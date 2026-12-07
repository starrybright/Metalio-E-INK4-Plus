#pragma once

#include <cstddef>
#include <string>
#include "business/conversation/xiaozhi_url.h"

// 自架 Drive 代理位址推導（純函式、無 ESP-IDF 相依，可主機測試）。
//
// Drive 代理與小智自架伺服器同主機（同一 Cloudflare Tunnel 主機名稱，
// 以路徑分流）：小智 OTA 位址 https://host/xiaozhi/ota/ 對應 Drive
// 代理基底 https://host/drive。未設定自架小智位址（使用官方雲端）
// 時回傳空字串，表示 Drive 服務未設定。

/** @brief 取出 URL 的 origin（scheme://host[:port]），格式不合法時回傳空字串 */
inline std::string DriveOriginFromUrl(const std::string& url) {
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
 * @brief 由已儲存的小智 OTA 位址推導 Drive 代理基底位址
 * @param stored NVS 中的 xz_ota_url 原始值（空字串表示未設定自架伺服器）
 * @return 自架位址的 origin + "/drive"；未設定或不合法時回傳空字串
 */
inline std::string DriveBaseUrlFromXiaozhiOtaUrl(const std::string& stored) {
    if (!XiaozhiOtaUrlIsCustom(stored)) {
        return {};
    }
    const std::string origin = DriveOriginFromUrl(XiaozhiOtaUrlTrim(stored));
    if (origin.empty()) {
        return {};
    }
    return origin + "/drive";
}

/** @brief Drive 資源清單位址（POST）；基底為空時回傳空字串 */
inline std::string DriveListUrl(const std::string& base) {
    return base.empty() ? base : base + "/list";
}
