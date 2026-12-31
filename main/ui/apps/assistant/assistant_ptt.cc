#include "business/conversation/conversation_presentation.h"
#include "business/conversation/conversation_controller.h"
#include "sysmgmt/system_state.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"

// assistant_ptt.cc — split from assistant_screen.cc
#include <cstring>
#include <esp_log.h>
#include "ui/apps/assistant/assistant_boot_photo.h"
#include "ui/apps/assistant/assistant_ptt.h"
#include "ui/apps/assistant/assistant_ptt_press_lost.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "ui/apps/book/reader/book_voice_bridge.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/input/boot_key_handler.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

void ArmTouchPttFromTimer(lv_timer_t* /*t*/) {
    // one-shot：先摘掉句柄，避免 Release/Unload 二次 delete
    Assistant_State().ptt.touch_ptt_arm_timer = nullptr;
    if (!Assistant_State().active.load(std::memory_order_acquire) || !Assistant_State().ptt.touch_ptt_finger_down) {
        return;
    }
    // 重绘堵住 LVGL 时 timer 可能迟到：抬起已进 touch_feed 则丢弃
    if (!TouchUiFingerIsDown()) {
        ESP_LOGD(TAG, "touch PTT arm ignored: finger already up");
        Assistant_State().ptt.touch_ptt_finger_down = false;
        return;
    }
    if (!Assistant_AllowListening()) {
        return;
    }
    if (Assistant_State().ptt.touch_ptt_held.exchange(true, std::memory_order_acq_rel)) {
        return;  // 已臂听（重复 timer 不应发生）
    }
    // 按下已由 HapticAttachClick 早震，臂听不再二次震（与阅读长按出浮层同）
    ESP_LOGD(TAG, "touch long-press (%ums) -> StartListening (same as BOOT PTT)",
             static_cast<unsigned>(kTouchPttLongPressMs));
    Assistant_RequestSyncPttOverlay();
    ConversationController::GetInstance().StartListening();
}

void OnTouchPttPressed() {
    if (!Assistant_State().active.load(std::memory_order_acquire)) {
        return;
    }
    // 脈絡卡改版：按下即非同步重送閱讀脈絡（結束狀態才送，決策在
    // 橋接內），與臂聽閾值並行，不卡錄音；非閱讀會話 no-op。
    BridgeOnPttPressDown();
    Assistant_State().ptt.touch_ptt_finger_down = true;
    Assistant_CancelTouchPttArmTimer();
    Assistant_State().ptt.touch_ptt_arm_timer = lv_timer_create(ArmTouchPttFromTimer, kTouchPttLongPressMs, nullptr);
    if (Assistant_State().ptt.touch_ptt_arm_timer == nullptr) {
        ESP_LOGW(TAG, "touch PTT: lv_timer_create failed");
        Assistant_State().ptt.touch_ptt_finger_down = false;
        return;
    }
    lv_timer_set_repeat_count(Assistant_State().ptt.touch_ptt_arm_timer, 1);
}

void OnTouchPttReleased(const char* why) {
    Assistant_State().ptt.touch_ptt_finger_down = false;
    Assistant_CancelTouchPttArmTimer();
    if (!Assistant_State().ptt.touch_ptt_held.exchange(false, std::memory_order_acq_rel)) {
        return;  // 未满阈值抬起，不开始录音。
    }
    Assistant_StopListeningIfNoPttHeld(why);
}

bool TouchEventPoint(lv_event_t* e, lv_point_t* out) {
    if (out == nullptr) {
        return false;
    }
    lv_indev_t* indev = e != nullptr ? lv_event_get_indev(e) : nullptr;
    if (indev == nullptr) {
        indev = lv_indev_active();
    }
    if (indev == nullptr || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
        return false;
    }
    lv_indev_get_point(indev, out);
    return true;
}

