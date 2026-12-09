// Host tests for touch PTT PRESS_LOST tolerance (89.22 bottom-touch fix).
// Build: g++ -std=c++17 -I main tools/assistant/test_ptt_press_lost.cc -o /tmp/test_ptt_press_lost
#include <cstdio>
#include "ui/apps/assistant/assistant_ptt_press_lost.h"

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
    // 89.22 熱區實測矩形（470：bar 1121..1205，熱區上擴 12、下至 1211）。
    constexpr int kHx1 = 23;
    constexpr int kHy1 = 1109;
    constexpr int kHx2 = 566;
    constexpr int kHy2 = 1211;
    constexpr int kMargin = kAssistantPttPressLostMarginPx;

    Check("margin constant is 48", kMargin == 48);

    // 範圍內：忽略 PRESS_LOST（不取消臂聽）。
    Check("point at hit center tolerated",
          AssistantPttPressLostTolerated(true, true, 300, 1163, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point at hit bottom edge tolerated",
          AssistantPttPressLostTolerated(true, true, 300, kHy2, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point below hit within margin tolerated",
          AssistantPttPressLostTolerated(true, true, 300, kHy2 + kMargin, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point above hit within margin tolerated",
          AssistantPttPressLostTolerated(true, true, 300, kHy1 - kMargin, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point at hit x edges tolerated",
          AssistantPttPressLostTolerated(true, true, kHx1, 1163, kHx1, kHy1, kHx2, kHy2, kMargin) &&
              AssistantPttPressLostTolerated(true, true, kHx2, 1163, kHx1, kHy1, kHx2, kHy2, kMargin));

    // 超出範圍：維持取消。
    Check("point below margin cancels",
          !AssistantPttPressLostTolerated(true, true, 300, kHy2 + kMargin + 1, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point above margin cancels",
          !AssistantPttPressLostTolerated(true, true, 300, kHy1 - kMargin - 1, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point left of hit cancels (camera zone)",
          !AssistantPttPressLostTolerated(true, true, kHx1 - 1, 1163, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("point right of hit cancels (action zone)",
          !AssistantPttPressLostTolerated(true, true, kHx2 + 1, 1163, kHx1, kHy1, kHx2, kHy2, kMargin));

    // 手指已抬起：取消（PRESS_LOST 為真實結束）。
    Check("finger up cancels even inside hit",
          !AssistantPttPressLostTolerated(false, true, 300, 1163, kHx1, kHy1, kHx2, kHy2, kMargin));
    Check("finger up cancels without point",
          !AssistantPttPressLostTolerated(false, false, 0, 0, kHx1, kHy1, kHx2, kHy2, kMargin));

    // 無觸點資訊：手指仍按下即忽略，等 RELEASED 收尾。
    Check("no point with finger down tolerated",
          AssistantPttPressLostTolerated(true, false, 0, 0, kHx1, kHy1, kHx2, kHy2, kMargin));

    // Abel 症狀回歸：按鈕中下方（bar 下緣附近 y=1200）漂移出舊熱區
    // （舊熱區下緣 1205）後再下滑 20px，仍在新熱區+容錯範圍內。
    Check("regression: drift below old bar bottom tolerated",
          AssistantPttPressLostTolerated(true, true, 300, 1225, kHx1, kHy1, kHx2, kHy2, kMargin));

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
