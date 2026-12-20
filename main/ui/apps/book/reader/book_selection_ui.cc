/**
 * @file book_selection_ui.cc
 * @brief P2 选区状态机＋动作列：长按进选区、点按移端点、扩句／扩段、问 AI、画线
 */
#include <algorithm>
#include <ctime>
#include <string>
#include <vector>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/apps/book/reader/book_selection_ui.h"
#include "assets/lang_reader.h"
#include "business/conversation/person_store.h"
#include "business/reader/book_bookmark_jobs.h"
#include "business/reader/book_reader_prefs.h"
#include "business/reader/book_text_selection.h"
#include "business/reader/page_text_raster.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_geom.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/reader/book_auto_turn.h"
#include "ui/apps/book/reader/book_note_editor.h"
#include "ui/apps/book/reader/book_reading_ai.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"

static constexpr const char* kTag = "BookSelection";
static lv_obj_t* s_bar = nullptr;                 // 动作列面板
static lv_obj_t* s_sentence_btn = nullptr;        // R9：擴到句鈕（已達句界變灰）
static lv_obj_t* s_para_btn = nullptr;            // R9：擴到段鈕（已達段界變灰）
static lv_obj_t* s_undo_btn = nullptr;            // S14：復原鈕（無快照變灰）
static bool s_bar_at_top = false;                 // R8：動作列目前在頂部（選區在底部時）
static bool s_footer_hidden_by_bar = false;       // 選取中由動作列隱藏書名列（Abel 定案 A）
static bool s_footer_was_hidden = false;          // 隱藏前書名列的 HIDDEN 狀態（恢復用）
static bool s_auto_turn_was_enabled = false;      // 进入选区前自动翻页是否开着
static bool s_saving = false;                     // 画线写盘进行中，不接第二次
static SelectionRange s_range;                    // 进行中的选区（含文字）
static SelectionUndoSnapshot s_undo;              // S14：一格上一步快照（擴選／移端點前保留）
static lv_obj_t* s_clear_note_dialog = nullptr;   // S6：清除備註確認框（登記，返回＝取消）

// S4：從選取模式進問 AI 時暫存的選取快照，問答結束回閱讀頁恢復。
// 只有 OnAskAi 會建立（編輯器入口、整頁問不暫存）；階段語意見
// SelectionRestorePhase。書身分以 path＋file_size＋mtime 比對
// （同 ApplySelectionSave 的身分判定），頁碼不同不恢復。
struct PendingSelectionRestore {
    SelectionRestorePhase phase = SelectionRestorePhase::kNone;
    SelectionRange range;
    int page = -1;
    std::string book_path;
    size_t book_file_size = 0;
    int64_t book_mtime = 0;
    bool auto_turn_was_enabled = false;  // 進選取前自動翻頁狀態（問 AI 期間保持停用）
    bool bar_at_top = false;             // 進問 AI 前動作列遲滯位置
};
static PendingSelectionRestore s_pending_restore;

struct SelectionSaveResult : ScreenUiCompletion {
    BookInfo info;
    BookBookmarkRequest request;
    bool excerpt_truncated = false;  // S7(c)：摘錄截斷明示
};
static SelectionSaveResult* s_save = nullptr;

// S7：截斷改用共用純函式 TruncateUtf8Bytes（book_bookmarks.h，可回報截斷）。

/** @brief 共用查詢：命中既有畫線／備註（長按與點按同一語意，id 降冪＝最新優先） */
static const BookBookmark* FindBookmarkAtHit(const SelectionHit& hit) {
    auto& st = Book_State();
    if (st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return nullptr;
    }
    return FindBookmarkAtSource(st.reader.session->BookmarkStore().Entries(), hit.source,
                                st.reader.session->CurrentPage());
}

static void ApplySelectionSave(ScreenUiCompletion* completion) {
    auto* result = static_cast<SelectionSaveResult*>(completion);
    auto& state = Book_State();
    auto* session = state.reader.session.get();
    std::unique_ptr<SelectionSaveResult> owner(result);
    s_save = nullptr;
    s_saving = false;
    if (!session || !session->IsOpen() || session->Info().path != result->info.path ||
        session->Info().file_size != result->info.file_size || session->Info().mtime != result->info.mtime) {
        return;
    }
    if (result->request->ok) {
        session->AdoptBookmarks(std::move(result->request->store));
        // S7(c)：摘錄超過 768 bytes 只存前段，明示而非只說已畫線。
        ScreenShowToast(result->excerpt_truncated ? LangString_BOOK_SEL_EXCERPT_TRUNCATED_SAVED
                                                  : LangString_BOOK_SEL_SAVED);
    } else {
        ScreenShowToast(result->request->error.empty() ? LangString_BOOK_SEL_SAVE_FAILED
                                                       : result->request->error.c_str());
    }
    BookSelectionExit();
}

