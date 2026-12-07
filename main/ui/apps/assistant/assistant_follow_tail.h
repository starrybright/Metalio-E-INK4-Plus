#pragma once

/**
 * @file assistant_follow_tail.h
 * @brief 對話內容尾端跟隨的純邏輯（無 LVGL/ESP 依賴，可主機測試）。
 *
 * 串流回覆增長跨頁時：使用者停在最後一頁（跟隨中）則自動前進到新尾端頁；
 * 使用者已手動翻回舊頁閱讀則不打擾，只更新頁碼指示。
 * 使用者發言（jump_to_new）維持 pin 行為，但原本跟隨中時停在內容尾端頁。
 */

#include <cstddef>

/** @brief 目前是否停在最後一頁（跟隨尾端）；尚無頁面時視為跟隨。 */
inline bool AssistantFollowingTail(int page_index, size_t page_count) {
    if (page_count == 0) {
        return true;
    }
    return page_index >= static_cast<int>(page_count) - 1;
}

/**
 * @brief 重排後決定 page_index。
 * @param following 重排前是否跟隨尾端（AssistantFollowingTail 的結果）。
 * @param jump_to_new 本次是否為使用者發言的新 chunk。
 * @param pin_page pin 項目所在的頁（-1 表示無 pin 或未入頁）。
 * @param current_page 重排前的 page_index。
 * @param page_count 重排後的總頁數。
 */
inline int AssistantFollowTailPageIndex(bool following, bool jump_to_new, int pin_page, int current_page,
                                        size_t page_count) {
    if (page_count == 0) {
        return 0;
    }
    const int last = static_cast<int>(page_count) - 1;
    if (following) {
        return last;
    }
    if (jump_to_new) {
        return pin_page >= 0 ? (pin_page <= last ? pin_page : last) : last;
    }
    if (current_page < 0) {
        return 0;
    }
    return current_page <= last ? current_page : last;
}
