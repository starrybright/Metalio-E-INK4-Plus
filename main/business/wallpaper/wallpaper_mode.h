#pragma once

#include <cstdint>

// 壁紙顯示模式（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 舊版韌體以每槽位一個布林 overlay 儲存顯示方式；89.12 起改列舉並新增
// 「全螢幕＋資訊」模式。NVS 同步寫舊布林（僅透明疊加為 true），降版回
// 舊韌體時資訊模式讀作全螢幕，不遺失桌布選擇。

enum class WallpaperDisplayMode : uint8_t {
    Fullscreen = 0,   // 全螢幕桌布
    OverlayAlpha = 1, // 透明桌布（疊加目前介面）
    InfoOverlay = 2,  // 全螢幕＋資訊（僅待機槽位）
};

/** @brief 由 NVS 儲存值推導模式；stored_mode < 0 表示新鍵不存在，改由舊布林推導。 */
inline WallpaperDisplayMode WallpaperModeFromStored(int32_t stored_mode, bool legacy_overlay) {
    if (stored_mode == static_cast<int32_t>(WallpaperDisplayMode::OverlayAlpha)) {
        return WallpaperDisplayMode::OverlayAlpha;
    }
    if (stored_mode == static_cast<int32_t>(WallpaperDisplayMode::InfoOverlay)) {
        return WallpaperDisplayMode::InfoOverlay;
    }
    if (stored_mode == static_cast<int32_t>(WallpaperDisplayMode::Fullscreen)) {
        return WallpaperDisplayMode::Fullscreen;
    }
    // 新鍵不存在或非法值：退回舊布林推導（true→透明疊加、false→全螢幕）。
    return legacy_overlay ? WallpaperDisplayMode::OverlayAlpha : WallpaperDisplayMode::Fullscreen;
}

/** @brief 寫入新模式時同步寫的舊布林值（降版相容）。 */
inline bool WallpaperModeLegacyOverlay(WallpaperDisplayMode mode) {
    return mode == WallpaperDisplayMode::OverlayAlpha;
}

/** @brief 模式是否為透明疊加（既有 overlay 路徑判定）。 */
inline bool WallpaperModeIsOverlayAlpha(WallpaperDisplayMode mode) {
    return mode == WallpaperDisplayMode::OverlayAlpha;
}
