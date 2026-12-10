#pragma once

#include <string>
#include <lvgl.h>
#include "business/reader/book_bookmarks.h"

/**
 * @brief 閱讀問 AI（P1）：閱讀選單入口、問題輸入、答案覆蓋頁。
 *
 * 流程：閱讀選單〔問 AI〕→ 選範圍（問這頁／問這段）→ 快捷問法、
 * 注音鍵盤自訂問題或語音問 → 文字問答走 HTTP（/mcp/text/explain），
 * 答案以覆蓋頁顯示，可上下翻頁，關閉回到原頁（頁面位置不變）；
 * 語音問先把上下文 POST 到 /mcp/reading-context，再沿用閱讀頁長按
 * AI 鍵的現成路徑開語音會話。v1 不存檔、不寫入對話記憶。
 * 由選單按鈕經 BookLvAsync 遞延呼叫，避免在選單事件中拆卡片。
 * P2 選區問答：BookReadingAiOpenWithSelection(text, range) 以外部選取文字
 * 為固定範圍（不顯示問這頁／問這段），其餘流程相同。
 * P3：答案頁〔存成備註〕把答案寫入該選取的 note（source=ai），同範圍
 * 已有畫線／備註就 Update，否則 Add；預設不寫入對話記憶。
 */
void BookReadingAiOpen();

/** @brief P2：以選取文字為固定範圍開問答頁（範圍不顯示切換列） */
void BookReadingAiOpenWithSelection(const std::string& text, const BookSourceRange& range);
