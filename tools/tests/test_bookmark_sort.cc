// Host tests for S15 bookmark list sort (依新增 id 降冪 / 依頁碼源位置升冪).
// Build: g++ -std=c++17 -I main tools/tests/test_bookmark_sort.cc -o /tmp/test_bookmark_sort
#include <cstdio>
#include <vector>
#include "business/reader/book_bookmarks.h"

static int g_pass = 0;
static int g_fail = 0;

static BookBookmark Entry(uint32_t id, uint32_t chapter, uint32_t block, uint32_t offset, uint32_t page = 0) {
    BookBookmark entry;
    entry.id = id;
    entry.start = {chapter, block, offset};
    entry.end = {chapter, block, offset + 10};
    entry.page = page;
    return entry;
}

static void CheckIds(const char* name, const std::vector<BookBookmark>& entries, BookBookmarkSort sort,
                     const std::vector<uint32_t>& want) {
    const auto order = SortedBookmarkIndices(entries, sort);
    std::vector<uint32_t> got;
    for (size_t index : order) {
        got.push_back(entries[index].id);
    }
    if (got == want) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=[", name);
        for (uint32_t id : got) {
            std::printf("%u ", id);
        }
        std::printf("] want=[");
        for (uint32_t id : want) {
            std::printf("%u ", id);
        }
        std::printf("]\n");
    }
}

int main() {
    // Stored order is id descending (newest first), positions scrambled.
    const std::vector<BookBookmark> entries = {
        Entry(5, 2, 0, 100),  // chapter 2
        Entry(4, 0, 3, 50),
        Entry(3, 0, 3, 10),
        Entry(2, 1, 0, 0),
        Entry(1, 0, 1, 999),
    };
    CheckIds("newest is id descending", entries, BookBookmarkSort::kNewest, {5, 4, 3, 2, 1});
    CheckIds("position is chapter/block/offset ascending", entries, BookBookmarkSort::kPosition, {1, 3, 4, 2, 5});

    // TXT: chapter/block are 0, offset is the file byte offset.
    const std::vector<BookBookmark> txt = {Entry(3, 0, 0, 9000), Entry(2, 0, 0, 120), Entry(1, 0, 0, 4500)};
    CheckIds("txt position by byte offset", txt, BookBookmarkSort::kPosition, {2, 1, 3});
    CheckIds("txt newest unchanged", txt, BookBookmarkSort::kNewest, {3, 2, 1});

    // Same start: shorter range first (end ascending), then id ascending —
    // deterministic regardless of stored order.
    BookBookmark wide = Entry(9, 0, 1, 10);
    wide.end = {0, 1, 500};
    BookBookmark narrow = Entry(7, 0, 1, 10);
    narrow.end = {0, 1, 60};
    BookBookmark narrow2 = Entry(8, 0, 1, 10);
    narrow2.end = {0, 1, 60};
    const std::vector<BookBookmark> same_start = {wide, narrow2, narrow};
    CheckIds("same start by end then id", same_start, BookBookmarkSort::kPosition, {7, 8, 9});

    // Page field (pagination at capture time) must not drive position order:
    // a later-position entry with a smaller stale page still sorts later.
    const std::vector<BookBookmark> stale_page = {Entry(2, 3, 0, 0, /*page=*/4), Entry(1, 0, 0, 0, /*page=*/90)};
    CheckIds("position ignores stale page field", stale_page, BookBookmarkSort::kPosition, {1, 2});

    // Mixed types sort together by position (no type grouping).
    BookBookmark bookmark = Entry(3, 0, 5, 0);
    bookmark.type = BookBookmarkType::kBookmark;
    BookBookmark highlight = Entry(2, 0, 2, 0);
    highlight.type = BookBookmarkType::kHighlight;
    BookBookmark note = Entry(1, 0, 8, 0);
    note.type = BookBookmarkType::kNote;
    CheckIds("types mixed by position", {bookmark, highlight, note}, BookBookmarkSort::kPosition, {2, 3, 1});

    CheckIds("empty", {}, BookBookmarkSort::kPosition, {});
    CheckIds("single", {Entry(1, 0, 0, 0)}, BookBookmarkSort::kNewest, {1});

    // Input vector is not mutated (storage order stays id descending).
    std::vector<BookBookmark> copy = entries;
    (void)SortedBookmarkIndices(copy, BookBookmarkSort::kPosition);
    if (copy[0].id == 5 && copy[4].id == 1) {
        ++g_pass;
        std::printf("PASS: input not mutated\n");
    } else {
        ++g_fail;
        std::printf("FAIL: input not mutated\n");
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
