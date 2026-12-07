#pragma once

#include <string>
#include "business/checklist/checklist_url.h"

// 分人記憶管理 API 位址推導（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 與清單 API 相同：記憶 API 與小智自架伺服器同主機（同一 Cloudflare
// Tunnel 主機名稱，路徑分流 /memory/*）。未設定自架小智位址時回傳
// 空字串，表示記憶服務未設定（UI 顯示離線提示，不阻擋選人）。

/** @brief 由已儲存的小智 OTA 位址推導記憶 API 基底位址（origin + "/memory"） */
inline std::string MemoryBaseUrlFromXiaozhiOtaUrl(const std::string& stored) {
    if (!XiaozhiOtaUrlIsCustom(stored)) {
        return {};
    }
    const std::string origin = ChecklistOriginFromUrl(XiaozhiOtaUrlTrim(stored));
    if (origin.empty()) {
        return {};
    }
    return origin + "/memory";
}

/** @brief person_id 是否可安全放入 URL 查詢字串（英數字、連字號、底線，1..32） */
inline bool MemoryPersonIdValid(const std::string& id) {
    if (id.empty() || id.size() > 32) {
        return false;
    }
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

/** @brief 取得單一人員記憶位址（GET）；基底或 id 不合法時回傳空字串 */
inline std::string MemoryGetUrl(const std::string& base, const std::string& person_id) {
    if (base.empty() || !MemoryPersonIdValid(person_id)) {
        return {};
    }
    return base + "/get?person_id=" + person_id;
}

/** @brief 全體人員上次話題清單位址（GET） */
inline std::string MemoryListUrl(const std::string& base) {
    return base.empty() ? base : base + "/list";
}

/** @brief 清除單一人員記憶位址（POST，body 為 JSON） */
inline std::string MemoryClearUrl(const std::string& base) {
    return base.empty() ? base : base + "/clear";
}
