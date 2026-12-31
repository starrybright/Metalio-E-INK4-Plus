#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <lvgl.h>
#include "sysmgmt/update/update_presentation.h"
#include "assets/lang_config.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

static constexpr const char* TAG = "OtaConfirmDlg";
static constexpr uint32_t kUserChoiceTimeoutMs = 120000;  // 等用户操作，最长 2 分钟
static constexpr size_t kVerCap = 48;
static constexpr size_t kMsgCap = 160;
static constexpr lv_coord_t kBtnH = UiSy(44);
static constexpr lv_coord_t kCardMargin = UiSx(80);
static constexpr lv_coord_t kCardMinH = UiSy(144);  // 短文案弹窗的最小高度
static constexpr lv_coord_t kCardPad = UiSx(20);
static constexpr lv_coord_t kCardRowGap = UiSy(20);
static constexpr lv_coord_t kBtnRowExtra = UiSy(4);
static constexpr lv_coord_t kColRowGap = UiSy(10);

static std::atomic<bool> s_input_locked{false};
static std::atomic<bool> s_ui_alive{false};
static std::atomic<uint32_t> s_gen{0};
// 已選擇升級、確認框 backdrop 保留交接給進度頁期間為 true：輸入維持鎖定、
// 選擇不可重複，backdrop 直到進度 overlay 建好（CompleteHandoff）或失敗
// 路徑 Dismiss 才移除，底層頁面不會在交接空檔被畫出。
static std::atomic<bool> s_handoff{false};

static lv_obj_t* s_root = nullptr;
static bool s_power_held = false;

static SemaphoreHandle_t s_choice_done = nullptr;

struct OtaConfirmSyncState {
    uint32_t gen = 0;
    OtaConfirmDialog::Choice choice = OtaConfirmDialog::Choice::Failed;
    char current[kVerCap] = {};
    char next[kVerCap] = {};
};

static OtaConfirmSyncState s_sync{};

static std::unique_ptr<OtaConfirmDialog::ChoiceCallback> s_async_cb;

static UiModal s_window_modal;

static void CopyCapped(char* dst, size_t cap, const char* src) {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr || src[0] == '\0') {
        std::snprintf(dst, cap, "%s", "—");
        return;
    }
    std::snprintf(dst, cap, "%s", src);
}

static bool EnsureSems() {
    if (s_choice_done == nullptr) {
        s_choice_done = xSemaphoreCreateBinary();
    }
    return s_choice_done != nullptr;
}

static void DrainSem(SemaphoreHandle_t sem) {
    if (sem == nullptr) {
        return;
    }
    while (xSemaphoreTake(sem, 0) == pdTRUE) {
    }
}

static bool LvAsyncCallLocked(lv_async_cb_t cb, void* user_data) {
    if (cb == nullptr) {
        return false;
    }
    auto* adapter = LVAdapterDisplay::Instance();
    if (adapter == nullptr || !adapter->IsReady()) {
        ESP_LOGW(TAG, "adapter not ready");
        return false;
    }
    if (!adapter->LockUi(-1)) {
        ESP_LOGW(TAG, "adapter lock failed");
        return false;
    }
    const bool ok = (lv_async_call(cb, user_data) == LV_RESULT_OK);
    adapter->UnlockUi();
    if (!ok) {
        ESP_LOGW(TAG, "lv_async_call failed");
    }
    return ok;
}

// full_refresh=true 用於關閉回底層頁面（整張 backdrop 消失、差異範圍大，
// 全刷清殘影）；交接拆除與開啟前清理傳 false，backdrop 與底層不變，
// 只讓差分更新動中間卡片範圍（部分更新試點）。
static void TeardownUi(bool full_refresh = true) {
    if (s_power_held) {
        PowerPolicy::GetInstance().Release(PowerNeed::OtaDownload);
        s_power_held = false;
    }
    lv_obj_t* root = s_root;
    s_root = nullptr;
    s_ui_alive.store(false, std::memory_order_release);
    if (root != nullptr && lv_obj_is_valid(root)) {
        lv_obj_delete(root);
        if (full_refresh) {
            if (auto* adapter = LVAdapterDisplay::Instance()) {
                adapter->RequestFullOnNextCommit();
            }
        }
    }
}

