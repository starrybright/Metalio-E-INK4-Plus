#include <algorithm>
#include <cstdint>
#include <new>
#include <string>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "business/reader/reader.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/reader/book_open_worker.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/home/reading/reading_nav.h"

static auto FindShelfSelection(const BookInfo& book) {
    auto& selected = Book_State().shelf.shelf_selected;
    return std::find_if(selected.begin(), selected.end(), [&](const BookBatchItem& item) {
        return item.path == book.path;
    });
}

static bool ShelfItemSelected(const BookInfo& book) {
    return FindShelfSelection(book) != Book_State().shelf.shelf_selected.end();
}

static void ToggleShelfItemSelected(const BookInfo& book) try {
    auto& selected = Book_State().shelf.shelf_selected;
    const auto found = FindShelfSelection(book);
    if (found == selected.end()) {
        selected.push_back({book.path, book.directory});
    } else {
        selected.erase(found);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "book selection allocation failed; selection unchanged");
}

static void UpdateShelfSelectionTitle() {
    const auto& st = Book_State();
    if (st.shelf.reading_layout) {
        UpdateShelfTitleLabel();
    } else if (st.reader.status_label && lv_obj_is_valid(st.reader.status_label)) {
        if (st.shelf.shelf_multi) {
            lv_label_set_text_fmt(st.reader.status_label, LangString_BOOK_SELECTED_FMT, static_cast<int>(st.shelf.shelf_selected.size()));
        } else {
            lv_label_set_text(st.reader.status_label, "");
        }
    }
}