static void SaveHighlight(bool confirmed_clear_note = false) {
    auto& st = Book_State();
    if (s_saving || s_save != nullptr || st.reader.session == nullptr || !st.reader.session->IsOpen() ||
        !SourceBefore(s_range.start, s_range.end)) {
        return;
    }
    const BookSourceRange range{s_range.start, s_range.end};
    // 縱深防禦：選區經擴句／擴段／移端點後可能與既有畫線完全相同或部分重疊，
    // 長按入口已攔過，此處送出前再查一次，絕不靜默新建重疊紀錄。
    const auto& entries = st.reader.session->BookmarkStore().Entries();
    const BookBookmark* existing = FindBookmarkForRange(entries, range, true);
    if (existing == nullptr) {
        existing = FindBookmarkForRange(entries, range, false);
        if (existing != nullptr) {
            // 部分重疊：合併語意未定案，不新建、不合併，改開既有項目讓使用者編輯／刪除。
            const uint32_t id = existing->id;
            BookSelectionExit();
            BookNoteEditorOpenForEntry(id);
            ScreenShowToast(LangString_BOOK_SEL_ALREADY_MARKED);
            return;
        }
    }
    // R3c：同範圍已有備註時按畫線會清掉備註文字——先確認，不靜默清除。
    // S6：登記清除備註框，返回鍵／點遮罩＝取消（選取保留、不清除）；
    // 繼續回呼驗證選取仍是開框當下範圍，選取已重置時不作用。
    if (existing != nullptr && !existing->note.empty() && !confirmed_clear_note) {
        if (s_clear_note_dialog != nullptr && lv_obj_is_valid(s_clear_note_dialog)) {
            return;  // 確認框已開著
        }
        const BookSourceRange captured = range;
        ScreenDialogAction actions[] = {
            {LangString_BOOK_SEL_CONTINUE,
             [captured]() {
                 s_clear_note_dialog = nullptr;
                 const bool same = BookSelectionIsActive() &&
                                   s_range.start.chapter == captured.start.chapter &&
                                   s_range.start.block == captured.start.block &&
                                   s_range.start.offset == captured.start.offset &&
                                   s_range.end.chapter == captured.end.chapter &&
                                   s_range.end.block == captured.end.block &&
                                   s_range.end.offset == captured.end.offset;
                 if (same) {
                     SaveHighlight(true);
                 }
             }},
            {LangString_BOOK_SEL_CANCEL, []() { s_clear_note_dialog = nullptr; }},
        };
        s_clear_note_dialog = ScreenShowChoiceDialog(
            lv_screen_active(), LangString_BOOK_SEL_CLEAR_NOTE_CONFIRM, actions, 2, nullptr,
            []() { s_clear_note_dialog = nullptr; });
        if (s_clear_note_dialog != nullptr) {
            return;
        }
        // S6：確認框開不起來（已有其他彈窗）時不清除、不落回靜默
        // 清除路徑；選取保留，關掉上層框後可再按畫線。
        if (ScreenChoiceDialogIsOpen()) {
            ScreenShowToast(LangString_BOOK_AI_BUSY);
        }
        return;
    }
    BookBookmark entry;
    bool update = false;
    bool excerpt_truncated = false;
    if (existing != nullptr) {
        // 完全相同範圍：Update 原紀錄（保留編號／頁碼／寫入時間），不新增。
        entry = *existing;
        entry.excerpt = TruncateUtf8Bytes(s_range.text, BookBookmarkStore::kMaxExcerptBytes, &excerpt_truncated);
        entry.type = BookBookmarkType::kHighlight;
        entry.note.clear();
        entry.note_source = BookNoteSource::kManual;
        update = true;
    } else {
        entry.start = s_range.start;
        entry.end = s_range.end;
        entry.page = static_cast<uint32_t>(std::max(0, st.reader.session->CurrentPage()));
        entry.added_at = std::time(nullptr);
        entry.excerpt = TruncateUtf8Bytes(s_range.text, BookBookmarkStore::kMaxExcerptBytes, &excerpt_truncated);
        entry.type = BookBookmarkType::kHighlight;
        entry.style = 0;
        entry.person_id = PersonStore::GetInstance().CurrentPersonId();
    }
    auto result = std::make_unique<SelectionSaveResult>();
    result->excerpt_truncated = excerpt_truncated;
    result->info = st.reader.session->Info();
    result->apply = ApplySelectionSave;
    auto* context = result.get();
    if (update) {
        result->request = BookBookmarkUpdateSubmit(st.reader.session->BookmarkStore(), std::move(entry),
                                                   [context]() { ScreenCompleteWork(context, true); });
    } else {
        result->request = BookBookmarkSubmit(st.reader.session->BookmarkStore(), std::move(entry), {},
                                             [context]() { ScreenCompleteWork(context, true); });
    }
    if (!result->request) {
        ScreenShowToast(LangString_BOOK_AI_BUSY);
        return;
    }
    s_saving = true;
    s_save = result.release();
}

static lv_obj_t* SelectionButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user_data = nullptr) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    // 第 2 項（防禦性）：按鈕不應捲動，清掉 LVGL 預設捲動旗標。
    lv_obj_clear_flag(button, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_MOMENTUM));
    lv_obj_set_scrollbar_mode(button, LV_SCROLLBAR_MODE_OFF);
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
    // 第 2 項按壓回饋（可選）：僅改顏色深淺，不動幾何／邊框／陰影。
    // 按下時底色反白、文字反色（沿用 workbuddy_screen.cc 的既有做法）。
    lv_obj_set_style_bg_color(button, UiColorForeground(), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(button, UiColorBackground(), LV_STATE_PRESSED);
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);  // R9：變灰看得出無效
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, user_data);
    return button;
}

