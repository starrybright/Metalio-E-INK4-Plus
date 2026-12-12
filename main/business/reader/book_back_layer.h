#pragma once

#include <cstdint>

/**
 * @brief S6：閱讀器返回鍵層級判定（純函式，主機可測）。
 *
 * 返回鍵一次只退一層，優先序由上而下：確認框（刪除／附加取代／
 * 未存／清除備註等 modal 確認框，返回＝取消該框）→ 翻譯語言選單
 * → 答案頁（回問題頁）→ 問 AI 面板（關面板）→ 備註編輯器（未存
 * 確認或離開）→ 無（交回閱讀器原本的返回流程）。確認框開著時
 * 下層一律不被返回關閉，框不變孤兒、未存修改不被丟棄。
 */
enum class BookBackLayer {
    kNone,
    kConfirmDialog,
    kTranslateMenu,
    kAnswerPage,
    kAiPanel,
    kNoteEditor,
};

struct BookBackLayerState {
    bool confirm_dialog = false;   // 任一 modal 確認框開著（最上層）
    bool translate_menu = false;   // 翻譯語言選單卡開著
    bool ai_panel = false;         // 問 AI 面板開著
    bool ai_answer_page = false;   // 問 AI 面板目前在答案頁
    bool note_editor = false;      // 備註編輯器開著（可在問 AI 下方）
};

constexpr BookBackLayer BookBackTopLayer(const BookBackLayerState& state) {
    if (state.confirm_dialog) {
        return BookBackLayer::kConfirmDialog;
    }
    if (state.translate_menu) {
        return BookBackLayer::kTranslateMenu;
    }
    if (state.ai_panel && state.ai_answer_page) {
        return BookBackLayer::kAnswerPage;
    }
    if (state.ai_panel) {
        return BookBackLayer::kAiPanel;
    }
    if (state.note_editor) {
        return BookBackLayer::kNoteEditor;
    }
    return BookBackLayer::kNone;
}

/**
 * @brief S6：確認框回呼的目標是否仍是開框當下那個編輯器實例。
 *
 * 編輯器每次開啟／關閉都換 generation；框開著期間編輯器被程式
 * 關閉或重開（id 已重置／換成另一筆）時，舊框的刪除／離開回呼
 * 不得作用於新實例。captured 為 0（未登記）一律無效。
 */
constexpr bool BookDialogTargetValid(bool editor_open, uint32_t captured_generation,
                                     uint32_t current_generation) {
    return editor_open && captured_generation != 0 && captured_generation == current_generation;
}
