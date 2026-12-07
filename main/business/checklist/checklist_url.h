#pragma once

#include <cstddef>
#include <string>
#include "business/conversation/xiaozhi_url.h"

// 自架清單 API 位址推導（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 清單 API 與小智自架伺服器同主機（同一 Cloudflare Tunnel 主機名稱，
// 以路徑分流）：小智 OTA 位址 https://host/xiaozhi/ota/ 對應清單
// API 基底 https://host/checklist。未設定自架小智位址（使用官方雲端）
// 時回傳空字串，表示清單服務未設定。

/** @brief 取出 URL 的 origin（scheme://host[:port]），格式不合法時回傳空字串 */
inline std::string ChecklistOriginFromUrl(const std::string& url) {
    const size_t scheme_end = url.find("://");
    if (scheme_end == std::string::npos || scheme_end == 0) {
        return {};
    }
    const size_t host_begin = scheme_end + 3;
    if (host_begin >= url.size()) {
        return {};
    }
    const size_t host_end = url.find_first_of("/?#", host_begin);
    if (host_end == host_begin) {
        return {};
    }
    return url.substr(0, host_end == std::string::npos ? url.size() : host_end);
}

/**
 * @brief 由已儲存的小智 OTA 位址推導清單 API 基底位址
 * @param stored NVS 中的 xz_ota_url 原始值（空字串表示未設定自架伺服器）
 * @return 自架位址的 origin + "/checklist"；未設定或不合法時回傳空字串
 */
inline std::string ChecklistBaseUrlFromXiaozhiOtaUrl(const std::string& stored) {
    if (!XiaozhiOtaUrlIsCustom(stored)) {
        return {};
    }
    const std::string origin = ChecklistOriginFromUrl(XiaozhiOtaUrlTrim(stored));
    if (origin.empty()) {
        return {};
    }
    return origin + "/checklist";
}

/** @brief 清單項目 id 是否可安全放入 URL 路徑（英數字、連字號、底線，長度 1..47） */
inline bool ChecklistIdValid(const std::string& id) {
    if (id.empty() || id.size() >= 48) {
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

/** @brief 全部項目列表位址（GET，v2：任務＋今日行程） */
inline std::string ChecklistItemsAllUrl(const std::string& base) {
    return base.empty() ? base : base + "/items/all?v=2";
}

/** @brief 建立待辦位址（POST） */
inline std::string ChecklistItemsCreateUrl(const std::string& base) {
    return base.empty() ? base : base + "/items";
}

/** @brief 單一待辦位址（DELETE）；基底或 id 不合法時回傳空字串 */
inline std::string ChecklistItemUrl(const std::string& base, const std::string& id) {
    if (base.empty() || !ChecklistIdValid(id)) {
        return {};
    }
    return base + "/items/" + id;
}

/** @brief 完成待辦位址（POST .../complete）；基底或 id 不合法時回傳空字串 */
inline std::string ChecklistItemCompleteUrl(const std::string& base, const std::string& id) {
    const std::string item = ChecklistItemUrl(base, id);
    return item.empty() ? item : item + "/complete";
}
