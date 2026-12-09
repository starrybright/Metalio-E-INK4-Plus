#pragma once

// touch_cal_y.h — 觸控 Y 軸雙參數校準的純函式（89.26 起改為裝置上可調）。
//
// 校準公式（UI 座標系，方向轉換後套用）：
//   ui_y = round(y * SCALE / 1000) + OFFSET
// SCALE 為千分比（1000 = 不縮放），OFFSET 為 UI px 平移。
// Runtime 值由 display_orient.cc 的 TouchCal* API 持有（atomic，
// DisplayUiBind 時自 Settings("touch") 載入），本檔只放範圍與套用
// 純函式，供主機測試直接涵蓋。

constexpr int kTouchCalYScaleNeutral = 1000;
constexpr int kTouchCalYScaleMin = 900;
constexpr int kTouchCalYScaleMax = 1100;
constexpr int kTouchCalYOffsetNeutral = 0;
constexpr int kTouchCalYOffsetMin = -80;
constexpr int kTouchCalYOffsetMax = 80;

/** @brief 將縮放千分比夾限到可調範圍 */
constexpr int TouchCalClampYScale(int permille) {
    return permille < kTouchCalYScaleMin ? kTouchCalYScaleMin
           : permille > kTouchCalYScaleMax ? kTouchCalYScaleMax
                                           : permille;
}

/** @brief 將 Y 偏移夾限到可調範圍 */
constexpr int TouchCalClampYOffset(int offset) {
    return offset < kTouchCalYOffsetMin ? kTouchCalYOffsetMin
           : offset > kTouchCalYOffsetMax ? kTouchCalYOffsetMax
                                          : offset;
}

/**
 * @brief 以指定參數套用 Y 校準（參數先夾限，四捨五入與 89.22 管線一致）
 * @param y 方向轉換後的 UI Y
 * @param scale_permille 縮放千分比（1000 = 不縮放）
 * @param offset Y 平移，UI px
 */
constexpr int TouchCalApplyYParams(int y, int scale_permille, int offset) {
    const int scale = TouchCalClampYScale(scale_permille);
    const int shift = TouchCalClampYOffset(offset);
    return (y * scale + (y >= 0 ? 500 : -500)) / 1000 + shift;
}
