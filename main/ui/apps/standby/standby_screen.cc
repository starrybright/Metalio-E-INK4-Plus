#include <atomic>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <lvgl.h>
#include "business/conversation/conversation_presentation.h"
#include "business/bluetooth/bluetooth_control.h"
#include "business/reader/book_cover_sidecar.h"
#include "ui/apps/book/book_screen.h"
#include "sysmgmt/power/standby_cover.h"
#include "ui/apps/assistant/assistant_screen.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/apps/standby/standby_classic.h"
#include "sysmgmt/power/standby_wallpaper.h"
#include "business/wallpaper/wallpaper_active.h"
#include "sysmgmt/power/power_lifecycle.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/rendering/wallpaper_frame.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static constexpr const char* TAG = "StandbyScreen";
static constexpr const char* kScreenId = "standby";

enum class StandbyVariant : uint8_t { None = 0, Classic = 1, Wallpaper = 2, WallpaperInfo = 3, Cover = 4 };

static bool s_as_overlay = false;
static lv_obj_t* s_standby_root = nullptr;
static lv_obj_t* s_overlay_root = nullptr;
static lv_obj_t* s_underlying_scr = nullptr;
static StandbyVariant s_variant = StandbyVariant::None;
static ReadingStandbyCoverMode s_cover_mode = ReadingStandbyCoverMode::Off;
// Show() 在轉向判定前先擷取的封面決策，MountVariant 消費；Create() 路徑自行判定。
static bool s_pending_cover = false;
static StandbyDisplayKind s_pending_kind = StandbyDisplayKind::Classic;
static ReadingStandbySnapshot s_pending_snapshot;
static std::atomic<uint32_t> s_paint_token{0};
static std::atomic<uint32_t> s_paint_flushed{0};
static SemaphoreHandle_t s_park_done = nullptr;
static std::atomic<bool> s_park_ok{false};
static std::atomic<unsigned> s_wake_request{0};
static uint64_t s_standby_started_ms = 0; // 当前待机开始时刻，由界面上下文维护
static uint64_t s_standby_total_ms = 0; // 已结束的待机累计时长
static bool s_standby_timing = false;

static void BeginStandbyTiming() {
    if (!s_standby_timing) {
        s_standby_started_ms = esp_timer_get_time() / 1000;
        s_standby_timing = true;
    }
}

static void EndStandbyTiming() {
    if (s_standby_timing) {
        s_standby_total_ms += esp_timer_get_time() / 1000 - s_standby_started_ms;
        s_standby_timing = false;
    }
}

uint64_t StandbyPresentation::TotalDurationMs() {
    return s_standby_total_ms + (s_standby_timing ? esp_timer_get_time() / 1000 - s_standby_started_ms : 0);
}

static void EnsureStandbyPortrait() {
    DisplayUiSetFullScreen(true);
    if (DisplayUiSetOrient(kDisplayUiPortrait)) {
        if (auto* disp = LVAdapterDisplay::Instance()) {
            disp->RequestFullOnNextCommit();
        }
    }
}

static void ClearStatusBindings() {
    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->BindStatusWidgets(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    }
}

static bool PreferWallpaperVariant() {
    return Wallpaper_HasStandbySelection();
}

static void TeardownVariant() {
    if (s_variant == StandbyVariant::Classic) {
        StandbyClassic_Teardown();
    } else if (s_variant == StandbyVariant::Wallpaper) {
        StandbyWallpaper_Teardown();
    } else if (s_variant == StandbyVariant::WallpaperInfo) {
        StandbyWallpaper_Teardown();
        StandbyClassic_Teardown();
    } else if (s_variant == StandbyVariant::Cover) {
        StandbyCover_Teardown();
        StandbyClassic_Teardown();
    }
    s_variant = StandbyVariant::None;
    s_cover_mode = ReadingStandbyCoverMode::Off;
    s_pending_cover = false;
}

// 兩層待機模型：一般待機＝既有經典／桌布模式；閱讀中待機＝封面模式
// 覆蓋一般待機，僅閱讀中且封面快取就緒時生效（ResolveStandbyDisplay
// 為優先序唯一來源）。無封面不顯示佔位，直接退回一般待機。
static StandbyDisplayKind DecideStandbyDisplay(ReadingStandbySnapshot& snapshot) {
    const ReadingStandbyCoverMode mode = Wallpaper_ReadingStandbyCoverMode();
    bool on_reading = false;
    bool cover_ready = false;
    if (mode != ReadingStandbyCoverMode::Off && BookScreen::CaptureReadingStandbySnapshot(snapshot)) {
        on_reading = snapshot.valid;
        cover_ready = BookStandbyCoverReady(snapshot.book_path.c_str());
    }
    return ResolveStandbyDisplay(mode, on_reading, cover_ready, PreferWallpaperVariant(),
                                 Wallpaper_GetDisplayMode(true));
}

