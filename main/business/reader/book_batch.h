#pragma once

#include <atomic>
#include <string>
#include <vector>
#include "business/transfer/sd_files.h"

enum class BookBatchOp { Delete, Move };

struct BookBatchItem {
    std::string path;
    bool folder;
    bool done = false;
};

struct BookBatch {
    BookBatchOp op;
    unsigned mount;
    std::atomic<bool> cancelled{false};
    std::vector<BookBatchItem> entries;
    std::string destination;
    SdFileStatus status = SdFileStatus::Ok;
    int succeeded = 0;
    int conflicts = 0;
    int failed = 0;
};

/** @brief 在后台逐项执行书架文件操作，取消时保留已完成的结果。 */
void RunBookBatch(BookBatch& batch);
