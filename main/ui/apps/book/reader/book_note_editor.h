#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include "business/reader/book_bookmarks.h"

/**
 * @brief P3 备註編輯器（2.0.89.33）：注音鍵盤 v3 輸入備註，看／改／刪已存畫線備註。
 *
 * 儲存沿用 .bmk v2：備註即畫線＋note（type=kNote），不另起格式；
 * person_id 只記錄、不過濾（不分人，所有人可見）；預設不寫入對話記憶。
 * 備註清空後存回畫線（type 回 kHighlight）；AI 答案存成備註時
 * source=kAi（S5：附加到手寫備註保留 kManual，下次存答案仍跳確認），
 * 同範圍已有畫線／備註就 Update，否則 Add。
 * 寫盤走 BookBookmarkSubmit／BookBookmarkUpdateSubmit 背景任務，
 * 完成後在 UI 執行緒接回（沿用 P2 選取儲存的模式）。
 */

/** @brief 儲存／刪除完成回呼（ok 為寫盤是否成功） */
using BookNoteSavedCallback = std::function<void(bool ok)>;

/**
 * @brief S7：AI 答案存成備註完成回呼。
 * note_truncated＝備註超過 768 bytes 只存前段（呼叫端 Toast 明示且
 * 不禁用「存成備註」鈕）；excerpt_truncated＝新建時摘錄只存前段。
 */
using BookAiNoteSavedCallback = std::function<void(bool ok, bool note_truncated, bool excerpt_truncated)>;

/** @brief 備註編輯器面板是否開著（面板指標非空且 LVGL 物件仍有效） */
bool BookNoteEditorIsOpen();

/**
 * @brief 關閉備註編輯器面板（89.35：對外匯出 ClosePanel）。
 *
 * 只關面板 UI、清編輯中狀態；寫盤進行中（s_saving／s_save）不動，寫盤完成
 * 後的 ApplyNoteSave 仍會接回（面板已關、session 已離開時皆有防護）。
 * 面板未開時為 no-op。由 ReleaseReaderSessionForLeave() 在離開閱讀器時呼叫。
 */
void BookNoteEditorClose();

/**
 * @brief R3＋S6：返回鍵離開編輯器——任一登記確認框（刪除／未存／
 * 附加取代）開著時先取消該框（不刪除、不存、繼續編輯），下層不動；
 * 無框時有未存修改先跳確認（儲存並離開／不儲存離開／繼續編輯），
 * 不靜默丟棄。回傳 true 表示已消費此鍵。
 */
bool BookNoteEditorHandleBackKey();

/**
 * @brief S6：取消附加／取代確認框（若開著），回呼 on_saved(false)。
 *
 * 問 AI 面板／語音覆蓋頁程式關閉（離開閱讀器等）時呼叫，不留孤兒框；
 * 框未開時為 no-op。
 */
void BookNoteEditorCancelAiConfirmDialog();

/** @brief 從選取範圍新增一則手寫備註（編輯器覆蓋頁，儲存後呼叫 on_saved） */
void BookNoteEditorOpenForRange(const BookSourceRange& range, const std::string& excerpt,
                                BookNoteSavedCallback on_saved = {});

/** @brief 看／改／刪已存的一則畫線或備註（由書籤清單或點正文畫線進入） */
void BookNoteEditorOpenForEntry(uint32_t id);

/** @brief 問 AI 答案存成備註（無編輯器，直接寫盤；同範圍已有則 Update，否則 Add） */
void BookNoteEditorSaveAiAnswer(const BookSourceRange& range, const std::string& excerpt,
                                const std::string& answer, BookAiNoteSavedCallback on_saved = {});
