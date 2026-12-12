/**
 * @file book_note_editor.cc
 * @brief P3 备註編輯器：注音鍵盤 v3 輸入、看／改／刪已存畫線備註、AI 答案存成備註
 */
#include <ctime>
#include <string>
#include <utility>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/apps/book/reader/book_note_editor.h"
#include "assets/lang_reader.h"
#include "business/conversation/person_store.h"
#include "business/reader/book_back_layer.h"
#include "business/reader/book_bookmark_jobs.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/reader/book_reader_overlay.h"
#include "ui/apps/book/reader/book_reading_ai.h"  // 備註編輯器〔問 AI〕（Abel 定案 B）
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_common.h"

static lv_obj_t* s_panel = nullptr;      // 備註覆蓋頁
static lv_obj_t* s_keyboard_layer = nullptr;  // 第 7 項：鍵盤全屏層（無 padding，鍵盤貼底）
static lv_obj_t* s_textarea = nullptr;   // 備註輸入框（注音鍵盤 v3）
static bool s_saving = false;            // 寫盤進行中，不接第二次
static bool s_existing = false;          // 編輯已存項目（可刪、可前往該頁）
static uint32_t s_entry_id = 0;          // 已存項目編號（新增為 0）
static BookBookmark s_entry;             // 編輯中的項目（新增時只有範圍／摘錄）
static BookNoteSavedCallback s_on_saved; // 儲存／刪除完成回呼

struct NoteSaveResult : ScreenUiCompletion {
    BookInfo info;
    BookBookmarkRequest request;
    bool deleted = false;
    // 完成回呼隨寫盤結果走（不再共用全域 s_on_saved）：編輯器開著時
    // AI 答案存成備註的回呼不可覆蓋編輯器自己的回呼，反之亦然。
    BookNoteSavedCallback on_saved;
    // true＝寫盤完成後不關編輯器（自動存檔後問 AI、AI 答案存成備註）；
    // 成功時改刷新編輯器內容。false＝沿用舊行為，關編輯器。
    bool keep_editor_open = false;
    // S7：截斷明示——成功 Toast 改報截斷，不宣稱完整存好。
    bool note_truncated = false;
    bool excerpt_truncated = false;
};
static NoteSaveResult* s_save = nullptr;
// S6：三種確認框統一登記（刪除／未存／附加取代）。返回鍵（UiModal
// 或 book_vk 層級判定）、點遮罩、程式取消都走登記的 on_cancel 清
// 指標，返回＝取消該框，下層編輯器／面板不被關閉、不變孤兒。
static lv_obj_t* s_delete_dialog = nullptr;  // S6：刪除確認框
static lv_obj_t* s_leave_dialog = nullptr;   // R3：未存修改確認框
static lv_obj_t* s_ai_confirm_dialog = nullptr;  // R3：AI 答案覆寫確認框
// S6：編輯器實例世代，開啟／關閉各換一代；確認框回呼以開框當下
// 世代驗證，編輯器已關閉／重開（id 已重置）時舊框回呼不作用。
static uint32_t s_editor_generation = 0;

// S7：截斷改用共用純函式 TruncateUtf8Bytes（book_bookmarks.h，可回報截斷）。

static void DeleteKeyboardLayer();  // 第 7 項：刪鍵盤全屏層（定義在 AttachPanelDeleteGuard 後）

/**
 * @brief S6：取消一張已登記的確認框（若正開著）。
 *
 * 登記指標有效時它就是共用確認框單例，走 ScreenDismissChoiceDialog
 * 取消語意（on_cancel 清指標；附加／取代框另回呼 on_saved(false)，
 * 呼叫端不懸等）。指標已失效（父畫面刪樹）只清指標，不誤關別人的框。
 */
static void CancelRegisteredDialog(lv_obj_t*& dialog) {
    if (dialog == nullptr) {
        return;
    }
    if (lv_obj_is_valid(dialog)) {
        ScreenDismissChoiceDialog();  // on_cancel 會清掉登記指標
    }
    dialog = nullptr;
}

void BookNoteEditorCancelAiConfirmDialog() {
    CancelRegisteredDialog(s_ai_confirm_dialog);
}

static void ClosePanel() {
    // S6：面板關閉前先取消還開著的確認框，不留孤兒框在畫面上；
    // 世代換新，任何殘留回呼都驗不過 BookDialogTargetValid。
    CancelRegisteredDialog(s_delete_dialog);
    CancelRegisteredDialog(s_leave_dialog);
    CancelRegisteredDialog(s_ai_confirm_dialog);
    ++s_editor_generation;
    // 第 7 項：先刪鍵盤層（鍵盤 DELETE 回呼會拆 textarea 事件，此時
    // textarea 還活著），再刪面板；順序反了會對已刪的 textarea 操作。
    DeleteKeyboardLayer();
    if (s_panel != nullptr && lv_obj_is_valid(s_panel)) {
        lv_obj_delete(s_panel);
    }
    s_panel = s_keyboard_layer = s_textarea = nullptr;
    s_existing = false;
    s_entry_id = 0;
    s_entry = BookBookmark{};
    s_on_saved = {};
}

bool BookNoteEditorIsOpen() {
    return s_panel != nullptr && lv_obj_is_valid(s_panel);
}