static bool IsCoverKind(StandbyDisplayKind kind) {
    return kind == StandbyDisplayKind::CoverOnly || kind == StandbyDisplayKind::CoverInfo ||
           kind == StandbyDisplayKind::CoverProgress;
}

static void MountByKind(StandbyDisplayKind kind, lv_obj_t* root, bool as_overlay,
                        const ReadingStandbySnapshot& snapshot) {
    s_standby_root = root;
    switch (kind) {
        case StandbyDisplayKind::WallpaperInfo:
            s_variant = StandbyVariant::WallpaperInfo;
            ESP_LOGI(TAG, "variant=wallpaper_info");
            StandbyWallpaper_Build(root);
            StandbyWallpaper_StartLoad();
            StandbyInfoOverlay_Build(root, Wallpaper_StandbyInfoTodosEnabled());
            StandbyClassic_StartRuntime();
            break;
        case StandbyDisplayKind::WallpaperFullscreen:
        case StandbyDisplayKind::WallpaperOverlay:
            s_variant = StandbyVariant::Wallpaper;
            ESP_LOGI(TAG, "variant=wallpaper");
            StandbyWallpaper_Build(root);
            StandbyWallpaper_StartLoad();
            break;
        case StandbyDisplayKind::CoverOnly:
        case StandbyDisplayKind::CoverInfo:
        case StandbyDisplayKind::CoverProgress: {
            s_variant = StandbyVariant::Cover;
            s_cover_mode = Wallpaper_ReadingStandbyCoverMode();
            ESP_LOGI(TAG, "variant=reading_cover mode=%u", static_cast<unsigned>(s_cover_mode));
            StandbyCover_Build(root, s_cover_mode, snapshot);
            if (s_cover_mode == ReadingStandbyCoverMode::CoverInfo) {
                // 清單卡開關與桌布「全螢幕＋資訊」共用同一值。
                StandbyInfoOverlay_Build(
                    root, ReadingStandbyCoverInfoTodosEnabled(s_cover_mode, Wallpaper_StandbyInfoTodosEnabled()));
                StandbyClassic_StartRuntime();
            }
            StandbyCover_StartLoad();
            break;
        }
        case StandbyDisplayKind::Classic:
        default:
            s_variant = StandbyVariant::Classic;
            ESP_LOGI(TAG, "variant=classic");
            StandbyClassic_Build(root, as_overlay);
            StandbyClassic_StartRuntime();
            break;
    }
}

static void MountVariant(lv_obj_t* root, bool as_overlay) {
    ReadingStandbySnapshot snapshot;
    StandbyDisplayKind kind;
    if (s_pending_cover) {
        snapshot = s_pending_snapshot;
        kind = s_pending_kind;
        s_pending_cover = false;
    } else {
        kind = DecideStandbyDisplay(snapshot);
    }
    MountByKind(kind, root, as_overlay, snapshot);
}

// 封面快取讀取失敗（罕見：就緒後檔案被刪／損壞／記憶體不足）時，
// 同步退回一般待機（經典／桌布），不顯示空白或錯誤訊息，待機流程不中斷。
void StandbyCoverLoadFailed() {
    if (s_variant != StandbyVariant::Cover || s_standby_root == nullptr) {
        return;
    }
    ESP_LOGW(TAG, "reading cover unavailable; fallback to existing standby");
    StandbyPresentation::InfoOverlaySetUnderlyingHidden(false);
    lv_obj_t* root = s_standby_root;
    const bool as_overlay = s_as_overlay;
    TeardownVariant();
    lv_obj_clean(root);
    const StandbyDisplayKind kind =
        ResolveStandbyDisplay(ReadingStandbyCoverMode::Off, false, false, PreferWallpaperVariant(),
                              Wallpaper_GetDisplayMode(true));
    MountByKind(kind, root, as_overlay, ReadingStandbySnapshot{});
}

