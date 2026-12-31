#include <algorithm>
#include <cstring>
#include <new>
#include <optional>
#include <esp_log.h>
#include <esp_timer.h>
#include "ui/common/drawing/display.h"
#include "business/conversation/conversation_presentation.h"
#include "business/conversation/conversation_controller.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/widgets/binding_panel.h"
#include "ui/apps/assistant/assistant_screen.h"
#include "assets/lang_screen.h"
#include "ui/apps/book/reader/book_voice_bridge.h"
#include "ui/apps/assistant/assistant_boot_photo.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "ui/apps/assistant/assistant_ingest.h"
#include "ui/apps/assistant/assistant_person.h"
#include "ui/apps/assistant/assistant_paginate.h"
#include "ui/apps/assistant/assistant_ptt.h"
#include "ui/apps/assistant/assistant_render.h"
#include "ui/apps/assistant/assistant_vk.h"
#include "boards/common/board/board.h"
#include "business/conversation/chat_cloud.h"
#include "business/conversation/person_store_core.h"
#include "business/checklist/checklist_service.h"
#include "business/yunxin_binding/yunxin_binding.h"
#include "infra/diagnostics/firmware_memory.h"
#include "ui/common/drawing/a2ui/a2ui.h"
#include "ui/common/drawing/a2ui/a2ui_image.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/boot_key_handler.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/input/vk_page_repeat.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static std::optional<PowerNeedHold> s_network_hold;  // 仅由 LVGL 生命周期持有，独立于语音通道
static std::atomic<bool> s_standby{false};           // 阻止待机期间的迟到语音启动和 UI 更新
static UiPageLifecycle s_page_lifecycle;

static AssistantUiState s_ui_state;

AssistantUiState& Assistant_State() {
    return s_ui_state;
}

bool Assistant_OnVkKey(const char* key) {
    if (key == nullptr) {
        return false;
    }
    if (AssistantPhoto_ClosePreview()) {
        return true;
    }

    // 89.36（§7 R2）：橋接覆蓋頁開著時第一次返回先關覆蓋頁、吃掉按鍵
    // （B 語意在對話畫面側的對應實作）；vk_prev 在覆蓋頁內平時是翻頁，
    // 已在頂端再按才關頁；vk_next 捲動，不關頁。
    if (BridgeOverlayIsOpen()) {
        if (std::strcmp(key, "vk_home") == 0) {
            BridgeCloseOverlay();
            return true;
        }
        if (std::strcmp(key, "vk_prev") == 0) {
            if (!BridgeOverlayScrollBy(-1)) {
                BridgeCloseOverlay();
            }
            return true;
        }
        if (std::strcmp(key, "vk_next") == 0) {
            BridgeOverlayScrollBy(1);
            return true;
        }
        return true;
    }

    // vk_home：直接出栈（阅读进百问回阅读）；不翻页、不清栈回首页
    if (std::strcmp(key, "vk_home") == 0) {
        ESP_LOGD(TAG, "vk_home -> navigate back");
        // S4：閱讀語音問回書，標記暫存選取等重開完成後恢復（無暫存 no-op）。
        BridgeMarkReturnToBook();
        // 导航可能等待或取消；页面资源统一在实际卸载时清理。
        VkPageRepeatStop();
        ScreenNavigateBack();
        return true;
    }

    if (std::strcmp(key, "vk_prev") == 0) {
        if (Assistant_TurnPage(-1)) {
            return true;
        }
        ESP_LOGD(TAG, "vk_prev on first page -> navigate back");
        BridgeMarkReturnToBook();  // S4：同 vk_home 回書路徑
        return false;  // 默认策略 ScreenNavigateBack
    }

    if (!Assistant_State().layout.has_a2ui_content || Assistant_State().layout.pages.empty()) {
        return false;
    }
    if (std::strcmp(key, "vk_next") == 0) {
        Assistant_TurnPage(1);
        return true;
    }
    return false;
}

