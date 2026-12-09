#include <cstdio>
#include <cstring>
#include <lvgl.h>
#include <esp_log.h>
#include <esp_random.h>
#include "sdkconfig.h"
#if defined(CONFIG_BOARD_TYPE_METALIO_E_INK4_PLUS) || defined(CONFIG_BOARD_TYPE_METALIO_E_INK4_PLUS_GLOBAL)
#include "boards/common/input/touch/ft6336u/touch_input.h"
#define TOUCH_TEST_HAS_RAW_STATS 1
#else
#define TOUCH_TEST_HAS_RAW_STATS 0
#endif
#include "ui/apps/settings/settings_test/settings_test_touch_screen.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/display_orient.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/screen_common_nav.h"

static constexpr const char* TAG = "SettingsTestTouch";
static constexpr const char* kScreenId = "settings_test_touch";

static constexpr lv_coord_t kTargetHit = UiSx(32) * 2;  // 点击热区边长
static constexpr lv_coord_t kRingSize = UiSx(24) * 2;   // 外环直径
static constexpr lv_coord_t kCrossLen = UiSx(28) * 2;   // 十字臂长
static constexpr lv_coord_t kCrossThick = UiSx(1);      // 十字线宽
static constexpr lv_coord_t kCoreSize = UiSx(5) * 2;    // 中心实心点
static constexpr lv_coord_t kCoreClear = UiSx(8) * 2;   // 中心留白
static constexpr lv_coord_t kEdgeInset = UiSx(48);      // 左右/上边距
static constexpr lv_coord_t kBottomInset = UiSy(96);    // 底排上移，序号不被挡住
static constexpr lv_coord_t kCenterGap = UiSx(70);      // 中心两点左右间距的一半
static constexpr int kFixedCount = 13;

static lv_obj_t* s_scr = nullptr;
static lv_obj_t* s_field = nullptr;
static lv_obj_t* s_readout = nullptr;
static lv_timer_t* s_raw_timer = nullptr;
static int s_press_count = 0;
static bool s_has_ui_point = false;
static lv_point_t s_last_ui_point = {};
static int s_remaining = 0;
static bool s_random_mode = false;

// 底部診斷讀數：顯示按下計數、最近一次 raw 座標（FT6336U 統計）
// 與 UI 邏輯座標（indev 點）。計數遞增代表有採樣（座標偏），計數不變
// 代表完全無採樣（邊緣感測衰減），供分辨底部觸控失效型態。89.29 起
// raw 由 200ms 計時器即時更新：被蓋板判定抑制或未達 UI 的按壓也能
// 看到 raw（如 ≈1600 蓋板側），n 仍只計 UI PRESSED。
static void RenderReadout() {
    if (s_readout == nullptr || !lv_obj_is_valid(s_readout)) {
        return;
    }
    char buf[96];
#if TOUCH_TEST_HAS_RAW_STATS
    const touch_input_stats_t stats = touch_input_stats();
    const bool has_raw = stats.samples > 0;  // 尚無採樣時 raw 顯示 (-,-)
#else
    const bool has_raw = false;
#endif
    (void)has_raw;
    if (s_has_ui_point) {
#if TOUCH_TEST_HAS_RAW_STATS
        if (has_raw) {
            std::snprintf(buf, sizeof(buf), "n=%d raw=(%d,%d) ui=(%d,%d) cal=%d/%d", s_press_count, stats.raw_x,
                          stats.raw_y, static_cast<int>(s_last_ui_point.x), static_cast<int>(s_last_ui_point.y),
                          TouchCalYScalePermille(), TouchCalYOffset());
        } else {
            std::snprintf(buf, sizeof(buf), "n=%d raw=(-,-) ui=(%d,%d) cal=%d/%d", s_press_count,
                          static_cast<int>(s_last_ui_point.x), static_cast<int>(s_last_ui_point.y),
                          TouchCalYScalePermille(), TouchCalYOffset());
        }
#else
        std::snprintf(buf, sizeof(buf), "n=%d raw=(-,-) ui=(%d,%d) cal=%d/%d", s_press_count,
                      static_cast<int>(s_last_ui_point.x), static_cast<int>(s_last_ui_point.y),
                      TouchCalYScalePermille(), TouchCalYOffset());
#endif
    } else {
#if TOUCH_TEST_HAS_RAW_STATS
        if (has_raw) {
            std::snprintf(buf, sizeof(buf), "n=%d raw=(%d,%d) ui=(-,-) cal=%d/%d", s_press_count, stats.raw_x,
                          stats.raw_y, TouchCalYScalePermille(), TouchCalYOffset());
        } else {
            std::snprintf(buf, sizeof(buf), "n=%d raw=(-,-) ui=(-,-) cal=%d/%d", s_press_count,
                          TouchCalYScalePermille(), TouchCalYOffset());
        }
#else
        std::snprintf(buf, sizeof(buf), "n=%d raw=(-,-) ui=(-,-) cal=%d/%d", s_press_count,
                      TouchCalYScalePermille(), TouchCalYOffset());
#endif
    }
    // 內容未變不重設文字，避免電子紙無謂刷新。
    const char* current = lv_label_get_text(s_readout);
    if (current == nullptr || std::strcmp(current, buf) != 0) {
        lv_label_set_text(s_readout, buf);
    }
}

