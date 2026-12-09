#pragma once

// 對話頁「長按對話」提示的絕對位置錨點（純函式，供主機測試）。
//
// 右側直式提示與指示線必須對齊機身側邊硬體按鍵的固定物理位置。
// 原始版面（commit 2742932 v2.0.86）：idle_hint 宿主為全螢幕
// （LV_HOR_RES × LV_VER_RES、位置 (0,0)），talk 絕對 Y =
// 135 × LV_VER_RES / 800 ≈ 205（LV_VER_RES=1216），中心約螢幕 23.6%，
// 與 2026-12-09 照片量測的按鍵中心 24.4% 吻合——原始位置即對準按鍵。
//
// 89.18 錨點誤以 host_height + person_strip_h（= LV_VER_RES − header_h）
// 為縮放基準，少算 header_h 一段，絕對位置比原始低約 61px。
// 本修法以原始全螢幕宿主為基準：talk 絕對 Y = ScaleY(135, LV_VER_RES, 800)，
// 宿主座標 TalkY = 絕對 Y − host_top（header_h + person_strip_h）；
// 指示線偏移/長度同樣以 LV_VER_RES 為基準縮放。人員列使宿主下移/壓縮時，
// 絕對位置不變。

// talk 標籤頂部在 800 參考高中的原始參考值（2742932 版面）。
constexpr int kAssistantIdleTalkRefY = 135;

constexpr int AssistantIdleScaleY(int value, int full_height, int reference_height) {
    return value * full_height / reference_height;
}

// talk 絕對 Y（螢幕座標）：與原始全螢幕宿主計算相等。
constexpr int AssistantIdleTalkAbsY(int full_height, int reference_height, int talk_ref_y) {
    return AssistantIdleScaleY(talk_ref_y, full_height, reference_height);
}

// talk 標籤在目前宿主座標的 Y：絕對 Y − host_top，夾取至宿主範圍內
// （標籤完整落在宿主內；標籤高於宿主時回 0）。
constexpr int AssistantIdleTalkY(int full_height, int host_top, int host_height, int talk_height,
                                 int reference_height, int talk_ref_y) {
    int y = AssistantIdleTalkAbsY(full_height, reference_height, talk_ref_y) - host_top;
    const int max_y = host_height > talk_height ? host_height - talk_height : 0;
    if (y < 0) {
        y = 0;
    }
    if (y > max_y) {
        y = max_y;
    }
    return y;
}

// 指示線偏移/長度以全螢幕高縮放（原始版面基準），不隨宿主壓縮改變。
constexpr int AssistantIdleRuleScaleY(int value, int full_height, int reference_height) {
    return AssistantIdleScaleY(value, full_height, reference_height);
}