// 進入升級交接狀態：保留全屏 backdrop 與輸入鎖，modal 改 Locked 使
// 返回／Home 不再觸發取消。確認框外觀原樣不動：改文案會使該行失效、
// 下一個 tick 先 commit 一次中間幀（閃一下升級字眼），之後才換進度卡；
// 交接空檔只剩喚醒／排程延遲，一次轉場直接到進度畫面即可。
// 須在 LVGL 上下文或持 UI 鎖時呼叫。
static void BeginHandoffUi() {
    s_handoff.store(true, std::memory_order_release);
    if (s_root != nullptr && lv_obj_is_valid(s_root)) {
        s_window_modal.Bind(s_root, nullptr, nullptr, UiModalPolicy::Locked);
    }
    ESP_LOGI(TAG, "upgrade handoff: backdrop retained until progress screen");
}

void FinishChoice(OtaConfirmDialog::Choice choice) {
    if (!s_input_locked.load(std::memory_order_acquire) || s_handoff.load(std::memory_order_acquire)) {
        return;
    }
    const uint32_t gen = s_gen.load(std::memory_order_acquire);
    if (s_sync.gen != gen) {
        return;
    }

    ESP_LOGD(TAG, "user choice=%d", static_cast<int>(choice));
    s_sync.choice = choice;
    if (choice == OtaConfirmDialog::Choice::Upgrade) {
        // 不先拆框：backdrop 保留到進度 overlay 建好才移除，避免閃回底層頁面。
        BeginHandoffUi();
    } else {
        TeardownUi();
        s_input_locked.store(false, std::memory_order_release);
    }

    auto cb = std::move(s_async_cb);
    s_async_cb.reset();

    if (s_choice_done != nullptr) {
        xSemaphoreGive(s_choice_done);
    }

    if (cb && *cb) {
        (*cb)(choice);
    }
}

static void OnMaskClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    FinishChoice(OtaConfirmDialog::Choice::RemindLater);
}

static void OnUpgradeClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    FinishChoice(OtaConfirmDialog::Choice::Upgrade);
}

static void OnIgnoreClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    FinishChoice(OtaConfirmDialog::Choice::IgnorePersist);
}

static void OnRemindClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    FinishChoice(OtaConfirmDialog::Choice::RemindLater);
}

static lv_obj_t* MakeButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, lv_coord_t width) {
    auto* btn = ScreenCreateSelectableOption(parent, text, cb, 0);
    lv_obj_set_width(btn, width);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_set_style_min_height(btn, kBtnH, 0);
    return btn;
}

