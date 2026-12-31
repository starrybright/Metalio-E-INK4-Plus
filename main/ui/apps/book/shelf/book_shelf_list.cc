#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "ui/common/widgets/screen_text.h"
#include "assets/lang_screen.h"
#include "ui/common/drawing/ui_theme.h"
#include "assets/lang_config.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "business/reader/book_library.h"
#include "business/reader/reader.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/font/fontpack_lvgl.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/book/cover/book_cover_cell.h"
#include "ui/apps/book/cover/book_cover_style.h"
#include "ui/apps/book/cover/book_cover_workers.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/shelf/book_bookshelf.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/reading_assets.h"
#include "ui/home/reading/reading_nav.h"

const std::string& ShelfCurrentDir() {
    const auto& shelf = Book_State().shelf;
    return shelf.move_dir.empty() ? shelf.shelf_dir : shelf.move_dir;
}

void RefreshShelfViewToggleUi() {
    const auto& shelf = Book_State().shelf;
    const bool cover = shelf.shelf_view != kBookReaderShelfViewList;
    const bool managing = shelf.reading_layout && shelf.shelf_multi;
    auto paint = [&shelf](lv_obj_t* btn, bool on) {
        if (btn == nullptr || !lv_obj_is_valid(btn)) {
            return;
        }
        if (shelf.reading_layout && !on) {
            ReadingSetSurface(btn);
        } else {
            if (shelf.reading_layout) {
                lv_obj_set_style_bg_image_src(btn, nullptr, 0);
            }
            lv_obj_set_style_bg_color(btn, on ? UiColorForeground() : UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(btn, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (auto* lbl = lv_obj_get_child(btn, 0)) {
            lv_obj_set_style_text_color(lbl, on ? UiColorBackground() : UiColorForeground(), 0);
        }
    };
    paint(shelf.shelf_view_cover_btn, !managing && cover);
    paint(shelf.shelf_view_list_btn, !managing && !cover);
    paint(shelf.shelf_manage_btn, managing);
}

static SdDirectoryPage s_shelf_directory;
static lv_timer_t* s_shelf_directory_timer = nullptr;
static std::string s_requested_dir;
static int s_requested_page = -1;
static int s_requested_size = 0;
static uint32_t s_directory_revision = 0;

static bool ShelfDirectoryFilter(const char* name, bool directory) {
    return directory || DetectFormatByPath(name) != BookFormat::kUnknown;
}

void CancelShelfDirectory() {
    CancelShelfBatch();
    Book_State().shelf.directory_loading = false;
    Book_State().shelf.screen_change_pending.store(false);
    s_shelf_directory.Cancel();
    if (s_shelf_directory_timer) {
        lv_timer_del(s_shelf_directory_timer);
    }
    s_shelf_directory_timer = nullptr;
    s_requested_page = -1;
}

int ShelfDirectoryPages() {
    return s_shelf_directory.Pages();
}

static void ShelfDirectoryTick(lv_timer_t*) {
    auto& st = Book_State();
    if (!st.shelf.list_scr || !st.shelf.list_body || st.shelf.back_root != BookUiState::NavRoot::kShelf ||
        SdAccessIsQuiescing()) {
        CancelShelfDirectory();
        return;
    }
    if (!EpdTryBeginUiRender()) {
        return;
    }
    struct RenderGuard {
        ~RenderGuard() { EpdEndUiRender(); }
    } guard;
    SdDirectoryPage::Result result;
    const bool received = s_shelf_directory.Poll(result);
    if (!received && st.shelf.directory_loading && !st.shelf.directory_loading_shown &&
        esp_timer_get_time() - st.shelf.directory_requested_us >= 180000) {
        st.shelf.directory_loading_shown = true;
        RebuildBookLibrary();
    }
    if (received) {
        if (result.page != st.shelf.list_page) {
            return;
        }
        if (result.ok && result.entries.empty() && result.page > 0) {
            --st.shelf.list_page;
            RebuildBookLibrary();
            return;
        }
        st.shelf.books.clear();
        st.shelf.books.reserve(result.entries.size());
        for (auto& item : result.entries) {
            auto& book = st.shelf.books.emplace_back();
            book.path = std::move(item.path);
            book.directory = item.directory;
            book.title = item.directory ? book.path.substr(book.path.rfind('/') + 1) : TitleFromPath(book.path.c_str());
            book.format = item.directory ? BookFormat::kUnknown : DetectFormatByPath(book.path.c_str());
            book.file_size = item.bytes;
            book.mtime = item.mtime;
        }
        st.shelf.directory_loading = false;
        st.shelf.directory_failed = !result.ok;
        st.shelf.directory_error = result.error;
        st.shelf.loaded_page = result.page;
        RebuildBookLibrary();
        if (!result.ok) {
            if (st.shelf.reading_layout && st.shelf.list_footer) {
                ReadingUpdatePager(st.shelf.list_footer, 0, 1, true);
            }
            CancelShelfDirectory();
            return;
        }
    }
    if (!st.shelf.directory_loading && st.shelf.list_footer) {
        const bool counted = s_shelf_directory.Counted();
        if (st.shelf.reading_layout) {
            ReadingUpdatePager(st.shelf.list_footer, st.shelf.list_page, ShelfDirectoryPages(), counted);
        } else if (counted) {
            lv_label_set_text_fmt(st.shelf.list_footer, "%d/%d", st.shelf.list_page + 1, ShelfDirectoryPages());
        } else {
            char text[32];
            std::snprintf(text, sizeof(text), "%d/…", st.shelf.list_page + 1);
            if (std::strcmp(lv_label_get_text(st.shelf.list_footer), text)) {
                lv_label_set_text(st.shelf.list_footer, text);
            }
        }
        if (counted) {
            lv_timer_del(s_shelf_directory_timer);
            s_shelf_directory_timer = nullptr;
        }
    }
}

bool EnsureShelfDirectoryPage() {
    auto& st = Book_State();
    if (st.shelf.shelf_dir.empty()) {
        st.shelf.shelf_dir = kDefaultBooksDir;
    }
    const bool moving = !st.shelf.move_dir.empty();
    const auto& directory = ShelfCurrentDir();
    if (s_directory_revision != BookLibraryRevision()) {
        s_directory_revision = BookLibraryRevision();
        s_shelf_directory.Cancel();
        s_requested_page = -1;
        if (!moving && !st.shelf.shelf_multi) {
            st.shelf.list_page = 0;
            st.shelf.page_before_search = 0;
        }
    }
    if (s_requested_dir != directory || s_requested_page != st.shelf.list_page ||
        s_requested_size != st.shelf.list_page_size) {
        if (s_requested_dir != directory && !s_requested_dir.empty()) {
            st.shelf.screen_change_pending.store(true);
        }
        s_requested_dir = directory;
        s_requested_page = st.shelf.list_page;
        s_requested_size = st.shelf.list_page_size;
        if (!st.shelf.shelf_multi) {
            st.shelf.selection_mount = SdAccessMountGeneration();
        }
        st.shelf.directory_loading_shown = false;
        st.shelf.directory_requested_us = esp_timer_get_time();
        st.shelf.directory_loading = true;
        st.shelf.directory_failed = false;
        st.shelf.loaded_page = -1;
        CancelListCoverFill();
        const bool searching = !moving && !st.shelf.shelf_query.empty();
        const auto folders = [](const char*, bool folder) { return folder; };
        s_shelf_directory.Request({searching ? kDefaultBooksDir : directory}, moving ? +folders : ShelfDirectoryFilter,
                                  s_requested_page, s_requested_size, false, nullptr, true,
                                  searching ? st.shelf.shelf_query : std::string{}, searching);
        if (!s_shelf_directory_timer) {
            s_shelf_directory_timer = lv_timer_create(ShelfDirectoryTick, 100, nullptr);
        }
        if (!s_shelf_directory_timer) {
            st.shelf.directory_loading = false;
            st.shelf.directory_failed = true;
            if (st.shelf.reading_layout && st.shelf.list_footer) {
                ReadingUpdatePager(st.shelf.list_footer, 0, 1, true);
            }
            ESP_LOGE(TAG, "directory page timer creation failed");
        }
    }
    const bool ready = !st.shelf.directory_loading && st.shelf.loaded_page == st.shelf.list_page;
    // 等待目录时仍保留旧控件，只有目标页就绪后才能消费翻页重刷请求。
    if (ready && !st.shelf.directory_failed && st.shelf.list_scr == lv_screen_active() &&
        st.shelf.screen_change_pending.exchange(false)) {
        EpdCancelPageTurn();
        EpdRequestScreenChange();
        lv_obj_invalidate(st.shelf.list_scr);
    }
    return ready;
}

void ReloadShelfDirListing() {
    s_requested_page = -1;
    s_shelf_directory.Cancel();
    EnsureShelfDirectoryPage();
    UpdateShelfTitleLabel();
}

// 扫盘 + 刷列表：须在 LVGL/异步任务跑，禁止 touch_feed 同步调用。
void ShelfReloadAndRenderAsync(void* /*user_data*/) {
    ESP_LOGD(TAG, "shelf directory page refresh");
    ReloadShelfDirListing();
    RequestRenderBookLibrary();
}

void ApplyShelfListPageSize() {
    auto& st = Book_State();
    int rows = 1;
    if (st.shelf.shelf_content_h > 0 && kShelfListRowH > 0) {
        rows = static_cast<int>(st.shelf.shelf_content_h / kShelfListRowH);
    }
    if (rows < 1) {
        rows = 1;
    }
    st.shelf.list_page_size = rows;
}

void SetShelfViewMode(int view) {
    auto& st = Book_State();
    if (ShelfBatchBusy() || !st.shelf.move_dir.empty()) {
        return;
    }
    const int next = (view == kBookReaderShelfViewList) ? kBookReaderShelfViewList : kBookReaderShelfViewCover;
    if (st.shelf.shelf_view == next) {
        if (st.shelf.reading_layout && st.shelf.shelf_multi) {
            ExitShelfMultiMode();
        }
        return;
    }
    if (st.shelf.shelf_multi) {
        ExitShelfMultiMode();
    }
    st.shelf.shelf_view = next;
    BookReaderPrefsSetShelfView(next);
    st.shelf.list_page = 0;
    st.shelf.page_before_search = 0;
    CancelShelfDirectory();
    if (next == kBookReaderShelfViewList) {
        if (st.shelf.shelf_dir.empty()) {
            st.shelf.shelf_dir = kDefaultBooksDir;
        }
        ApplyShelfListPageSize();
        ReloadShelfDirListing();
    } else {
        st.shelf.list_page_size = kShelfCols * kShelfRows;
        UpdateShelfTitleLabel();
    }
    RefreshShelfViewToggleUi();
    RequestRenderBookLibrary(true);
}

void OnShelfViewCoverClicked(lv_event_t* /*e*/) {
    SetShelfViewMode(kBookReaderShelfViewCover);
}

void OnShelfViewListClicked(lv_event_t* /*e*/) {
    SetShelfViewMode(kBookReaderShelfViewList);
}

void RenderBookshelfListPage() {
    auto& st = Book_State();
    const lv_coord_t row_w = ShelfContentWidth();
    const lv_font_t* item_font = Book_ItemFont();
    const int end = static_cast<int>(st.shelf.books.size());
    const auto icon_size = ScreenFileIconSize(ScreenTextHeight(item_font), kShelfListRowH - 2);

    for (int i = 0; i < end; ++i) {
        const auto& book = st.shelf.books[i];

        lv_obj_t* row = lv_obj_create(st.shelf.list_body);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, row_w, kShelfListRowH);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(row, UiColorSurface(0xE8E8E8), 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(row, 2, 0);
        lv_obj_set_style_border_color(row, UiColorForeground(), 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, kShelfListColGap, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        Book_DisableScroll(row);
        HapticAttachClick(row);
        lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(i)));

        ScreenAddFileIcon(row, book.directory, icon_size);

        lv_obj_t* tail = lv_label_create(row);
        lv_obj_set_style_text_font(tail, item_font, 0);
        lv_obj_set_style_text_color(tail, UiColorForeground(), 0);
        if (st.shelf.reading_layout) {
            lv_obj_set_style_margin_left(tail, kShelfListTailGap, 0);
        }
        lv_obj_clear_flag(tail, LV_OBJ_FLAG_CLICKABLE);

        const char* tail_txt = book.directory ? ">" : "";
        lv_label_set_text(tail, tail_txt);
        if (!book.directory) {
            EnqueueListCoverFill(book, 0, 0, row, nullptr);
        }
        const auto name_src = book.directory ? book.title + "/" : book.path.substr(book.path.rfind('/') + 1);
        const lv_coord_t tail_w = ScreenMeasureTextWidth(item_font, tail_txt);
        const lv_coord_t name_w = row_w - icon_size.width - kShelfListColGap * 2 - tail_w - kShelfListTailGap;
        const lv_coord_t name_budget = name_w > 24 ? name_w : 24;

        lv_obj_t* name = lv_label_create(row);
        lv_obj_set_width(name, name_budget);
        lv_obj_set_style_text_font(name, item_font, 0);
        lv_obj_set_style_text_color(name, UiColorForeground(), 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_CLIP);
        lv_label_set_text(name, TruncateFilenameKeepExt(name_src, item_font, name_budget).c_str());
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_move_to_index(name, 1);

        auto* index = reinterpret_cast<void*>(static_cast<intptr_t>(i));
        lv_obj_add_event_cb(row, OnBookRowClicked, LV_EVENT_SHORT_CLICKED, index);
        if (st.shelf.move_dir.empty()) {
            // 勾选框浮在图标槽上，异步更新文件信息时仍沿用相同的文字宽度。
            auto* check = ScreenCreateSelectionCheckbox(row, kShelfCheckSize, item_font, false);
            lv_obj_add_flag(check, LV_OBJ_FLAG_FLOATING);
            lv_obj_add_flag(check, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(check, LV_ALIGN_LEFT_MID, (icon_size.width - kShelfCheckSize) / 2, 0);
            lv_obj_add_event_cb(row, OnBookRowClicked, LV_EVENT_LONG_PRESSED, index);
        }
    }

    RefreshShelfFooterMode();
}

void ApplyShelfEntryMetadata(const BookInfo& info, lv_obj_t* host, bool progress_ready) {
    auto& st = Book_State();
    if (st.shelf.back_root != BookUiState::NavRoot::kShelf || st.shelf.directory_loading || !st.shelf.list_scr ||
        lv_obj_get_screen(host) != st.shelf.list_scr) {
        return;
    }
    auto entry = std::find_if(st.shelf.books.begin(), st.shelf.books.end(), [&](const BookInfo& book) {
        return !book.directory && book.path == info.path;
    });
    if (entry == st.shelf.books.end()) {
        return;
    }
    entry->file_size = info.file_size;
    entry->mtime = info.mtime;
    if (st.shelf.shelf_view == kBookReaderShelfViewCover) {
        if (progress_ready && st.shelf.reading_layout) {
            auto* caption = lv_obj_get_sibling(host, 1);
            if (caption) {
                UpdateReadingCoverProgress(caption, Book_CachedProgressX10OrZero(info.path.c_str()));
            }
        } else if (progress_ready && BookReaderPrefsShowShelfProgress() != 0) {
            auto* badge = Book_CreateProgressPctBadge(host, Book_CachedProgressX10OrZero(info.path.c_str()));
            if (badge) {
                lv_obj_align(badge, LV_ALIGN_TOP_LEFT, kCoverSpineInset + kCoverFrameBorder + 4, 8);
            }
        }
        return;
    }
    auto* name = lv_obj_get_child(host, 1);
    auto* tail = lv_obj_get_child(host, 2);
    if (!name || !tail) {
        return;
    }
    char size_text[32], text[64];
    FormatFileSize(size_text, sizeof(size_text), info.file_size);
    if (progress_ready && (st.shelf.reading_layout || BookReaderPrefsShowShelfProgress() != 0)) {
        const int pct = Book_CachedProgressX10OrZero(info.path.c_str());
        if (pct >= 1000) {
            std::snprintf(text, sizeof(text), "%s/100%%", size_text);
        } else {
            std::snprintf(text, sizeof(text), "%s/%d.%d%%", size_text, pct / 10, pct % 10);
        }
    } else {
        std::snprintf(text, sizeof(text), "%s", size_text);
    }
    lv_label_set_text(tail, text);
    const lv_coord_t lead = ScreenFileIconSize(ScreenTextHeight(Book_ItemFont()), kShelfListRowH - 2).width;
    const lv_coord_t width = std::max<int>(24, ShelfContentWidth() - lead - kShelfListColGap * 2 -
                                                   ScreenMeasureTextWidth(Book_ItemFont(), text) - kShelfListTailGap);
    lv_obj_set_width(name, width);
    const auto filename = entry->path.substr(entry->path.rfind('/') + 1);
    lv_label_set_text(name, TruncateFilenameKeepExt(filename, Book_ItemFont(), width).c_str());
}
