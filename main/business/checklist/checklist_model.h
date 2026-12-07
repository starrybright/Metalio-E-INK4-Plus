#pragma once

#include <algorithm>
#include <cstring>
#include <vector>
#include "business/checklist/checklist_cache.h"

// 清單顯示模型（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 排序權威在伺服器：Google 後端回傳「行程（全天→定時依開始時間）＋
// 任務（逾期→今日到期→未設日期→今日已完成，同組有時間者依時間在前）」
// 的既定順序。裝置端只做穩定分區保險：行程排最前（全天在前、定時依
// 開始時間升冪），任務維持伺服器相對順序，不再重排。

/** @brief 行程排序鍵：全天 0、定時 1（再依 plan_time 升冪） */
inline int ChecklistEventRank(const checklist_cache_item_t& item) {
    return item.plan_time[0] == '\0' ? 0 : 1;
}

/** @brief 穩定排序：行程在前（全天→定時依時間），任務維持原相對順序 */
inline void ChecklistSortForDisplay(std::vector<checklist_cache_item_t>& items) {
    std::stable_sort(items.begin(), items.end(),
                     [](const checklist_cache_item_t& a, const checklist_cache_item_t& b) {
                         const bool a_event = checklist_item_is_event(&a);
                         const bool b_event = checklist_item_is_event(&b);
                         if (a_event != b_event) {
                             return a_event;
                         }
                         if (!a_event) {
                             return false;  // 任務維持伺服器順序
                         }
                         const int rank = ChecklistEventRank(a) - ChecklistEventRank(b);
                         if (rank != 0) {
                             return rank < 0;
                         }
                         return std::strcmp(a.plan_time, b.plan_time) < 0;
                     });
}

/** @brief 項目是否已完成（僅任務；行程恆為未完成顯示） */
inline bool ChecklistItemDone(const checklist_cache_item_t& item) {
    return !checklist_item_is_event(&item) && std::strcmp(item.status, "done") == 0;
}

/**
 * @brief 項目是否屬於指定分頁：0=待辦（行程＋未完成任務）、1=已完成（已完成任務）
 */
inline bool ChecklistItemInTab(const checklist_cache_item_t& item, int tab) {
    return tab == 1 ? ChecklistItemDone(item) : !ChecklistItemDone(item);
}

/** @brief 待辦計數（不含行程）：回傳未完成任務數 */
inline size_t ChecklistPendingTaskCount(const std::vector<checklist_cache_item_t>& items) {
    size_t n = 0;
    for (const auto& item : items) {
        if (!checklist_item_is_event(&item) && std::strcmp(item.status, "done") != 0) {
            ++n;
        }
    }
    return n;
}

/** @brief 裝置端是否應擋下此項目的完成/刪除（行程唯讀） */
inline bool ChecklistActionBlocked(const checklist_cache_item_t& item) {
    return checklist_item_readonly(&item);
}
