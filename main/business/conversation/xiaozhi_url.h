#pragma once

#include <cstddef>
#include <string>

// Pure Xiaozhi OTA endpoint helpers (no ESP-IDF dependencies; host-testable
// via tools/conversation/test_xiaozhi_url.cc).

/** @brief 小智官方雲端 OTA 位址，未設定自架伺服器時使用 */
inline constexpr const char* kXiaozhiDefaultOtaUrl = "https://api.tenclass.net/xiaozhi/ota/";

/** @brief 自架伺服器位址長度上限（不含結尾 NUL），與 NVS 儲存緩衝一致 */
inline constexpr size_t kXiaozhiOtaUrlMaxLength = 255;

/** @brief 去除位址前後 ASCII 空白（空白、Tab、CR、LF） */
inline std::string XiaozhiOtaUrlTrim(const std::string& input) {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    size_t begin = 0;
    size_t end = input.size();
    while (begin < end && is_space(input[begin])) {
        ++begin;
    }
    while (end > begin && is_space(input[end - 1])) {
        --end;
    }
    return input.substr(begin, end - begin);
}

/**
 * @brief 檢查小智 OTA 位址是否可接受（輸入須先 Trim）
 * @note 須為 http:// 或 https:// 開頭、總長 10..255、主機部分非空，
 *       且不含空白、控制字元或非 ASCII 字元。空字串視為「未設定」，
 *       由呼叫端另外處理，不在此判定為有效位址。
 */
inline bool XiaozhiOtaUrlValid(const std::string& url) {
    if (url.size() < 10 || url.size() > kXiaozhiOtaUrlMaxLength) {
        return false;
    }
    const auto scheme_length = [&url]() -> size_t {
        const auto starts_with = [&url](const char* scheme, size_t length) {
            if (url.size() < length) {
                return false;
            }
            for (size_t i = 0; i < length; ++i) {
                char c = url[i];
                if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>(c - 'A' + 'a');
                }
                if (c != scheme[i]) {
                    return false;
                }
            }
            return true;
        };
        if (starts_with("https://", 8)) {
            return 8;
        }
        if (starts_with("http://", 7)) {
            return 7;
        }
        return 0;
    }();
    if (scheme_length == 0) {
        return false;
    }
    // 主機部分：scheme 後到第一個 '/'、'?' 或 '#' 之前，須非空。
    size_t host_end = scheme_length;
    while (host_end < url.size() && url[host_end] != '/' && url[host_end] != '?' && url[host_end] != '#') {
        ++host_end;
    }
    if (host_end == scheme_length) {
        return false;
    }
    for (const unsigned char c : url) {
        if (c <= 0x20 || c == 0x7F || c >= 0x80) {
            return false;
        }
    }
    return true;
}

/** @brief 取得實際生效的小智 OTA 位址：已儲存的有效自架位址，否則官方雲端 */
inline std::string XiaozhiEffectiveOtaUrl(const std::string& stored) {
    const std::string trimmed = XiaozhiOtaUrlTrim(stored);
    return XiaozhiOtaUrlValid(trimmed) ? trimmed : std::string(kXiaozhiDefaultOtaUrl);
}

/** @brief 已儲存位址是否為自架伺服器（有效且不同於官方雲端） */
inline bool XiaozhiOtaUrlIsCustom(const std::string& stored) {
    const std::string trimmed = XiaozhiOtaUrlTrim(stored);
    return XiaozhiOtaUrlValid(trimmed) && trimmed != kXiaozhiDefaultOtaUrl;
}

// --- 小智自架服務商（2.0.89.7）：遷移判定與位址選擇（純邏輯，主機可測） ---

/** @brief 服務商編號：與 ChatCloudProvider 列舉一致（純邏輯層以整數傳遞）。 */
inline constexpr int kProviderBaiwen = 0;
inline constexpr int kProviderXiaozhi = 1;
inline constexpr int kProviderYunxin = 2;
inline constexpr int kProviderXiaozhiSelfhost = 3;

/**
 * @brief 是否需要把「小智＋自架位址」遷移為「小智自架」服務商。
 * @note 僅在尚未遷移、目前服務商為小智、且 xz_ota_url 為有效自架位址時成立；
 *       官方雲端（空位址或官方預設）不遷移。遷移成功後以旗標記住，只做一次，
 *       使用者日後主動切回小智不會被再次遷移。
 */
inline bool SelfhostMigrationNeeded(int stored_provider, const std::string& xz_ota_url, bool already_migrated) {
    if (already_migrated || stored_provider != kProviderXiaozhi) {
        return false;
    }
    return XiaozhiOtaUrlIsCustom(xz_ota_url);
}

/**
 * @brief 自架相關服務（記憶/清單/Drive/天氣/韌體查詢）推導位址用的已儲存 OTA 位址。
 * @note 優先用小智自架位址 sh_ota_url（有效時取 Trim 後值）；否則沿用舊 xz_ota_url
 *       原始值（未遷移裝置相容，下游 *FromXiaozhiOtaUrl 會再驗證）。
 */
inline std::string SelfhostStoredOtaUrl(const std::string& sh_ota_url, const std::string& xz_ota_url) {
    const std::string trimmed = XiaozhiOtaUrlTrim(sh_ota_url);
    return XiaozhiOtaUrlValid(trimmed) ? trimmed : xz_ota_url;
}
