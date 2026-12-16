/**
 * @file lv_adapter_epdiy_touch.cc
 * @brief LVGL 触摸：盖板 VK + 屏内早震（独立 TU，避免 epdiy 大文件触发 GCC ICE）
 */

#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <esp_log.h>
#include <esp_timer.h>
#include "ui/common/runtime/input/input_dispatch.h"
#include "ui/common/runtime/input/screen_gesture.h"
#include "lv_adapter_epdiy_touch.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "config.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/touch_edge_bridge.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "boards/common/input/touch/ft6336u/touch_input.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "infra/diagnostics/perf_stats.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/widgets/screen_frontlight.h"
#include "sysmgmt/update/update_presentation.h"
#include "sysmgmt/power/standby_presentation.h"
#include "ui/common/drawing/ui_scale.h"

#define TAG "epdiy_touch"

/** @brief 逻辑坐标 → UI：扣 content inset 再加板级微调；越界返回 false */
static bool MapLogicalToUi(int lx, int ly, int* ux, int* uy, bool clamp_border = false) {
    int x, y;
    DisplayUiTouchToLogical(lx + DISPLAY_TOUCH_OFFSET_X, ly + DISPLAY_TOUCH_OFFSET_Y, &x, &y);
    // Y 軸雙參數校準（UI 座標系）：ui_y = round(y * SCALE / 1000) + OFFSET。
    // 89.26 起改讀 runtime 值（裝置上可調，見 display_orient TouchCal*），
    // 在方向轉換後套用，早震判定與 LVGL 交付共用同一映射，校準一次全路徑一致。
    y = TouchCalApplyY(y);
    // 仅手势起点接纳屏幕留白，普通点击仍限制在内容区域。
    if (clamp_border && lx >= 0 && lx < DISPLAY_WIDTH && ly >= 0 && ly < DISPLAY_HEIGHT) {
        x = std::clamp(x, 0, DisplayUiLogW() - 1);
        y = std::clamp(y, 0, DisplayUiLogH() - 1);
    }
    if (x < 0 || x >= DisplayUiLogW() || y < 0 || y >= DisplayUiLogH()) {
        return false;
    }
    *ux = x;
    *uy = y;
    return true;
}

enum class EpdTouchRegion {
    kNone, // 尚未开始物理手势
    kUi, // 从屏内或留白开始，不转换为盖板按键
    kCover, // 从盖板按键开始
    kIgnored, // 已取消，等待物理抬起
};
static EpdTouchRegion s_touch_region = EpdTouchRegion::kNone;

static const char* s_vk_hold_name = nullptr;
static int64_t s_vk_hold_down_us = 0;
static bool s_vk_hold_long = false;
static std::atomic<bool> s_ui_finger_down{false};
static std::atomic<bool> s_ui_touch_cancelled{false};
static std::atomic<int64_t> s_ui_press_start_us{0};
static std::atomic<bool> s_ui_finger_moved{false};
static int s_ui_press_x = 0;
static int s_ui_press_y = 0;

struct CoverKey {
    const char* name;
    int x;
};

static constexpr CoverKey kCoverKeys[] = {
    {"vk_home", TOUCH_VK_HOME_X},
    {"vk_prev", TOUCH_VK_PREV_X},
    {"vk_next", TOUCH_VK_NEXT_X},
};

static const char* HitCoverKey(int raw_x, int raw_y) {
    if (raw_y < TOUCH_VK_Y - TOUCH_VK_TOL || raw_y > TOUCH_VK_Y + TOUCH_VK_TOL) {
        return nullptr;
    }
    for (const CoverKey& k : kCoverKeys) {
        const int dx = raw_x - k.x;
        if (dx >= -TOUCH_VK_TOL && dx <= TOUCH_VK_TOL) {
            return k.name;
        }
    }
    return nullptr;
}

static void EndCoverHold(bool emit) {
    if (s_vk_hold_name == nullptr) {
        return;
    }
    if (emit) {
        const char* name = s_vk_hold_name;
        if (!s_vk_hold_long) {
            HapticPulseIfEnabled();
        }
        VkKey_PostTouch(VkTouchPhase::kUp, name);
    } else {
        VkKey_PostTouch(VkTouchPhase::kCancel, s_vk_hold_name);
    }
    s_vk_hold_name = nullptr;
    s_vk_hold_down_us = 0;
    s_vk_hold_long = false;
}

