#pragma once

#include <string>
#include <lvgl.h>
#include "business/reader/book_bookmarks.h"

/**
 * @brief 閱讀問 AI（P1）：閱讀選單入口、問題輸入、答案覆蓋頁。
 *
 * 流程：閱讀選單〔問 AI〕→ 直接問整頁（第 6 項 B：「問這段」已移除，
 * 問整段改靠長按選取擴到整段）→ 快捷問法、
 * 注音鍵盤自訂問題或語音問 → 文字問答走 HTTP（/mcp/text/explain），
 * 答案以覆蓋頁顯示，可上下翻頁，關閉回到原頁（頁面位置不變）；
 * 語音問先把上下文 POST 到 /mcp/reading-context，再沿用閱讀頁長按
 * AI 鍵的現成路徑開語音會話。v1 不存檔、不寫入對話記憶。
 * 由選單按鈕經 BookLvAsync 遞延呼叫，避免在選單事件中拆卡片。
 * P2 選區問答：BookReadingAiOpenWithSelection(text, range) 以外部選取文字
 * 為固定範圍，其餘流程相同。
 * P3：答案頁〔存成備註〕把答案寫入該選取的 note（source=ai），同範圍
 * 已有畫線／備註就 Update，否則 Add；預設不寫入對話記憶。
 * 頁面圖模式（CBZ／整頁圖 EPUB）：選單入口改整頁圖問答，當前頁
 * 圖片直送 /mcp/vision/explain；問題頁顯示頁面縮圖＋書名＋頁碼，
 * 快捷問法換頁面版，語音問與存備註不提供（第一版）。
 */
void BookReadingAiOpen();

/**
 * @brief S4：問 AI 面板此刻是否可開（共用可用性檢查）。
 *
 * 面板已開著 Toast「正在處理，請稍候」、AI 未設定 Toast 既有
 * 未設定文案，皆回傳 false。選取模式按〔問 AI〕先呼叫本函式，
 * 不可用時保留選取不銷毀；面板入口（整頁／選區／編輯器）開頁前
 * 亦走同一檢查，兩處判斷不分岔。
 */
bool BookReadingAiCanOpenOrToast();

/** @brief 問 AI 面板是否開著（面板指標非空且 LVGL 物件仍有效） */
bool BookReadingAiIsOpen();

/**
 * @brief 關閉問 AI 面板（89.35：對外匯出 ClosePanel）。
 *
 * 停輪詢、清 s_busy、刪面板、全部靜態指標歸空；進行中的文字／語音請求無
 * 取消 API，背景任務跑完或逾時（問答 60 秒、上下文 15 秒）後自行結束，
 * 結果丟棄，s_ask_busy／s_context_busy 由背景任務收尾清零。
 * 面板未開時為 no-op。由 ReleaseReaderSessionForLeave() 在離開閱讀器時呼叫。
 * @param restore_selection S4：關閉回閱讀頁時恢復進問 AI 前的選取
 *        （僅選取模式入口有暫存；編輯器入口、整頁問自動 no-op）。
 *        離開閱讀器路徑傳 false，暫存由呼叫端另行丟棄。
 * @param force_handoff 語音問交接中面板被鎖定保留（不拆面板、不畫
 *        閱讀頁，等對話介面直接交接）；一般關閉請求在此期間被忽略，
 *        只有導覽真正執行前的離開閱讀器清理傳 true 強制關閉。
 */
void BookReadingAiClose(bool restore_selection = true, bool force_handoff = false);

/** @brief P2：以選取文字為固定範圍開問答頁（範圍不顯示切換列） */
void BookReadingAiOpenWithSelection(const std::string& text, const BookSourceRange& range);

/**
 * @brief 選取原文區塊（問題頁／答案頁／語音橋接覆蓋頁共用）。
 *
 * 呈現比照備註編輯器摘錄標籤（Abel 2026-12-11 定案 A＋規格微調，取代
 * 89.37 第 4 項的單行「…」截斷）：多行換行、行距 UiSy(6)、高度跟著內容
 * 長，短與一般長度選取直接完整顯示。限高只是超長選取（可達 8000 bytes）
 * 的保險：max_lines 由呼叫端依該頁版面允許的最大值給定，超過才在區塊內
 * 捲動。呼叫端負責守門（has_sel_range 且文字非空才呼叫；整頁問答不
 * 顯示），本函式只在 text 非空時建立區塊＋分隔線。
 * S13 flex_fill=true（問題頁／備註編輯器）：區塊 flex 吃面板剩餘
 * 高度、下方按鈕列釘底，max_lines 不決定高度，超長區塊內捲動；
 * 呼叫端面板高度須先定死（螢幕高－鍵盤首選高）。回傳區塊物件，
 * 未建立回 nullptr。
 */
lv_obj_t* BookReadingAiAddSelectedTextBlock(lv_obj_t* panel, const std::string& text, int max_lines,
                                            bool with_prefix = true, bool flex_fill = false);

/**
 * @brief S13：翻頁進度標籤（答案頁／語音覆蓋頁共用）。
 *
 * 寬度以兩位數頁碼量測固定、文字置中；單頁不顯示文字但保留固定
 * 寬空位，同列按鈕寬度不跳動。捲到底 current=total（計算見
 * business/reader/book_page_progress.h）。
 */
lv_obj_t* BookReadingAiAddProgressLabel(lv_obj_t* row);
void BookReadingAiUpdateProgressLabel(lv_obj_t* progress, lv_obj_t* scroll);

/**
 * @brief 更新答案翻頁鈕與進度（文字答案頁／語音覆蓋頁共用）。
 *
 * 單頁時隱藏整個翻頁列（上一頁／下一頁／進度），答案捲動區
 * 擴高、底部動作列位置不跳動；多頁時顯示翻頁列，捲到邊界的
 * 一側維持 DISABLED＋半透明變灰。
 */
void BookReadingAiUpdateAnswerNavButtons(lv_obj_t* prev, lv_obj_t* next, lv_obj_t* progress, lv_obj_t* scroll);

/**
 * @brief 已存成備註狀態呈現（文字答案頁／語音覆蓋頁共用）。
 *
 * 電子紙上 DISABLED＋半透明與可按狀態太接近（Abel 實機回報），
 * 已存改為純文字呈現：去邊框、背景透明、文字半透明變灰並禁用，
 * 一看就知道不能再按；版面寬度不變，標籤先適配按鈕內容寬。
 */
void BookReadingAiSetSavedNoteButtonState(lv_obj_t* button);

/** @brief S6：翻譯語言選單卡是否開著（返回鍵層級判定用） */
bool BookReadingAiTranslateMenuOpen();

/** @brief S6：問 AI 面板是否在答案頁（返回鍵層級判定用） */
bool BookReadingAiOnAnswerPage();

/**
 * @brief 返回鍵關閉分層（與〔關閉〕鈕一致）：翻譯選單開著先關選單；
 * 答案頁先回問題頁；問題頁回 false 由呼叫端關面板離開。確認框在
 * 更上層（S6），先由 UiModal／層級判定取消，不進本函式。
 * @return true＝已消費；false＝問題頁，照常關面板。
 */
bool BookReadingAiHandleBackKey();