static void TeardownHostState() {
    EndStandbyTiming();
    // 保險：資訊卡重畫的底層隱藏若有殘留，拆卸前先還原，避免底層畫面缺件。
    StandbyPresentation::InfoOverlaySetUnderlyingHidden(false);
    TeardownVariant();
    WallpaperFrame_Clear();
    DisplayUiSetFullScreen(false);
    PowerLifecycleSetStandby(false);
    BluetoothResumeAfterStandby();
    s_as_overlay = false;
    s_standby_root = nullptr;
    s_overlay_root = nullptr;
    s_underlying_scr = nullptr;
}

static void OnOverlayDeleted(lv_event_t* /*e*/) {
    if (!PowerLifecycleIsStandby()) {
        return;
    }
    TeardownHostState();
}

static void OnScreenUnloaded(lv_event_t* /*e*/) {
    if (s_as_overlay) {
        return;
    }
    TeardownHostState();
}

static bool StandbyOnVkKey(const char* /*key_name*/) {
    return true;
}

lv_obj_t* StandbyScreen::Create() {
    BeginStandbyTiming();
    EnsureStandbyPortrait();
    lv_obj_t* scr = lv_obj_create(nullptr);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    ClearStatusBindings();
    s_as_overlay = false;
    PowerLifecycleSetStandby(true);
    MountVariant(scr, false);
    lv_obj_add_event_cb(scr, OnScreenUnloaded, LV_EVENT_SCREEN_UNLOADED, nullptr);
    VkKey_AttachScreen(scr, kScreenId,
                       VkKeyScreenDesc{StandbyScreen::Create, StandbyOnVkKey, StandbyPresentation::HandleBootClick,
                                       StandbyPresentation::HandleBootLongPress});
    return scr;
}

void StandbyPresentation::Show() {
    if (PowerLifecycleIsStandby()) {
        return;
    }
    lv_obj_t* under = lv_screen_active();
    if (!under || !BluetoothPauseForStandby()) {
        ESP_LOGW(TAG, "standby deferred, no screen or Bluetooth busy");
        return;
    }
    if (!PowerPolicy::GetInstance().CanStartStandby()) {
        BluetoothResumeAfterStandby();
        ESP_LOGW(TAG, "standby blocked by power policy");
        return;
    }
    ScreenFrontlightHide();
    s_wake_request.store(0);
    PowerLifecycleSetStandbyResuming(false);
    // 藍牙／電源閘門通過後、轉向與底圖準備前判定閱讀封面：
    // 快照須反映進入待機當下的閱讀狀態，延後待機時不提前判定。
    s_pending_kind = DecideStandbyDisplay(s_pending_snapshot);
    s_pending_cover = IsCoverKind(s_pending_kind);
    // 預備中的封面解碼讓路給待機流程，避免與 SD 停放搶資源。
    BookStandbyCoverPrepareCancel();
    PowerLifecyclePrepareStandbyOverlay();
    ESP_LOGI(TAG, "show overlay on screen=%p", static_cast<void*>(under));
    if (s_pending_cover || !PreferWallpaperVariant()) {
        EnsureStandbyPortrait();
    }

    lv_obj_t* overlay = lv_obj_create(under);
    lv_obj_remove_style_all(overlay);
    // Standby covers the drawable screen, independently of the underlying
    // page's flex/grid placement and scroll offset.
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_FLOATING);
    lv_obj_set_size(overlay, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);

    s_underlying_scr = under;
    s_overlay_root = overlay;
    s_as_overlay = true;
    BeginStandbyTiming();
    PowerLifecycleSetStandby(true);
    s_paint_token.fetch_add(1, std::memory_order_relaxed);
    s_paint_flushed.store(0, std::memory_order_relaxed);

    MountVariant(overlay, true);
    lv_obj_move_foreground(overlay);
    lv_obj_add_event_cb(overlay, OnOverlayDeleted, LV_EVENT_DELETE, nullptr);

    // 前光关在 Park 上墨之后（见 ParkEpdForStandby），勿在此提前灭

    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->BeginStandbyEnterPaint();
    }

    if (!PowerLifecyclePauseStandbyActivities()) {
        ESP_LOGW(TAG, "standby: LP session not armed, restoring UI");
        Dismiss();
    }
}

