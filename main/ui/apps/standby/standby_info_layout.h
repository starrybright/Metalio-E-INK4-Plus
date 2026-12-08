#pragma once

// 資訊疊加上卡副行版面算術（89.13）：純函式，供主機測試覆蓋。
// 背景：89.12 上卡副行「週X·農曆…」與分隔線/天氣重疊，根因是固定元件
// （UiSx 縮放）加字型寬度超出卡片內容寬；此處集中計算可用寬度與縮字決策。

struct StandbyInfoSublineSpace {
    int content_w = 0;       // 上卡內容寬（扣 padding/border 後）
    int cal_icon_w = 0;      // 日曆圖示寬
    int cal_gap = 0;         // 日曆圖示與日期欄間距
    bool weather_visible = false;
    int meta_gap = 0;        // meta_row 欄間距（日期欄與天氣區之間共兩處）
    int split_w = 0;         // 分隔線寬
    int weather_icon_w = 0;  // 天氣圖示寬
    int weather_gap = 0;     // 天氣圖示與文字欄間距
    int weather_meta_w = 0;  // 天氣文字/溫度量測寬（取大者）
    int safety = 0;          // 安全邊距
};

/** @brief 副行（日期欄）可用寬度；天氣隱藏時分隔線與天氣區不佔寬。 */
inline int StandbyInfoSublineAvailWidth(const StandbyInfoSublineSpace& s) {
    int avail = s.content_w - s.cal_icon_w - s.cal_gap - s.safety;
    if (s.weather_visible) {
        avail -= 2 * s.meta_gap + s.split_w + s.weather_icon_w + s.weather_gap + s.weather_meta_w;
    }
    return avail;
}

/** @brief Body 字級量測寬超過可用寬時，副行降為 Caption 字級。 */
inline bool StandbyInfoSublineNeedsCaption(int sub_w_body, int avail_w) {
    return sub_w_body > avail_w;
}