static void UpdateReadout(lv_event_t* e) {
    if (s_readout == nullptr || !lv_obj_is_valid(s_readout)) {
        return;
    }
    ++s_press_count;
    lv_indev_t* indev = e != nullptr ? lv_event_get_indev(e) : nullptr;
    if (indev == nullptr) {
        indev = lv_indev_active();
    }
    if (indev != nullptr && lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
        lv_indev_get_point(indev, &s_last_ui_point);
        s_has_ui_point = true;
    }
    RenderReadout();
}

static void OnRawTimer(lv_timer_t*) {
    RenderReadout();
}

static void OnFieldPressed(lv_event_t* e) {
    UpdateReadout(e);
}

// 全屏无顶栏：摘掉上一页状态栏指针，避免 UpdateStatusBar 写已释放对象
static void ClearStatusBindings() {
    if (auto* disp = LVAdapterDisplay::Instance()) {
        disp->BindStatusBar(nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    }
}

static lv_obj_t* MakeBar(lv_obj_t* parent, lv_coord_t w, lv_coord_t h) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, w, h);
    lv_obj_set_style_bg_color(bar, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    return bar;
}

static void SpawnTarget(lv_coord_t cx, lv_coord_t cy, int index);

static void SpawnRandomTarget() {
    if (s_field == nullptr || !lv_obj_is_valid(s_field)) {
        return;
    }
    const lv_coord_t fw = lv_obj_get_width(s_field);
    const lv_coord_t fh = lv_obj_get_height(s_field);
    const lv_coord_t half = kTargetHit / 2;
    const lv_coord_t min_x = half;
    const lv_coord_t max_x = fw > half ? (fw - half) : half;
    const lv_coord_t min_y = half;
    // 隨機靶可探至螢幕底部（89.22 底部診斷），不再被 kBottomInset 截斷。
    const lv_coord_t max_y = fh > half ? (fh - half) : half;
    const lv_coord_t span_x = (max_x > min_x) ? (max_x - min_x) : 0;
    const lv_coord_t span_y = (max_y > min_y) ? (max_y - min_y) : 0;
    const lv_coord_t rx = min_x + static_cast<lv_coord_t>(esp_random() % (span_x + 1));
    const lv_coord_t ry = min_y + static_cast<lv_coord_t>(esp_random() % (span_y + 1));
    SpawnTarget(rx, ry, 0);
}

