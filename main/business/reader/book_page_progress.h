#pragma once

#include <algorithm>

/**
 * @file book_page_progress.h
 * @brief S13：答案頁／語音覆蓋頁翻頁進度計算（純函式，主機可測）。
 *
 * 以重疊一行的翻頁步長（step）換算約略頁數。舊算法 current =
 * 1 + scroll_top / step，可捲距離非步長整數倍時捲到底仍顯示
 * 「約 2/3 頁」而下一頁已變灰；改為捲到底（scroll_bottom == 0
 * 且曾捲動）直接 current = total。單頁（total == 1）show=false，
 * 呼叫端不顯示進度文字（保留固定寬空位避免按鈕列寬度跳動）。
 */
struct BookPageProgress {
    int current = 1;
    int total = 1;
    bool show = false;
};

/**
 * @brief 答案翻頁鈕狀態（純函式，主機可測）。
 *
 * show=false 代表答案只有一頁，呼叫端隱藏整個翻頁列（動作列仍
 * 釘底、捲動區擴高）；多頁時再依 can_prev／can_next 決定邊界變灰。
 */
struct BookAnswerNavState {
    bool show = false;
    bool can_prev = false;
    bool can_next = false;
};

/**
 * @brief 由捲動邊界換算翻頁鈕顯示與可用狀態。
 * @param scroll_top 已捲過的距離（px，負值視為 0）
 * @param scroll_bottom 底端剩餘可捲距離（px，負值視為 0）
 */
inline BookAnswerNavState BookComputeAnswerNavState(int scroll_top, int scroll_bottom) {
    BookAnswerNavState state;
    state.can_prev = std::max(0, scroll_top) > 0;
    state.can_next = std::max(0, scroll_bottom) > 0;
    state.show = state.can_prev || state.can_next;
    return state;
}

/**
 * @brief 由捲動位置換算進度。
 * @param scroll_top 已捲過的距離（px，負值視為 0）
 * @param scroll_bottom 底端剩餘可捲距離（px，負值視為 0）
 * @param step 一次翻頁的步長（px，<=0 視為單頁）
 */
/**
 * @brief 底欄頁碼（純函式，主機可測）。
 *
 * 整頁圖模式（CBZ／整頁圖 EPUB）一章一頁，章內頁碼恆為 1/1，
 * 改顯示全書頁序（章序號+1 / 章總數）；一般文字書維持章內頁碼。
 */
struct BookFooterPages {
    int current = 1;
    int total = 1;
};

inline BookFooterPages BookComputeFooterPages(bool page_images_mode, int chapter_index, int chapter_count,
                                              int current_page, int page_count) {
    BookFooterPages pages;
    if (page_images_mode && chapter_count > 0) {
        pages.total = chapter_count;
        pages.current = std::min(std::max(0, chapter_index) + 1, pages.total);
    } else {
        pages.total = std::max(1, page_count);
        pages.current = std::min(std::max(0, current_page) + 1, pages.total);
    }
    return pages;
}

/**
 * @brief 待機封面 C 版面的頁碼與進度（純函式，主機可測）。
 *
 * 與閱讀底欄（book_toc_footer）同口徑：CBZ 以全書頁序計頁、進度由
 * 章序推導（末頁 100%）；結構掃描未完成（非 TXT）進度未知（-1）；
 * 無目錄 TXT 或頁數估算中頁碼未知。percent_x10 為千分比。
 */
struct BookStandbyProgress {
    int page_current = 1;
    int page_total = 1;
    int percent_x10 = -1;
    bool pages_known = true;
};

inline BookStandbyProgress BookComputeStandbyProgress(bool is_cbz, bool page_images_mode, int chapter_index,
                                                      int chapter_count, int current_page, int page_count,
                                                      int reading_progress_x10, bool structure_pending,
                                                      bool txt_without_toc, bool page_counts_estimated) {
    BookStandbyProgress out;
    const bool cbz_footer = is_cbz && chapter_count > 0;
    if (cbz_footer) {
        const int chapter = std::clamp(chapter_index, 0, chapter_count - 1);
        out.page_current = chapter + 1;
        out.page_total = chapter_count;
        out.percent_x10 = chapter + 1 == chapter_count ? 1000 : chapter * 1000 / chapter_count;
        return out;
    }
    out.percent_x10 = structure_pending ? -1 : std::clamp(reading_progress_x10, 0, 1000);
    if (txt_without_toc || page_counts_estimated) {
        out.pages_known = false;
        return out;
    }
    const BookFooterPages pages =
        BookComputeFooterPages(page_images_mode, chapter_index, chapter_count, current_page, page_count);
    out.page_current = pages.current;
    out.page_total = pages.total;
    return out;
}

inline BookPageProgress BookComputePageProgress(int scroll_top, int scroll_bottom, int step) {
    if (step <= 0) {
        return BookPageProgress{};
    }
    const int top = std::max(0, scroll_top);
    const int bottom = std::max(0, scroll_bottom);
    BookPageProgress progress;
    progress.total = 1 + (top + bottom + step - 1) / step;
    if (top + bottom == 0) {
        progress.total = 1;
    }
    // 捲到底（底端無剩餘且不在頂端）即末頁，不受步長整除與否影響。
    progress.current = (bottom == 0 && top > 0) ? progress.total : 1 + top / step;
    progress.current = std::min(progress.current, progress.total);
    progress.show = progress.total > 1;
    return progress;
}