void BuildUi(const char* current_ver, const char* new_ver, OtaConfirmDialog::Mode mode, int auto_seconds = 0) {
    // 開啟前清理殘留 root 不強制全刷，避免全刷混入開啟那一幀。
    TeardownUi(false);

    if (StandbyPresentation::IsActive()) {
        StandbyPresentation::ExitEpdSleep();
    }

    lv_obj_t* parent = lv_layer_top();
    if (parent == nullptr) {
        ESP_LOGE(TAG, "lv_layer_top null");
        return;
    }

    lv_obj_t* root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(root, 0, 0);
    ScreenApplyDotBackdrop(root);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(root, OnMaskClicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_move_foreground(root);

    const bool boot = (mode == OtaConfirmDialog::Mode::Boot);
    const bool sd = (mode == OtaConfirmDialog::Mode::Sd);
    const bool manual = (mode == OtaConfirmDialog::Mode::Manual);
    const bool bt_sd = (mode == OtaConfirmDialog::Mode::BtSd);

    lv_obj_t* card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_HOR_RES - kCardMargin, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(card, kCardMinH, 0);
    lv_obj_center(card);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, kCardRowGap, 0);
    ScreenStyleDialogCard(card, kCardPad);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, [](lv_event_t* e) { lv_event_stop_bubbling(e); }, LV_EVENT_CLICKED, nullptr);

    char msg[kMsgCap];
    if (sd && new_ver != nullptr && new_ver[0] != '\0') {
        std::snprintf(msg, sizeof(msg), LangString_OTA_SD_CONFIRM_VER_FMT, current_ver, new_ver);
    } else if (sd) {
        std::snprintf(msg, sizeof(msg), LangString_OTA_SD_CONFIRM_FMT, current_ver);
    } else if (manual && auto_seconds > 0 && new_ver != nullptr && new_ver[0] != '\0' &&
               std::strcmp(new_ver, LangString_OTA_MANUAL) != 0) {
        std::snprintf(msg, sizeof(msg), LangString_OTA_MANUAL_AUTO_VER_FMT, current_ver, new_ver, auto_seconds);
    } else if (manual && auto_seconds > 0) {
        std::snprintf(msg, sizeof(msg), LangString_OTA_MANUAL_AUTO_FMT, auto_seconds);
    } else if (manual && new_ver != nullptr && new_ver[0] != '\0' &&
               std::strcmp(new_ver, LangString_OTA_MANUAL) != 0) {
        std::snprintf(msg, sizeof(msg), LangString_OTA_MANUAL_CONFIRM_VER_FMT, current_ver, new_ver);
    } else if (manual) {
        std::snprintf(msg, sizeof(msg), LangString_OTA_MANUAL_CONFIRM_FMT, current_ver);
    } else if (bt_sd) {
        std::snprintf(msg, sizeof(msg), LangString_BT_OTA_SD_CONFIRM_FMT, current_ver);
    } else {
        std::snprintf(msg, sizeof(msg), LangString_OTA_CONFIRM_FMT, new_ver);
    }

    lv_obj_t* lbl = lv_label_create(card);
    // 交接期間確認框外觀不變（見 BeginHandoffUi）：自動升級逾時可能先於
    // 建頁進入交接狀態，建頁仍顯示原確認文案，進度 overlay 建好才一次換掉。
    lv_label_set_text(lbl, msg);
    lv_obj_set_width(lbl, lv_pct(100));
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);

    if (boot) {
        lv_obj_t* col = lv_obj_create(card);
        lv_obj_remove_style_all(col);
        lv_obj_set_width(col, lv_pct(100));
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, kColRowGap, 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);

        const lv_coord_t btn_w = lv_pct(100);
        MakeButton(col, LangString_OTA_UPGRADE_NOW, OnUpgradeClicked, btn_w);
        MakeButton(col, LangString_OTA_IGNORE_VERSION, OnIgnoreClicked, btn_w);
        MakeButton(col, LangString_OTA_REMIND_LATER, OnRemindClicked, btn_w);
    } else {
        lv_obj_t* row = lv_obj_create(card);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(row, kBtnH + kBtnRowExtra, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

        MakeButton(row, LangString_OTA_UPGRADE_NOW, OnUpgradeClicked, lv_pct(46));
        MakeButton(row, LangString_COMMON_CANCEL, OnRemindClicked, lv_pct(46));
    }

    lv_obj_update_layout(root);
    lv_obj_center(card);
    // 開啟不強制全刷（部分更新試點）：全屏 invalidate 確保舊畫面範圍都被
    // 重繪進 framebuffer，面板端差分只驅動變了的像素（backdrop＋卡片）。
    lv_obj_invalidate(root);
    PowerPolicy::GetInstance().Acquire(PowerNeed::OtaDownload);
    s_power_held = true;
    s_root = root;
    if (s_handoff.load(std::memory_order_acquire)) {
        s_window_modal.Bind(root, nullptr, nullptr, UiModalPolicy::Locked);
    } else {
        s_window_modal.Bind(root, [](void*) { FinishChoice(OtaConfirmDialog::Choice::RemindLater); });
    }
    s_ui_alive.store(true, std::memory_order_release);
    ESP_LOGI(TAG, "shown mode=%s cur=%s new=%s",
             boot ? "boot" : (sd ? "sd" : (manual ? "manual" : (bt_sd ? "bt_sd" : "about"))),
             current_ver, new_ver);
}

struct OtaConfirmBuildMsg {
    uint32_t gen = 0;
    OtaConfirmDialog::Mode mode = OtaConfirmDialog::Mode::Boot;
    int auto_seconds = 0;
    char current[kVerCap] = {};
    char next[kVerCap] = {};
};

