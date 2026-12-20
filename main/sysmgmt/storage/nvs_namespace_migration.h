#pragma once

#include <cstdint>

// NVS 命名空間改名遷移（純邏輯、無 ESP-IDF 相依，可主機測試）。
//
// 上游 v2.0.94 把語言／對話偏好依產品版本分開保存：
//   ui         -> ui_global（GLOBAL）/ ui_cn（CN）
//   chat_cloud -> chat_cloud_gl（GLOBAL）/ chat_cloud_cn（CN）
// 我方既有裝置的值都在舊命名空間，若不遷移，升級後語言與
// provider/xz_ota_url/sh_* 會退回預設。遷移規則：舊有值、新無值
// 才複製；舊值保留不刪（降版仍可用）。新值已存在（已遷移、已在
// 新版設定過、或恢復原廠寫入的預設）一律不覆寫。
//
// 開機引導防攔截：setup_done 只存在新命名空間。既有裝置升級時
// setup_done 不存在，但語言／provider 等既有設定存在，應自動標記
// 完成，避免現有裝置被 onboarding 攔下；全新裝置（無既有設定）
// 與恢復原廠後（setup_done 已被寫入 -1）不自動標記。

/** @brief 遷移鍵的 NVS 編碼型別（與 Settings 寫入型別一致）。 */
enum class NvsMigrationKind : uint8_t {
    Int32,  // provider、setup_done
    UInt8,  // 布爾開關（Settings::SetBool 存 u8）
    String, // language、xz_ota_url、sh_ota_url
};

/** @brief 一個待遷移鍵；counts_as_existing 表示其存在即視為既有裝置設定。 */
struct NvsMigrationKey {
    const char* key;
    NvsMigrationKind kind;
    bool counts_as_existing;
};

// ui 命名空間的已知鍵（setup_done 為新版新增，不在遷移清單）。
inline constexpr NvsMigrationKey kUiMigrationKeys[] = {
    {"language", NvsMigrationKind::String, true},
};

// chat_cloud 命名空間的已知鍵。sh_migrated 不在 user_config 欄位表，
// 但必須一併複製，否則切回小智的使用者會被再次遷移到自架。
inline constexpr NvsMigrationKey kChatCloudMigrationKeys[] = {
    {"provider", NvsMigrationKind::Int32, true},
    {"xz_ota_url", NvsMigrationKind::String, true},
    {"sh_ota_url", NvsMigrationKind::String, true},
    {"xz_tts", NvsMigrationKind::UInt8, false},
    {"yx_tts", NvsMigrationKind::UInt8, false},
    {"sh_tts", NvsMigrationKind::UInt8, false},
    {"sh_migrated", NvsMigrationKind::UInt8, false},
};

/** @brief 單一鍵的遷移處置。 */
enum class NvsMigrationAction : uint8_t {
    SkipNoSource,     // 舊命名空間無此鍵：無可複製
    SkipTargetExists, // 新命名空間已有值：不覆寫
    Copy,             // 舊有值、新無值：複製
};

inline NvsMigrationAction NvsMigrationDecide(bool source_exists, bool target_exists) {
    if (!source_exists) {
        return NvsMigrationAction::SkipNoSource;
    }
    return target_exists ? NvsMigrationAction::SkipTargetExists : NvsMigrationAction::Copy;
}

/**
 * @brief 是否自動標記 setup_done=0（完成）。
 * @param setup_done_present 新命名空間已有 setup_done 鍵（0 完成／-1 未完成皆算）。
 * @param has_existing_config 舊或新命名空間已有語言／provider／自架位址等設定。
 */
inline bool NvsSetupDoneShouldAutoMark(bool setup_done_present, bool has_existing_config) {
    return !setup_done_present && has_existing_config;
}
