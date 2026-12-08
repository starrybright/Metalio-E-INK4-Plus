#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// 桌布清單呈現策略：有內容就不顯示 loading（stale-while-revalidate），清單未變不重建。

/** @brief 目前 files 是否持有 list_page 的可顯示內容（可能是背景重掃中的舊內容）。 */
inline bool WallpaperListHasContent(int loaded_page, int list_page) {
    return loaded_page >= 0 && loaded_page == list_page;
}

/** @brief 是否應以「載入中…」取代畫面：僅限載入中且無可顯示內容。 */
inline bool WallpaperListShowLoading(bool loading, bool has_content) {
    return loading && !has_content;
}

/** @brief 格狀頁已呈現且視覺簽名未變時保留畫面，不清屏重畫。 */
inline bool WallpaperListKeepGrid(bool has_content, bool grid_current) {
    return has_content && grid_current;
}

/** @brief 內層圖片的同心圓角半徑：外框半徑減邊框寬，下限 0，避免方角蓋住外框弧線。 */
inline int WallpaperInnerRadius(int outer_radius, int border) {
    const int inner = outer_radius - border;
    return inner > 0 ? inner : 0;
}

struct WallpaperListEntryKey {
    const char* path = nullptr;  // 檔案路徑，僅用於比對
    uint64_t bytes = 0;          // 檔案大小
    int64_t mtime = 0;           // 修改時間
};

/** @brief 兩份清單是否完全相同（路徑＋大小＋mtime＋順序一致）。 */
inline bool WallpaperListEntriesUnchanged(const WallpaperListEntryKey* old_entries, size_t old_count,
                                          const WallpaperListEntryKey* new_entries, size_t new_count) {
    if (old_count != new_count) {
        return false;
    }
    if (old_count == 0) {
        return true;
    }
    if (old_entries == nullptr || new_entries == nullptr) {
        return false;
    }
    for (size_t i = 0; i < old_count; ++i) {
        const auto& a = old_entries[i];
        const auto& b = new_entries[i];
        if (a.path == nullptr || b.path == nullptr || std::strcmp(a.path, b.path) != 0 || a.bytes != b.bytes ||
            a.mtime != b.mtime) {
            return false;
        }
    }
    return true;
}