static void AsyncBuild(void* p) {
    auto* msg = static_cast<OtaConfirmBuildMsg*>(p);
    if (msg == nullptr) {
        return;
    }
    const bool still =
        (msg->gen == s_gen.load(std::memory_order_acquire)) && s_input_locked.load(std::memory_order_acquire);
    if (still) {
        BuildUi(msg->current, msg->next, msg->mode, msg->auto_seconds);
    }
    // 世代已失效的遲到建頁不得改寫新一代的 choice／輸入鎖狀態。
    if (s_choice_done != nullptr && msg->gen == s_gen.load(std::memory_order_acquire) &&
        (!still || !s_ui_alive.load(std::memory_order_acquire))) {
        // 建页失败：通知调用方重试，不伪造用户选择
        s_sync.choice = OtaConfirmDialog::Choice::Failed;
        s_input_locked.store(false, std::memory_order_release);
        xSemaphoreGive(s_choice_done);
    }
    delete msg;
}

static bool BeginShow(const char* current_version, const char* new_version, OtaConfirmDialog::Mode mode, bool blocking,
                      OtaConfirmDialog::ChoiceCallback cb, int auto_seconds = 0) {
    if (OtaUpgradeScreen::IsActive() || OtaConfirmDialog::IsActive()) {
        ESP_LOGW(TAG, "BeginShow rejected: overlay busy");
        return false;
    }
    if (!EnsureSems()) {
        ESP_LOGE(TAG, "no semaphore");
        return false;
    }

    std::unique_ptr<OtaConfirmDialog::ChoiceCallback> callback;
    if (!blocking) {
        callback.reset(new (std::nothrow) OtaConfirmDialog::ChoiceCallback(std::move(cb)));
        if (!callback) {
            ESP_LOGE(TAG, "operation=show_confirmation result=no_memory");
            return false;
        }
    }

    s_input_locked.store(true, std::memory_order_release);
    const uint32_t gen = s_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
    s_sync.gen = gen;
    s_sync.choice = OtaConfirmDialog::Choice::Failed;
    CopyCapped(s_sync.current, sizeof(s_sync.current), current_version);
    CopyCapped(s_sync.next, sizeof(s_sync.next), new_version);

    if (blocking) {
        s_async_cb.reset();
        DrainSem(s_choice_done);
    } else {
        s_async_cb = std::move(callback);
    }

    // About 在 LVGL 回调内直接建页，不能等待同一任务的异步结果。
    if (!blocking) {
        BuildUi(s_sync.current, s_sync.next, mode);
        if (!s_ui_alive.load(std::memory_order_acquire)) {
            s_input_locked.store(false, std::memory_order_release);
            s_async_cb.reset();
            return false;
        }
        return true;
    }

    auto* msg = new (std::nothrow) OtaConfirmBuildMsg{};
    if (msg == nullptr) {
        s_input_locked.store(false, std::memory_order_release);
        return false;
    }
    msg->gen = gen;
    msg->mode = mode;
    msg->auto_seconds = auto_seconds;
    CopyCapped(msg->current, sizeof(msg->current), current_version);
    CopyCapped(msg->next, sizeof(msg->next), new_version);

    if (!LvAsyncCallLocked(AsyncBuild, msg)) {
        delete msg;
        s_input_locked.store(false, std::memory_order_release);
        return false;
    }
    return true;
}