static void PatchShelfCellSelection(lv_obj_t* cell, bool list) {
    // 封面格和列表行都将浮动勾选框放在最后，跳过书架底座与空状态提示。
    if (!lv_obj_has_flag(cell, LV_OBJ_FLAG_CLICKABLE) || !lv_obj_get_child_count(cell)) {
        return;
    }
    auto* check = lv_obj_get_child(cell, -1);
    if (!lv_obj_has_flag(check, LV_OBJ_FLAG_FLOATING)) {
        return;
    }
    const auto& shelf = Book_State().shelf;
    const bool multi = shelf.shelf_multi;
    const bool visible = !lv_obj_has_flag(check, LV_OBJ_FLAG_HIDDEN);
    if (visible != multi) {
        lv_obj_set_flag(check, LV_OBJ_FLAG_HIDDEN, !multi);
        if (list) {
            // 保留图标的布局宽度，勾选时不挪动书名与进度。
            lv_obj_set_style_opa(lv_obj_get_child(cell, 0), multi ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
        }
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(cell)));
    const bool selected = multi && index >= 0 && index < static_cast<int>(shelf.books.size()) &&
                          ShelfItemSelected(shelf.books[index]);
    const bool was_selected = lv_obj_get_child_count(check) != 0;
    if (list && was_selected != selected) {
        lv_obj_set_style_bg_opa(cell, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    ScreenSetSelectionCheckMark(check, Book_ItemFont(), selected);
}

static void PatchShelfVisibleCheckMarks() {
    const auto& shelf = Book_State().shelf;
    if (!shelf.list_body || !lv_obj_is_valid(shelf.list_body)) {
        return;
    }
    UpdateShelfSelectionTitle();
    if (!shelf.move_dir.empty()) {
        return;
    }
    if (shelf.shelf_multi && (shelf.directory_loading || shelf.loaded_page != shelf.list_page)) {
        return;
    }
    const bool list = shelf.shelf_view == kBookReaderShelfViewList;
    const uint32_t rows = lv_obj_get_child_count(shelf.list_body);
    for (uint32_t i = 0; i < rows; ++i) {
        auto* row = lv_obj_get_child(shelf.list_body, i);
        if (list) {
            PatchShelfCellSelection(row, true);
            continue;
        }
        const uint32_t count = lv_obj_get_child_count(row);
        for (uint32_t j = 0; j < count; ++j) {
            PatchShelfCellSelection(lv_obj_get_child(row, j), false);
        }
    }
}

void RequestShelfCheckMarksPaint() {
    if (s_shelf_check_paint.paint == nullptr) {
        s_shelf_check_paint.paint = PatchShelfVisibleCheckMarks;
    }
    ScreenPaintCoalesceRequestDebounced(&s_shelf_check_paint, kShelfCheckPaintDebounceUs);
}

static void OnShelfMove(lv_event_t*) {
    const auto& shelf = Book_State().shelf;
    if (shelf.move_dir.empty() && !shelf.shelf_selected.empty() && !shelf.directory_loading && !ShelfBatchBusy()) {
        SetShelfMoveMode(true);
        ShelfReloadAndRenderAsync(nullptr);
    }
}

static void CreateShelfActions(lv_obj_t* bar, bool moving, bool reading) {
    const auto* font = UiFont(UiFontRole::Caption);
    const auto add = [&](const char* title, lv_event_cb_t callback) {
        if (lv_obj_get_child_count(bar)) {
            ScreenAddFooterActionDot(bar);
        }
        ScreenCreateFooterTextAction(bar, title, kScreenListFooterH, font, callback, moving ? 4 : 0);
    };
    add(LangString_COMMON_CANCEL, OnShelfMultiCancel);
    if (moving) {
        add(LangString_FILES_MOVE_HERE, [](lv_event_t*) { StartShelfBatch(BookBatchOp::Move); });
    } else {
        const bool compact = reading || LV_HOR_RES < 600;
        add(compact ? LangString_BOOK_SELECT_ALL_SHORT : LangString_COMMON_SELECT_ALL, OnShelfMultiSelectAll);
        add(LangString_BOOK_MOVE_TO, OnShelfMove);
        add(LangString_COMMON_REMOVE, OnShelfMultiRemove);
    }
}

void RefreshShelfFooterMode() {
    const auto& shelf = Book_State().shelf;
    const bool multi = shelf.shelf_multi;
    if (shelf.multi_bar) {
        if (multi && !lv_obj_get_child_count(shelf.multi_bar)) {
            CreateShelfActions(shelf.multi_bar, !shelf.move_dir.empty(), shelf.reading_layout);
        }
        lv_obj_set_flag(shelf.multi_bar, LV_OBJ_FLAG_HIDDEN, !multi);
    }
    if (shelf.reading_layout) {
        RefreshShelfViewToggleUi();
    }
    if (shelf.list_footer) {
        const int inset = shelf.reading_layout ? kReadingPagerInset : UiSx(6);
        lv_obj_align(shelf.list_footer, multi ? LV_ALIGN_RIGHT_MID : LV_ALIGN_CENTER, multi ? -inset : 0, 0);
    }
    PatchShelfVisibleCheckMarks();
}

void ExitShelfMultiMode() {
    CancelShelfBatch();
    ScreenPaintCoalesceReset(&s_shelf_check_paint);
    auto& st = Book_State();
    st.shelf.shelf_multi = false;
    st.shelf.shelf_selected.clear();
    RefreshShelfFooterMode();
}

void EnterShelfMultiModeSelect(int idx) {
    auto& st = Book_State();
    st.shelf.shelf_multi = true;
    st.shelf.shelf_selected.clear();
    if (idx >= 0 && idx < static_cast<int>(st.shelf.books.size())) {
        ToggleShelfItemSelected(st.shelf.books[idx]);
    }
    RefreshShelfFooterMode();
}

void OnShelfMultiCancel(lv_event_t* /*e*/) {
    if (!Book_State().shelf.list_scr) {
        return;
    }
    if (ShelfBatchBusy()) {
        CancelShelfBatch();
    } else if (!Book_State().shelf.move_dir.empty()) {
        SetShelfMoveMode(false);
        ShelfReloadAndRenderAsync(nullptr);
    } else {
        ExitShelfMultiMode();
    }
}

void OnShelfMultiSelectAll(lv_event_t* /*e*/) {
    const auto& shelf = Book_State().shelf;
    if (!shelf.shelf_multi || shelf.directory_loading || ShelfBatchBusy()) {
        return;
    }
    const bool clear = std::all_of(shelf.books.begin(), shelf.books.end(), ShelfItemSelected);
    for (const auto& book : shelf.books) {
        if (ShelfItemSelected(book) == clear) {
            ToggleShelfItemSelected(book);
        }
    }
    RequestShelfCheckMarksPaint();
}

void OnShelfMultiRemove(lv_event_t* /*e*/) {
    auto& st = Book_State();
    if (!st.shelf.shelf_multi || st.reader.opening.load()) {
        return;
    }

    if (!st.shelf.shelf_selected.empty()) {
        ScreenConfirmDelete(st.shelf.list_scr, [] { StartShelfBatch(BookBatchOp::Delete); });
    }
}

void OnBookRowClicked(lv_event_t* e) {
    const auto& st = Book_State();
    const auto& shelf = st.shelf;
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (shelf.directory_loading || ShelfBatchBusy() || st.reader.opening.load() ||
        index < 0 || index >= static_cast<int>(shelf.books.size())) {
        return;
    }
    const auto& book = shelf.books[index];
    const bool moving = !shelf.move_dir.empty();
    if (!moving && shelf.shelf_multi) {
        ToggleShelfItemSelected(book);
        RequestShelfCheckMarksPaint();
    } else if (!moving && lv_event_get_code(e) == LV_EVENT_LONG_PRESSED) {
        EnterShelfMultiModeSelect(index);
    } else if (moving && ShelfItemSelected(book)) {
        ScreenShowToast(LangString_TRANSFER_MOVE_SELF);
    } else if (book.directory) {
        NavigateShelfPath(book.path);
    } else if (!moving && lv_async_call(OpenShelfBookAsync, lv_event_get_user_data(e)) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "operation=navigate stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}