void OnTouchPttEvent(lv_event_t* e) {
    if (lv_event_get_target(e) != Assistant_State().ptt.touch_ptt_hit) {
        return;
    }
    const lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        OnTouchPttPressed();
        return;
    }
    if (code == LV_EVENT_PRESS_LOST) {
        // 容錯：手指仍按下且觸點在熱區上下擴展範圍內時，視為短暫命中
        // 遺失，不取消臂聽（PRESS_LOCK 之外的第二道防線，見
        // assistant_ptt_press_lost.h）；RELEASED 行為不變。
        lv_area_t area;
        lv_obj_get_coords(Assistant_State().ptt.touch_ptt_hit, &area);
        lv_point_t pt = {};
        const bool has_pt = TouchEventPoint(e, &pt);
        if (AssistantPttPressLostTolerated(TouchUiFingerIsDown(), has_pt, pt.x, pt.y, area.x1, area.y1, area.x2,
                                           area.y2, kAssistantPttPressLostMarginPx)) {
            ESP_LOGD(TAG, "touch PTT press-lost tolerated (finger down, pt=%d,%d has_pt=%d)",
                     static_cast<int>(pt.x), static_cast<int>(pt.y), has_pt ? 1 : 0);
            return;
        }
        OnTouchPttReleased("touch press-lost");
        return;
    }
    if (code == LV_EVENT_RELEASED) {
        OnTouchPttReleased("touch press-up");
    }
}

lv_coord_t PttWaveBarHeight(uint8_t curve_v) {
    if (Assistant_State().ptt.ptt_wave_max_h <= 0) {
        return 2;
    }
    lv_coord_t h = static_cast<lv_coord_t>((static_cast<int>(curve_v) * Assistant_State().ptt.ptt_wave_max_h) / 44);
    if (h < 2) {
        h = 2;
    }
    if (h > Assistant_State().ptt.ptt_wave_max_h) {
        h = Assistant_State().ptt.ptt_wave_max_h;
    }
    return h;
}

lv_obj_t* CreatePttWaveBar(lv_obj_t* parent) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_set_width(bar, kPttWaveBarW);
    lv_obj_set_height(bar, 2);
    lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(bar, 1, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    Assistant_DisableScroll(bar);
    return bar;
}

void UpdatePttWaveBars() {
    constexpr int kCenter = kPttWaveBars / 2;
    for (int i = 0; i < kPttWaveBars; ++i) {
        if (Assistant_State().ptt.ptt_wave_bars[i] == nullptr ||
            !lv_obj_is_valid(Assistant_State().ptt.ptt_wave_bars[i])) {
            continue;
        }
        const int dist = (i >= kCenter) ? (i - kCenter) : (kCenter - i);
        const int phase = (Assistant_State().ptt.ptt_wave_frame + dist) % kPttWaveFrames;
        lv_obj_set_height(Assistant_State().ptt.ptt_wave_bars[i], PttWaveBarHeight(kPttWaveCurve[phase]));
    }
}

void OnPttWaveTimer(lv_timer_t* /*t*/) {
    if (!Assistant_State().ptt.ptt_wave_visible) {
        return;
    }
    const auto refresh = EpdGetStats();
    if (refresh.busy || refresh.completed < refresh.submitted || refresh.test_active) {
        return;
    }
    Assistant_State().ptt.ptt_wave_frame =
        static_cast<uint8_t>((Assistant_State().ptt.ptt_wave_frame + 1) % kPttWaveFrames);
    UpdatePttWaveBars();
}

void StartPttWaveAnim() {
    Assistant_StopPttWaveAnim();
    for (int i = 0; i < kPttWaveBars; ++i) {
        if (Assistant_State().ptt.ptt_wave_bars[i] == nullptr ||
            !lv_obj_is_valid(Assistant_State().ptt.ptt_wave_bars[i])) {
            return;
        }
    }
    UpdatePttWaveBars();
    Assistant_State().ptt.ptt_wave_timer = lv_timer_create(OnPttWaveTimer, kPttWaveFrameMs, nullptr);
    if (Assistant_State().ptt.ptt_wave_timer == nullptr) {
        ESP_LOGW(TAG, "StartPttWaveAnim: lv_timer_create failed");
    }
}

void HideStatusCenterText() {
    if (Assistant_State().chrome.status_label != nullptr && lv_obj_is_valid(Assistant_State().chrome.status_label)) {
        lv_obj_add_flag(Assistant_State().chrome.status_label, LV_OBJ_FLAG_HIDDEN);
    }
    if (Assistant_State().chrome.notification_label != nullptr &&
        lv_obj_is_valid(Assistant_State().chrome.notification_label)) {
        lv_obj_add_flag(Assistant_State().chrome.notification_label, LV_OBJ_FLAG_HIDDEN);
    }
}

void RestoreStatusCenterText() {
    if (Assistant_State().chrome.status_label != nullptr && lv_obj_is_valid(Assistant_State().chrome.status_label)) {
        lv_obj_remove_flag(Assistant_State().chrome.status_label, LV_OBJ_FLAG_HIDDEN);
    }
}