void StandbyPresentation::QueueWakeFrame() {
    if (!HasWakeRequest() || PowerLifecycleIsPoweringOff()) {
        return;
    }
    PowerLifecycleSetStandbyResuming(true);
    const auto token = static_cast<uintptr_t>(s_paint_token.load());
    if (!ScreenLvAsyncUrgent([](void* arg) {
            if (reinterpret_cast<uintptr_t>(arg) != s_paint_token.load() ||
                !IsActive() || !HasWakeRequest() || PowerLifecycleIsPoweringOff() ||
                !s_overlay_root || !s_underlying_scr || lv_screen_active() != s_underlying_scr) {
                return;
            }
            auto* disp = LVAdapterDisplay::Instance();
            if (!disp) {
                return;
            }
            // 只恢复画面，输入和 SD 访问仍由 FinishWake 统一放行。
            ExitEpdSleep();
            lv_obj_add_flag(s_overlay_root, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(s_underlying_scr);
            lv_refr_now(nullptr);
            if (IsResuming() || EpdGetStats().last_error != ESP_OK) {
                ESP_LOGW(TAG, "wake frame incomplete, retry on dismiss");
                disp->RequestNextFullRefresh();
            }
        }, reinterpret_cast<void*>(token))) {
        ESP_LOGW(TAG, "wake queue busy, refresh on dismiss");
    }
}

void StandbyPresentation::Dismiss() {
    if (!PowerLifecycleIsStandby()) {
        return;
    }
    ExitEpdSleep();
    // 唤醒推白帧完成前保持恢复窗口，前台应用业务等到画面落墨后再继续。
    PowerLifecycleSetStandbyResuming(true);
    PowerLifecycleResumeStandbyStorage();
    ESP_LOGI(TAG, "dismiss overlay (under=%p variant=%u)", static_cast<void*>(s_underlying_scr),
             static_cast<unsigned>(s_variant));

    if (s_variant == StandbyVariant::Classic || s_variant == StandbyVariant::WallpaperInfo ||
        s_variant == StandbyVariant::Cover) {
        StandbyClassic_StopRuntime();
    }
    // 保險：還原資訊卡重畫期間可能殘留的底層隱藏，喚醒後底層畫面須完整。
    InfoOverlaySetUnderlyingHidden(false);

    lv_obj_t* overlay = s_overlay_root;
    s_overlay_root = nullptr;
    EndStandbyTiming();
    PowerLifecycleSetStandby(false);

    if (overlay != nullptr) {
        lv_obj_remove_event_cb(overlay, OnOverlayDeleted);
        // 先卸变体像素/timer，再删 overlay，避免 DELETE 回调二次 Teardown
        TeardownVariant();
        lv_obj_delete(overlay);
    } else {
        TeardownVariant();
    }

    s_as_overlay = false;
    s_standby_root = nullptr;
    s_underlying_scr = nullptr;

    DisplayUiSetFullScreen(false);
    PowerLifecycleResumeStandbyActivities();
    BluetoothResumeAfterStandby();
    // 勿在此 FullRefresh：会堵 LVGL 数秒，浅醒后侧键同步易把仍按下的电源当成已满长按→关机图
    // 底层下一帧落墨后再开前光（见 RequestRestoreFrontlightAfterCommit）
    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->RequestRestoreFrontlightAfterCommit();
        if (lv_screen_active() != nullptr) {
            lv_obj_invalidate(lv_screen_active());
        }
    }
    PowerLifecycleFinishStandbyResume();
}

bool StandbyPresentation::IsActive() {
    return PowerLifecycleIsStandby();
}

bool StandbyPresentation::IsResuming() {
    return PowerLifecycleIsStandbyResuming();
}

void StandbyPresentation::RequestWake(bool assistant) {
    s_wake_request.store(assistant ? 2 : 1, std::memory_order_release);
}

bool StandbyPresentation::HasWakeRequest() {
    return s_wake_request.load(std::memory_order_acquire) != 0;
}

void StandbyPresentation::FinishWake() {
    const unsigned request = s_wake_request.exchange(0);
    Dismiss();
    if (request == 2) {
        ConversationPresentation::RequestOpen();
    }
}

bool StandbyPresentation::IsPaintReady() {
    if (!PowerLifecycleIsStandby()) {
        return false;
    }
    if (s_variant == StandbyVariant::Wallpaper || s_variant == StandbyVariant::WallpaperInfo) {
        // 資訊卡資料於建構時同步套用，就緒條件同桌布解碼（含失敗，Park 時退回經典）。
        return StandbyWallpaper_IsContentReady();
    }
    if (s_variant == StandbyVariant::Cover) {
        // 封面快取讀檔完成才 Park；失敗已同步退回既有 variant，不會停在此分支。
        return StandbyCover_IsContentReady();
    }
    // 经典页：须等至少一帧 flush 落地，避免 standby_lp 过早 Park 在 CPU0 上再次刷屏
    const uint32_t tok = s_paint_token.load(std::memory_order_relaxed);
    return tok != 0 && s_paint_flushed.load(std::memory_order_relaxed) == tok;
}

