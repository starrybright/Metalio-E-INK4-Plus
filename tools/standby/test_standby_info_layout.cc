// Host tests for info-overlay subline layout arithmetic (89.13 overlap fix).
// Build: g++ -std=c++17 -I main tools/standby/test_standby_info_layout.cc -o /tmp/test_standby_info_layout
#include <cstdio>
#include "ui/apps/standby/standby_info_layout.h"
#include "ui/common/drawing/rendering/rounded_rect_shape.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

// 470 實機換算值（UiSx 680/480）：卡內容寬 544、資訊模式固定元件如 priv 常數。
static StandbyInfoSublineSpace DeviceSpace(bool weather_visible, int weather_meta_w) {
    StandbyInfoSublineSpace s;
    s.content_w = 544;
    s.cal_icon_w = 74;   // UiSx(52)
    s.cal_gap = 17;      // UiSx(12)
    s.weather_visible = weather_visible;
    s.meta_gap = 14;     // UiSx(10)
    s.split_w = 3;       // UiSx(2)
    s.weather_icon_w = 82;  // UiSx(58)
    s.weather_gap = 17;     // UiSx(12)
    s.weather_meta_w = weather_meta_w;
    s.safety = 2;
    return s;
}

int main() {
    // 天氣可見（文字欄約 55px）：可用寬 = 544-74-17-2-(28+3+82+17+55) = 266。
    Check("avail with weather", StandbyInfoSublineAvailWidth(DeviceSpace(true, 55)) == 266);
    // 天氣隱藏：分隔線與天氣區不佔寬，可用寬 = 544-74-17-2 = 451。
    Check("avail without weather", StandbyInfoSublineAvailWidth(DeviceSpace(false, 55)) == 451);
    // 天氣文字較寬（長現象詞）時可用寬同步縮小。
    Check("avail with wide weather text", StandbyInfoSublineAvailWidth(DeviceSpace(true, 110)) == 211);
    // 89.12 舊尺寸對照：經典固定元件（88/17/46/3/99/17）下可用寬僅 217，
    // 9 字副行（Body 約 245）必然溢出——即實機重疊的算術根因。
    StandbyInfoSublineSpace old_space = DeviceSpace(true, 55);
    old_space.cal_icon_w = 88;
    old_space.meta_gap = 23;
    old_space.weather_icon_w = 99;
    Check("89.12 sizes avail 217", StandbyInfoSublineAvailWidth(old_space) == 217);
    Check("89.12 sizes overflow body 245", StandbyInfoSublineNeedsCaption(245, 217));

    // 縮字決策：放得下不縮、剛好等寬不縮、超出才縮。
    Check("body fits", !StandbyInfoSublineNeedsCaption(245, 266));
    Check("body exact fit", !StandbyInfoSublineNeedsCaption(266, 266));
    Check("leap month needs caption", StandbyInfoSublineNeedsCaption(300, 266));
    Check("no weather keeps body", !StandbyInfoSublineNeedsCaption(300, 451));

    // 圓角形狀判定（89.14）：卡片 644×150、半徑 17（UiSx(12) 實機值）。
    const int W = 644, H = 150, R = 17;
    Check("corner TL outside", UiPixelOutsideRoundedRect(0, 0, W, H, R));
    Check("corner TR outside", UiPixelOutsideRoundedRect(W - 1, 0, W, H, R));
    Check("corner BL outside", UiPixelOutsideRoundedRect(0, H - 1, W, H, R));
    Check("corner BR outside", UiPixelOutsideRoundedRect(W - 1, H - 1, W, H, R));
    Check("edge top inside", !UiPixelOutsideRoundedRect(W / 2, 0, W, H, R));
    Check("edge left inside", !UiPixelOutsideRoundedRect(0, H / 2, W, H, R));
    Check("center inside", !UiPixelOutsideRoundedRect(W / 2, H / 2, W, H, R));
    // 弧邊界鄰近點：(4,4) 在圓外、(5,5) 在圓內（圓心 (17,17)、半徑 17）。
    Check("arc just outside", UiPixelOutsideRoundedRect(4, 4, W, H, R));
    Check("arc just inside", !UiPixelOutsideRoundedRect(5, 5, W, H, R));
    Check("arc top row inside at r-1", !UiPixelOutsideRoundedRect(R - 1, 0, W, H, R));
    Check("arc left col inside at r-1", !UiPixelOutsideRoundedRect(0, R - 1, W, H, R));
    // 半徑 0 退化為直角矩形：矩形內全不算外側。
    Check("radius 0 corner inside", !UiPixelOutsideRoundedRect(0, 0, W, H, 0));
    Check("radius 0 center inside", !UiPixelOutsideRoundedRect(W / 2, H / 2, W, H, 0));
    // 半徑夾取：10×10 半徑 100 → 有效半徑 5。
    Check("clamped radius corner outside", UiPixelOutsideRoundedRect(0, 0, 10, 10, 100));
    Check("clamped radius near-center inside", !UiPixelOutsideRoundedRect(4, 0, 10, 10, 100));
    // 矩形外座標一律視為外側。
    Check("out of rect left", UiPixelOutsideRoundedRect(-1, 5, W, H, R));
    Check("out of rect bottom", UiPixelOutsideRoundedRect(5, H, W, H, R));
    Check("degenerate rect", UiPixelOutsideRoundedRect(0, 0, 0, H, R));

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