static void BeginCoverHold(const char* vk, int raw_x, int raw_y) {
    s_vk_hold_name = vk;
    s_vk_hold_down_us = esp_timer_get_time();
    s_vk_hold_long = false;
    HapticBeginPress();
    VkKey_PostTouch(VkTouchPhase::kDown, vk);
    ESP_LOGD(TAG, "cover key [%s] down raw=(%d,%d)", vk, raw_x, raw_y);
}

static uint32_t OnTouchSample(touch_input_sample_state_t state, int raw_x, int raw_y, int lx, int ly) {
    const bool pressed = state == TouchInputSamplePressed;
    static bool perf_was_pressed = false;
    if (pressed && !perf_was_pressed) {
        PerfNoteTouchDown();
    } else if (!pressed && perf_was_pressed) {
        PerfNoteTouchUp();
    }
    perf_was_pressed = pressed;
    PowerPolicy::GetInstance().NotifyTouchPressed(pressed);
    if (!pressed) {
        const bool cancelled = state == TouchInputSampleCancelled;
        if (cancelled) {
            s_ui_touch_cancelled.store(true, std::memory_order_release);
        }
        EndCoverHold(!cancelled && s_touch_region == EpdTouchRegion::kCover);
        touch_input_set_ui_suppress(false);
        s_ui_finger_down = false;
        s_touch_region = cancelled ? EpdTouchRegion::kIgnored : EpdTouchRegion::kNone;
        return 0;
    }

    PowerPolicy::GetInstance().NotifyUserActivity();
    const char* vk = HitCoverKey(raw_x, raw_y);
    if (s_touch_region == EpdTouchRegion::kNone) {
        s_touch_region = vk ? EpdTouchRegion::kCover : EpdTouchRegion::kUi;
        if (vk) {
            BeginCoverHold(vk, raw_x, raw_y);
        }
    }
    if (s_touch_region == EpdTouchRegion::kCover) {
        touch_input_set_ui_suppress(true);
        if (!vk || std::strcmp(s_vk_hold_name, vk) != 0) {
            EndCoverHold(false);
            s_touch_region = EpdTouchRegion::kIgnored;
        } else if (!s_vk_hold_long) {
            const int64_t elapsed_ms = (esp_timer_get_time() - s_vk_hold_down_us) / 1000;
            if (elapsed_ms >= kBootLongPressMs) {
                s_vk_hold_long = true;
                VkKey_PostTouch(VkTouchPhase::kLong, s_vk_hold_name);
            }
        }
        return 0;
    }
    if (s_touch_region == EpdTouchRegion::kIgnored) {
        touch_input_set_ui_suppress(true);
        return 0;
    }

    touch_input_set_ui_suppress(false);
    int ux = 0;
    int uy = 0;
    if (!MapLogicalToUi(lx, ly, &ux, &uy)) {
        // 內容區外但面板範圍內（如底部 Y 偏差）：以夾限座標視為按在
        // 內容邊緣，讓 s_ui_finger_down 與早震判定和 TouchReadCb 的
        // 夾限追蹤一致（89.22）；面板外座標仍不接納。
        if (!MapLogicalToUi(lx, ly, &ux, &uy, true)) {
            return s_ui_finger_down ? HapticCapturePress() : 0;
        }
    }
    if (!s_ui_finger_down) {
        s_ui_finger_down = true;
        s_ui_press_start_us.store(esp_timer_get_time(), std::memory_order_release);
        s_ui_finger_moved.store(false, std::memory_order_release);
        s_ui_press_x = ux;
        s_ui_press_y = uy;
        HapticBeginPress();
        HapticTryPulseAtUiPoint(static_cast<int16_t>(ux), static_cast<int16_t>(uy));
    } else if (!s_ui_finger_moved.load(std::memory_order_relaxed)) {
        const int dx = ux - s_ui_press_x;
        const int dy = uy - s_ui_press_y;
        if (dx * dx + dy * dy > 24 * 24) {
            s_ui_finger_moved.store(true, std::memory_order_release);
        }
    }
    return HapticCapturePress();
}