void StandbyPresentation::NotifyFlushCompleted() {
    if (!PowerLifecycleIsStandby()) {
        return;
    }
    const uint32_t tok = s_paint_token.load(std::memory_order_relaxed);
    if (tok != 0) {
        s_paint_flushed.store(tok, std::memory_order_relaxed);
    }
}

static void ParkEpdAsync(void* /*arg*/) {
    if (auto* disp = LVAdapterDisplay::Instance()) {
        s_park_ok.store(disp->ParkEpdForStandby());
    }
    if (s_park_done != nullptr) {
        xSemaphoreGive(s_park_done);
    }
}

bool StandbyPresentation::EnterEpdSleep() {
    if (!PowerLifecycleIsStandby()) {
        return false;
    }
    // Park 刷屏放到 lv_epdiy_tick（CPU1）执行，避免 standby_lp（CPU0）堵死 IDLE0→WDT
    if (s_park_done == nullptr) {
        s_park_done = xSemaphoreCreateBinary();
    }
    if (s_park_done == nullptr) {
        return false;
    }
    s_park_ok.store(false);
    while (xSemaphoreTake(s_park_done, 0) == pdTRUE) {
    }
    ESP_LOGI(TAG, "park: queue on LVGL tick");
    bool queued = false;
    for (int i = 0; i < 40 && !queued; ++i) {
        queued = ScreenLvAsyncUrgent(ParkEpdAsync);
        if (!queued) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (!queued) {
        ESP_LOGW(TAG, "park: async fail, direct on caller");
        if (auto* disp = LVAdapterDisplay::Instance()) {
            return disp->ParkEpdForStandby();
        }
        return false;
    }
    // 等待已排队的回调结束，避免超时后重入 Park 或与唤醒竞争。
    xSemaphoreTake(s_park_done, portMAX_DELAY);
    return s_park_ok.load();
}

void StandbyPresentation::ExitEpdSleep() {
    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->WakeEpdFromStandby();
    }
}

bool StandbyPresentation::HandleBootClick() {
    if (!PowerLifecycleIsStandby()) {
        return false;
    }
    ESP_LOGI(TAG, "boot short -> ignore (stay standby)");
    return true;
}

bool StandbyPresentation::HandleBootLongPress() {
    if (!PowerLifecycleIsStandby()) {
        return false;
    }
    ESP_LOGI(TAG, "boot long -> dismiss + assistant (hold-through)");
    RequestWake(true);
    return true;
}

bool StandbyPresentation::InfoOverlayActive() {
    return PowerLifecycleIsStandby() && s_variant == StandbyVariant::WallpaperInfo;
}

bool StandbyPresentation::CoverActive() {
    return PowerLifecycleIsStandby() && s_variant == StandbyVariant::Cover;
}

ReadingStandbyCoverMode StandbyPresentation::CoverMode() {
    return CoverActive() ? s_cover_mode : ReadingStandbyCoverMode::Off;
}

bool StandbyPresentation::CardOverlayActive() {
    if (!PowerLifecycleIsStandby()) {
        return false;
    }
    if (s_variant == StandbyVariant::WallpaperInfo) {
        return true;
    }
    return s_variant == StandbyVariant::Cover && s_cover_mode != ReadingStandbyCoverMode::CoverOnly;
}

bool StandbyPresentation::InfoOverlayCardArea(int index, int* x1, int* y1, int* x2, int* y2) {
    if (x1 == nullptr || y1 == nullptr || x2 == nullptr || y2 == nullptr || !CardOverlayActive()) {
        return false;
    }
    lv_area_t area;
    const bool cover_text = s_variant == StandbyVariant::Cover &&
                            s_cover_mode == ReadingStandbyCoverMode::CoverProgress;
    const bool ok = cover_text ? (index == 0 && StandbyCover_TextArea(&area))
                               : StandbyInfoOverlay_GetCardArea(index, &area);
    if (!ok) {
        return false;
    }
    *x1 = area.x1;
    *y1 = area.y1;
    *x2 = area.x2;
    *y2 = area.y2;
    return true;
}