void BookNoteEditorClose() {
    if (s_panel == nullptr) {
        // S6：面板已不在但確認框可能還浮著（孤兒），一併取消。
        CancelRegisteredDialog(s_delete_dialog);
        CancelRegisteredDialog(s_leave_dialog);
        CancelRegisteredDialog(s_ai_confirm_dialog);
        return;
    }
    ClosePanel();
}

/**
 * @brief 面板掛 LV_EVENT_DELETE 自清（89.35，與選區動作列同款做法）。
 *
 * 面板本體若被外部刪樹，s_panel 在此歸空，不再懸空。ClosePanel() 經
 * lv_obj_delete 刪面板時也會走這裡，兩邊冪等。
 */
static void AttachPanelDeleteGuard() {
    lv_obj_add_event_cb(
        s_panel,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_panel) {
                s_panel = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
}

/**
 * @brief 第 7 項：鍵盤全屏層——無 padding 的透明容器，鍵盤改掛此層。
 *
 * 根因同問 AI 頁：鍵盤卡片 FLOATING + LV_ALIGN_BOTTOM_MID，對齊以父容器
 * content 區（扣 padding 後）計算；備註面板 pad_all = UiSx(16) 使鍵盤
 * 左右各縮 23px、底部留空 23px。比照書架遮罩：remove_style_all、
 * 100%×100%、不設 padding、不接點擊；掛在 screen 下、面板之後建。
 * 刪層路徑與面板同款：DELETE 自清 + ClosePanel 先刪層再刪面板 +
 * ClearStalePanel 清孤層，三邊冪等。
 */
static void AttachKeyboardLayerDeleteGuard() {
    lv_obj_add_event_cb(
        s_keyboard_layer,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_keyboard_layer) {
                s_keyboard_layer = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
}

static void DeleteKeyboardLayer() {
    if (s_keyboard_layer != nullptr && lv_obj_is_valid(s_keyboard_layer)) {
        lv_obj_delete(s_keyboard_layer);
    }
    s_keyboard_layer = nullptr;
}

static lv_obj_t* CreateKeyboardLayer(lv_obj_t* screen) {
    if (screen == nullptr || !lv_obj_is_valid(screen)) {
        return nullptr;
    }
    auto* layer = lv_obj_create(screen);
    if (layer == nullptr) {
        return nullptr;
    }
    s_keyboard_layer = layer;
    AttachKeyboardLayerDeleteGuard();
    lv_obj_remove_style_all(layer);
    lv_obj_set_size(layer, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(layer, 0, 0);
    lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_SCROLLABLE);
    return layer;
}

/**
 * @brief 縱深防禦：面板指標殘留但 LVGL 物件已失效時，先清掉殘留指標。
 *
 * 正常路徑 DELETE 回呼已歸空，此處只防萬一；s_textarea 為面板子樹，隨同失效。
 */
static void ClearStalePanel() {
    if (s_panel != nullptr && !lv_obj_is_valid(s_panel)) {
        ESP_LOGW(TAG, "note-editor open: stale panel, clearing");
        // S6：面板被外部刪樹時確認框掛在畫面下不會跟著刪，取消之。
        CancelRegisteredDialog(s_delete_dialog);
        CancelRegisteredDialog(s_leave_dialog);
        CancelRegisteredDialog(s_ai_confirm_dialog);
        ++s_editor_generation;
        // 第 7 項：面板被外部刪樹時，鍵盤層是 screen 下的兄弟節點、不會
        // 跟著刪，須一併清掉，否則鍵盤孤兒殘留。
        DeleteKeyboardLayer();
        s_panel = s_textarea = nullptr;
        s_existing = false;
        s_entry_id = 0;
        s_entry = BookBookmark{};
        s_on_saved = {};
    } else if (s_panel == nullptr && s_keyboard_layer != nullptr) {
        // 第 7 項：面板已不在、鍵盤層孤兒，一併清掉。
        DeleteKeyboardLayer();
    } else if (s_keyboard_layer != nullptr && !lv_obj_is_valid(s_keyboard_layer)) {
        s_keyboard_layer = nullptr;
    }
}

/** @brief 寫盤成功後把編輯器內容刷新為儲存層的最新一筆（同範圍比對） */
static void RefreshEditorFromStore() {
    auto& state = Book_State();
    auto* session = state.reader.session.get();
    if (!BookNoteEditorIsOpen() || session == nullptr || !session->IsOpen()) {
        return;
    }
    for (const auto& entry : session->BookmarkStore().Entries()) {
        if (entry.start.chapter == s_entry.start.chapter && entry.start.block == s_entry.start.block &&
            entry.start.offset == s_entry.start.offset && entry.end.chapter == s_entry.end.chapter &&
            entry.end.block == s_entry.end.block && entry.end.offset == s_entry.end.offset) {
            s_entry = entry;
            s_existing = true;
            s_entry_id = entry.id;
            if (s_textarea != nullptr && lv_obj_is_valid(s_textarea)) {
                lv_textarea_set_text(s_textarea, s_entry.note.c_str());
            }
            return;
        }
    }
}

static void ApplyNoteSave(ScreenUiCompletion* completion) {
    auto* result = static_cast<NoteSaveResult*>(completion);
    auto& state = Book_State();
    auto* session = state.reader.session.get();
    std::unique_ptr<NoteSaveResult> owner(result);
    s_save = nullptr;
    s_saving = false;
    const bool ok = result->request && result->request->ok;
    const bool was_deleted = result->deleted;
    const bool keep_editor_open = result->keep_editor_open;
    const bool note_truncated = result->note_truncated;
    const bool excerpt_truncated = result->excerpt_truncated;
    BookNoteSavedCallback on_saved = std::move(result->on_saved);
    const bool had_panel = s_panel != nullptr;
    // R3a：儲存／刪除失敗不關編輯器，保留打好的文字可重試（舊行為不論
    // 成敗都關頁，文字直接遺失）。成功才關；keep_editor_open 路徑不變。
    if (had_panel && !keep_editor_open && ok) {
        ClosePanel();
    }
    if (session != nullptr && session->IsOpen() && session->Info().path == result->info.path &&
        session->Info().file_size == result->info.file_size && session->Info().mtime == result->info.mtime) {
        if (ok) {
            session->AdoptBookmarks(std::move(result->request->store));
        }
    }
    if (ok && keep_editor_open) {
        // 編輯器還開著（自動存檔後問 AI／AI 答案存成備註）：顯示最新備註
        // 文字，摘錄不變；問 AI 關閉回到編輯器時看到的就是存好的內容。
        RefreshEditorFromStore();
    }
    if (ok && note_truncated) {
        ScreenShowToast(LangString_BOOK_SEL_NOTE_TRUNCATED_SAVED);  // S7：截斷明示
    } else if (ok && excerpt_truncated) {
        ScreenShowToast(LangString_BOOK_SEL_EXCERPT_TRUNCATED_SAVED);  // S7(c)
    } else if (ok) {
        ScreenShowToast(was_deleted ? LangString_BOOK_SEL_NOTE_DELETED : LangString_BOOK_SEL_NOTE_SAVED);
    } else {
        ScreenShowToast(result->request && !result->request->error.empty() ? result->request->error.c_str()
                                                                           : LangString_BOOK_SEL_SAVE_FAILED);
    }
    if (on_saved) {
        on_saved(ok);
    }
    if (session != nullptr && session->IsOpen()) {
        RequestRenderReaderPage();  // 畫線底線／備註狀態隨重光柵更新
    }
}

/** @brief 提交一則新增（Add）或更新（Update）；失敗時直接回報，不開寫盤旗標 */
static bool SubmitSave(BookBookmark entry, bool update, bool deleted, const BookInfo& info,
                       BookNoteSavedCallback on_saved, bool keep_editor_open, bool note_truncated = false,
                       bool excerpt_truncated = false, uint32_t delete_id = 0) {
    auto result = std::make_unique<NoteSaveResult>();
    result->info = info;
    result->apply = ApplyNoteSave;
    result->deleted = deleted;
    result->on_saved = std::move(on_saved);
    result->keep_editor_open = keep_editor_open;
    result->note_truncated = note_truncated;
    result->excerpt_truncated = excerpt_truncated;
    auto* context = result.get();
    if (update) {
        result->request =
            BookBookmarkUpdateSubmit(Book_State().reader.session->BookmarkStore(), std::move(entry),
                                     [context]() { ScreenCompleteWork(context, true); });
    } else {
        // S6：刪除 id 由確認框開框當下捕獲傳入，不讀可能已重置的
        // s_entry_id（舊框回呼不得刪到重開後的另一筆）。
        result->request = BookBookmarkSubmit(Book_State().reader.session->BookmarkStore(), std::move(entry),
                                             deleted ? std::vector<uint32_t>{delete_id} : std::vector<uint32_t>{},
                                             [context]() { ScreenCompleteWork(context, true); });
    }
    if (!result->request) {
        ScreenShowToast(LangString_BOOK_AI_BUSY);
        if (result->on_saved) {
            result->on_saved(false);  // 提交失敗也回呼，呼叫端不懸等
        }
        return false;
    }
    s_saving = true;
    s_save = result.release();
    return true;
}

static bool SessionReady(BookInfo& info) {
    auto& st = Book_State();
    if (st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return false;
    }
    info = st.reader.session->Info();
    return true;
}

/** @brief 以本筆摘錄原文開問 AI 面板（編輯器留在下方，關閉後回到編輯器） */
static void OpenAskAiFromEditor() {
    if (s_entry.excerpt.empty() || !SourceBefore(s_entry.start, s_entry.end)) {
        ScreenShowToast(LangString_BOOK_AI_NO_TEXT);
        return;
    }
    BookReadingAiOpenWithSelection(s_entry.excerpt, BookSourceRange{s_entry.start, s_entry.end});
}

enum class AfterSave { kClose, kAsk, kLeaveClose, kLeaveGoTo };
static void DoLeave(bool go_to);
static void SaveCurrentNote(AfterSave after = AfterSave::kClose) {
    const bool then_ask = after == AfterSave::kAsk;
    if (s_saving || s_textarea == nullptr || !lv_obj_is_valid(s_textarea)) {
        return;
    }
    BookInfo info;
    if (!SessionReady(info)) {
        return;
    }
    const char* raw = lv_textarea_get_text(s_textarea);
    // S7(b)：輸入框已以 bytes 上限即時截斷（見 EnforceNoteByteLimit），
    // 這裡是縱深防禦；真的截到時旗標帶去 ApplyNoteSave 明示。
    bool note_truncated = false;
    const std::string note =
        TruncateUtf8Bytes(raw != nullptr ? raw : "", BookBookmarkStore::kMaxNoteBytes, &note_truncated);
    if (then_ask && ((s_existing && note == s_entry.note) || (!s_existing && note.empty()))) {
        // 備註未改（或新備註還沒打字）：沒有未存內容，直接去問；
        // 答案存成備註時同範圍 Update／Add，與選取後問 AI 一致。
        OpenAskAiFromEditor();
        return;
    }
    BookBookmark entry = s_entry;
    if (!s_existing && note.empty()) {
        ScreenShowToast(LangString_BOOK_SEL_NOTE_EMPTY);
        return;
    }
    // 備註清空＝改回純畫線（type 回 kHighlight，note／source 清掉）。
    if (note.empty()) {
        entry.type = BookBookmarkType::kHighlight;
        entry.note.clear();
        entry.note_source = BookNoteSource::kManual;
    } else {
        entry.type = BookBookmarkType::kNote;
        entry.note = note;
        // AI 答案經 SaveAiAnswer 寫入時 source 已是 kAi，編輯器改寫視為手寫。
        entry.note_source = BookNoteSource::kManual;
    }
    // 問 AI 前自動存檔／儲存並離開：不先關編輯器，存成功才續行下一步；
    // 存失敗留在編輯器並由 ApplyNoteSave 提示，不弄丟打的字（R3）。
    BookNoteSavedCallback on_saved = std::move(s_on_saved);
    s_on_saved = {};
    if (after != AfterSave::kClose) {
        BookNoteSavedCallback editor_saved = std::move(on_saved);
        on_saved = [editor_saved, after](bool ok) {
            if (editor_saved) {
                editor_saved(ok);
            }
            if (!ok || !BookNoteEditorIsOpen()) {
                return;
            }
            if (after == AfterSave::kAsk) {
                OpenAskAiFromEditor();
            } else {
                DoLeave(after == AfterSave::kLeaveGoTo);
            }
        };
    }
    SubmitSave(std::move(entry), s_existing, false, info, std::move(on_saved), after != AfterSave::kClose,
               note_truncated);
}

/** @brief 〔問 AI〕：未存的備註先自動存檔，成功後以摘錄原文開問 AI 面板 */
static void OnAskAiFromEditor(lv_event_t*) {
    SaveCurrentNote(AfterSave::kAsk);
}

static void DeleteCurrentNote() {
    if (s_saving || !s_existing || s_entry_id == 0) {
        return;
    }
    BookInfo info;
    if (!SessionReady(info)) {
        return;
    }
    if (s_delete_dialog != nullptr && lv_obj_is_valid(s_delete_dialog)) {
        return;  // 確認框已開著
    }
    // R10：刪除確認指名刪除對象（畫線與備註一併消失），不用通用文案。
    // S6：登記刪除框，返回鍵／點遮罩＝取消（不刪除、編輯器不動）；
    // 回呼捕獲開框當下的 id 與世代，編輯器已關閉／重開時不作用。
    const uint32_t entry_id = s_entry_id;
    const uint32_t generation = s_editor_generation;
    ScreenDialogAction actions[] = {
        {LangString_BOOK_SEL_NOTE_DELETE,
         [info, entry_id, generation]() {
             s_delete_dialog = nullptr;
             if (s_saving || !BookDialogTargetValid(BookNoteEditorIsOpen(), generation, s_editor_generation) ||
                 s_entry_id != entry_id) {
                 ESP_LOGW(TAG, "note-editor delete confirm stale, ignored");
                 return;
             }
             BookNoteSavedCallback on_saved = std::move(s_on_saved);
             s_on_saved = {};
             SubmitSave(BookBookmark{}, false, true, info, std::move(on_saved), false, false, false, entry_id);
         }},
        {LangString_BOOK_SEL_CANCEL, []() { s_delete_dialog = nullptr; }},
    };
    s_delete_dialog = ScreenShowChoiceDialog(lv_screen_active(), LangString_BOOK_SEL_DELETE_CONFIRM, actions, 2,
                                             nullptr, []() { s_delete_dialog = nullptr; });
    if (s_delete_dialog == nullptr && ScreenChoiceDialogIsOpen()) {
        ScreenShowToast(LangString_BOOK_AI_BUSY);  // 已有其他確認框：不刪除、不困住
    }
}

static void DoLeave(bool go_to) {
    if (!go_to) {
        ClosePanel();
        return;
    }
    if (!s_existing || s_entry_id == 0) {
        ClosePanel();
        return;
    }
    const uint32_t id = s_entry_id;
    ClosePanel();
    if (!RequestReaderNavigation(BookSession::NavigationKind::kBookmark, static_cast<int>(id))) {
        ScreenShowToast(LangString_BOOK_BOOKMARK_LOCATE_FAILED);
        return;
    }
    HideReadChrome();
    RequestRenderReaderPage();
}

/** @brief R3：輸入框內容與已存備註是否不同（新增未打字不算未存修改） */
static bool HasUnsavedChanges() {
    if (s_textarea == nullptr || !lv_obj_is_valid(s_textarea)) {
        return false;
    }
    const char* raw = lv_textarea_get_text(s_textarea);
    // S7(b)：比對原文不先截斷——尾段修改也要算未存（舊版截斷後比對，
    // 超過 768 bytes 的尾段改了也看不出來，取消可能不跳確認就丟）。
    const std::string note = raw != nullptr ? raw : "";
    return s_existing ? note != s_entry.note : !note.empty();
}

/**
 * @brief R3：離開編輯器（取消／返回／前往該頁）統一入口。
 * 有未存修改先確認：儲存並離開／不儲存離開／繼續編輯；確認框點遮罩
 * 收起＝繼續編輯，永遠有離開路徑、不困住使用者。與問 AI 自動存檔
 * 統一「哪條路會存」的預期，不再靜默丟棄。
 */
static void RequestLeave(bool go_to) {
    if (s_saving) {
        return;
    }
    if (!HasUnsavedChanges()) {
        DoLeave(go_to);
        return;
    }
    if (s_leave_dialog != nullptr && lv_obj_is_valid(s_leave_dialog)) {
        return;  // 確認框已開著
    }
    // S6：回呼捕獲開框當下世代，編輯器已關閉／重開時舊框不作用；
    // 返回鍵／點遮罩走 on_cancel＝繼續編輯（維持 R3），不丟修改。
    const uint32_t generation = s_editor_generation;
    ScreenDialogAction actions[] = {
        {LangString_BOOK_SEL_UNSAVED_SAVE_LEAVE,
         [go_to, generation]() {
             s_leave_dialog = nullptr;
             if (BookDialogTargetValid(BookNoteEditorIsOpen(), generation, s_editor_generation)) {
                 SaveCurrentNote(go_to ? AfterSave::kLeaveGoTo : AfterSave::kLeaveClose);
             }
         }},
        {LangString_BOOK_SEL_UNSAVED_DISCARD,
         [go_to, generation]() {
             s_leave_dialog = nullptr;
             if (BookDialogTargetValid(BookNoteEditorIsOpen(), generation, s_editor_generation)) {
                 DoLeave(go_to);
             }
         }},
        {LangString_BOOK_SEL_UNSAVED_KEEP, []() { s_leave_dialog = nullptr; }},
    };
    s_leave_dialog = ScreenShowChoiceDialog(lv_screen_active(), LangString_BOOK_SEL_UNSAVED_TITLE, actions, 3,
                                            nullptr, []() { s_leave_dialog = nullptr; });
    if (s_leave_dialog == nullptr) {
        // S6：確認框開不起來（已有其他彈窗）時留在編輯器，不再直接
        // 離開丟棄未存修改；關掉上層框後再按一次取消／返回即可。
        if (ScreenChoiceDialogIsOpen()) {
            ScreenShowToast(LangString_BOOK_AI_BUSY);
        }
    }
}

bool BookNoteEditorHandleBackKey() {
    // S6：任一登記確認框開著時返回先取消該框（刪除不刪、附加取代
    // 不存、未存繼續編輯），下層編輯器不動；下一次返回才離開。
    // 一般路徑 UiModal 已先攔截，此處是層級判定的防禦性第二道。
    if ((s_delete_dialog != nullptr && lv_obj_is_valid(s_delete_dialog)) ||
        (s_leave_dialog != nullptr && lv_obj_is_valid(s_leave_dialog)) ||
        (s_ai_confirm_dialog != nullptr && lv_obj_is_valid(s_ai_confirm_dialog))) {
        ScreenDismissChoiceDialog();
        return true;
    }
    if (!BookNoteEditorIsOpen()) {
        return false;
    }
    RequestLeave(false);
    return true;
}

static lv_obj_t* NoteButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_height(button, UiSy(52));
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, UiSx(8), 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_text_color(button, UiColorForeground(), 0);
    lv_obj_set_style_text_font(button, UiFont(), 0);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, nullptr);
    return button;
}