/**
 * @brief R8＋S3＋R9：動作列位置與擴選鈕可用狀態，隨選區變化更新。
 * R8：判斷用選區終點實際下緣座標（SelectionEndBottomY），不用 item
 * 序號比例：橫排短頁比例會誤判，直排 item 序是欄位進度而非字元 y，
 * 比例兩方向都反（Abel 89.40 實機回報：上方選取跑頂、下方選取留底
 * 遮字）。S3：位置加遲滯帶（SelectionBarAtTop）——終點進入下 1/4
 * 才移頂、回到上 1/2 才回底，中間帶維持目前位置，擴段／微調不再
 * 逐次上下翻跳換位；遲滯狀態 s_bar_at_top 在進入選取模式時重置
 * （ShowBar／長按入口），首次依當下位置決定。其餘維持 Abel 定案 A
 * 的到底＋安全邊距。
 * R9：已達句／段界時對應擴選鈕變灰禁用，標籤與行為一致、不再無聲無變化。
 * S14：無上一步快照時〔復原〕鈕同樣變灰禁用，有快照才可用。
 */
static void UpdateBarPlacementAndExpandState() {
    auto& st = Book_State();
    if (s_bar == nullptr || !lv_obj_is_valid(s_bar) || st.reader.session == nullptr) {
        return;
    }
    const Page* page = st.reader.session->CurrentPageData();
    if (page == nullptr) {
        return;
    }
    const int end_bottom = SelectionEndBottomY(
        *page, BookFont(), st.reader.session->LineSpacingPercent(), st.reader.session->ParaGap(),
        st.reader.text_col_w, st.reader.viewport_h, st.reader.session->Style(), s_range.end,
        st.reader.session->VerticalWriting());
    const bool at_top = SelectionBarAtTop(end_bottom, st.reader.viewport_h, s_bar_at_top);
    // 每次更新都重新對齊，不只在狀態改變時（對齊冪等，成本可忽略）；
    // S3 遲滯由 s_bar_at_top 承載，中間帶不翻跳。
    s_bar_at_top = at_top;
    if (at_top) {
        lv_obj_align(s_bar, LV_ALIGN_TOP_MID, 0, UiSy(8));
    } else {
        lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, -UiSy(8));
    }
    const auto sentence = SelectionExpandSentence(*page, s_range);
    const bool sentence_done = SourceEqual(sentence.start, s_range.start) && SourceEqual(sentence.end, s_range.end);
    const auto para = SelectionExpandParagraph(*page, s_range);
    const bool para_done = SourceEqual(para.start, s_range.start) && SourceEqual(para.end, s_range.end);
    if (s_sentence_btn != nullptr && lv_obj_is_valid(s_sentence_btn)) {
        if (sentence_done) {
            lv_obj_add_state(s_sentence_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(s_sentence_btn, LV_STATE_DISABLED);
        }
    }
    if (s_para_btn != nullptr && lv_obj_is_valid(s_para_btn)) {
        if (para_done) {
            lv_obj_add_state(s_para_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(s_para_btn, LV_STATE_DISABLED);
        }
    }
    if (s_undo_btn != nullptr && lv_obj_is_valid(s_undo_btn)) {
        if (SelectionUndoAvailable(s_undo)) {
            lv_obj_remove_state(s_undo_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(s_undo_btn, LV_STATE_DISABLED);
        }
    }
}

static void RequestSelectionReraster() {
    auto& st = Book_State();
    st.reader.selection_active = true;
    st.reader.selection_range = BookSourceRange{s_range.start, s_range.end};
    UpdateBarPlacementAndExpandState();
    RequestReaderNavigation(BookSession::NavigationKind::kRefresh);
    RequestRenderReaderPage();
}

static void OnExpandSentence(lv_event_t*) {
    auto& st = Book_State();
    if (st.reader.session == nullptr) {
        return;
    }
    const Page* page = st.reader.session->CurrentPageData();
    if (page == nullptr) {
        return;
    }
    const auto expanded = SelectionExpandSentence(*page, s_range);
    if (!SourceBefore(expanded.start, expanded.end)) {
        return;
    }
    SelectionUndoCapture(s_undo, s_range, expanded);  // S14：變更前保留上一步（無變化不覆寫）
    s_range = expanded;
    RequestSelectionReraster();
}

static void OnExpandPara(lv_event_t*) {
    auto& st = Book_State();
    if (st.reader.session == nullptr) {
        return;
    }
    const Page* page = st.reader.session->CurrentPageData();
    if (page == nullptr) {
        return;
    }
    const auto expanded = SelectionExpandParagraph(*page, s_range);
    if (!SourceBefore(expanded.start, expanded.end)) {
        return;
    }
    SelectionUndoCapture(s_undo, s_range, expanded);  // S14：變更前保留上一步（無變化不覆寫）
    s_range = expanded;
    RequestSelectionReraster();
}

/** @brief S14：退回上一步選取範圍；快照只一格，復原後清除、鈕變灰 */
static void OnUndo(lv_event_t*) {
    if (!SelectionUndoApply(s_undo, s_range)) {
        return;  // 無快照（鈕本應變灰，防禦性不動作）
    }
    RequestSelectionReraster();
}

static void OnAskAi(lv_event_t*) {
    const std::string text = s_range.text;
    if (text.empty()) {
        return;
    }
    // S4：先檢查 AI 是否可用再退選區（與面板端同一共用檢查）。
    // 不可用（未設定／面板忙碌）時 Toast 既有文案並保留選取模式，
    // 不銷毀選區讓使用者白選一場。
    if (!BookReadingAiCanOpenOrToast()) {
        return;
    }
    // S4：暫存選取快照，問答關閉回閱讀頁時恢復（文字路徑關面板
    // 恢復；語音路徑回書重開後恢復），可直接接著畫線／加備註。
    PendingSelectionRestore pending;
    pending.phase = SelectionRestorePhase::kInAsk;
    pending.range = s_range;
    pending.page = Book_State().reader.selection_page;
    if (auto* session = Book_State().reader.session.get(); session != nullptr && session->IsOpen()) {
        pending.book_path = session->Info().path;
        pending.book_file_size = session->Info().file_size;
        pending.book_mtime = session->Info().mtime;
        if (pending.page < 0) {
            pending.page = session->CurrentPage();
        }
    }
    pending.auto_turn_was_enabled = s_auto_turn_was_enabled;
    pending.bar_at_top = s_bar_at_top;
    // 问答页盖住正文：先退选区，答案页关闭后回到原页（位置不变）。
    // P3：把选取范围一并带过去，答案页〔存成备注〕写回同一段选取。
    const BookSourceRange range{s_range.start, s_range.end};
    BookSelectionExit();
    s_pending_restore = std::move(pending);
    // 問 AI 期間選取只是暫停、不是結束：自動翻頁維持停用，否則
    // 面板開著時計時翻頁，關閉後頁面已變、選取恢復不了（S4 守門
    // 會丟棄）。恢復選取或丟棄暫存時再依原狀態處理。
    if (s_pending_restore.auto_turn_was_enabled) {
        StopReaderAutoTurn();  // 上游 94 以 Stop/SyncFromPrefs 取代 SetEnabled
    }
    BookReadingAiOpenWithSelection(text, range);
    if (!BookReadingAiIsOpen()) {
        // 面板沒開起來（工作階段失效等靜默失敗，或鍵盤建立失敗已由
        // ClosePanel 恢復）：立刻把選取還回來，不讓暫存懸著。
        BookSelectionRestoreAfterAskAi();
    }
}

static void OnAddNote(lv_event_t*) {
    if (!SourceBefore(s_range.start, s_range.end) || s_range.text.empty()) {
        return;
    }
    // P3：从选取范围新增手写备注；存档成功后退出选区（画线随重光栅显示）。
    BookNoteEditorOpenForRange(BookSourceRange{s_range.start, s_range.end}, s_range.text,
                               [](bool ok) {
                                   if (ok) {
                                       BookSelectionExit();
                                   }
                               });
}

static void OnHighlight(lv_event_t*) {
    SaveHighlight();
}

static void OnCancel(lv_event_t*) {
    BookSelectionExit();
}

/** @brief 恢復被動作列隱藏的書名列（冪等；HideBar 與面板 DELETE 自清共用） */
static void RestoreFooterAfterBar() {
    if (!s_footer_hidden_by_bar) {
        return;
    }
    s_footer_hidden_by_bar = false;
    auto* footer = Book_State().reader.footer_host;
    if (footer != nullptr && lv_obj_is_valid(footer)) {
        lv_obj_set_flag(footer, LV_OBJ_FLAG_HIDDEN, s_footer_was_hidden);
    }
}

// initial_at_top：S4 恢復選取時帶入進問 AI 前的遲滯位置，動作列
// 回到原處不跳位；長按新進選取維持 false，首次依當下位置決定。
static void ShowBar(bool initial_at_top = false) {
    auto& st = Book_State();
    if (s_bar != nullptr || st.reader.read_scr == nullptr || !lv_obj_is_valid(st.reader.read_scr)) {
        return;
    }
    auto* panel = lv_obj_create(st.reader.read_scr);
    s_bar = panel;
    lv_obj_remove_style_all(panel);
    // 第 2 項：面板高度原為 52*2+18，少算一邊 pad（pad_all 8＋pad_row 8，
    // 兩列 52＋上下 pad 各 8＋列間 8＝128 參考單位）；內容比面板高 7px，
    // 溢出成為可捲動區域，按壓下排按鈕微移即觸發彈性超捲整體下移。
    // 修正高度使內容不再溢出，並清掉 LVGL 預設捲動旗標（動作列不應捲動）。
    lv_obj_set_size(panel, LV_HOR_RES, UiSy(52 * 2 + 8 * 3));
    lv_obj_clear_flag(panel, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_MOMENTUM));
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_OFF);
    // Abel 2026-12-11 定案 A：選取時隱藏下方書名列，動作列推到最下方，
    // 只留 UiSy(8)（約 12px）安全邊距不貼死邊緣（最底緣觸控採樣不可靠，
    // 89.29；面板內 pad 另有約 11px，下排按鈕底緣距螢幕底約 23px，
    // 比鍵盤 pad_bottom 的 18px 更保守）。書名列恢復走 HideBar／面板
    // DELETE 自清（RestoreFooterAfterBar），幾何同步期間由 book_geom.cc
    // 依 selection_active 保持隱藏，不會中途冒出來。
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, -UiSy(8));
    if (st.reader.footer_host != nullptr && lv_obj_is_valid(st.reader.footer_host)) {
        s_footer_was_hidden = lv_obj_has_flag(st.reader.footer_host, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(st.reader.footer_host, LV_OBJ_FLAG_HIDDEN);
        s_footer_hidden_by_bar = true;
    }
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_radius(panel, UiSx(8), 0);
    lv_obj_set_style_pad_all(panel, UiSx(8), 0);
    lv_obj_set_style_pad_row(panel, UiSy(8), 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    // 点在动作列上不穿透到正文。
    lv_obj_add_event_cb(panel, [](lv_event_t* ev) { lv_event_stop_bubbling(ev); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(
        panel,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_bar) {
                s_bar = nullptr;
                s_sentence_btn = s_para_btn = s_undo_btn = nullptr;
                s_bar_at_top = false;
                // 面板被外部刪樹（離開閱讀器等）也要恢復書名列，不留消失狀態。
                RestoreFooterAfterBar();
            }
        },
        LV_EVENT_DELETE, nullptr);
    auto* row1 = lv_obj_create(panel);
    lv_obj_remove_style_all(row1);
    lv_obj_clear_flag(row1, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_MOMENTUM));
    lv_obj_set_scrollbar_mode(row1, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_width(row1, lv_pct(100));
    lv_obj_set_height(row1, UiSy(52));
    lv_obj_set_flex_flow(row1, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row1, UiSx(8), 0);
    auto* sentence = SelectionButton(row1, LangString_BOOK_SEL_EXPAND_SENTENCE, OnExpandSentence);
    auto* para = SelectionButton(row1, LangString_BOOK_SEL_EXPAND_PARA, OnExpandPara);
    s_sentence_btn = sentence;
    s_para_btn = para;
    auto* ask = SelectionButton(row1, LangString_BOOK_AI_ASK, OnAskAi);
    lv_obj_set_flex_grow(sentence, 1);
    lv_obj_set_flex_grow(para, 1);
    lv_obj_set_flex_grow(ask, 1);
    auto* row2 = lv_obj_create(panel);
    lv_obj_remove_style_all(row2);
    lv_obj_clear_flag(row2, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_MOMENTUM));
    lv_obj_set_scrollbar_mode(row2, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_width(row2, lv_pct(100));
    lv_obj_set_height(row2, UiSy(52));
    lv_obj_set_flex_flow(row2, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row2, UiSx(8), 0);
    // S14：下排加〔復原〕成四顆（上排擴選英文標籤較長，維持三顆）；
    // 取消維持最右、語意不變（一次離開）。面板寬 684、pad／間距各
    // UiSx(8)=11，四顆各約 157px，30px 字級下中英標籤皆不截斷。
    auto* highlight = SelectionButton(row2, LangString_BOOK_SEL_HIGHLIGHT, OnHighlight);
    auto* add_note = SelectionButton(row2, LangString_BOOK_SEL_ADD_NOTE, OnAddNote);
    auto* undo = SelectionButton(row2, LangString_BOOK_SEL_UNDO, OnUndo);
    auto* cancel = SelectionButton(row2, LangString_BOOK_SEL_CANCEL, OnCancel);
    s_undo_btn = undo;
    lv_obj_add_state(undo, LV_STATE_DISABLED);  // 建置當下無快照，隨即由下方更新校正
    lv_obj_set_flex_grow(highlight, 1);
    lv_obj_set_flex_grow(add_note, 1);
    lv_obj_set_flex_grow(undo, 1);
    lv_obj_set_flex_grow(cancel, 1);
    s_bar_at_top = initial_at_top;  // 建置時先在底部，隨即依選區位置＋遲滯校正（R8／S3）
    UpdateBarPlacementAndExpandState();
}

static void HideBar() {
    if (s_bar != nullptr && lv_obj_is_valid(s_bar)) {
        lv_obj_delete(s_bar);  // DELETE 自清會恢復書名列
    }
    s_bar = nullptr;
    s_sentence_btn = s_para_btn = s_undo_btn = nullptr;
    s_bar_at_top = false;
    RestoreFooterAfterBar();  // 面板已不在時的保險（冪等）
}

/** @brief 命中坐标换算与进入选区共用的前置检查 */
static bool SelectionPreconditions(const Page*& page, bool& vertical, bool& rtl) {
    auto& st = Book_State();
    page = nullptr;
    if (st.reader.content == nullptr || st.reader.opening.load() || st.reader.session == nullptr ||
        !st.reader.session->IsOpen() || st.reader.read_chrome != BookUiState::ReadChrome::kReading) {
        return false;
    }
    if (st.reader.session->IsPageImagesMode() || st.reader.text_raster_image == nullptr ||
        !lv_obj_is_valid(st.reader.text_raster_image) || st.reader.text_col_w <= 0) {
        return false;  // 插图页与 label 回退路径跳过选区
    }
    page = st.reader.session->CurrentPageData();
    if (page == nullptr || !PageIsTextOnly(*page)) {
        return false;
    }
    vertical = st.reader.session->VerticalWriting();
    rtl = BookReaderPrefsTextDirection() == kBookReaderTextRightToLeft;
    return true;
}

bool BookSelectionIsActive() {
    return Book_State().reader.selection_active;
}

void BookSelectionHandleLongPress(lv_event_t* e) {
    auto& st = Book_State();
    if (BookSelectionIsActive() || st.reader.content == nullptr || lv_event_get_target(e) != st.reader.content) {
        return;
    }
    // S2：閱讀中長按正文即選取意圖。未命中（吸附範圍外／空白）與整頁
    // 不可選（圖文頁）都吃掉抬起那次 CLICKED（比照 R2 suppress），不再
    // 翻頁／開選單把人帶離本頁；圖文頁另 Toast 說明不可選，不再靜默。
    // 非閱讀狀態（開書中／設定或目錄開啟）不攔，抬起點按照常分派；
    // 正常點按（無長按）與長按命中路徑不受影響。
    if (st.reader.opening.load() || st.reader.session == nullptr || !st.reader.session->IsOpen() ||
        st.reader.read_chrome != BookUiState::ReadChrome::kReading) {
        return;
    }
    const Page* page = nullptr;
    bool vertical = false, rtl = false;
    if (!SelectionPreconditions(page, vertical, rtl)) {
        st.reader.selection_suppress_click = true;  // S2：吃掉抬起點按
        const Page* current = st.reader.session->CurrentPageData();
        if (st.reader.session->IsPageImagesMode() || (current != nullptr && !PageIsTextOnly(*current))) {
            ScreenShowToast(LangString_BOOK_SEL_IMAGE_PAGE);
        }
        return;
    }
    lv_point_t pt = {};
    if (!ReadEventPoint(e, &pt)) {
        st.reader.selection_suppress_click = true;  // S2：座標讀不到也吃掉，不翻頁
        return;
    }
    const auto area = ReadContentArea();
    const int lx = static_cast<int>(pt.x) - st.reader.text_col_x;
    const int ly = static_cast<int>(pt.y) - area.y1;
    const auto hit = SelectionHitTestSnap(*page, BookFont(), st.reader.session->LineSpacingPercent(),
                                      st.reader.session->ParaGap(), st.reader.text_col_w, st.reader.viewport_h,
                                      st.reader.session->Style(), lx, ly, vertical, rtl);
    if (!hit.found) {
        st.reader.selection_suppress_click = true;  // S2：未命中吃掉抬起點按，不翻頁／開選單
        return;
    }
    // 主修复：长按已画线／备注的范围直接开既有项目的编辑器，不建新选区、
    // 不 ShowBar。R2：抬起那次 CLICKED 必須吃掉——不吃的話選單格會在
    // 編輯器上再疊閱讀選單（靠覆蓋順序而非旗標，脆弱）；設 suppress 後
    // 分派端跳過選單格、由 BookSelectionHandleTap 消費。
    if (const auto* existing = FindBookmarkAtHit(hit)) {
        // 長按觸發的第二下震動與進選取路徑一致（Abel 2026-12-11 實機回報：
        // 此路徑原先繞過 HapticPulseIfEnabled，只有按壓那一下）。
        HapticPulseIfEnabled();
        st.reader.selection_suppress_click = true;  // R2：吃掉抬起點按，防重入分派
        BookNoteEditorOpenForEntry(existing->id);
        return;
    }
    const auto word = SelectionExpandWord(*page, hit);
    if (!SourceBefore(word.start, word.end)) {
        st.reader.selection_suppress_click = true;  // S2：同未命中，吃掉抬起點按
        ScreenShowToast(LangString_BOOK_SEL_NO_TEXT);
        return;
    }
    s_range = word;
    SelectionUndoReset(s_undo);  // S14：進選取模式重置快照，復原鈕變灰
    s_bar_at_top = false;  // S3：遲滯重置，首次依當下選區位置決定（ShowBar 內校正）
    s_auto_turn_was_enabled = ReaderAutoTurnEnabled();
    StopReaderAutoTurn();  // 上游 94 以 Stop/SyncFromPrefs 取代 SetEnabled  // 选区内停掉自动翻页计时
    st.reader.selection_page = st.reader.session->CurrentPage();
    st.reader.selection_suppress_click = true;  // 抬起那次 CLICKED 吃掉
    HapticPulseIfEnabled();
    ESP_LOGI(kTag, "enter selection page=%d item=%u", st.reader.selection_page,
             static_cast<unsigned>(hit.item_index));
    ShowBar();
    RequestSelectionReraster();
}

/** @brief P3：点按命中已存画线／备注的文字时开备注编辑器，命中则 true（消费此次点按） */
static bool TryOpenNoteAtTap(lv_event_t* e) {
    auto& st = Book_State();
    if (st.reader.content == nullptr || lv_event_get_target(e) != st.reader.content ||
        st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return false;
    }
    // 当前页没有任何画线／备注时不做命中判定（快速路径，沿用旧行为）。
    const int current = st.reader.session->CurrentPage();
    bool any_on_page = false;
    for (const auto& entry : st.reader.session->BookmarkStore().Entries()) {
        if ((entry.type == BookBookmarkType::kHighlight || entry.type == BookBookmarkType::kNote) &&
            static_cast<int>(entry.page) == current) {
            any_on_page = true;
            break;
        }
    }
    if (!any_on_page) {
        return false;
    }
    const Page* page = nullptr;
    bool vertical = false, rtl = false;
    if (!SelectionPreconditions(page, vertical, rtl)) {
        return false;
    }
    lv_point_t pt = {};
    if (!ReadEventPoint(e, &pt)) {
        return false;
    }
    const auto area = ReadContentArea();
    const int lx = static_cast<int>(pt.x) - st.reader.text_col_x;
    const int ly = static_cast<int>(pt.y) - area.y1;
    const auto hit = SelectionHitTest(*page, BookFont(), st.reader.session->LineSpacingPercent(),
                                      st.reader.session->ParaGap(), st.reader.text_col_w, st.reader.viewport_h,
                                      st.reader.session->Style(), lx, ly, vertical, rtl);
    if (!hit.found) {
        return false;
    }
    const auto* existing = FindBookmarkAtHit(hit);
    if (existing == nullptr) {
        return false;
    }
    BookNoteEditorOpenForEntry(existing->id);
    return true;
}

bool BookSelectionHandleTap(lv_event_t* e) {
    auto& st = Book_State();
    if (st.reader.selection_suppress_click) {
        st.reader.selection_suppress_click = false;
        return true;
    }
    if (!st.reader.selection_active) {
        // P3：未进入选区时，点中已存画线／备注的文字开备注编辑器（看／改／删），
        // 没点中则放行，照常走 3x3 翻页。当前页没有任何画线时不做命中判定。
        if (st.reader.read_chrome == BookUiState::ReadChrome::kReading && TryOpenNoteAtTap(e)) {
            return true;
        }
        return false;
    }
    if (st.reader.read_chrome != BookUiState::ReadChrome::kReading) {
        BookSelectionExit();
        return false;
    }
    if (st.reader.content == nullptr || lv_event_get_target(e) != st.reader.content ||
        st.reader.session == nullptr || !st.reader.session->IsOpen()) {
        return true;
    }
    if (st.reader.session->CurrentPage() != st.reader.selection_page) {
        BookSelectionExit();  // 盖板键翻页后，旧选区失效
        return true;
    }
    lv_point_t pt = {};
    if (!ReadEventPoint(e, &pt)) {
        return true;
    }
    const Page* page = nullptr;
    bool vertical = false, rtl = false;
    if (!SelectionPreconditions(page, vertical, rtl)) {
        return true;
    }
    const auto area = ReadContentArea();
    const int lx = static_cast<int>(pt.x) - st.reader.text_col_x;
    const int ly = static_cast<int>(pt.y) - area.y1;
    const auto hit = SelectionHitTest(*page, BookFont(), st.reader.session->LineSpacingPercent(),
                                      st.reader.session->ParaGap(), st.reader.text_col_w, st.reader.viewport_h,
                                      st.reader.session->Style(), lx, ly, vertical, rtl);
    if (!hit.found) {
        return true;  // 选区内点空白不翻页、不动端点
    }
    // R1：點按移動最近端，端點序號由來源位置即時重算（擴選後快取序號
    // 過期會誤移且 size_t 下溢）。命中選區外移外側端、區內移較近端。
    const BookSourcePosition pos = hit.source;
    const bool move_start = SelectionTapMovesStart(*page, s_range, hit);
    SelectionRange next = s_range;
    if (move_start) {
        if (!SourceBefore(pos, s_range.end)) {
            return true;
        }
        next.start = pos;
    } else {
        if (!SourceBefore(s_range.start, pos)) {
            return true;
        }
        next.end = pos;
    }
    if (!SourceBefore(next.start, next.end)) {
        return true;
    }
    next.text = SelectionTextForRange(*page, next.start, next.end);
    if (next.text.empty()) {
        return true;  // 不動原選區（舊寫法已改端點才發現文字空，狀態不一致）
    }
    SelectionUndoCapture(s_undo, s_range, next);  // S14：移端點前保留上一步（點原端點不覆寫）
    s_range = std::move(next);
    RequestSelectionReraster();
    return true;
}

void BookSelectionExit() {
    auto& st = Book_State();
    const bool was_active = st.reader.selection_active;
    // S6：選取結束時取消還開著的清除備註框，不留孤兒框。
    if (s_clear_note_dialog != nullptr && lv_obj_is_valid(s_clear_note_dialog)) {
        ScreenDismissChoiceDialog();
    }
    s_clear_note_dialog = nullptr;
    HideBar();
    st.reader.selection_active = false;
    st.reader.selection_range = BookSourceRange{};
    st.reader.selection_page = -1;
    st.reader.selection_suppress_click = false;
    s_range = SelectionRange{};
    SelectionUndoReset(s_undo);  // S14：取消／完成畫線／離開閱讀清除快照
    if (s_auto_turn_was_enabled) {
        s_auto_turn_was_enabled = false;
        SyncReaderAutoTurnFromPrefs();  // 依已保存偏好恢復（上游 94 新 API）
    }
    if (was_active && st.reader.content != nullptr && st.reader.session != nullptr &&
        st.reader.session->IsOpen()) {
        RequestReaderNavigation(BookSession::NavigationKind::kRefresh);
        RequestRenderReaderPage();
    }
}

void BookSelectionDiscardPendingRestore(bool resume_auto_turn) {
    if (s_pending_restore.phase == SelectionRestorePhase::kNone) {
        return;
    }
    const bool auto_turn_was_enabled = s_pending_restore.auto_turn_was_enabled;
    s_pending_restore = PendingSelectionRestore{};
    if (resume_auto_turn && auto_turn_was_enabled) {
        SyncReaderAutoTurnFromPrefs();  // 依已保存偏好恢復（上游 94 新 API）
    }
}

void BookSelectionMarkAwaitingResume() {
    if (s_pending_restore.phase == SelectionRestorePhase::kInAsk) {
        s_pending_restore.phase = SelectionRestorePhase::kAwaitingResume;
    }
}

/** @brief S4：依觸發時機嘗試恢復暫存選取；不符合資格即丟棄並恢復自動翻頁 */
static void TryRestorePendingSelection(SelectionRestoreTrigger trigger) {
    if (s_pending_restore.phase == SelectionRestorePhase::kNone) {
        return;  // 整頁問／編輯器入口無暫存，維持既有行為
    }
    auto& st = Book_State();
    auto* session = st.reader.session.get();
    const bool session_open = session != nullptr && session->IsOpen();
    const Page* page = session_open ? session->CurrentPageData() : nullptr;
    // 閱讀畫面就緒：工作階段開著、閱讀狀態、純文字頁（選取只能
    // 在這種頁恢復；圖文頁／插圖模式不恢復）。不要求光柵已完成——
    // 語音回書重開後光柵由 RequestSelectionReraster 觸發重畫。
    const bool reader_ready = session_open && !st.reader.opening.load() &&
                              st.reader.read_chrome == BookUiState::ReadChrome::kReading &&
                              st.reader.read_scr != nullptr && lv_obj_is_valid(st.reader.read_scr) &&
                              st.reader.content != nullptr && !session->IsPageImagesMode() &&
                              page != nullptr && PageIsTextOnly(*page);
    const bool same_book = session_open && session->Info().path == s_pending_restore.book_path &&
                           session->Info().file_size == s_pending_restore.book_file_size &&
                           session->Info().mtime == s_pending_restore.book_mtime;
    const bool same_page = session_open && session->CurrentPage() == s_pending_restore.page;
    const bool range_valid = SourceBefore(s_pending_restore.range.start, s_pending_restore.range.end) &&
                             !s_pending_restore.range.text.empty();
    if (!SelectionRestoreEligible(s_pending_restore.phase, trigger, same_book, same_page, range_valid,
                                  reader_ready, st.reader.selection_active)) {
        // 頁面已變／階段不配對／畫面未就緒：丟棄暫存，不留錯位選區；
        // 人已回到閱讀畫面，自動翻頁恢復進選取前的狀態。
        ESP_LOGI(kTag, "selection restore dropped phase=%d trigger=%d same_book=%d same_page=%d ready=%d",
                 static_cast<int>(s_pending_restore.phase), static_cast<int>(trigger), same_book ? 1 : 0,
                 same_page ? 1 : 0, reader_ready ? 1 : 0);
        BookSelectionDiscardPendingRestore(true);
        return;
    }
    PendingSelectionRestore pending = std::move(s_pending_restore);
    s_pending_restore = PendingSelectionRestore{};
    s_range = std::move(pending.range);
    SelectionUndoReset(s_undo);  // S14：問 AI 恢復選取比照進選取模式，快照重置
    // 自動翻頁維持停用（選取進行中），退出選取時依原狀態恢復。
    s_auto_turn_was_enabled = pending.auto_turn_was_enabled;
    st.reader.selection_page = pending.page;
    st.reader.selection_suppress_click = false;
    ESP_LOGI(kTag, "selection restored after ask-ai page=%d", pending.page);
    ShowBar(pending.bar_at_top);  // 動作列＋書名列隱藏＋遲滯位置一併恢復
    RequestSelectionReraster();   // selection_active／範圍寫回狀態並重光柵畫底線
}

void BookSelectionRestoreAfterAskAi() {
    TryRestorePendingSelection(SelectionRestoreTrigger::kAskPanelClosed);
}

void BookSelectionRestoreAfterBookReopen() {
    TryRestorePendingSelection(SelectionRestoreTrigger::kBookReopened);
}