void Assistant_OnAssistantLifecycle(lv_event_t* e) {
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_SCREEN_LOADED) {
        Assistant_State().chrome.scr = static_cast<lv_obj_t*>(lv_event_get_target(e));
        Assistant_State().active.store(true, std::memory_order_release);
        s_standby.store(false);
        if (!s_network_hold) {
            s_network_hold.emplace(PowerNeed::ForegroundNetwork);
        }
        const bool hold_through = BootKey_IsHeld();
        if (auto* disp = LVAdapterDisplay::Instance()) {
            disp->SetStatusTitlePrefix(nullptr);
            // 顶栏：联网提示走 SetStatus；聆听/说话文案过滤；Idle 后刷时钟
            disp->SetIdleStatusMode(IdleStatusMode::kClock);
            disp->UpdateStatusBar(true);
        }
        if (Assistant_State().chrome.content != nullptr && lv_obj_is_valid(Assistant_State().chrome.content)) {
            a2ui_set_host(Assistant_State().chrome.content);
        }
        // 語音問一進對話介面就顯示脈絡卡，不等開口
        // 說話的 PTT 同步點；SCREEN_LOADED 在首幀 commit 前觸發。
        // 一般對話旗標未立，刷新結果為隱藏。
        BridgeRefreshHintBand();
        if (const char* hint = Board::GetInstance().GetNetworkErrorText(nullptr)) {
            ScreenShowToast(hint);
            Assistant_ApplyPttWave(false);
            return;
        }
        ChecklistSubmit(ChecklistOperation::Refresh);
        // 分人記憶：先解析人員（每次詢問時先選人），再啟動工作階段。
        AssistantPerson_OnScreenLoaded(hold_through);
        Assistant_ApplyPttWave(Assistant_IsPttWaveWanted());
        BridgeRefreshHintBand();  // 人員解析／會話啟動後再刷一次脈絡卡
    } else if (code == LV_EVENT_SCREEN_UNLOADED) {
        ESP_LOGD(TAG, "leave -> schedule voice session stop (keep session RAM)");
        Assistant_State().active.store(false, std::memory_order_release);
        s_standby.store(false);
        s_network_hold.reset();
        if (Assistant_State().stream.coalesce_timer != nullptr) {
            esp_timer_stop(Assistant_State().stream.coalesce_timer);
        }
        Assistant_State().stream.coalesce_pending = false;
        Assistant_State().stream.coalesce_buf.clear();
        VkPageRepeatStop();
        AssistantPerson_OnScreenUnloaded();
        Assistant_StopPttWaveAnim();
        ScreenPaintCoalesceReset(&Assistant_State().stream.page_paint);
        a2ui_set_host(nullptr);
        // 保留 Assistant_State().layout.flow/Assistant_State().layout.pages；须先毁引用像素的控件，再
        // a2ui_image_clear（与 Assistant_ClearSession 同序）
        a2ui_image_abort_loads();
        if (Assistant_State().chrome.content != nullptr && lv_obj_is_valid(Assistant_State().chrome.content)) {
            lv_obj_clean(Assistant_State().chrome.content);
        }
        a2ui_image_clear();
        Assistant_ResetTouchPttState();
        AssistantPhoto_Reset();
        Assistant_State().chrome.scr = nullptr;
        Assistant_State().chrome.content = nullptr;
        Assistant_State().chrome.page_label = nullptr;
        Assistant_State().chrome.photo_action = nullptr;
        Assistant_State().chrome.photo_action_label = nullptr;
        Assistant_State().chrome.idle_hint = nullptr;
        Assistant_State().chrome.idle_features = nullptr;
        Assistant_State().chrome.idle_greeting = nullptr;
        Assistant_State().chrome.status_label = nullptr;
        Assistant_State().chrome.notification_label = nullptr;
        Assistant_State().ptt.ptt_wave = nullptr;
        Assistant_State().ptt.touch_ptt_hit = nullptr;
        Assistant_State().ptt.touch_ptt_label = nullptr;
        Assistant_State().ptt.ptt_wave_visible = false;
        for (int i = 0; i < kPttWaveBars; ++i) {
            Assistant_State().ptt.ptt_wave_bars[i] = nullptr;
        }
        Assistant_State().layout.viewport_w = 0;
        Assistant_State().layout.viewport_h = 0;
        if (auto* disp = LVAdapterDisplay::Instance()) {
            disp->SetStatusTitlePrefix(nullptr);
            disp->SetIdleStatusMode(IdleStatusMode::kClock);
        }
        ConversationController::GetInstance().StopSession();
        // 89.36（§9／§7 R12）：UNLOADED 是最後防線——覆蓋頁隨畫面刪除，
        // 橋接字串必須在這裡清，不可依賴面板 DELETE guard（見 §9）。
        BridgeReset();
    }
}

lv_obj_t* AssistantScreen::ScreenObject() {
    auto* scr = Assistant_State().chrome.scr;
    return (scr != nullptr && lv_obj_is_valid(scr)) ? scr : nullptr;
}

void Assistant_OpenAssistantAsync(void* /*arg*/) {
    if (ConversationPresentation::IsActive()) {
        ESP_LOGD(TAG, "RequestOpen no-op: already active");
        return;
    }
    HapticPulseIfEnabled();
    ESP_LOGD(TAG, "RequestOpen -> ScreenNavigateTo");
    ScreenNavigateTo(AssistantScreen::Create);
}

bool Assistant_OnBootPressDown() {
    // 开听只走 LongPress / hold-through；按下不听，避免短按先闪「聆听中」
    ESP_LOGD(TAG, "boot press-down ignored for listen (click/long own the semantics)");
    // 脈絡卡改版：按下即非同步重送閱讀脈絡（結束狀態才送，決策在
    // 橋接內），與長按臂聽閾值並行，不卡錄音；非閱讀會話 no-op。
    // BOOT 回呼不在 LVGL 執行緒（同 OnBootLongPress），經 ScreenLvAsync
    // 投遞，佇列延遲遠小於 500ms 臂聽閾值。
    ScreenLvAsync([](void*) {
        if (ConversationPresentation::IsActive()) {
            BridgeOnPttPressDown();
        }
    });
    return true;
}

bool Assistant_OnBootPressUp() {
    // BootKey 已清 IsHeld；屏触仍按住时不能停听，否则多源 PTT 会互相打断
    Assistant_StopListeningIfNoPttHeld("boot press-up");
    return true;
}