/**
 * @brief S7(b)：備註輸入上限改 bytes 計（768 bytes），打多少存多少。
 *
 * lv_textarea max_length 與注音鍵盤都以字元數計（768 字元可達 2304
 * bytes），舊版可打 768 個中文字、存檔只剩約 256 字還顯示已儲存。
 * 此處在每次 VALUE_CHANGED 後檢查 bytes：超過就截回字元邊界並 Toast
 * 明示已達上限。set_text 回寫會再觸發本回呼，但回寫後已在上限內，
 * 直接返回、不遞迴。max_length 保留 768 字元作外層界（ASCII 恰好
 * 768 bytes，注音鍵盤的滿格提示語意不變）。
 */
static void EnforceNoteByteLimit(lv_event_t* event) {
    auto* textarea = static_cast<lv_obj_t*>(lv_event_get_target(event));
    const char* raw = lv_textarea_get_text(textarea);
    if (raw == nullptr || std::string(raw).size() <= BookBookmarkStore::kMaxNoteBytes) {
        return;
    }
    lv_textarea_set_text(textarea, TruncateUtf8Bytes(raw, BookBookmarkStore::kMaxNoteBytes).c_str());
    ScreenShowToast(LangString_BOOK_SEL_NOTE_FULL);
}

static void OpenEditorPanel() {
    auto* screen = lv_screen_active();
    if (screen == nullptr) {
        return;
    }
    ++s_editor_generation;  // S6：新編輯器實例，舊確認框回呼作廢
    auto* panel = lv_obj_create(screen);
    s_panel = panel;
    AttachPanelDeleteGuard();
    lv_obj_remove_style_all(panel);
    // S13 版面釘底：面板高度只到鍵盤頂（實際首選高，注音 tall 約
    // 516px），摘錄區 flex 吃剩餘高度，輸入框與兩列按鈕釘在鍵盤
    // 正上方，不再隨摘錄行數漂移、與鍵盤間不留空隙。
    lv_obj_set_size(panel, LV_HOR_RES, LV_VER_RES - ScreenPinyinInputPreferredHeight());
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, UiSx(16), 0);
    lv_obj_set_style_pad_bottom(panel, UiSy(8), 0);  // 按鈕列貼齊鍵盤頂
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(panel, UiSy(10), 0);
    auto* title = lv_label_create(panel);
    // R10：標題顯示類型（畫線／備註／AI 備註），進編輯器知道自己在哪一筆。
    const char* title_text = LangString_BOOK_SEL_TYPE_NOTE;
    if (s_existing && s_entry.type == BookBookmarkType::kHighlight) {
        title_text = LangString_BOOK_SEL_TYPE_HIGHLIGHT;
    } else if (s_existing && s_entry.note_source == BookNoteSource::kAi) {
        title_text = LangString_BOOK_SEL_TYPE_AI_NOTE;
    }
    lv_label_set_text(title, title_text);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    // R10＋S13：摘錄共用區塊 flex 吃剩餘高度（超長區塊內捲），長摘錄
    // 不再把輸入框與按鈕往下推、被常駐鍵盤蓋住。
    if (BookReadingAiAddSelectedTextBlock(panel, s_entry.excerpt, 4, false, true) == nullptr) {
        auto* spacer = lv_obj_create(panel);  // 摘錄為空時 spacer 佔位釘底
        lv_obj_remove_style_all(spacer);
        lv_obj_set_width(spacer, lv_pct(100));
        lv_obj_set_height(spacer, 0);
        lv_obj_set_flex_grow(spacer, 1);
        lv_obj_clear_flag(spacer, LV_OBJ_FLAG_SCROLLABLE);
    }
    auto* textarea = lv_textarea_create(panel);
    s_textarea = textarea;
    lv_obj_set_width(textarea, lv_pct(100));
    lv_obj_set_height(textarea, UiSy(96));  // S13：與問 AI 問題頁同高
    lv_textarea_set_max_length(textarea, 768);  // 字元外層界；bytes 上限見 EnforceNoteByteLimit
    lv_obj_add_event_cb(textarea, EnforceNoteByteLimit, LV_EVENT_VALUE_CHANGED, nullptr);
    lv_textarea_set_placeholder_text(textarea, LangString_BOOK_SEL_NOTE_PLACEHOLDER);
    lv_textarea_set_text(textarea, s_entry.note.c_str());
    lv_obj_set_style_text_font(textarea, UiFont(), 0);
    lv_obj_set_style_text_color(textarea, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(textarea, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(textarea, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(textarea, UiColorForeground(), 0);
    lv_obj_set_style_border_width(textarea, 1, 0);
    lv_obj_set_style_radius(textarea, UiSx(8), 0);
    auto* row1 = lv_obj_create(panel);
    lv_obj_remove_style_all(row1);
    lv_obj_set_width(row1, lv_pct(100));
    lv_obj_set_height(row1, UiSy(52));
    lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row1, UiSx(8), 0);
    auto* save = NoteButton(row1, LangString_BOOK_SEL_NOTE_SAVE, [](lv_event_t*) { SaveCurrentNote(); });
    lv_obj_set_flex_grow(save, 1);
    if (s_existing) {
        auto* del = NoteButton(row1, LangString_BOOK_SEL_NOTE_DELETE, [](lv_event_t*) { DeleteCurrentNote(); });
        lv_obj_set_flex_grow(del, 1);
    }
    auto* row2 = lv_obj_create(panel);
    lv_obj_remove_style_all(row2);
    lv_obj_set_width(row2, lv_pct(100));
    lv_obj_set_height(row2, UiSy(52));
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row2, UiSx(8), 0);
    // Abel 2026-12-11 定案 B：〔問 AI〕用本筆摘錄原文問，問完回編輯器。
    // 放在第二列第一顆，不新增列高，鍵盤覆蓋範圍與既有按鈕相同。
    auto* ask_ai = NoteButton(row2, LangString_BOOK_AI_ASK, OnAskAiFromEditor);
    lv_obj_set_flex_grow(ask_ai, 1);
    if (s_existing) {
        auto* go = NoteButton(row2, LangString_BOOK_SEL_NOTE_GOTO, [](lv_event_t*) { RequestLeave(true); });
        lv_obj_set_flex_grow(go, 1);
    }
    auto* cancel = NoteButton(row2, LangString_BOOK_SEL_CANCEL, [](lv_event_t*) { RequestLeave(false); });
    lv_obj_set_flex_grow(cancel, 1);
    // 第 7 項：鍵盤改掛無 padding 全屏層（比照書架遮罩），不再掛在
    // pad_all = UiSx(16) 的面板下，否則左右各縮 23px、底部留空 23px。
    auto* keyboard_layer = CreateKeyboardLayer(screen);
    if (keyboard_layer == nullptr) {
        ScreenShowToast(LangString_BOOK_AI_OFFLINE);
        ClosePanel();
        return;
    }
    auto* keyboard = ScreenPinyinInputCreate(keyboard_layer, textarea, []() { SaveCurrentNote(); });
    if (keyboard == nullptr) {
        ScreenShowToast(LangString_BOOK_AI_OFFLINE);
        ClosePanel();
        return;
    }
    lv_obj_add_state(textarea, LV_STATE_FOCUSED);
}

