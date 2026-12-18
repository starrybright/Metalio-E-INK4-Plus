#pragma once

#include <string>
#include "business/checklist/checklist_url.h"

// 有聲書（聽書）自架 API 位址推導（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 與清單 API 相同：有聲書 API 與小智自架伺服器同主機（同一 Cloudflare
// Tunnel 主機名稱，路徑分流 /audiobook/*）。上游公開版三個端點常數為空
// 字串；改由小智自架 OTA 位址推導。未設定自架位址時回傳空字串，表示
// 有聲書服務未設定（呼叫端維持原「端點不可用」錯誤行為）。

/** @brief 由已儲存的小智 OTA 位址推導有聲書 API 基底位址（origin + "/audiobook"） */
inline std::string AudiobookBaseUrlFromXiaozhiOtaUrl(const std::string& stored) {
    if (!XiaozhiOtaUrlIsCustom(stored)) {
        return {};
    }
    const std::string origin = ChecklistOriginFromUrl(XiaozhiOtaUrlTrim(stored));
    if (origin.empty()) {
        return {};
    }
    return origin + "/audiobook";
}

/** @brief 音色清單位址（GET）；基底不合法時回傳空字串 */
inline std::string AudiobookVoicesUrl(const std::string& base) {
    return base.empty() ? base : base + "/voices";
}

/** @brief 試聽位址（POST）；基底不合法時回傳空字串 */
inline std::string AudiobookPreviewUrl(const std::string& base) {
    return base.empty() ? base : base + "/preview";
}

/**
 * @brief 合成 WebSocket 位址：https 基底改 wss、http 改 ws，其餘原樣接 "/ws"。
 * @note 基底來自 AudiobookBaseUrlFromXiaozhiOtaUrl，scheme 必為 http/https；
 *       大小寫不敏感比對，其餘部分（主機、埠）原樣保留。
 */
inline std::string AudiobookWsUrl(const std::string& base) {
    if (base.empty()) {
        return {};
    }
    const auto starts_with_ci = [&base](const char* scheme, size_t length) {
        if (base.size() < length) {
            return false;
        }
        for (size_t i = 0; i < length; ++i) {
            char c = base[i];
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
            if (c != scheme[i]) {
                return false;
            }
        }
        return true;
    };
    if (starts_with_ci("https://", 8)) {
        return "wss://" + base.substr(8) + "/ws";
    }
    if (starts_with_ci("http://", 7)) {
        return "ws://" + base.substr(7) + "/ws";
    }
    return {};
}
