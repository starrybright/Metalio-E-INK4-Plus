#pragma once

// 轉換進度輕量合併的純邏輯：以 task_id 對齊，只更新
// status/progress/statusReason/pageCount/大小/雜湊/下載位址，
// 不重建清單（頁碼、多選、下載佇列皆不受影響）。主機可測
// （tools/tests/test_cloud_convert_merge.cc），不依賴 LVGL/lang；
// 項目型別以 template 傳入，須有 task_id/status/status_reason/
// progress_done/progress_total/page_count/file_size/sha256/
// download_url/format 欄位（CloudPushResource 形狀）。

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cloud_convert {

enum class Status { kReady, kConverting, kFailed, kOther };

inline Status ParseStatus(const std::string& status) {
    std::string lower = status;
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (lower == "converting") {
        return Status::kConverting;
    }
    if (lower == "failed") {
        return Status::kFailed;
    }
    if (lower.empty() || lower == "ready") {
        return Status::kReady;
    }
    return Status::kOther;
}

// 進度百分比；total=0（排隊/抓檔階段未知）回 -1，UI 不帶百分比。
inline int Percent(uint64_t done, uint64_t total) {
    if (total == 0) {
        return -1;
    }
    const uint64_t clamped = std::min(done, total);
    return static_cast<int>(clamped * 100 / total);
}

enum class FailReason { kUnknown, kTimeout, kUnsupported, kSourceUnavailable, kTooLarge };

// statusReason token 分類（伺服器自由字串，關鍵字比對）；
// 未知原因 UI 顯示通用「轉換失敗」，不直接秀伺服器原文。
inline FailReason ClassifyFailReason(const std::string& reason) {
    std::string lower = reason;
    for (char& c : lower) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    auto has = [&](const char* token) { return lower.find(token) != std::string::npos; };
    if (has("timeout") || has("timed_out") || has("timed out")) {
        return FailReason::kTimeout;
    }
    if (has("unsupported") || has("format") || has("invalid") || has("corrupt")) {
        return FailReason::kUnsupported;
    }
    if (has("too_large") || has("too large") || has("size") || has("limit")) {
        return FailReason::kTooLarge;
    }
    if (has("not_found") || has("not found") || has("unavailable") || has("missing") ||
        has("download") || has("fetch") || has("source")) {
        return FailReason::kSourceUnavailable;
    }
    return FailReason::kUnknown;
}

struct Change {
    size_t index = 0;
    Status from = Status::kReady;
    Status to = Status::kReady;
    bool status_changed = false;
};

// 將 fresh 清單合併進 current（原地），回傳有變化的列。
// fresh 中不存在的列不動（輕量輪詢不刪列）；current 中不存在的
// 新列忽略（等手動刷新完整清單）。名稱/類型不更新，列標題穩定。
template <typename Item>
inline std::vector<Change> Merge(std::vector<Item>& current, const std::vector<Item>& fresh) {
    std::vector<Change> changes;
    for (size_t i = 0; i < current.size(); ++i) {
        Item& item = current[i];
        if (item.task_id.empty()) {
            continue;
        }
        const Item* match = nullptr;
        for (const auto& candidate : fresh) {
            if (candidate.task_id == item.task_id) {
                match = &candidate;
                break;
            }
        }
        if (!match) {
            continue;
        }
        const Status from = ParseStatus(item.status);
        const Status to = ParseStatus(match->status);
        bool changed = false;
        auto update = [&](auto& field, const auto& value) {
            if (field != value) {
                field = value;
                changed = true;
            }
        };
        update(item.status, match->status);
        update(item.status_reason, match->status_reason);
        update(item.progress_done, match->progress_done);
        update(item.progress_total, match->progress_total);
        update(item.page_count, match->page_count);
        update(item.file_size, match->file_size);
        update(item.sha256, match->sha256);
        if (!match->download_url.empty()) {
            update(item.download_url, match->download_url);
        }
        if (!match->format.empty()) {
            update(item.format, match->format);
        }
        if (changed) {
            changes.push_back(Change{i, from, to, from != to});
        }
    }
    return changes;
}

template <typename Item>
inline bool HasConverting(const std::vector<Item>& items) {
    for (const auto& item : items) {
        if (ParseStatus(item.status) == Status::kConverting) {
            return true;
        }
    }
    return false;
}

// 輪詢決策：有 converting、傳輸頁可見（mode_app）、距上次
// >= interval_ms，且不在下載中/對話框開啟/已有請求在途時才輪詢。
struct PollContext {
    bool has_converting = false;
    bool mode_app = false;
    bool downloading = false;
    bool dialog_open = false;
    bool request_inflight = false;
    int64_t elapsed_ms = 0;
    int64_t interval_ms = 5000;
};

inline bool ShouldPoll(const PollContext& ctx) {
    return ctx.has_converting && ctx.mode_app && !ctx.downloading && !ctx.dialog_open &&
           !ctx.request_inflight && ctx.elapsed_ms >= ctx.interval_ms;
}

}  // namespace cloud_convert