void BookNoteEditorOpenForRange(const BookSourceRange& range, const std::string& excerpt,
                                BookNoteSavedCallback on_saved) {
    ClearStalePanel();
    if (BookNoteEditorIsOpen()) {
        ESP_LOGW(TAG, "note-editor open-for-range: panel already open, ignored");
        return;
    }
    if (s_saving || !SourceBefore(range.start, range.end)) {
        return;
    }
    auto& st = Book_State();
    if (st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return;
    }
    // 縱深防禦：同一範圍／重疊範圍已有畫線／備註時不新建，改開既有項目編輯
    // （SaveAiAnswer 同款去重語意；合併語意未定案，不合併）。
    const auto& entries = st.reader.session->BookmarkStore().Entries();
    const BookBookmark* existing = FindBookmarkForRange(entries, range, true);
    bool partial = false;
    if (existing == nullptr) {
        existing = FindBookmarkForRange(entries, range, false);
        partial = existing != nullptr;
    }
    if (existing != nullptr) {
        s_existing = true;
        s_entry_id = existing->id;
        s_entry = *existing;
        s_on_saved = std::move(on_saved);
        OpenEditorPanel();
        if (partial) {
            ScreenShowToast(LangString_BOOK_SEL_ALREADY_MARKED);
        }
        return;
    }
    s_existing = false;
    s_entry_id = 0;
    s_entry = BookBookmark{};
    s_entry.start = range.start;
    s_entry.end = range.end;
    s_entry.page = static_cast<uint32_t>(st.reader.session->CurrentPage());
    s_entry.added_at = std::time(nullptr);
    bool excerpt_truncated = false;
    s_entry.excerpt = TruncateUtf8Bytes(excerpt, BookBookmarkStore::kMaxExcerptBytes, &excerpt_truncated);
    s_entry.type = BookBookmarkType::kNote;
    s_entry.style = 0;
    s_entry.note_source = BookNoteSource::kManual;
    s_entry.person_id = PersonStore::GetInstance().CurrentPersonId();
    s_on_saved = std::move(on_saved);
    OpenEditorPanel();
    if (excerpt_truncated) {
        ScreenShowToast(LangString_BOOK_SEL_EXCERPT_TRUNCATED);  // S7(c)：摘錄截斷明示
    }
}