static void OnTargetClicked(lv_event_t* e) {
    lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));
    while (target != nullptr && target != s_field && lv_obj_get_parent(target) != s_field) {
        target = lv_obj_get_parent(target);
    }
    if (target == nullptr || target == s_field) {
        return;
    }

    lv_obj_t* lbl = static_cast<lv_obj_t*>(lv_obj_get_user_data(target));
    if (lbl != nullptr && lv_obj_is_valid(lbl)) {
        lv_obj_delete(lbl);
    }
    lv_obj_delete(target);

    if (!s_random_mode) {
        if (s_remaining > 0) {
            --s_remaining;
        }
        ESP_LOGI(TAG, "fixed remaining=%d", s_remaining);
        if (s_remaining == 0) {
            s_random_mode = true;
            ESP_LOGI(TAG, "enter random mode");
            SpawnRandomTarget();
        }
        return;
    }

    SpawnRandomTarget();
}

static void SpawnTarget(lv_coord_t cx, lv_coord_t cy, int index) {
    if (s_field == nullptr || !lv_obj_is_valid(s_field)) {
        return;
    }

    // 透明热区；内部画「外环 + 十字 + 中心点」准星
    lv_obj_t* t = lv_obj_create(s_field);
    lv_obj_remove_style_all(t);
    lv_obj_set_size(t, kTargetHit, kTargetHit);
    lv_obj_set_style_bg_opa(t, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(t, 0, 0);
    lv_obj_set_style_pad_all(t, 0, 0);
    lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(t, cx - kTargetHit / 2, cy - kTargetHit / 2);

    lv_obj_t* hbar = MakeBar(t, kCrossLen, kCrossThick);
    lv_obj_center(hbar);
    lv_obj_t* vbar = MakeBar(t, kCrossThick, kCrossLen);
    lv_obj_center(vbar);

    lv_obj_t* ring = lv_obj_create(t);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, kRingSize, kRingSize);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, UiColorForeground(), 0);
    lv_obj_set_style_border_opa(ring, LV_OPA_COVER, 0);
    lv_obj_center(ring);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* clear = lv_obj_create(t);
    lv_obj_remove_style_all(clear);
    lv_obj_set_size(clear, kCoreClear, kCoreClear);
    lv_obj_set_style_radius(clear, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(clear, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(clear, LV_OPA_COVER, 0);
    lv_obj_center(clear);
    lv_obj_clear_flag(clear, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(clear, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* core = lv_obj_create(t);
    lv_obj_remove_style_all(core);
    lv_obj_set_size(core, kCoreSize, kCoreSize);
    lv_obj_set_style_radius(core, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(core, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(core, LV_OPA_COVER, 0);
    lv_obj_center(core);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(core, LV_OBJ_FLAG_SCROLLABLE);

    if (index > 0) {
        lv_obj_t* lbl = lv_label_create(s_field);
        char buf[4];
        std::snprintf(buf, sizeof(buf), "%d", index);
        lv_label_set_text(lbl, buf);
        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        lv_obj_set_style_text_font(lbl, UiFont(), 0);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        // 底排靶序號改放靶上方，避免超出螢幕下緣被裁掉。
        lv_coord_t lbl_y = cy + kRingSize / 2 + 2;
        if (lbl_y + lv_font_get_line_height(UiFont()) > LV_VER_RES) {
            lbl_y = cy - kRingSize / 2 - lv_font_get_line_height(UiFont()) - 2;
        }
        lv_obj_set_pos(lbl, cx - 6, lbl_y);
        lv_obj_set_user_data(t, lbl);
    } else {
        lv_obj_set_user_data(t, nullptr);
    }

    HapticAttachClick(t);
    lv_obj_add_event_cb(t, OnFieldPressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(t, OnTargetClicked, LV_EVENT_CLICKED, nullptr);
}

static void SpawnFixedSymmetric() {
    if (s_field == nullptr) {
        return;
    }
    const lv_coord_t w = LV_HOR_RES;
    const lv_coord_t h = LV_VER_RES;
    lv_obj_set_size(s_field, w, h);

    const lv_coord_t L = kEdgeInset;
    const lv_coord_t R = w - kEdgeInset;
    const lv_coord_t T = kEdgeInset;
    const lv_coord_t B = h - kBottomInset;
    const lv_coord_t cx = w / 2;
    const lv_coord_t cy = h / 2;

    // 底排診斷靶（89.22）：中心貼近螢幕底緣，驗證底部觸控可達性。
    const lv_coord_t B2 = LV_VER_RES - 32;
    const lv_coord_t pts[kFixedCount][2] = {
        {L, T},
        {cx, T},
        {R, T},
        {L, cy},
        {R, cy},
        {L, B},
        {cx, B},
        {R, B},
        {cx - kCenterGap, cy},
        {cx + kCenterGap, cy},
        {L, B2},
        {cx, B2},
        {R, B2},
    };

    for (int i = 0; i < kFixedCount; ++i) {
        SpawnTarget(pts[i][0], pts[i][1], i + 1);
    }
    s_remaining = kFixedCount;
    s_random_mode = false;
    ESP_LOGI(TAG, "fullscreen %dx%d fixed=%d", static_cast<int>(w), static_cast<int>(h), kFixedCount);
}

static void OnDeleted(lv_event_t* e) {
    if (lv_event_get_target(e) != s_scr) {
        return;
    }
    if (s_raw_timer != nullptr) {
        lv_timer_delete(s_raw_timer);
        s_raw_timer = nullptr;
    }
    s_scr = nullptr;
    s_field = nullptr;
    s_readout = nullptr;
    s_press_count = 0;
    s_has_ui_point = false;
    s_remaining = 0;
    s_random_mode = false;
}

lv_obj_t* SettingsTestTouchScreen::Create() {
    ESP_LOGI(TAG, "create touch test screen");
    ScreenSetIsHome(false);
    ClearStatusBindings();

    s_field = nullptr;
    s_readout = nullptr;
    s_raw_timer = nullptr;
    s_press_count = 0;
    s_has_ui_point = false;
    s_remaining = 0;
    s_random_mode = false;

    lv_obj_t* scr = lv_obj_create(nullptr);
    s_scr = scr;
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_CLICKABLE);

    s_field = lv_obj_create(scr);
    lv_obj_remove_style_all(s_field);
    lv_obj_set_size(s_field, LV_HOR_RES, LV_VER_RES);
    lv_obj_align(s_field, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(s_field, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_field, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_field, 0, 0);
    lv_obj_set_style_pad_all(s_field, 0, 0);
    lv_obj_clear_flag(s_field, LV_OBJ_FLAG_SCROLLABLE);
    // field 可點按但無點擊動作：僅供任何按下時更新診斷讀數（靶子仍
    // 優先命中，field 只接靶外按下）。
    lv_obj_add_flag(s_field, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_field, OnFieldPressed, LV_EVENT_PRESSED, nullptr);

    // 上方診斷讀數（非 clickable，不擋靶）。
    s_readout = lv_label_create(scr);
    lv_obj_set_size(s_readout, LV_HOR_RES, lv_font_get_line_height(UiFont()));
    lv_obj_align(s_readout, LV_ALIGN_TOP_MID, 0, 2);
    lv_obj_set_style_text_align(s_readout, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_readout, UiFont(), 0);
    lv_obj_set_style_text_color(s_readout, UiColorForeground(), 0);
    // 單行裁切不換行：讀數恆為一行，拍照判讀不被重繪洗掉或折行。
    lv_label_set_long_mode(s_readout, LV_LABEL_LONG_CLIP);
    char init_buf[96];
    std::snprintf(init_buf, sizeof(init_buf), "n=0 raw=(-,-) ui=(-,-) cal=%d/%d", TouchCalYScalePermille(),
                  TouchCalYOffset());
    lv_label_set_text(s_readout, init_buf);
    lv_obj_clear_flag(s_readout, LV_OBJ_FLAG_CLICKABLE);

    // raw 即時更新計時器（89.29）：被抑制/無 UI 採樣的按壓也能看到
    // raw 變化；畫面銷毀時於 OnDeleted 停止。
    s_raw_timer = lv_timer_create(OnRawTimer, 200, nullptr);

    SpawnFixedSymmetric();
    lv_obj_add_event_cb(scr, OnDeleted, LV_EVENT_DELETE, nullptr);
    VkKey_AttachScreen(scr, kScreenId, VkKeyScreenDesc{SettingsTestTouchScreen::Create});
    return scr;
}
