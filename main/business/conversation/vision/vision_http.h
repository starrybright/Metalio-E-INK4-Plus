#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

/**
 * @brief vision 端點 multipart 傳輸（相機拍照與頁面圖整頁問共用）。
 *
 * POST multipart/form-data（question＋可選 book／person_id＋file），
 * 雙標頭 Device-Id（MAC）＋Client-Id（裝置 UUID）供伺服器 WAF 閘門
 * 驗證；token 非空時另帶 Authorization: Bearer（相機路徑的會話
 * 下發 token；頁面圖路由自架基底推導、無 token 來源，傳空字串）。
 * chunked 上傳、回應上限 64KB、整體以 timeout_ms 為期限。
 * 不擲例外；失敗以 stage／status 回報，文案由呼叫端決定。
 */
struct VisionHttpResult {
    bool ok = false;
    int status = 0;              // HTTP 狀態碼，0＝未取得回應
    const char* stage = "init";  // network/connect/upload/response（僅供日誌）
    std::string body;            // 成功時的回應內文
};

VisionHttpResult VisionHttpPostMultipart(const std::string& url, const std::string& token,
                                         const std::string& question, const std::string& book,
                                         const std::string& person_id, const std::string& filename,
                                         const uint8_t* jpeg, size_t jpeg_len, int timeout_ms);
