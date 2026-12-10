#pragma once

/**
 * @brief 閱讀問 AI（P1）：閱讀選單入口、問題輸入、答案覆蓋頁。
 *
 * 流程：閱讀選單〔問 AI〕→ 選範圍（問這頁／問這段）→ 快捷問法、
 * 注音鍵盤自訂問題或語音問 → 文字問答走 HTTP（/mcp/text/explain），
 * 答案以覆蓋頁顯示，可上下翻頁，關閉回到原頁（頁面位置不變）；
 * 語音問先把上下文 POST 到 /mcp/reading-context，再沿用閱讀頁長按
 * AI 鍵的現成路徑開語音會話。v1 不存檔、不寫入對話記憶。
 * 由選單按鈕經 BookLvAsync 遞延呼叫，避免在選單事件中拆卡片。
 */
void BookReadingAiOpen();
