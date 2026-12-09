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
    constexpr int kTalkRefY = kAssistantIdleTalkRefY;  // 126（89.28 校準）
    constexpr int kVer = 1216;                         // 裝置螢幕高 LV_VER_RES
    constexpr int kTalkH = 169;                        // 直式四字標籤約高（照片換算）

    // 89.28 校準：特寫照片同框量測文字墨跡中心比按鍵中心低 14px，
    // 標籤上移 14px：絕對 Y 205（ref 135）→ 191（ref 126）。
    CheckEq("talk ref constant is 126", kTalkRefY, 126);
    CheckEq("absolute talk y is 191 at 1216", AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY), 191);
    CheckEq("calibration shift is 14px above original 205",
            AssistantIdleTalkAbsY(kVer, kRefH, 135) - AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY),
            14);

    // 文字中心對準按鍵中心：校準前（ref 135）墨跡中心 = 205 + 169/2 = 289，
    // 照片量測墨跡比按鍵低 14px → 按鍵中心 275；校準後中心 = 191 + 84 = 275。
    // （全景照片 24.4%≈297 受傾斜透視影響，同框相對量測為準。）
    {
        const int ink_center_before = AssistantIdleTalkAbsY(kVer, kRefH, 135) + kTalkH / 2;
        const int button_center = ink_center_before - 14;
        const int center = AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) + kTalkH / 2;
        CheckEq("button center from photo relative measurement", button_center, 275);
        CheckEq("text center equals button center", center, button_center);
        const int pct_x10 = center * 1000 / kVer;  // 226 → 22.6%
        Check("center ratio approx 22.6% (close-up measurement)", pct_x10 >= 222 && pct_x10 <= 230);
    }

    // 多 header/strip 組合：絕對 Y 與絕對中心恆定（宿主座標 = 191 − host_top）。
    {
        bool all_same = true;
        for (int header : {56, 64, 73}) {
            for (int strip : {0, 40, 61, 100}) {
                const int host_top = header + strip;
                const int host = kVer - host_top;
                const int talk_y =
                    AssistantIdleTalkY(kVer, host_top, host, kTalkH, kRefH, kTalkRefY);
                const int center = AssistantIdleTalkCenterY(talk_y, kTalkH);
                all_same = all_same && (host_top + talk_y == 191) && (host_top + center == 275);
            }
        }
        Check("absolute y and center invariant across header/strip combos", all_same);
    }

    // 現行情境（header 64、strip 61）：宿主座標 66，中心 150。
    {
        const int talk_y = AssistantIdleTalkY(kVer, 125, kVer - 125, kTalkH, kRefH, kTalkRefY);
        CheckEq("talk y in host coords (header 64, strip 61)", talk_y, 66);
        CheckEq("talk center in host coords", AssistantIdleTalkCenterY(talk_y, kTalkH), 150);
    }

    // 指示線中心 == 文字中心：長線半長 32、短線 18（800 參考），
    // 線頂 + 線長/2 須等於文字中心（整數縮放容許 1px）。
    {
        const int center = AssistantIdleTalkCenterY(66, kTalkH);
        const int long_top = AssistantIdleRuleTopY(center, 32, kVer, kRefH);
        const int long_len = AssistantIdleRuleScaleY(64, kVer, kRefH);
        const int short_top = AssistantIdleRuleTopY(center, 18, kVer, kRefH);
        const int short_len = AssistantIdleRuleScaleY(36, kVer, kRefH);
        CheckEq("long rule length equals original scale", long_len, 64 * kVer / kRefH);
        CheckEq("short rule length equals original scale", short_len, 36 * kVer / kRefH);
        Check("long rule center equals text center",
              long_top + long_len / 2 >= center - 1 && long_top + long_len / 2 <= center + 1);
        Check("short rule center equals text center",
              short_top + short_len / 2 >= center - 1 && short_top + short_len / 2 <= center + 1);
        Check("rules bracket the text center",
              long_top < center && long_top + long_len > center && short_top < center &&
                  short_top + short_len > center);
    }

    // 89.21 迴歸對照：舊碼 set_y 後讀 lv_obj_get_y 得到移動前舊值（0），
    // 線中心 = 0 + h/2，比正確中心高一個 talk_y（ref 135 情境 80px；
    // 實機量測線比文字高約 89px，差異為 header/strip 情境不同）。
    // 新算法以算術中心計算，差值須等於 talk_y 且大於 50。
    {
        const int talk_y_8921 = AssistantIdleTalkY(kVer, 125, kVer - 125, kTalkH, kRefH, 135);
        const int stale_center = 0 + kTalkH / 2;  // 舊碼：get_y 讀到 set_y 前 coords
        const int fixed_center = AssistantIdleTalkCenterY(talk_y_8921, kTalkH);
        CheckEq("89.21 talk y (header 64, strip 61)", talk_y_8921, 80);
        CheckEq("stale-center error equals talk y", fixed_center - stale_center, talk_y_8921);
        Check("stale-center error is large (>50px)", fixed_center - stale_center > 50);
        Check("fixed center differs from stale center", fixed_center != stale_center);
    }

    // Stale-coords 情境（89.21 根因防再發）：LVGL9 set_y 只寫 style，
    // coords 下一次 layout 才刷新。生產碼中心只依 (talk_y, talk_h) 算術，
    // 不讀 coords；模擬 get_y 回傳各種舊值，中心必須恆等於正確值。
    {
        const int talk_y = AssistantIdleTalkY(kVer, 125, kVer - 125, kTalkH, kRefH, kTalkRefY);
        const int correct = AssistantIdleTalkCenterY(talk_y, kTalkH);
        bool immune = true;
        for (int stale_y : {0, 1, 40, 80, 205, 400}) {
            const int center = AssistantIdleTalkCenterY(talk_y, kTalkH);  // 不使用 stale_y
            immune = immune && (center == correct) && (center == talk_y + kTalkH / 2);
            if (stale_y != talk_y) {
                immune = immune && (center != stale_y + kTalkH / 2);
            }
        }
        Check("center immune to stale coords (arithmetic only)", immune);
    }

    // 渲染幾何斷言：文字墨跡中心與兩線中心相等、且對準按鍵目標絕對值。
    // 墨跡幾何（2026-12-09 特寫照片換算）：墨跡高約 160px、標籤盒高 169
    // （行高 (169−3×3)/4 = 40、字墨高約 34、墨跡上偏移 (40−34)/2 = 3），
    // 墨跡中心 = 盒頂 + 3 + 160/2 = 盒頂 + 83，盒中心 = 盒頂 + 84。
    {
        constexpr int kInkH = 160;
        constexpr int kInkTopOffset = 3;
        const int talk_y = AssistantIdleTalkY(kVer, 125, kVer - 125, kTalkH, kRefH, kTalkRefY);
        const int box_center = AssistantIdleTalkCenterY(talk_y, kTalkH);
        const int ink_center = talk_y + kInkTopOffset + kInkH / 2;
        Check("ink center within 2px of box center",
              ink_center >= box_center - 2 && ink_center <= box_center + 2);
        const int ink_abs = 125 + ink_center;
        Check("ink absolute center within 2px of button target 275",
              ink_abs >= 273 && ink_abs <= 277);
        const int long_center =
            AssistantIdleRuleTopY(box_center, 32, kVer, kRefH) + AssistantIdleRuleScaleY(64, kVer, kRefH) / 2;
        const int short_center =
            AssistantIdleRuleTopY(box_center, 18, kVer, kRefH) + AssistantIdleRuleScaleY(36, kVer, kRefH) / 2;
        Check("ink center equals long rule center (<=2px)",
              ink_center >= long_center - 2 && ink_center <= long_center + 2);
        Check("ink center equals short rule center (<=2px)",
              ink_center >= short_center - 2 && ink_center <= short_center + 2);
        // 89.21 錯誤狀態對照：線中心（stale）與墨跡中心差約 talk_y 量級，
        // 遠超容許誤差，迴歸測試必須能抓到。
        const int stale_line_center = 0 + kTalkH / 2;
        Check("89.21 stale line center far from ink center (>50px)",
              ink_center - stale_line_center > 50);
    }

    // 與 89.18 錯誤基準的對照：舊算法絕對 Y = header + ref×(VER−header)/800，
    // 比校準後低（header 64 時 245 vs 191）；新算法不得等於舊值。
    {
        const int header = 64;
        const int buggy_abs = header + AssistantIdleScaleY(kTalkRefY, kVer - header, kRefH);
        CheckEq("89.18-style buggy absolute y (header 64)", buggy_abs, 245);
        Check("fixed absolute y differs from buggy", AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) != buggy_abs);
        Check("fixed is above buggy by >= 50px", buggy_abs - AssistantIdleTalkAbsY(kVer, kRefH, kTalkRefY) >= 50);
    }

    // 夾取：標籤完整落在宿主內（標籤高於宿主時回 0）。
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
