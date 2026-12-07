#pragma once

/**
 * @file assistant_snapshot_core.h
 * @brief 各人對話內容快照的純邏輯核心（無 LVGL/ESP 依賴，可主機測試）。
 *
 * 韌體端以 FlowList 為 payload 保存各人對話畫面狀態（RAM/PSRAM，不落盤，
 * 重開機不保留）。訪客內容不保存：切離或離開對話畫面即丟棄。
 * 總量上限以 flow 項目數計，超限時淘汰最久未使用（LRU）的人員快照，
 * 剛保存者不淘汰；單一快照本身超過上限時保留（其 flow 已受 kMaxPages 裁剪）。
 */

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "business/conversation/person_store_core.h"

/** @brief 快照總量上限（flow 項目數，跨所有人員） */
constexpr size_t kPersonSnapshotMaxTotalItems = 4000;
/** @brief 快照份數上限（人員上限 8 ＋ default） */
constexpr size_t kPersonSnapshotMaxEntries = 9;

/** @brief 該身分的對話內容是否可保存為快照（訪客與空身分不可） */
inline bool PersonSnapshotSaveable(const std::string& person_id) {
    return !person_id.empty() && person_id != kPersonGuestId;
}

/** @brief 人員列是否顯示切換入口（無人員時隱藏，避免誤切訪客） */
inline bool PersonStripSwitchVisible(size_t person_count) {
    return person_count > 0;
}

/**
 * @brief 以 person_id 為鍵的快照保存庫（move 語意，取走即移除）。
 * @tparam Payload 快照內容型別（韌體端為 FlowList 等畫面狀態組合）。
 */
template <typename Payload>
class PersonSnapshotStore {
  public:
    /** @brief 保存快照；訪客/空身分拒絕。超限時淘汰 LRU（不含本次保存者）。 */
    bool Save(const std::string& person_id, Payload&& payload, size_t items) {
        if (!PersonSnapshotSaveable(person_id)) {
            return false;
        }
        Entry entry;
        entry.payload = std::move(payload);
        entry.items = items;
        entry.last_used = ++tick_;
        auto it = entries_.find(person_id);
        if (it != entries_.end()) {
            total_items_ -= it->second.items;
            it->second = std::move(entry);
        } else {
            entries_.emplace(person_id, std::move(entry));
        }
        total_items_ += items;
        Evict(person_id);
        return true;
    }

    /** @brief 取走快照（還原用，取走後庫中不再保留該份）。 */
    std::optional<Payload> Take(const std::string& person_id) {
        auto it = entries_.find(person_id);
        if (it == entries_.end()) {
            return std::nullopt;
        }
        total_items_ -= it->second.items;
        Payload out = std::move(it->second.payload);
        entries_.erase(it);
        return out;
    }

    /** @brief 丟棄某人身分的快照（內容被明確清除時）。 */
    void Discard(const std::string& person_id) {
        auto it = entries_.find(person_id);
        if (it != entries_.end()) {
            total_items_ -= it->second.items;
            entries_.erase(it);
        }
    }

    bool Has(const std::string& person_id) const {
        return entries_.find(person_id) != entries_.end();
    }

    size_t Count() const {
        return entries_.size();
    }

    size_t TotalItems() const {
        return total_items_;
    }

  private:
    struct Entry {
        Payload payload;
        size_t items = 0;
        uint64_t last_used = 0;
    };

    void Evict(const std::string& keep_id) {
        while (entries_.size() > kPersonSnapshotMaxEntries || total_items_ > kPersonSnapshotMaxTotalItems) {
            auto victim = entries_.end();
            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                if (it->first == keep_id) {
                    continue;
                }
                if (victim == entries_.end() || it->second.last_used < victim->second.last_used) {
                    victim = it;
                }
            }
            if (victim == entries_.end()) {
                break;  // 只剩剛保存者：保留（單份超限不淘汰）
            }
            total_items_ -= victim->second.items;
            entries_.erase(victim);
        }
    }

    std::map<std::string, Entry> entries_;
    size_t total_items_ = 0;
    uint64_t tick_ = 0;
};