void AsyncSyncPttOverlay(void* /*arg*/) {
    if (Assistant_State().ptt.touch_ptt_label) {
        lv_label_set_text(Assistant_State().ptt.touch_ptt_label, Assistant_IsPttWaveWanted()
                                                                     ? LangString_ASSISTANT_RELEASE_SEND
                                                                     : LangString_SETTINGS_TEST_AUDIO_HOLD);
    }
    const bool connecting = ConversationPresentation::IsActive() && Assistant_IsAnyPttHeld() &&
                            SystemState::GetInstance().Device() == kDeviceStateConnecting;
    if (connecting && !Assistant_State().ptt.ptt_connecting_hint_shown) {
        ScreenShowToast(LangString_ASSISTANT_CONNECTING_HOLD);
    }
    Assistant_State().ptt.ptt_connecting_hint_shown = connecting;
    Assistant_ApplyPttWave(Assistant_IsPttWaveWanted());
    // 裝置狀態每次翻轉（聆聽／播音／待命／連線中）都會經
    // UiPresentConversationState → SyncPttOverlay 走到本同步點；指示帶
    // （脈絡卡／提示行＋問候顯隱＋〔看全文〕鈕）在此刷新。一般對話
    // 不立旗，脈絡卡與〔看全文〕鈕維持隱藏、問候照常顯示。
    BridgeRefreshHintBand();
}

// dir: -1 上一页，+1 下一页。已在首页时上一页返回 false；末页下一页 no-op 仍返回 true。
bool Assistant_TurnPage(int dir) {
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        if (!Assistant_State().layout.has_a2ui_content || Assistant_State().layout.pages.empty()) {
            return dir > 0;
        }
        if (dir < 0) {
            if (Assistant_State().layout.page_index <= 0) {
                return false;
            }
            --Assistant_State().layout.page_index;
            ESP_LOGD(TAG, "page turn -> %d/%d", Assistant_State().layout.page_index + 1,
                     static_cast<int>(Assistant_State().layout.pages.size()));
        } else if (dir > 0) {
            if (Assistant_State().layout.page_index + 1 < static_cast<int>(Assistant_State().layout.pages.size())) {
                ++Assistant_State().layout.page_index;
                ESP_LOGD(TAG, "page turn -> %d/%d", Assistant_State().layout.page_index + 1,
                         static_cast<int>(Assistant_State().layout.pages.size()));
            } else {
                return true;
            }
        } else {
            return false;
        }
    }
    Assistant_RequestRenderCurrentPage();
    return true;
}

void Assistant_ResetTouchPttState() {
    Assistant_CancelTouchPttArmTimer();
    Assistant_State().ptt.ptt_connecting_hint_shown = false;
    Assistant_State().ptt.touch_ptt_finger_down = false;
    Assistant_State().ptt.touch_ptt_held.store(false, std::memory_order_release);
    if (Assistant_State().ptt.touch_ptt_label) {
        lv_label_set_text(Assistant_State().ptt.touch_ptt_label, LangString_SETTINGS_TEST_AUDIO_HOLD);
    }
}