bool Assistant_OnBootLongPress() {
    // 仅开听；打断说话由 StartListening(Speaking) 内部处理，不走 AbortSpeakingToIdle
    ESP_LOGD(TAG, "boot long-press (%ums) -> StartListening", static_cast<unsigned>(kBootLongPressMs));
    ScreenLvAsync([](void*) {
        // 89.36（§2.4）：覆蓋頁開著時 BOOT 長按不開聽（觸控 PTT 已被全屏
        // 覆蓋頁蓋住，BOOT 須由橋接守門擋下，不可依賴畫面蓋住）。
        if (BridgeOverlayIsOpen()) {
            return;
        }
        if (!ConversationPresentation::IsActive() || !BootKey_IsHeld()) {
            return;
        }
        if (!Assistant_AllowListening()) {
            return;
        }
        Assistant_RequestSyncPttOverlay();
        ConversationController::GetInstance().StartListening();
    });
    return true;
}

static bool Assistant_OnPageKey(const char* key, bool long_press) {
    // 89.36（§2.4／§7 R2）：覆蓋頁開著時翻頁鍵捲動覆蓋頁內文，不翻對話頁；
    // 已在頂端再按上一頁即關覆蓋頁（B 語意）；長按連翻本項不接（單步捲動）。
    if (BridgeOverlayIsOpen()) {
        if (std::strcmp(key, "vk_prev") == 0) {
            if (!BridgeOverlayScrollBy(-1)) {
                BridgeCloseOverlay();
            }
        } else {
            BridgeOverlayScrollBy(1);
        }
        return true;
    }
    if (!Assistant_State().layout.has_a2ui_content || Assistant_State().layout.pages.empty()) {
        return false;
    }
    if (long_press) {
        VkPageRepeatTryStart(key, Assistant_PageRepeatStep);
    } else {
        Assistant_TurnPage(std::strcmp(key, "vk_prev") == 0 ? -1 : 1);
    }
    return true;
}

bool Assistant_OnVkKeyLongPress(const char* key) {
    if (key == nullptr) {
        return false;
    }
    // vk_home 长按不消费 → VkKey 默认一键回系统首页（不再作 PTT）
    if (!ConversationPresentation::IsActive()) {
        return false;
    }
    if (AssistantPhoto_ClosePreview()) {
        return true;
    }
    if (VkPageRepeatTryStart(key, Assistant_PageRepeatStep)) {
        return true;
    }
    return false;
}