bool TouchUiFingerIsDown() {
    return s_ui_finger_down;
}

int TouchUiPressAgeMs() {
    if (!s_ui_finger_down.load(std::memory_order_acquire)) {
        return -1;
    }
    const int64_t start = s_ui_press_start_us.load(std::memory_order_acquire);
    return start > 0 ? static_cast<int>((esp_timer_get_time() - start) / 1000) : -1;
}

bool TouchUiFingerMoved() {
    return s_ui_finger_moved.load(std::memory_order_acquire);
}

bool TouchUiHasPendingEdges() {
    return touch_input_has_pending_edges();
}

void LvAdapterEpdiy_TouchBind(void) {
    touch_input_set_sample_cb(OnTouchSample);
    const auto discard_input = [](lv_event_t*) {
        touch_input_discard_pending();
        s_ui_touch_cancelled.store(true, std::memory_order_release);
    };
    lv_display_add_event_cb(lv_display_get_default(), discard_input, LV_EVENT_SCREEN_LOAD_START, nullptr);
    lv_display_add_event_cb(lv_display_get_default(), discard_input, LV_EVENT_INDEV_RESET, nullptr);
}

void LvAdapterEpdiy_TouchReadCb(lv_indev_t* indev, lv_indev_data_t* data) {
    static bool tracking = false;
    static bool consumed = false;
    static bool close_panel = false;
    static bool ignore_until_release = false;
    static lv_point_t origin = {};
    static lv_obj_t* start_screen = nullptr;
    // 底緣採樣橋接狀態（89.29）：最後 pressed 樣本時刻與座標。
    static int64_t last_pressed_ms = 0;
    static lv_point_t last_pressed_point = {0, -1};
    if (s_ui_touch_cancelled.exchange(false, std::memory_order_acq_rel)) {
        lv_indev_reset(indev, nullptr);
        tracking = false;
        consumed = false;
        ignore_until_release = false;
        last_pressed_point = {0, -1};
    }
    touch_input_point_t p = {};
    const bool pressed = touch_input_read(&p);
    HapticUseInputPress(p.context);
    const bool blocked = StandbyPresentation::IsActive() || UiInputQuickPanelBlocked();
    int swipe_x = 0, swipe_y = 0;
    int swipe_start_x = 0, swipe_start_y = 0;
    const bool swipe_valid = !blocked &&
        MapLogicalToUi(p.x, p.y, &swipe_x, &swipe_y, true) &&
        MapLogicalToUi(p.start_x, p.start_y, &swipe_start_x, &swipe_start_y, true);
    lv_point_t swipe_point = {swipe_x, swipe_y};
    if (pressed && swipe_valid) {
        last_pressed_ms = esp_timer_get_time() / 1000;
        last_pressed_point = swipe_point;
    }
    if (ScreenHandleHorizontalSwipe(indev, pressed, swipe_point,
                                    {swipe_start_x, swipe_start_y}, swipe_valid)) {
        tracking = false;
        consumed = false;
        ignore_until_release = pressed;
        data->state = LV_INDEV_STATE_RELEASED;
        data->continue_reading = touch_input_has_pending_edges();
        return;
    }
    if (blocked || (tracking && start_screen != lv_screen_active())) {
        tracking = false;
        consumed = false;
        ignore_until_release = pressed;
    }
    int ux = 0;
    int uy = 0;
    if ((pressed || tracking) && !MapLogicalToUi(p.x, p.y, &ux, &uy)) {
        // 追蹤中滑出內容區（如底部 PTT 按住微漂移至 y>=1212）：以夾限
        // 座標繼續追蹤，不合成 RELEASED/ignore_until_release，避免誤
        // 取消長按（89.22）。
        if (pressed && !blocked && tracking && MapLogicalToUi(p.x, p.y, &ux, &uy, true)) {
            // 落入下方正常追蹤路徑（data->point 已是夾限後的 swipe_point）。
        }
        // 按下起始落在內容區外但面板範圍內（如底部 Y 偏差使回報 y>=1212）：
        // 以夾限座標直接開始追蹤，視為按在內容邊緣，不再等待手指進入
        // 內容區（89.22）。蓋板鍵樣本已在 sample_cb 抑制（pressed=false），
        // 不會走到這裡；夾限映射失敗（面板外座標）仍走下方忽略路徑。
        else if (pressed && !blocked && !tracking && !ignore_until_release &&
                 MapLogicalToUi(p.x, p.y, &ux, &uy, true)) {
            // 落入下方追蹤起始路徑（origin 由 start 座標夾限映射）。
        } else {
            data->state = LV_INDEV_STATE_RELEASED;
            tracking = false;
            consumed = false;
            ignore_until_release = pressed;
            return;
        }
    }
    if (pressed && !blocked && !ignore_until_release && !tracking) {
        tracking = true;
        int start_x = 0, start_y = 0;
        if (!MapLogicalToUi(p.start_x, p.start_y, &start_x, &start_y, true)) {
            data->state = LV_INDEV_STATE_RELEASED;
            tracking = false;
            ignore_until_release = true;
            return;
        }
        origin = {static_cast<int32_t>(start_x), static_cast<int32_t>(start_y)};
        start_screen = lv_screen_active();
        close_panel = ScreenFrontlightIsVisible();
        if ((close_panel && ScreenFrontlightOwnsDrag(origin.x, origin.y)) ||
            (!close_panel && ScreenPageOwnsVerticalDrag(origin))) {
            tracking = false;
            ignore_until_release = true;
        }
    }
    if (tracking && !consumed) {
        const int dy = uy - origin.y;
        const int distance = close_panel ? -dy : dy;
        if (distance >= UiSy(60) && distance > 2 * std::abs(ux - origin.x)) {
            consumed = true;
            lv_indev_wait_release(indev);
        }
    }
    data->point = swipe_point;
    if (!pressed && tracking && !consumed && !blocked) {
        // 底緣採樣橋接（89.29）：按住中質心滑出感測區造成短暫無採樣
        // 時，150ms 內維持 PRESSED 等採樣回來，不誤取消長按。
        const long elapsed_ms = static_cast<long>(esp_timer_get_time() / 1000 - last_pressed_ms);
        const TouchEdgeBridgeResult bridge =
            TouchEdgeBridgeStep(tracking, pressed, last_pressed_point.y, DisplayUiLogH(), elapsed_ms);
        if (bridge.report_pressed) {
            data->state = LV_INDEV_STATE_PRESSED;
            data->point = last_pressed_point;
            // 不設 continue_reading：等下一個 indev 週期再讀，避免
            // LVGL 在橋接窗內忙等重讀；採樣回來時事件佇列會被讀到。
            return;
        }
    }
    if (!pressed) {
        data->continue_reading = touch_input_has_pending_edges();
        data->state = LV_INDEV_STATE_RELEASED;
        if (consumed && !blocked) {
            // 松手后再创建遮罩，避免当前手势继续操作新面板。
            if (close_panel) {
                if (lv_async_call([](void*) { ScreenFrontlightHide(); }, nullptr) != LV_RESULT_OK)
                    ESP_LOGW(TAG, "quick panel close request failed");
            } else {
                if (lv_async_call(
                        [](void* screen) {
                            if (screen == lv_screen_active()) {
                                ScreenFrontlightShow();
                            }
                        },
                        start_screen) != LV_RESULT_OK)
                    ESP_LOGW(TAG, "quick panel open request failed");
            }
        }
        tracking = false;
        consumed = false;
        ignore_until_release = false;
        return;
    }
    if (consumed) {
        data->state = LV_INDEV_STATE_RELEASED;
        data->continue_reading = touch_input_has_pending_edges();
        return;
    }
    data->state = LV_INDEV_STATE_PRESSED;
    // 按顺序交付积压的按下、移动和抬起，保持点击边界。
    if (touch_input_has_pending_edges()) {
        data->continue_reading = true;
    }
}
