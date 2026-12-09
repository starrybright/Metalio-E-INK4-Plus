#pragma once

// 對話頁「長按對話」提示的絕對位置錨點（純函式，供主機測試）。
//
// 右側直式提示與指示線必須對齊機身側邊硬體按鍵的固定物理位置。
// 原始版面（commit 2742932 v2.0.86）：idle_hint 宿主為全螢幕
// （LV_HOR_RES × LV_VER_RES、位置 (0,0)），talk 絕對 Y =
// 135 × LV_VER_RES / 800 ≈ 205（LV_VER_RES=1216）。
//
// 89.18 錨點誤以 host_height + person_strip_h（= LV_VER_RES − header_h）
// 為縮放基準，少算 header_h 一段，絕對位置比原始低約 61px；89.21 改回
// 全螢幕基準（絕對 Y 205）。
//
// 89.28 校準（Abel 2026-12-09 18:10–18:11 實機照片，89.26 裝置）：
// 特寫照片同框相對量測——文字墨跡中心比最上方按鍵中心低約 14 個裝置
// 像素（裁切圖墨跡中心 585.5 vs 按鍵中心 566.5，差 19 單位；裁切高
// 1320px 對應原圖 660px，原圖螢幕寬約 610px 對應 684 裝置 px，
// 19/1000×660×684/610 ≈ 14px）。全景照片量測按鍵中心約螢幕 24.4%
// （≈297px）受裝置傾斜透視影響誤差較大（同張照片墨跡比例與已知絕對
// 位置回推差約 3%），故採同框相對偏移定值：標籤整體上移 14px，
// 絕對 Y 205 → 191，參考值 135 → 126（126 × 1216 / 800 = 191）。
//
// 指示線中心必須等於標籤最終 layout 的中心（talk_y + talk_height / 2）。
// 注意 LVGL9 的 lv_obj_set_y 只寫 style（lv_obj_set_style_y），coords 要等
// 下一次 layout（layout_update_core → lv_obj_refr_pos）才刷新；set_y 後
// 立刻 lv_obj_get_y 會讀到移動前的舊 coords。89.21 即因此把指示線中心
// 算在舊位置（y=0），線比文字高約一個 TalkY（實測約 89px）。中心一律
// 以算術（已設定的 talk_y 與量測到的 talk_height）計算，不讀 coords。

// talk 標籤頂部在 800 參考高中的參考值（2742932 原始 135，89.28 依
// 2026-12-09 特寫照片量測上移 14px 校準為 126）。
constexpr int kAssistantIdleTalkRefY = 126;

constexpr int AssistantIdleScaleY(int value, int full_height, int reference_height) {
    return value * full_height / reference_height;
}

// talk 絕對 Y（螢幕座標）：以原始全螢幕宿主為基準縮放。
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

// 標籤（文字）中心（宿主座標）：以已設定的 talk_y 與最終 layout 量測的
// talk_height 算術計算。指示線以此為中心，保證線字對齊；不得改用
// lv_obj_get_y（set_y 後 coords 尚未刷新，會讀到舊值）。
constexpr int AssistantIdleTalkCenterY(int talk_y, int talk_height) {
    return talk_y + talk_height / 2;
}

// 指示線偏移/長度以全螢幕高縮放（原始版面基準），不隨宿主壓縮改變。
constexpr int AssistantIdleRuleScaleY(int value, int full_height, int reference_height) {
    return AssistantIdleScaleY(value, full_height, reference_height);
}

// 指示線頂端（宿主座標）：中心 − 半長參考值縮放。長線半長 32、短線 18
// （800 參考），線長分別為半長兩倍，線中心即文字中心。
constexpr int AssistantIdleRuleTopY(int center_y, int half_ref, int full_height,
                                    int reference_height) {
    return center_y - AssistantIdleRuleScaleY(half_ref, full_height, reference_height);
}
