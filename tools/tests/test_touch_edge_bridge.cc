// Host tests for bottom-edge touch sample bridging (89.29).
// Build: g++ -std=c++17 -I main tools/tests/test_touch_edge_bridge.cc -o /tmp/test_touch_edge_bridge
#include <cstdio>
#include "ui/common/drawing/touch_edge_bridge.h"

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

static const int kLogH = 1212;  // 470 邏輯高度

int main() {
    // 常數與規格一致。
    Check("bridge window 150ms", kTouchEdgeBridgeMs == 150);
    Check("bottom zone 40px", kTouchEdgeBridgeBottomPx == 40);

    // pressed 時恆回報按下、不釋放。
    {
        const auto r = TouchEdgeBridgeStep(true, true, 1208, kLogH, 0);
        Check("pressed reports pressed", r.report_pressed && !r.release_now);
    }
    {
        const auto r = TouchEdgeBridgeStep(false, true, 100, kLogH, 5000);
        Check("pressed without tracking", r.report_pressed && !r.release_now);
    }

    // 底緣遺失 <150ms：維持 PRESSED（核心橋接）。
    {
        const auto r = TouchEdgeBridgeStep(true, false, 1208, kLogH, 50);
        Check("bottom loss 50ms bridges", r.report_pressed && !r.release_now);
    }
    {
        const auto r = TouchEdgeBridgeStep(true, false, 1211, kLogH, 149);
        Check("bottom loss 149ms bridges", r.report_pressed && !r.release_now);
    }
    // 底緣區邊界：uy = log_h-40 屬底緣區，log_h-41 不屬。
    {
        const auto r = TouchEdgeBridgeStep(true, false, kLogH - 40, kLogH, 50);
        Check("bottom zone boundary in", r.report_pressed && !r.release_now);
    }
    {
        const auto r = TouchEdgeBridgeStep(true, false, kLogH - 41, kLogH, 50);
        Check("bottom zone boundary out", !r.report_pressed && r.release_now);
    }

    // 逾時（>=150ms）：釋放。
    {
        const auto r = TouchEdgeBridgeStep(true, false, 1208, kLogH, 150);
        Check("bottom loss 150ms releases", !r.report_pressed && r.release_now);
    }
    {
        const auto r = TouchEdgeBridgeStep(true, false, 1208, kLogH, 1000);
        Check("bottom loss 1000ms releases", !r.report_pressed && r.release_now);
    }

    // 非底緣區遺失：即時釋放（不延遲一般點擊放開）。
    {
        const auto r = TouchEdgeBridgeStep(true, false, 606, kLogH, 10);
        Check("mid loss releases now", !r.report_pressed && r.release_now);
    }
    {
        const auto r = TouchEdgeBridgeStep(true, false, 68, kLogH, 10);
        Check("top loss releases now", !r.report_pressed && r.release_now);
    }

    // 未追蹤：釋放。
    {
        const auto r = TouchEdgeBridgeStep(false, false, 1208, kLogH, 10);
        Check("not tracking releases", !r.report_pressed && r.release_now);
    }

    // 無最後樣本（last_uy=-1）：非底緣區，釋放。
    {
        const auto r = TouchEdgeBridgeStep(true, false, -1, kLogH, 10);
        Check("no last sample releases", !r.report_pressed && r.release_now);
    }

    // 採樣回來續追：遺失橋接後 pressed 回到 true → 回報按下，
    // 且後續再遺失以新 elapsed 重新起算（呼叫端更新 last_pressed_ms）。
    {
        const auto lost = TouchEdgeBridgeStep(true, false, 1208, kLogH, 100);
        const auto back = TouchEdgeBridgeStep(true, true, 1208, kLogH, 0);
        const auto lost2 = TouchEdgeBridgeStep(true, false, 1208, kLogH, 20);
        Check("sample returns continues", lost.report_pressed && back.report_pressed && lost2.report_pressed);
    }

    // 實測回歸：Abel 最低回報 ui 1208 屬底緣區（1212-40=1172）。
    {
        const auto r = TouchEdgeBridgeStep(true, false, 1208, kLogH, 30);
        Check("measured 1208 in bottom zone", r.report_pressed);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
