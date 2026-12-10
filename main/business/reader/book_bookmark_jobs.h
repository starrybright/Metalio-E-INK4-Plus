#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include "book_bookmarks.h"

struct BookBookmarkResult {
    std::atomic<bool> completed{false};
    BookBookmarkStore store;
    std::string error;
    bool ok = false;
};
using BookBookmarkRequest = std::shared_ptr<BookBookmarkResult>;

/** @brief 在内部RAM存储通道保存独立书签快照，空remove表示添加；回调在后台完成后调用。 */
BookBookmarkRequest BookBookmarkSubmit(const BookBookmarkStore& store, BookBookmark entry,
                                       std::vector<uint32_t> remove,
                                       std::function<void()> completed);

/** @brief P3：按编号更新一则记录（备註改／删文字、AI 答案存成备註用）；回调在后台完成后调用。 */
BookBookmarkRequest BookBookmarkUpdateSubmit(const BookBookmarkStore& store, BookBookmark entry,
                                             std::function<void()> completed);