void StandbyPresentation::InfoOverlayInvalidateCard(int index) {
    if (!CardOverlayActive()) {
        return;
    }
    if (s_variant == StandbyVariant::Cover && s_cover_mode == ReadingStandbyCoverMode::CoverProgress) {
        if (index == 0) {
            StandbyCover_InvalidateText();
        }
        return;
    }
    StandbyInfoOverlay_InvalidateCard(index);
}

int StandbyPresentation::InfoOverlayCardRadius() {
    if (s_variant == StandbyVariant::Cover && s_cover_mode == ReadingStandbyCoverMode::CoverProgress) {
        return 0;
    }
    return StandbyInfoOverlay_CardRadius();
}

bool StandbyPresentation::InfoOverlayFallbackToClassic() {
    if ((!CardOverlayActive() && !CoverActive()) || s_standby_root == nullptr) {
        return false;
    }
    ESP_LOGW(TAG, "card overlay image unavailable; fallback to classic standby");
    // 退回經典前確保底層隱藏已還原（RenderStandbyInfoCards 正常路徑會先還原，這裡防殘留）。
    InfoOverlaySetUnderlyingHidden(false);
    StandbyWallpaper_Teardown();
    StandbyCover_Teardown();
    StandbyClassic_Teardown();
    s_cover_mode = ReadingStandbyCoverMode::Off;
    lv_obj_clean(s_standby_root);
    s_variant = StandbyVariant::Classic;
    StandbyClassic_Build(s_standby_root, s_as_overlay);
    StandbyClassic_StartRuntime();
    return true;
}

// 資訊卡重畫期間被本函式隱藏的物件（只還原這些，原本就隱藏的不動）。
static std::vector<lv_obj_t*> s_info_hidden_objs;
static bool s_info_underlying_bg_saved = false;
static lv_opa_t s_info_underlying_bg_opa = LV_OPA_COVER;

static void InfoOverlayHideChildren(lv_obj_t* parent, lv_obj_t* keep) {
    if (parent == nullptr) {
        return;
    }
    const uint32_t count = lv_obj_get_child_count(parent);
    for (uint32_t i = 0; i < count; ++i) {
        lv_obj_t* child = lv_obj_get_child(parent, i);
        if (child == keep || lv_obj_has_flag(child, LV_OBJ_FLAG_HIDDEN)) {
            continue;
        }
        lv_obj_add_flag(child, LV_OBJ_FLAG_HIDDEN);
        s_info_hidden_objs.push_back(child);
    }
}

void StandbyPresentation::InfoOverlaySetUnderlyingHidden(bool hidden) {
    if (hidden) {
        if (!s_info_hidden_objs.empty() || s_info_underlying_bg_saved) {
            return;  // 已處於隱藏狀態，避免重複收集與覆寫保存值
        }
        // 底層畫面：子物件（除待機 overlay 外）全部隱藏，畫面自身背景暫改透明，
        // 否則 LVGL 重畫卡片裁剪區時會把底層畫面重畫進緩衝、覆蓋已寫入的桌布。
        if (s_underlying_scr != nullptr) {
            InfoOverlayHideChildren(s_underlying_scr, s_overlay_root);
            s_info_underlying_bg_opa = lv_obj_get_style_bg_opa(s_underlying_scr, LV_PART_MAIN);
            s_info_underlying_bg_saved = true;
            lv_obj_set_style_bg_opa(s_underlying_scr, LV_OPA_TRANSP, LV_PART_MAIN);
        }
        InfoOverlayHideChildren(lv_layer_top(), nullptr);
        InfoOverlayHideChildren(lv_layer_sys(), nullptr);
        ESP_LOGD(TAG, "info overlay: underlying hidden (%u objs)",
                 static_cast<unsigned>(s_info_hidden_objs.size()));
        return;
    }
    for (lv_obj_t* obj : s_info_hidden_objs) {
        if (lv_obj_is_valid(obj)) {
            lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
    s_info_hidden_objs.clear();
    if (s_info_underlying_bg_saved) {
        if (s_underlying_scr != nullptr && lv_obj_is_valid(s_underlying_scr)) {
            lv_obj_set_style_bg_opa(s_underlying_scr, s_info_underlying_bg_opa, LV_PART_MAIN);
        }
        s_info_underlying_bg_saved = false;
    }
}
