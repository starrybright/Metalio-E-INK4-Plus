// Host tests for touch Y calibration pure functions (89.26 on-device adjustable).
// Build: g++ -std=c++17 -I main tools/tests/test_touch_cal_y.cc -o /tmp/test_touch_cal_y
#include <cstdio>
#include "ui/common/drawing/touch_cal_y.h"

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

int main() {
    // 範圍常數與 89.26 規格一致。
    Check("scale range 900..1100 neutral 1000",
          kTouchCalYScaleMin == 900 && kTouchCalYScaleMax == 1100 && kTouchCalYScaleNeutral == 1000);
    Check("offset range -80..80 neutral 0",
          kTouchCalYOffsetMin == -80 && kTouchCalYOffsetMax == 80 && kTouchCalYOffsetNeutral == 0);

    // 中性值恆等（含負座標與邊界）。
    Check("neutral identity at 0", TouchCalApplyYParams(0, 1000, 0) == 0);
    Check("neutral identity mid", TouchCalApplyYParams(606, 1000, 0) == 606);
    Check("neutral identity bottom", TouchCalApplyYParams(1211, 1000, 0) == 1211);
    Check("neutral identity negative", TouchCalApplyYParams(-12, 1000, 0) == -12);

    // 純偏移平移。
    Check("offset -25 shifts up", TouchCalApplyYParams(1190, 1000, -25) == 1165);
    Check("offset +30 shifts down", TouchCalApplyYParams(100, 1000, 30) == 130);
    Check("offset applies at 0", TouchCalApplyYParams(0, 1000, -80) == -80);

    // 縮放與四捨五入（與 89.22 管線公式一致）。
    Check("scale 985 at bottom", TouchCalApplyYParams(1211, 985, 0) == 1193);
    Check("scale 1100 rounds half up", TouchCalApplyYParams(5, 1100, 0) == 6);
    Check("scale 1100 rounds half down for negative", TouchCalApplyYParams(-5, 1100, 0) == -6);
    Check("scale 900 at mid", TouchCalApplyYParams(606, 900, 0) == 545);
    Check("scale and offset combined", TouchCalApplyYParams(1180, 975, -10) == 1141);

    // 夾限：超範圍參數先夾限再套用。
    Check("clamp scale high", TouchCalClampYScale(2000) == 1100);
    Check("clamp scale low", TouchCalClampYScale(100) == 900);
    Check("clamp offset high", TouchCalClampYOffset(999) == 80);
    Check("clamp offset low", TouchCalClampYOffset(-999) == -80);
    Check("apply clamps scale", TouchCalApplyYParams(1000, 2000, 0) == 1100);
    Check("apply clamps offset", TouchCalApplyYParams(1000, 1000, 999) == 1080);
    Check("apply clamps both low", TouchCalApplyYParams(1000, 0, -999) == 820);

    // 重設語意：中性參數套用後與未校準相同（TouchCalResetY 寫入此二值）。
    Check("reset values are neutral",
          TouchCalApplyYParams(1180, kTouchCalYScaleNeutral, kTouchCalYOffsetNeutral) == 1180);

    // Abel 症狀回歸：底部回報偏低約 +30px（按 1180 回報 1210），
    // 以 scale 975/offset 0 校準後回報回到 1180 附近。
    Check("regression: bottom bias corrected by scale", TouchCalApplyYParams(1210, 975, 0) == 1180);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
