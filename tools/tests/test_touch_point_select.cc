// Host tests for FT6336U dual touch point selection (89.29 bottom-edge fix).
// Build: g++ -std=c++17 -I main tools/tests/test_touch_point_select.cc -o /tmp/test_touch_point_select
#include <cstdio>
#include "boards/common/input/touch/ft6336u/touch_point_select.h"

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

static const int kVkY = 1600;
static const int kTol = 30;
static const int kVkXs[] = {100, 200, 300};

static int Select(const touch_raw_point_t* pts, int count) {
    return TouchSelectPointIndex(pts, count, kVkY, kTol, kVkXs, 3);
}

int main() {
    // 蓋板命中判定：y 在 1600±30 且 x 對上蓋板鍵。
    Check("cover hit center", TouchPointIsCoverHit(200, 1600, kVkY, kTol, kVkXs, 3));
    Check("cover hit tol edge", TouchPointIsCoverHit(230, 1570, kVkY, kTol, kVkXs, 3));
    Check("cover miss x between keys", !TouchPointIsCoverHit(250, 1600, kVkY, kTol, kVkXs, 3));
    Check("cover miss y above band", !TouchPointIsCoverHit(200, 1569, kVkY, kTol, kVkXs, 3));
    Check("cover miss y below band", !TouchPointIsCoverHit(200, 1631, kVkY, kTol, kVkXs, 3));

    // UI 側判定：蓋板帶上方（含面板底緣 raw 1215）。
    Check("ui side panel bottom", TouchPointIsUiSide(340, 1215, kVkY, kTol, kVkXs, 3));
    Check("ui side just above band", TouchPointIsUiSide(200, 1569, kVkY, kTol, kVkXs, 3));
    Check("not ui side cover hit", !TouchPointIsUiSide(200, 1600, kVkY, kTol, kVkXs, 3));
    Check("not ui side in band x miss", !TouchPointIsUiSide(250, 1600, kVkY, kTol, kVkXs, 3));

    // 單點 UI：選該點。
    {
        const touch_raw_point_t pts[] = {{true, 340, 1200}};
        Check("single ui point", Select(pts, 1) == 0);
    }
    // 單點蓋板：選該點（走既有蓋板流程）。
    {
        const touch_raw_point_t pts[] = {{true, 200, 1600}};
        Check("single cover point", Select(pts, 1) == 0);
    }
    // 雙點 UI+蓋板（第一點蓋板）：取 UI 點（核心修復）。
    {
        const touch_raw_point_t pts[] = {{true, 200, 1600}, {true, 340, 1213}};
        Check("dual cover-first picks ui", Select(pts, 2) == 1);
    }
    // 雙點 UI+蓋板（第一點 UI）：取第一點。
    {
        const touch_raw_point_t pts[] = {{true, 340, 1213}, {true, 200, 1600}};
        Check("dual ui-first picks first", Select(pts, 2) == 0);
    }
    // 雙點皆 UI：取第一點（維持既有行為）。
    {
        const touch_raw_point_t pts[] = {{true, 100, 600}, {true, 340, 1213}};
        Check("dual both ui picks first", Select(pts, 2) == 0);
    }
    // 雙點皆蓋板：取第一點。
    {
        const touch_raw_point_t pts[] = {{true, 100, 1600}, {true, 300, 1590}};
        Check("dual both cover picks first", Select(pts, 2) == 0);
    }
    // 第二點事件異常（valid=false）：忽略，取第一點。
    {
        const touch_raw_point_t pts[] = {{true, 200, 1600}, {false, 340, 1213}};
        Check("second invalid ignored", Select(pts, 2) == 0);
    }
    // 第一點事件異常、第二點 UI 有效：取第二點。
    {
        const touch_raw_point_t pts[] = {{false, 200, 1600}, {true, 340, 1213}};
        Check("first invalid picks second ui", Select(pts, 2) == 1);
    }
    // 無有效觸點：回 -1（呼叫端走 release）。
    {
        const touch_raw_point_t pts[] = {{false, 340, 1200}, {false, 200, 1600}};
        Check("none valid returns -1", Select(pts, 2) == -1);
    }
    // n>2 情境由呼叫端取前兩點：前兩點同規則（蓋板+UI → UI）。
    {
        const touch_raw_point_t pts[] = {{true, 300, 1610}, {true, 340, 1208}};
        Check("n>2 first two rule", Select(pts, 2) == 1);
    }
    // 底緣實測回歸：raw 1215（面板邊緣）屬 UI 側，雙點時勝過蓋板點。
    {
        const touch_raw_point_t pts[] = {{true, 100, 1585}, {true, 338, 1215}};
        Check("edge raw 1215 wins over cover", Select(pts, 2) == 1);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