lv_obj_t* Assistant_CreateTouchPttHitLayer(lv_obj_t* scr) {
    // 底欄錄音熱區：scr 層級前景物件（由呼叫端在 bar 之後建立並定位，
    // 向下擴至螢幕底緣），不攔截正文和圖片點擊。
    lv_obj_t* hit = lv_obj_create(scr);
    lv_obj_remove_style_all(hit);
    lv_obj_set_size(hit, LV_HOR_RES, kFooterH);
    lv_obj_set_pos(hit, 0, 0);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hit, 0, 0);
    lv_obj_set_style_pad_all(hit, 0, 0);
    lv_obj_set_style_radius(hit, 0, 0);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    // 按住期間鎖定命中：手指微漂移出熱區也不送 PRESS_LOST，RELEASED
    // 仍送回本物件（89.22 底部觸控修復）。
    lv_obj_add_flag(hit, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_clear_flag(hit, LV_OBJ_FLAG_GESTURE_BUBBLE);
    Assistant_DisableScroll(hit);
    // 按下早震，长按开听时不重复震动。
    HapticAttachClick(hit);
    lv_obj_add_event_cb(hit, OnTouchPttEvent, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(hit, OnTouchPttEvent, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(hit, OnTouchPttEvent, LV_EVENT_PRESS_LOST, nullptr);
    auto* label = lv_label_create(hit);
    lv_label_set_text(label, LangString_SETTINGS_TEST_AUDIO_HOLD);
    lv_obj_center(label);
    Assistant_State().ptt.touch_ptt_label = label;
    return hit;
}

void OnTouchPageClicked(lv_event_t* e) {
    if (!Assistant_State().layout.has_a2ui_content || Assistant_State().layout.pages.empty()) {
        return;
    }
    lv_point_t pt = {};
    const bool has_point = TouchEventPoint(e, &pt);
    // 透明翻页层盖在正文上，图片收不到点击，由此处按坐标优先转交。
    if (has_point && !Assistant_IsAnyPttHeld() && AssistantPhoto_OpenImageAt(pt)) {
        return;
    }
    const int dir = (has_point && pt.x < LV_HOR_RES / 3) ? -1 : 1;
    Assistant_TurnPage(dir);
}

void Assistant_StopPttWaveAnim() {
    if (Assistant_State().ptt.ptt_wave_timer != nullptr) {
        lv_timer_delete(Assistant_State().ptt.ptt_wave_timer);
        Assistant_State().ptt.ptt_wave_timer = nullptr;
    }
    Assistant_State().ptt.ptt_wave_frame = 0;
}

// PTT 任一源仍按住（BOOT 任意按下 ∪ 屏触已臂听）。跨线程可读。
bool Assistant_IsAnyPttHeld() {
    return BootKey_IsHeld() || Assistant_State().ptt.touch_ptt_held.load(std::memory_order_acquire);
}

void Assistant_RequestSyncPttOverlay() {
    // BOOT/触摸回调不在 LVGL 任务：经 ScreenLvAsync，勿在本线程死等锁
    ScreenLvAsync(AsyncSyncPttOverlay);
}

// 某一 PTT 源刚松开后：若其它源仍持有则保持聆听，否则 StopListening。
void Assistant_StopListeningIfNoPttHeld(const char* why) {
    Assistant_RequestSyncPttOverlay();
    if (Assistant_IsAnyPttHeld()) {
        ESP_LOGD(TAG, "%s: other PTT still held, keep listening", why);
        return;
    }
    ESP_LOGD(TAG, "%s -> StopListening", why);
    ConversationController::GetInstance().StopListening();
}

void Assistant_ApplyPttWave(bool show) {
    if (Assistant_State().ptt.ptt_wave == nullptr || !lv_obj_is_valid(Assistant_State().ptt.ptt_wave)) {
        return;
    }
    if (!ConversationPresentation::IsActive()) {
        return;
    }
    if (show == Assistant_State().ptt.ptt_wave_visible) {
        return;
    }
    Assistant_State().ptt.ptt_wave_visible = show;
    if (show) {
        HideStatusCenterText();
        lv_obj_remove_flag(Assistant_State().ptt.ptt_wave, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(Assistant_State().ptt.ptt_wave);
        StartPttWaveAnim();
    } else {
        Assistant_StopPttWaveAnim();
        lv_obj_add_flag(Assistant_State().ptt.ptt_wave, LV_OBJ_FLAG_HIDDEN);
        RestoreStatusCenterText();
    }
}

lv_obj_t* Assistant_CreatePttWaveHost(lv_obj_t* parent, lv_coord_t bar_h) {
    lv_obj_t* host = lv_obj_create(parent);
    lv_obj_set_size(host, LV_SIZE_CONTENT, bar_h);
    lv_obj_set_style_bg_opa(host, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(host, 0, 0);
    lv_obj_set_style_pad_all(host, 0, 0);
    lv_obj_set_style_pad_column(host, kPttWaveBarGap, 0);
    lv_obj_set_style_radius(host, 0, 0);
    lv_obj_set_flex_flow(host, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(host, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);
    Assistant_DisableScroll(host);
    for (int i = 0; i < kPttWaveBars; ++i) {
        Assistant_State().ptt.ptt_wave_bars[i] = CreatePttWaveBar(host);
    }
    return host;
}

void Assistant_CancelTouchPttArmTimer() {
    if (Assistant_State().ptt.touch_ptt_arm_timer == nullptr) {
        return;
    }
    lv_timer_delete(Assistant_State().ptt.touch_ptt_arm_timer);
    Assistant_State().ptt.touch_ptt_arm_timer = nullptr;
}

// PTT 状态栏波形：仍按住，且已进 Listening（联网/通道就绪后），Connecting 期间不显示。
bool Assistant_IsPttWaveWanted() {
    if (SystemState::GetInstance().Device() != kDeviceStateListening) {
        return false;
    }
    if (Assistant_State().ptt.touch_ptt_held.load(std::memory_order_acquire)) {
        return true;
    }
    return BootKey_IsHeld() && BootKey_DidLongPress();
}