void Assistant_UpdatePhotoAction() {
    auto& state = Assistant_State();
    if (!state.chrome.photo_action) {
        return;
    }
    const bool pending = AssistantPhoto_HasPending();
    lv_obj_set_style_bg_color(state.chrome.photo_action, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(state.chrome.photo_action, pending ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    if (pending) {
        lv_obj_add_flag(state.chrome.photo_action, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(state.chrome.photo_action_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(state.chrome.photo_action, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(state.chrome.photo_action_label, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_invalidate(state.chrome.photo_action);
}

bool Assistant_AllowListening() {
    if (const char* hint = Board::GetInstance().GetNetworkErrorText(nullptr)) {
        ScreenShowToast(hint);
        return false;
    }
    return AssistantPhoto_AllowListening();
}

lv_obj_t* AssistantScreen::Create() {
    ESP_LOGI(TAG, "launch AssistantScreen");
    const lv_font_t* ui_font = Assistant_UiFont();
    Assistant_UiFontBold();

    lv_obj_t* scr = lv_obj_create(nullptr);
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, ui_font, 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    Assistant_DisableScroll(scr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    const lv_coord_t header_h = status.height;
    // 分人記憶人員列佔狀態欄下方一列，正文高度相應扣除（不覆蓋既有元素）；非小智服務商高度為 0。
    const lv_coord_t person_strip_h = AssistantPerson_StripHeight();
    const lv_coord_t body_h = LV_VER_RES - header_h - person_strip_h - kFooterH - kPageIndicatorH;
    // 正文寬度取整字寬的倍數，餘量均分到兩側。
    const lv_coord_t min_inset = std::max<lv_coord_t>(ScreenPageInset(kContentPadX), kTextMinInset);
    const lv_coord_t cell = Assistant_GlyphWidth(ui_font, 0x4E2D);
    const lv_coord_t text_w = (LV_HOR_RES - min_inset * 2) / cell * cell;
    const lv_coord_t content_inset = (LV_HOR_RES - text_w) / 2;
    Assistant_State().layout.viewport_w = text_w;
    Assistant_State().layout.viewport_h = body_h - kContentPadY * 2;
    // S9＋脈絡卡改版：閱讀語音問會話時正文 viewport 頂部扣脈絡卡區
    // （卡片＋提示行，字幕在卡片下方分頁、卡片固定不捲走）、底部扣
    // 〔看全文〕鈕帶，分頁／跟隨尾端計算連動，字幕尾行不被按鈕
    // 遮住；一般對話不扣。旗標在進頁前由接手立好
    // （BridgeCaptureFromReadingAi），Create 當下即知；會話結束卡片
    // 仍在、高度不還原（避免重分頁跳動），離開重進依當時旗標重算。
    const lv_coord_t card_zone_h =
        BridgeIsReadingVoiceSession() ? BridgeContextCardZoneHeight() : 0;
    if (BridgeIsReadingVoiceSession()) {
        Assistant_State().layout.viewport_h -= card_zone_h + BridgeHintBandHeight();
    }
    if (Assistant_State().layout.viewport_h < Assistant_FontLineHeight(ui_font)) {
        Assistant_State().layout.viewport_h = Assistant_FontLineHeight(ui_font);
    }

    lv_obj_t* container = lv_obj_create(scr);
    lv_obj_set_size(container, LV_HOR_RES, LV_VER_RES - header_h - person_strip_h);
    lv_obj_align(container, LV_ALIGN_TOP_MID, 0, header_h + person_strip_h);
    lv_obj_set_style_radius(container, 0, 0);
    lv_obj_set_style_pad_all(container, 0, 0);
    lv_obj_set_style_border_width(container, 0, 0);
    lv_obj_set_style_bg_color(container, UiColorBackground(), 0);
    lv_obj_set_flex_flow(container, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(container, 0, 0);
    lv_obj_clear_flag(container, LV_OBJ_FLAG_CLICKABLE);
    Assistant_DisableScroll(container);

    lv_obj_t* content = lv_obj_create(container);
    lv_obj_set_width(content, LV_HOR_RES);
    lv_obj_set_height(content, body_h - card_zone_h);
    if (card_zone_h > 0) {
        // 脈絡卡區在正文上方：正文下移卡片區高度，字幕從卡片下方開始。
        lv_obj_set_style_margin_top(content, card_zone_h, 0);
    }
    lv_obj_set_style_radius(content, 0, 0);
    lv_obj_set_style_pad_left(content, content_inset, 0);
    lv_obj_set_style_pad_right(content, LV_HOR_RES - content_inset - Assistant_State().layout.viewport_w, 0);
    lv_obj_set_style_pad_ver(content, kContentPadY, 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_bg_color(content, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(content, LV_OPA_COVER, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_CLICKABLE);
    Assistant_DisableScroll(content);

    // 空会话页由 LVGL 控件绘制，状态栏保持在最上层；範圍避開人員列。
    lv_obj_t* idle_hint = lv_obj_create(scr);
    lv_obj_remove_style_all(idle_hint);
    lv_obj_set_size(idle_hint, LV_HOR_RES, LV_VER_RES - header_h - person_strip_h);
    lv_obj_set_pos(idle_hint, 0, header_h + person_strip_h);
    lv_obj_add_flag(idle_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(idle_hint, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    // 閱讀語音問會話隱藏問候標題區、直排「長按對話」與三功能區塊
    // （脈絡卡改版）：脈絡卡置頂，問候是噪音；初始顯隱依橋接狀態，
    // 之後由 PTT 同步點刷新。
    Assistant_BuildIdleHint(idle_hint, person_strip_h, BridgeIdleFeaturesVisible(),
                            BridgeIdleGreetingVisible());
    lv_obj_move_foreground(status.bar);
    lv_obj_move_foreground(status.overlay);

    // 录音波形叠在状态栏条带居中：高度约半栏偏矮、竖条更密；不改状态栏尺寸；按住说话时盖住时钟
    Assistant_State().ptt.ptt_wave_max_h = header_h / 2;
    if (Assistant_State().ptt.ptt_wave_max_h < kPttWaveMinBarH) {
        Assistant_State().ptt.ptt_wave_max_h = kPttWaveMinBarH;
    }
    lv_obj_t* ptt_wave = Assistant_CreatePttWaveHost(scr, Assistant_State().ptt.ptt_wave_max_h);
    const bool reading = UiThemeIsReading();
    lv_obj_align(ptt_wave, reading ? LV_ALIGN_TOP_LEFT : LV_ALIGN_TOP_MID, reading ? UiSx(15) : 0,
                 (header_h - Assistant_State().ptt.ptt_wave_max_h) / 2);
    lv_obj_add_flag(ptt_wave, LV_OBJ_FLAG_HIDDEN);

    // 分人記憶人員列（狀態欄正下方，點按開選人覆蓋層）。
    AssistantPerson_BuildStrip(scr, header_h);

    // 正文透明層處理圖片點擊和翻頁，不覆蓋頂欄或底欄。
    auto* page_hit = lv_obj_create(scr);
    lv_obj_remove_style_all(page_hit);
    lv_obj_set_size(page_hit, LV_HOR_RES, body_h);
    lv_obj_set_pos(page_hit, 0, header_h + person_strip_h);
    lv_obj_add_flag(page_hit, LV_OBJ_FLAG_CLICKABLE);
    Assistant_DisableScroll(page_hit);
    HapticAttachClick(page_hit);
    lv_obj_add_event_cb(page_hit, OnTouchPageClicked, LV_EVENT_CLICKED, nullptr);

    const lv_coord_t bar_w = LV_HOR_RES - ScreenPageInset(kFooterInset) * 2;
    const lv_coord_t bar_h = kFooterH - UiSy(8);
    const lv_coord_t bar_left = (LV_HOR_RES - bar_w) / 2;
    const lv_coord_t bar_top = LV_VER_RES - UiSy(4) - bar_h;
    auto* bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, bar_w, bar_h);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -UiSy(4));
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_set_style_radius(bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bar, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 2, 0);
    lv_obj_set_style_border_color(bar, UiColorForeground(), 0);
    Assistant_DisableScroll(bar);
    const bool baiwen = ChatCloudActiveProvider() == ChatCloudProvider::Baiwen;
    const bool camera_available = baiwen && Board::GetInstance().GetCamera() != nullptr;
    // 百問固定預留拍照入口，偵測完成只顯示圖示，不移動錄音區域。
    const lv_coord_t camera_w = baiwen ? kFooterActionW : 0;
    // PTT 熱區改為 scr 前景物件（89.22）：x 範圍同舊版（排除左側相機與
    // 右側貓爪區），y 向下擴至螢幕底緣、上擴 12px，讓按住微漂移不再
    // 掉出命中矩形；label 以偏移補償維持視覺置中於 bar 中心。
    lv_obj_t* touch_ptt_hit = Assistant_CreateTouchPttHitLayer(scr);
    const lv_coord_t hit_top = bar_top - UiSy(8);
    const lv_coord_t hit_h = LV_VER_RES - hit_top;  // 下緣 = LV_VER_RES - 1
    lv_obj_set_pos(touch_ptt_hit, bar_left + camera_w + UiSx(4), hit_top);
    lv_obj_set_size(touch_ptt_hit, bar_w - camera_w - kFooterActionW - UiSx(8), hit_h);
    lv_obj_set_style_text_font(touch_ptt_hit, UiFont(), 0);
    const lv_coord_t label_dy = static_cast<lv_coord_t>(((bar_top * 2 + bar_h) - (hit_top * 2 + hit_h)) / 2);
    lv_obj_align(Assistant_State().ptt.touch_ptt_label, LV_ALIGN_CENTER, 0, label_dy);
    if (baiwen) {
        auto* camera = lv_button_create(bar);
        lv_obj_remove_style_all(camera);
        lv_obj_add_flag(camera, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(camera, kFooterActionW, kFooterH - UiSy(8));
        lv_obj_set_pos(camera, UiSx(4), 0);
        if (!camera_available) {
            lv_obj_add_flag(camera, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_set_style_bg_opa(camera, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(camera, 0, 0);
        lv_obj_set_style_text_color(camera, UiColorForeground(), 0);
        Assistant_DisableScroll(camera);
        lv_obj_add_event_cb(
            camera,
            [](lv_event_t* event) {
                lv_area_t bounds;
                lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(event)), &bounds);
                const int cx = (bounds.x1 + bounds.x2) / 2;
                const int cy = (bounds.y1 + bounds.y2) / 2;
                lv_draw_rect_dsc_t box;
                lv_draw_rect_dsc_init(&box);
                box.bg_opa = LV_OPA_TRANSP;
                box.border_color = UiColorForeground();
                box.border_width = 2;
                box.radius = UiSx(4);
                lv_area_t area = {cx - UiSx(18), cy - UiSy(12), cx + UiSx(18), cy + UiSy(12)};
                lv_draw_rect(lv_event_get_layer(event), &box, &area);
                lv_draw_arc_dsc_t lens;
                lv_draw_arc_dsc_init(&lens);
                lens.color = UiColorForeground();
                lens.width = 2;
                lens.center = {cx, cy};
                lens.radius = UiSx(7);
                lens.start_angle = 0;
                lens.end_angle = 360;
                lv_draw_arc(lv_event_get_layer(event), &lens);
                area = {cx - UiSx(8), cy - UiSy(16), cx + UiSx(8), cy - UiSy(12)};
                box.bg_opa = LV_OPA_COVER;
                box.bg_color = UiColorForeground();
                lv_draw_rect(lv_event_get_layer(event), &box, &area);
            },
            LV_EVENT_DRAW_MAIN, nullptr);
        HapticAttachClick(camera);
        lv_obj_add_event_cb(camera, [](lv_event_t*) { AssistantBootPhoto_OnDoubleClick(); }, LV_EVENT_CLICKED, nullptr);
    }
    auto* action = lv_obj_create(bar);
    lv_obj_remove_style_all(action);
    lv_obj_set_size(action, kFooterActionW, kFooterH - UiSy(16));
    lv_obj_align(action, LV_ALIGN_RIGHT_MID, -UiSx(4), 0);
    lv_obj_set_style_radius(action, LV_RADIUS_CIRCLE, 0);
    Assistant_DisableScroll(action);
    lv_obj_clear_flag(action, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(action);
    lv_obj_add_event_cb(
        action,
        [](lv_event_t* event) {
            if (AssistantPhoto_HasPending()) {
                return;
            }
            lv_area_t area;
            lv_obj_get_coords(static_cast<lv_obj_t*>(lv_event_get_target(event)), &area);
            const int cx = (area.x1 + area.x2) / 2;
            const int cy = (area.y1 + area.y2) / 2;
            lv_draw_rect_dsc_t ink;
            lv_draw_rect_dsc_init(&ink);
            ink.bg_color = UiColorForeground();
            ink.bg_opa = LV_OPA_COVER;
            ink.radius = LV_RADIUS_CIRCLE;
            const int toes[][4] = {{-17, -9, 7, 9}, {-7, -16, 8, 10}, {5, -16, 8, 10}, {15, -8, 7, 9}};
            for (const auto& toe : toes) {
                const int x = cx + UiSx(toe[0]);
                const int y = cy + UiSy(toe[1]);
                lv_area_t dot = {x - UiSx(toe[2]) / 2, y - UiSy(toe[3]) / 2, x + UiSx(toe[2]) / 2,
                                 y + UiSy(toe[3]) / 2};
                lv_draw_rect(lv_event_get_layer(event), &ink, &dot);
            }
            lv_area_t pad = {cx - UiSx(12), cy, cx + UiSx(12), cy + UiSy(17)};
            ink.radius = UiSx(10);
            lv_draw_rect(lv_event_get_layer(event), &ink, &pad);
        },
        LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_add_event_cb(action, [](lv_event_t*) { AssistantPhoto_Send(); }, LV_EVENT_CLICKED, nullptr);
    auto* action_label = lv_label_create(action);
    lv_label_set_text(action_label, LangString_ASSISTANT_SEND);
    lv_obj_set_style_text_font(action_label, UiFont(), 0);
    lv_obj_set_style_text_color(action_label, UiColorBackground(), 0);
    lv_obj_center(action_label);
    lv_obj_add_flag(action_label, LV_OBJ_FLAG_HIDDEN);
    auto* footer = lv_label_create(scr);
    lv_obj_set_size(footer, LV_HOR_RES, kPageIndicatorH);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -kFooterH);
    lv_obj_set_style_text_align(footer, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(footer, UiFont(), 0);
    lv_label_set_text(footer, "");
    lv_obj_add_flag(footer, LV_OBJ_FLAG_HIDDEN);
    // 熱區上擴後與頁碼標籤下緣重疊數 px：把熱區移到頁碼標籤之前，
    // 避免標籤吞掉熱區上緣的按下（照片覆蓋層稍後建立，仍在其上）。
    lv_obj_move_foreground(touch_ptt_hit);

    Assistant_State().chrome.scr = scr;
    Assistant_State().chrome.content = content;
    Assistant_State().chrome.page_label = footer;
    Assistant_State().chrome.photo_action = action;
    Assistant_State().chrome.photo_action_label = action_label;
    Assistant_State().chrome.idle_hint = idle_hint;
    Assistant_State().chrome.status_label = status.status_label;
    Assistant_State().chrome.notification_label = status.notification_label;
    Assistant_State().ptt.ptt_wave = ptt_wave;
    Assistant_State().ptt.touch_ptt_hit = touch_ptt_hit;
    Assistant_State().ptt.ptt_wave_visible = false;
    if (camera_available) {
        AssistantPhoto_Create(scr);
    }
    Assistant_ResetTouchPttState();
    ScreenPaintCoalesceReset(&Assistant_State().stream.page_paint);
    Assistant_State().stream.rendered_page_json.clear();
    const bool restore_session = !Assistant_State().layout.flow.empty();
    if (!restore_session) {
        Assistant_State().layout.pages.clear();
        Assistant_State().layout.flow_first_page.clear();
        Assistant_State().layout.page_flow_begin.clear();
        Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
        Assistant_State().layout.page_index = 0;
        Assistant_State().layout.pin_flow_idx = -1;
        Assistant_State().layout.has_a2ui_content = false;
    }

    Assistant_EnsureA2ui(scr);
    a2ui_set_host(content);
    if (ChatCloudIsXiaozhiSelfhost()) {
        // 小智自架：對話內容依人保存於快照，待人員解析（OnScreenLoaded/選人）
        // 後還原並同步渲染；Create 階段先顯示空狀態，避免未解析人員就顯示他人內容。
        Assistant_ShowIdleHint();
    } else if (restore_session) {
        ESP_LOGD(TAG, "restore session flow=%u pages=%u idx=%d",
                 static_cast<unsigned>(Assistant_State().layout.flow.size()),
                 static_cast<unsigned>(Assistant_State().layout.pages.size()), Assistant_State().layout.page_index);
        Assistant_RebuildPages();
        Assistant_TrimFlowToMaxPages();
        if (Assistant_State().layout.page_index >= static_cast<int>(Assistant_State().layout.pages.size())) {
            Assistant_State().layout.page_index = static_cast<int>(Assistant_State().layout.pages.size()) - 1;
        }
        if (Assistant_State().layout.page_index < 0) {
            Assistant_State().layout.page_index = 0;
        }
        if (!Assistant_State().layout.pages.empty()) {
            Assistant_State().layout.has_a2ui_content = true;
            Assistant_HideIdleHint();
            Assistant_RenderCurrentPage();
        } else {
            Assistant_ShowIdleHint();
        }
    } else {
        // 非小智自架無分人：紀錄標記皆為 default（或無標記舊紀錄），以 default 過濾回放。
        Assistant_ReplayHistoryFromStore(kPersonDefaultId);
        if (Assistant_State().layout.has_a2ui_content || !Assistant_State().layout.flow.empty()) {
            Assistant_HideIdleHint();
        } else {
            Assistant_ShowIdleHint();
        }
    }
    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->SetStatusTitlePrefix(nullptr);
        disp->SetIdleStatusMode(IdleStatusMode::kClock);
        disp->UpdateStatusBar(true);
    }

    ScreenSetIsHome(false);
    {
        VkKeyScreenDesc desc{};
        desc.factory = AssistantScreen::Create;
        desc.on_key = Assistant_OnVkKey;
        desc.on_page_key = Assistant_OnPageKey;
        desc.on_boot_long_press = Assistant_OnBootLongPress;
        desc.on_boot_press_down = Assistant_OnBootPressDown;
        desc.on_boot_press_up = Assistant_OnBootPressUp;
        desc.on_key_long_press = Assistant_OnVkKeyLongPress;
        VkKey_AttachScreen(scr, "assistant", desc);
    }
    lv_obj_add_event_cb(scr, Assistant_OnAssistantLifecycle, LV_EVENT_SCREEN_LOADED, nullptr);
    lv_obj_add_event_cb(scr, Assistant_OnAssistantLifecycle, LV_EVENT_SCREEN_UNLOADED, nullptr);
    s_page_lifecycle.Bind(scr, {nullptr, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications) {
            // 89.36（§7 R6）：待機前先關覆蓋頁（不經導覽），否則喚醒後新會話
            // 配舊答案覆蓋頁是假狀態；舊答案與選取已清，不恢復覆蓋頁。
            BridgeCloseOverlayForStandby();
            ConversationPresentation::SetStandby(true);
        } else if (event == UiPagePowerEvent::ResumeApplications) {
            ConversationPresentation::SetStandby(false);
            // S8＋脈絡卡：喚醒是新會話，卡片下提示行依宣稱狀態刷新
            // （結束文案），不等裝置狀態翻轉的 PTT 同步點。
            BridgeRefreshHintBand();
        }
    }});
    if (auto* binding = YunxinBindingCreatePanel(scr)) {
        lv_obj_set_size(binding, LV_HOR_RES, body_h);
        lv_obj_set_pos(binding, 0, header_h + person_strip_h);
    }
    // 89.36：對話畫面〔看全文〕鈕（正文區右下角、PTT 熱區之上；初始隱藏，
    // 有答案 turn 時才顯示）。放最後建立並抬到最前景，避免被 page_hit／
    // PTT 熱區／綁定面板蓋住；正文底緣 = VER - FooterH - PageIndH。
    BridgeAttachFullTextButton(scr, LV_VER_RES - kFooterH - kPageIndicatorH);
    // 脈絡卡（人員條下方邊框卡片：標題＋節錄＋書名，卡片下提示行
    // 顯示結束／重送失敗文案；初始隱藏，只在閱讀語音問會話由 PTT
    // 同步點刷新顯示，一般語音對話不出現）。取代原底部指示行。
    BridgeAttachContextCard(scr, header_h + person_strip_h);
    FirmwareMemoryCheckpoint("assistant-screen-ready");
    return scr;
}

bool ConversationPresentation::IsActive() {
    // 主事件循环 / SetStatus 会跨线程调用；勿 lv_obj_is_valid / lv_screen_active
    return Assistant_State().active.load(std::memory_order_acquire) && !s_standby.load();
}

void ConversationPresentation::SetStandby(bool standby) {
    if ((!Assistant_State().active.load() && !s_network_hold) || s_standby.exchange(standby) == standby) {
        return;
    }
    if (standby) {
        Assistant_ResetTouchPttState();
        AssistantPhoto_Suspend();
        Assistant_ApplyPttWave(false);
        s_network_hold.reset();
        ConversationController::GetInstance().StopSession();
    } else {
        s_network_hold.emplace(PowerNeed::ForegroundNetwork);
        ConversationController::GetInstance().StartSession(false);
    }
}

bool ConversationPresentation::IsPttHeld() {
    return Assistant_IsAnyPttHeld();
}

bool ConversationPresentation::IsPttWaveVisible() {
    return Assistant_State().ptt.ptt_wave_visible;
}

void ConversationPresentation::SyncPttOverlay() {
    Assistant_RequestSyncPttOverlay();
}

bool ConversationPresentation::BeginPhotoListening(uint32_t turn) {
    return ScreenLvAsync(
        [](void* value) {
            if (ConversationPresentation::IsActive()) {
                AssistantPhoto_BeginListening(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(value)));
            }
        },
        reinterpret_cast<void*>(static_cast<uintptr_t>(turn)));
}

bool ConversationPresentation::EndPhotoListening(uint32_t turn) {
    return ScreenLvAsync(
        [](void* value) {
            if (ConversationPresentation::IsActive()) {
                AssistantPhoto_EndListening(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(value)));
            }
        },
        reinterpret_cast<void*>(static_cast<uintptr_t>(turn)));
}

bool ConversationPresentation::UploadPhotoQuestion(uint32_t turn, bool ready) {
    struct Result {
        uint32_t turn;  // 提问轮次。
        bool ready;     // WebSocket 会话是否就绪。
    };

    auto* result = new (std::nothrow) Result{turn, ready};
    if (!result) {
        ESP_LOGE(TAG, "photo readiness failed stage=allocate");
        return false;
    }
    const auto apply = [](void* context) {
        std::unique_ptr<Result> result(static_cast<Result*>(context));
        AssistantPhoto_UploadQuestion(result->turn, result->ready);
    };
    if (ScreenLvAsync(apply, result) || ScreenLvAsyncUrgent(apply, result)) {
        return true;
    }
    delete result;
    ESP_LOGE(TAG, "photo readiness failed stage=dispatch");
    return false;
}

void ConversationPresentation::PhotoQuestionError(const std::string& image_id, bool reupload, bool disabled) {
    struct Error {
        std::string image_id;  // 失败问题关联的图片编号，仅用于匹配，不写入日志。
        bool reupload;         // 是否需要重新上传原图。
        bool disabled;         // 服务端是否未开启识图。
    };

    Error* error = nullptr;
    try {
        error = new Error{image_id, reupload, disabled};
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "photo error delivery failed stage=allocate");
        return;
    }
    const auto apply = [](void* context) {
        std::unique_ptr<Error> error(static_cast<Error*>(context));
        if (ConversationPresentation::IsActive()) {
            AssistantPhoto_QuestionError(error->image_id, error->reupload, error->disabled);
        }
    };
    if (!ScreenLvAsync(apply, error) && !ScreenLvAsyncUrgent(apply, error)) {
        delete error;
        ESP_LOGE(TAG, "photo error delivery failed stage=dispatch");
    }
}

void ConversationPresentation::FinishPhotoQuestion() {
    const auto apply = [](void*) { AssistantPhoto_FinishQuestion(); };
    if (!ScreenLvAsync(apply) && !ScreenLvAsyncUrgent(apply)) {
        ESP_LOGE(TAG, "photo release failed stage=dispatch");
    }
}

void ConversationPresentation::RequestOpen() {
    auto* adapter = LVAdapterDisplay::Instance();
    if (adapter == nullptr || !adapter->IsReady()) {
        return;
    }
    if (!adapter->LockUi(-1)) {
        ESP_LOGW(TAG, "RequestOpen: adapter lock failed");
        return;
    }
    if (lv_async_call(Assistant_OpenAssistantAsync, nullptr) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "RequestOpen: lv_async_call failed");
    }
    adapter->UnlockUi();
}

void ConversationPresentation::SetEmotion(const char* emotion) {
    if (Assistant_State().chrome.idle_hint == nullptr || !lv_obj_is_valid(Assistant_State().chrome.idle_hint)) {
        return;
    }
    if (Assistant_State().layout.has_a2ui_content || !Assistant_State().layout.flow.empty()) {
        Assistant_HideIdleHint();
        return;
    }
    (void)emotion;
    Assistant_ShowIdleHint();
}

void ConversationPresentation::SetStatus(const char* status) {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->SetStatus(status);
    }
}

void ConversationPresentation::SetDisplayMessage(const char* role, const char* text) {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->SetChatMessage(role, text);
    }
}

void ConversationPresentation::SetDisplayEmotion(const char* emotion) {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->SetEmotion(emotion);
    }
}

void ConversationPresentation::ShowNotification(const char* text) {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->ShowNotification(text);
    }
}

void ConversationPresentation::RefreshStatusBar(bool force) {
    if (auto* display = Board::GetInstance().GetDisplay()) {
        display->UpdateStatusBar(force);
    }
}

void ConversationPresentation::NotifyBinding() {
    BindingPromptIfNeeded();
}

void ConversationPresentation::Notify(const char* text) {
    ScreenShowToast(text);
}

bool ConversationPresentation::Dispatch(void (*callback)(void*), bool urgent) {
    return urgent ? ScreenLvAsyncUrgent(callback) : ScreenLvAsync(callback);
}

void ConversationPresentation::PostSessionEnded(SessionEndedReason reason) {
    // 看守二（設計 §3.2）：原因以 user_data 指針寬度帶過去，不堆上配置
    // （對照 BeginPhotoListening 的寫法）；trampoline 在 LVGL 執行緒把
    // 原因交回控制器，由其讀取當下註冊的回呼並呼叫（已註銷即丟棄）。
    auto trampoline = [](void* value) {
        ConversationController::GetInstance().InvokeSessionEndedCallback(
            static_cast<SessionEndedReason>(reinterpret_cast<uintptr_t>(value)));
    };
    void* payload = reinterpret_cast<void*>(static_cast<uintptr_t>(reason));
    if (ScreenLvAsyncUrgent(trampoline, payload)) {
        return;
    }
    if (!ScreenLvAsync(trampoline, payload)) {
        ESP_LOGW(TAG, "session-ended notify dropped: LVGL queue full; watchdog backstop applies");
    }
}

bool ConversationPresentation::IsBootHeld() {
    return BootKey_IsHeld();
}