void BookNoteEditorOpenForEntry(uint32_t id) {
    ClearStalePanel();
    if (BookNoteEditorIsOpen()) {
        ESP_LOGW(TAG, "note-editor open-for-entry: panel already open, ignored");
        return;
    }
    if (s_saving || id == 0) {
        return;
    }
    auto& st = Book_State();
    if (st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return;
    }
    const BookBookmark* found = nullptr;
    for (const auto& entry : st.reader.session->BookmarkStore().Entries()) {
        if (entry.id == id && (entry.type == BookBookmarkType::kHighlight || entry.type == BookBookmarkType::kNote)) {
            found = &entry;
            break;
        }
    }
    if (found == nullptr) {
        return;
    }
    s_existing = true;
    s_entry_id = id;
    s_entry = *found;
    s_on_saved = {};
    OpenEditorPanel();
}

static void DoSaveAiAnswer(const BookSourceRange& range, const std::string& excerpt,
                           const std::string& answer, BookAiNoteSavedCallback on_saved,
                           bool appended_to_manual = false) {
    if (s_saving || !SourceBefore(range.start, range.end) || answer.empty()) {
        if (on_saved) {
            on_saved(false, false, false);
        }
        return;
    }
    BookInfo info;
    if (!SessionReady(info)) {
        if (on_saved) {
            on_saved(false, false, false);
        }
        return;
    }
    // S7(a)：答案（或附加後的整段）超過 768 bytes 只存前段，旗標經
    // ApplyNoteSave 的 Toast 與回呼明示，呼叫端不禁用「存成備註」鈕。
    bool note_truncated = false;
    const std::string note = TruncateUtf8Bytes(answer, BookBookmarkStore::kMaxNoteBytes, &note_truncated);
    bool excerpt_truncated = false;
    // 同範圍已有畫線／備註就 Update（保留原編號與頁碼），否則 Add 新的一則。
    const BookBookmark* found = nullptr;
    for (const auto& entry : Book_State().reader.session->BookmarkStore().Entries()) {
        if ((entry.type == BookBookmarkType::kHighlight || entry.type == BookBookmarkType::kNote) &&
            entry.start.chapter == range.start.chapter && entry.start.block == range.start.block &&
            entry.start.offset == range.start.offset && entry.end.chapter == range.end.chapter &&
            entry.end.block == range.end.block && entry.end.offset == range.end.offset) {
            found = &entry;
            break;
        }
    }
    BookBookmark entry;
    bool update = false;
    if (found != nullptr) {
        entry = *found;
        update = true;
    } else {
        entry.start = range.start;
        entry.end = range.end;
        entry.page = static_cast<uint32_t>(Book_State().reader.session->CurrentPage());
        entry.added_at = std::time(nullptr);
        entry.excerpt = TruncateUtf8Bytes(excerpt, BookBookmarkStore::kMaxExcerptBytes, &excerpt_truncated);
        entry.style = 0;
        entry.person_id = PersonStore::GetInstance().CurrentPersonId();
    }
    entry.type = BookBookmarkType::kNote;
    entry.note = note;
    // S5：附加保留 kManual（下次仍跳確認、標題仍「備註」），取代／新建才 kAi。
    entry.note_source = BookNoteSourceForAiSave(appended_to_manual);
    // keep_editor_open：備註編輯器若開在問 AI 面板下方，存完不關編輯器，
    // 改刷新其備註文字（問完回到編輯器看到 AI 答案）。
    BookNoteSavedCallback wrapped = [on_saved, note_truncated, excerpt_truncated](bool ok) {
        if (on_saved) {
            on_saved(ok, note_truncated, excerpt_truncated);
        }
    };
    SubmitSave(std::move(entry), update, false, info, std::move(wrapped), true, note_truncated,
               excerpt_truncated);
}

