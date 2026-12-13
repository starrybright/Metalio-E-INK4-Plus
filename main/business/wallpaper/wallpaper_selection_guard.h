#pragma once

#include <cstdint>

// 桌布選擇保護（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 2026-12-13 實機 bug：已設待機桌布＋資訊卡，切換閱讀封面選項後待機
// 變回經典貓待機。查證出三條會弄丟選擇的路徑，本檔集中判定、
// wallpaper_active 與 user_config 共用，避免各處自行決定清除：
// 1. hydrate 時檔案暫時不可用（SD 掛載競態）永久清除 NVS 選擇，
//    且清除動作經鏡像同步把 JSON 檔名也洗成空字串，無法還原。
// 2. 鏡像 fresh 同步不匯出待寫（dirty）欄位，卻以舊 JSON 匯入覆寫 NVS。
// 3. JSON 檔名為空字串（舊鏡像）匯入時覆寫 NVS 現行選擇。

/** @brief hydrate 遇到選擇狀態時的處置。 */
enum class WallpaperHydrateAction : uint8_t {
    UseSelection = 0,  // 檔名合法且檔案存在：正常使用
    KeepSelection,     // 檔案暫時不可用或檔名不合法：保留 NVS 選擇，顯示退回
    ClearSelection,    // 僅使用者明確清除／刪檔時
};

/** @brief hydrate 判定：檔案不可用絕不永久清除使用者選擇。 */
inline WallpaperHydrateAction WallpaperHydrateDecide(bool name_present, bool name_valid, bool file_available,
                                                    bool explicit_clear) {
    if (explicit_clear) {
        return WallpaperHydrateAction::ClearSelection;
    }
    if (!name_present) {
        return WallpaperHydrateAction::KeepSelection;
    }
    if (name_valid && file_available) {
        return WallpaperHydrateAction::UseSelection;
    }
    // 檔案暫時不可用（掛載競態、卡片暫離）或檔名不合法：保留選擇，
    // 檔案回來後下次 hydrate 自動恢復；顯示層退回經典待機即可。
    return WallpaperHydrateAction::KeepSelection;
}

/** @brief 鏡像 JSON 與 NVS 桌布檔名不一致時的處置。 */
enum class WallpaperMirrorNameAction : uint8_t {
    ImportJson = 0,   // JSON 有檔名：匯入 NVS（受害選擇自動還原路徑）
    KeepNvsBackfill,  // JSON 缺鍵或空字串、NVS 有選擇：保留 NVS 並回填 JSON
    NoSelection,      // 兩邊皆無選擇
};

/** @brief 鏡像檔名判定：空 JSON 不得覆寫非空 NVS 選擇。 */
inline WallpaperMirrorNameAction WallpaperMirrorNameDecide(bool json_present, bool json_empty, bool nvs_empty) {
    if (json_present && !json_empty) {
        return WallpaperMirrorNameAction::ImportJson;
    }
    if (!nvs_empty) {
        return WallpaperMirrorNameAction::KeepNvsBackfill;
    }
    return WallpaperMirrorNameAction::NoSelection;
}

/** @brief fresh 同步是否匯出欄位：待寫變更優先於舊 JSON，不得被匯入洗掉。 */
inline bool WallpaperMirrorShouldExport(bool created, bool restoring, bool missing_key, bool seed_scope, bool dirty) {
    return created || restoring || missing_key || seed_scope || dirty;
}