OtaConfirmDialog::Choice OtaConfirmDialog::ShowBlocking(const char* current_version, const char* new_version,
                                                        Mode mode, uint32_t auto_upgrade_ms) {
    const int auto_seconds = auto_upgrade_ms > 0 ? static_cast<int>(auto_upgrade_ms / 1000) : 0;
    if (!BeginShow(current_version, new_version, mode, true, nullptr, auto_seconds)) {
        return Choice::Failed;
    }
    const uint32_t wait_ms = auto_upgrade_ms > 0 ? auto_upgrade_ms : kUserChoiceTimeoutMs;
    if (xSemaphoreTake(s_choice_done, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        // 逾時與使用者點按可能同時發生：持 UI 鎖與 LVGL 回調序列化後再定案，
        // 已決定的選擇（取消／升級／建頁失敗）優先於逾時預設值。
        auto* adapter = LVAdapterDisplay::Instance();
        if (adapter != nullptr && adapter->IsReady() && adapter->LockUi(-1)) {
            Choice result;
            if (s_handoff.load(std::memory_order_acquire)) {
                result = Choice::Upgrade;
            } else if (!s_input_locked.load(std::memory_order_acquire)) {
                result = s_sync.choice;
            } else if (auto_upgrade_ms > 0) {
                s_sync.choice = Choice::Upgrade;
                BeginHandoffUi();
                result = Choice::Upgrade;
            } else {
                s_sync.choice = Choice::RemindLater;
                TeardownUi();
                s_input_locked.store(false, std::memory_order_release);
                result = Choice::RemindLater;
            }
            adapter->UnlockUi();
            ESP_LOGI(TAG, "confirmation timeout resolved choice=%d", static_cast<int>(result));
            return result;
        }
        Dismiss();
        if (auto_upgrade_ms > 0) {
            ESP_LOGI(TAG, "auto upgrade after %u ms without cancel", static_cast<unsigned>(auto_upgrade_ms));
            return Choice::Upgrade;
        }
        ESP_LOGI(TAG, "confirmation timed out; remind later");
        return Choice::RemindLater;
    }
    return s_sync.choice;
}

bool OtaConfirmDialog::ShowAsync(const char* current_version, const char* new_version, Mode mode, ChoiceCallback cb) {
    if (!cb) {
        return false;
    }
    return BeginShow(current_version, new_version, mode, false, std::move(cb));
}

void OtaConfirmDialog::Dismiss() {
    if (!s_input_locked.load(std::memory_order_acquire) && !s_ui_alive.load(std::memory_order_acquire)) {
        return;
    }
    s_gen.fetch_add(1, std::memory_order_acq_rel);

    auto finish = []() {
        TeardownUi();
        s_handoff.store(false, std::memory_order_release);
        s_input_locked.store(false, std::memory_order_release);
        s_async_cb.reset();
        if (s_choice_done != nullptr) {
            xSemaphoreGive(s_choice_done);
        }
    };

    // EPDiy 使用递归锁，LVGL 回调内可重入；其他任务也必须持锁拆 UI。
    auto* adapter = LVAdapterDisplay::Instance();
    if (adapter != nullptr && adapter->IsReady()) {
        if (adapter->LockUi(-1)) {
            finish();
            adapter->UnlockUi();
            ESP_LOGI(TAG, "dismissed (locked)");
            return;
        }
        ESP_LOGW(TAG, "dismiss: adapter lock failed");
        return;
    }

    finish();
    ESP_LOGI(TAG, "dismissed");
}

void OtaConfirmDialog::CompleteHandoff() {
    if (!s_handoff.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    // 進度 overlay 已建好並位於前景，現在才移除確認框 backdrop：
    // 兩者在同一 LVGL callback 內交接，下一次 flush 只會畫進度頁。
    // 世代推進使任何遲到的確認框建頁失效。
    s_gen.fetch_add(1, std::memory_order_acq_rel);
    // 交接拆除不強制全刷（部分更新試點）：兩框共用同一 backdrop，
    // 差分只動中間卡片範圍；舊卡片範圍由 delete 的 invalidate 涵蓋。
    TeardownUi(false);
    s_input_locked.store(false, std::memory_order_release);
    ESP_LOGI(TAG, "upgrade handoff complete: progress screen in foreground");
}

bool OtaConfirmDialog::IsActive() {
    return s_input_locked.load(std::memory_order_acquire);
}

void OtaConfirmDialog::ShowMissingPackageNotice() {
    if (!ScreenLvAsync([](void*) { ScreenShowToast(LangString_BT_OTA_FILE_MISSING); })) {
        ESP_LOGW(TAG, "operation=notify result=ui_queue_full");
    }
}

void OtaConfirmDialog::ShowNotice(const char* text) {
    if (!ScreenLvAsync([](void* message) { ScreenShowToast(static_cast<const char*>(message)); },
                       const_cast<char*>(text))) {
        ESP_LOGW(TAG, "operation=notify result=ui_queue_full");
    }
}