/** @brief S6：目前工作階段是否仍是開框當下那本書（path＋大小＋mtime） */
static bool SessionMatchesBook(const BookInfo& info) {
    BookInfo current;
    return SessionReady(current) && current.path == info.path && current.file_size == info.file_size &&
           current.mtime == info.mtime;
}

/** @brief S6：重讀同範圍手寫備註現行文字（附加以現行內容為底，不用開框快照） */
static bool FindManualNoteText(const BookSourceRange& range, std::string& note) {
    BookInfo info;
    if (!SessionReady(info)) {
        return false;
    }
    for (const auto& entry : Book_State().reader.session->BookmarkStore().Entries()) {
        if (entry.type == BookBookmarkType::kNote && entry.note_source == BookNoteSource::kManual &&
            !entry.note.empty() && entry.start.chapter == range.start.chapter &&
            entry.start.block == range.start.block && entry.start.offset == range.start.offset &&
            entry.end.chapter == range.end.chapter && entry.end.block == range.end.block &&
            entry.end.offset == range.end.offset) {
            note = entry.note;
            return true;
        }
    }
    return false;
}

void BookNoteEditorSaveAiAnswer(const BookSourceRange& range, const std::string& excerpt,
                                const std::string& answer, BookAiNoteSavedCallback on_saved) {
    // R3d：同範圍已有手寫備註時，AI 答案不再整段靜默覆寫——先確認
    // 附加（原備註＋空行＋答案）或取代；取消／點遮罩收起不存、回呼 false。
    // 已有 AI 備註或純畫線維持原 Update 語意，不跳確認。
    if (!s_saving && SourceBefore(range.start, range.end) && !answer.empty()) {
        BookInfo info;
        if (SessionReady(info)) {
            for (const auto& entry : Book_State().reader.session->BookmarkStore().Entries()) {
                if (entry.type == BookBookmarkType::kNote && entry.note_source == BookNoteSource::kManual &&
                    !entry.note.empty() && entry.start.chapter == range.start.chapter &&
                    entry.start.block == range.start.block && entry.start.offset == range.start.offset &&
                    entry.end.chapter == range.end.chapter && entry.end.block == range.end.block &&
                    entry.end.offset == range.end.offset) {
                    if (s_ai_confirm_dialog != nullptr && lv_obj_is_valid(s_ai_confirm_dialog)) {
                        if (on_saved) {
                            on_saved(false, false, false);
                        }
                        return;
                    }
                    // S6：登記附加／取代框，返回鍵／點遮罩＝取消（不附加、
                    // 不取代，回呼 on_saved(false) 與按取消鈕一致）；回呼
                    // 驗證仍是同一本書，附加以重讀的現行備註為底，框開著
                    // 期間的非同步刷新不會被開框快照覆蓋回去。
                    ScreenDialogAction actions[] = {
                        {LangString_BOOK_AI_APPEND_NOTE,
                         [range, excerpt, answer, info, on_saved]() mutable {
                             s_ai_confirm_dialog = nullptr;
                             std::string existing_note;
                             if (!SessionMatchesBook(info) || !FindManualNoteText(range, existing_note)) {
                                 if (on_saved) {
                                     on_saved(false, false, false);
                                 }
                                 return;
                             }
                             // S5：附加保留手寫來源，下次存答案仍跳本確認。
                             DoSaveAiAnswer(range, excerpt, existing_note + "\n\n" + answer,
                                            std::move(on_saved), true);
                         }},
                        {LangString_BOOK_AI_REPLACE_NOTE,
                         [range, excerpt, answer, info, on_saved]() mutable {
                             s_ai_confirm_dialog = nullptr;
                             if (!SessionMatchesBook(info)) {
                                 if (on_saved) {
                                     on_saved(false, false, false);
                                 }
                                 return;
                             }
                             DoSaveAiAnswer(range, excerpt, answer, std::move(on_saved));
                         }},
                        {LangString_BOOK_SEL_CANCEL,
                         [on_saved]() mutable {
                             s_ai_confirm_dialog = nullptr;
                             if (on_saved) {
                                 on_saved(false, false, false);
                             }
                         }},
                    };
                    s_ai_confirm_dialog = ScreenShowChoiceDialog(
                        lv_screen_active(), LangString_BOOK_AI_OVERWRITE_NOTE_CONFIRM, actions, 3, nullptr,
                        [on_saved]() mutable {
                            s_ai_confirm_dialog = nullptr;
                            if (on_saved) {
                                on_saved(false, false, false);
                            }
                        });
                    if (s_ai_confirm_dialog != nullptr) {
                        return;
                    }
                    // S6：確認框開不起來（已有其他彈窗）時不存、不靜默
                    // 取代手寫備註；回呼 false，使用者關掉上層框可重按。
                    if (ScreenChoiceDialogIsOpen()) {
                        ScreenShowToast(LangString_BOOK_AI_BUSY);
                    }
                    if (on_saved) {
                        on_saved(false, false, false);
                    }
                    return;
                }
            }
        }
    }
    DoSaveAiAnswer(range, excerpt, answer, std::move(on_saved));
}
