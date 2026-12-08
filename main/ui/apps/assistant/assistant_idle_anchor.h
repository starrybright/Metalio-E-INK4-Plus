#pragma once

// 對話頁「長按對話」提示的絕對位置錨點（純函式，供主機測試）。
//
// 右側直式提示與指示線必須對齊機身側邊硬體按鍵的固定物理位置。
// 人員列加入後，idle_hint 宿主頂部下移 person_strip_h 且高度被壓縮，
// 若 talk 標籤仍以宿主高度縮放定位，絕對位置會下移、對不上按鍵。
// 修法：以「無人員列」時的原版面計算絕對 Y，再換算回目前宿主座標；
// 指示線的偏移與長度同樣以原宿主高度（host_height + person_strip_h）縮放。
// person_strip_h=0 時結果與原計算完全一致。

constexpr int AssistantIdleScaleY(int value, int host_height, int reference_height) {
    return value * host_height / reference_height;
}

// talk 標籤在目前宿主座標的 Y：host_top + 回傳值 == 無人員列時的絕對 Y。
constexpr int AssistantIdleTalkY(int host_height, int person_strip_h, int reference_height,
                                 int talk_reference_y) {
    const int reference_host_height = host_height + person_strip_h;
    const int y = AssistantIdleScaleY(talk_reference_y, reference_host_height, reference_height) - person_strip_h;
    return y < 0 ? 0 : y;
}

// 指示線偏移/長度以原宿主高度縮放，避免人員列壓縮線長。
constexpr int AssistantIdleRuleScaleY(int value, int host_height, int person_strip_h, int reference_height) {
    return AssistantIdleScaleY(value, host_height + person_strip_h, reference_height);
}
