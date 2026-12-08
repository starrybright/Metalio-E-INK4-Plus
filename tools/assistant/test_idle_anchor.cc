// Host tests for idle-hint talk anchor (「長按對話」提示對齊側邊按鍵).
// Build: g++ -std=c++17 -I main tools/assistant/test_idle_anchor.cc -o /tmp/test_idle_anchor
#include <cstdio>
#include <initializer_list>
#include "ui/apps/assistant/assistant_idle_anchor.h"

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

static void CheckEq(const char* name, int actual, int expected) {
    if (actual == expected) {
        ++g_pass;
        std::printf("PASS: %s (%d)\n", name, actual);
    } else {
        ++g_fail;
        std::printf("FAIL: %s (actual %d, expected %d)\n", name, actual, expected);
    }
}

int main() {
    constexpr int kRefH = 800;
    constexpr int kTalkRefY = 135;

    // 無人員列（strip=0）：與原計算 y(135) 完全一致（迴歸保證）。
    CheckEq("strip 0 keeps original talk y (h=740)", AssistantIdleTalkY(740, 0, kRefH, kTalkRefY),
            AssistantIdleScaleY(kTalkRefY, 740, kRefH));
    CheckEq("strip 0 keeps original talk y (h=864)", AssistantIdleTalkY(864, 0, kRefH, kTalkRefY),
            AssistantIdleScaleY(kTalkRefY, 864, kRefH));
    CheckEq("strip 0 keeps original rule scale", AssistantIdleRuleScaleY(64, 864, 0, kRefH),
            AssistantIdleScaleY(64, 864, kRefH));

    // 有人員列：絕對 Y 與無人員列時相同（header 56、strip 40、VER 960）。
    {
        const int header = 56, strip = 40, ver = 960;
        const int host = ver - header - strip;          // 864
        const int ref_host = ver - header;              // 904
        const int abs_ref = header + AssistantIdleScaleY(kTalkRefY, ref_host, kRefH);
        const int talk_y = AssistantIdleTalkY(host, strip, kRefH, kTalkRefY);
        CheckEq("talk y in host coords", talk_y, 112);
        CheckEq("absolute talk y unchanged by strip", header + strip + talk_y, abs_ref);
        // 舊算法（宿主壓縮縮放）會下移，修復後不得等於舊值。
        const int buggy_abs = header + strip + AssistantIdleScaleY(kTalkRefY, host, kRefH);
        Check("fixed absolute y differs from buggy shifted y", header + strip + talk_y != buggy_abs);
        Check("buggy y was below reference (shifted down)", buggy_abs > abs_ref);
    }

    // talk 中心與指示線絕對位置同樣不隨人員列移動（線長不被壓縮）。
    {
        const int header = 56, strip = 40, ver = 960;
        const int host = ver - header - strip;
        const int ref_host = ver - header;
        const int talk_h = 120;  // 直式四字約高，僅驗證相對不變性
        const int center_ref = header + AssistantIdleScaleY(kTalkRefY, ref_host, kRefH) + talk_h / 2;
        const int center_new = header + strip + AssistantIdleTalkY(host, strip, kRefH, kTalkRefY) + talk_h / 2;
        CheckEq("talk center absolute unchanged", center_new, center_ref);
        const int long_top_ref = center_ref - AssistantIdleScaleY(32, ref_host, kRefH);
        const int long_top_new = center_new - AssistantIdleRuleScaleY(32, host, strip, kRefH);
        CheckEq("long rule top absolute unchanged", long_top_new, long_top_ref);
        CheckEq("long rule length uncompressed", AssistantIdleRuleScaleY(64, host, strip, kRefH),
                AssistantIdleScaleY(64, ref_host, kRefH));
        CheckEq("short rule length uncompressed", AssistantIdleRuleScaleY(36, host, strip, kRefH),
                AssistantIdleScaleY(36, ref_host, kRefH));
    }

    // 不同 strip 高度下絕對 Y 恆定。
    {
        const int header = 56, ver = 960;
        const int abs_ref = header + AssistantIdleScaleY(kTalkRefY, ver - header, kRefH);
        bool all_same = true;
        for (int strip : {0, 20, 40, 64}) {
            const int host = ver - header - strip;
            all_same = all_same && (header + strip + AssistantIdleTalkY(host, strip, kRefH, kTalkRefY) == abs_ref);
        }
        Check("absolute y invariant across strip heights", all_same);
    }

    // 極端 strip：夾取不為負。
    CheckEq("oversized strip clamps to 0", AssistantIdleTalkY(200, 400, kRefH, kTalkRefY), 0);

    // 版面健全性：talk 上移後仍在宿主內，且 prompt 取 max 後不與 talk 重疊。
    {
        const int header = 56, strip = 40, ver = 960;
        const int host = ver - header - strip;
        const int talk_y = AssistantIdleTalkY(host, strip, kRefH, kTalkRefY);
        const int talk_h = 120;
        Check("talk fully inside host", talk_y >= 0 && talk_y + talk_h <= host);
        const int greeting_bottom = AssistantIdleScaleY(65, host, kRefH) + 90;  // 標題+問候約高
        const int prompt_top = (greeting_bottom > talk_y + talk_h ? greeting_bottom : talk_y + talk_h) + 12;
        Check("prompt starts below talk bottom", prompt_top >= talk_y + talk_h);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
