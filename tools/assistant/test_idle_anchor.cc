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
    constexpr int kTalkRefY = kAssistantIdleTalkRefY;  // 135
    constexpr int kVer = 1216;                         // 裝置螢幕高 LV_VER_RES
    constexpr int kTalkH = 169;                        // 直式四字標籤約高（照片換算）

    // 迴歸斷言：絕對 Y 與原始全螢幕宿主（2742932）計算相等。
    // 原始：宿主全螢幕、位置 (0,0)，talk Y = 135 × 1216 / 800 = 205。
    CheckEq("talk ref constant is 135", kTalkRefY, 135);
    CheckEq("absolute talk y equals original layout (205)",
            AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY), 135 * kVer / kRefH);
    CheckEq("absolute talk y is 205 at 1216", AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY), 205);

    // 中心比例：205 + 169/2 = 289 → 約螢幕 23.8%，與照片量測按鍵中心
    // 24.4% 差距在量測誤差內（照片透視與 bbox 判讀約 ±1%）。
    {
        const int center = AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) + kTalkH / 2;
        const int pct_x10 = center * 1000 / kVer;  // 237 → 23.7%
        Check("center ratio approx 23.6-24.4% (photo measurement tolerance)",
              pct_x10 >= 236 && pct_x10 <= 244);
    }

    // 多 header/strip 組合：絕對 Y 恆定（宿主座標 = 205 − host_top）。
    {
        bool all_same = true;
        for (int header : {56, 64, 73}) {
            for (int strip : {0, 40, 61, 100}) {
                const int host_top = header + strip;
                const int host = kVer - host_top;
                const int talk_y =
                    AssistantIdleTalkY(kVer, host_top, host, kTalkH, kRefH, kTalkRefY);
                all_same = all_same && (host_top + talk_y == 205);
            }
        }
        Check("absolute y invariant across header/strip combos", all_same);
    }

    // 現行情境（header 64、strip 61）：宿主座標 80。
    CheckEq("talk y in host coords (header 64, strip 61)",
            AssistantIdleTalkY(kVer, 125, kVer - 125, kTalkH, kRefH, kTalkRefY), 80);

    // 與 89.18 錯誤基準的對照：舊算法絕對 Y = header + 135×(VER−header)/800，
    // 比原始低（header 64 時 266 vs 205，低 61px）；新算法不得等於舊值。
    {
        const int header = 64;
        const int buggy_abs = header + AssistantIdleScaleY(kTalkRefY, kVer - header, kRefH);
        CheckEq("89.18 buggy absolute y (header 64)", buggy_abs, 258);
        Check("fixed absolute y differs from buggy", AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) != buggy_abs);
        Check("fixed is above buggy by >= 50px", buggy_abs - AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) >= 50);
    }

    // 指示線：以 LV_VER_RES 基準縮放，與原始全螢幕計算相等，中心衍生。
    {
        const int center = AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) + kTalkH / 2;
        CheckEq("long rule length equals original scale", AssistantIdleRuleScaleY(64, kVer, kRefH),
                64 * kVer / kRefH);
        CheckEq("short rule length equals original scale", AssistantIdleRuleScaleY(36, kVer, kRefH),
                36 * kVer / kRefH);
        CheckEq("long rule top from center", center - AssistantIdleRuleScaleY(32, kVer, kRefH),
                center - 32 * kVer / kRefH);
        // 舊 y_ref（host+strip 基準）線長較短，修復後不得相等。
        Check("rule length differs from 89.18 compressed scale",
              AssistantIdleRuleScaleY(64, kVer, kRefH) != AssistantIdleScaleY(64, kVer - 64, kRefH));
    }

    // 夾取：中心不超出宿主範圍（標籤完整落在宿主內）。
    CheckEq("host top below target clamps to 0",
            AssistantIdleTalkY(kVer, 400, 800, kTalkH, kRefH, kTalkRefY), 0);
    CheckEq("short host clamps to bottom",
            AssistantIdleTalkY(kVer, 100, 200, kTalkH, kRefH, kTalkRefY), 200 - kTalkH);
    CheckEq("talk taller than host returns 0",
            AssistantIdleTalkY(kVer, 100, 100, kTalkH, kRefH, kTalkRefY), 0);

    // 版面健全性：talk 在宿主內；prompt 取 max 後不與 talk 重疊；
    // heading 水平避讓（heading_width 依 talk_left）不受縱向錨點影響。
    {
        const int host_top = 125;
        const int host = kVer - host_top;
        const int talk_y = AssistantIdleTalkY(kVer, host_top, host, kTalkH, kRefH, kTalkRefY);
        Check("talk fully inside host", talk_y >= 0 && talk_y + kTalkH <= host);
        const int greeting_bottom = AssistantIdleScaleY(65, host, kRefH) + 140;  // 標題+問候約高
        const int prompt_top = (greeting_bottom > talk_y + kTalkH ? greeting_bottom : talk_y + kTalkH) + 18;
        Check("prompt starts below talk bottom", prompt_top >= talk_y + kTalkH);
        Check("talk top above greeting bottom (side-by-side heading)", talk_y < greeting_bottom);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
