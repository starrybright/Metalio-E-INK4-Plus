#pragma once

#include <string>
#include "business/checklist/checklist_url.h"

// 閱讀問 AI API 位址推導（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 與清單／記憶 API 相同：文字問答與閱讀上下文交接皆與小智自架伺服器
// 同主機（同一 Cloudflare Tunnel 主機名稱，路徑分流 /mcp/*）。未設定
// 自架小智位址時回傳空字串，表示服務未設定（UI 顯示提示，不送出）。
// 伺服器端點由另一路建置；裝置端照此合約實作。
//   POST /mcp/text/explain   {question, selected_text, book, person_id}
//                             -> {"success": true, "response": "<答案文字>"}
//   POST /mcp/reading-context {selected_text, book, person_id}
//                             -> {"success": true}（暫存後由該次語音會話首輪帶入）

/** @brief 由已儲存的小智 OTA 位址推導閱讀問答 API 基底位址（origin + "/mcp"） */
inline std::string ReadingAiBaseUrlFromXiaozhiOtaUrl(const std::string& stored) {
    if (!XiaozhiOtaUrlIsCustom(stored)) {
        return {};
    }
    const std::string origin = ChecklistOriginFromUrl(XiaozhiOtaUrlTrim(stored));
    if (origin.empty()) {
        return {};
    }
    return origin + "/mcp";
}

/** @brief 純文字問答位址（POST，body 為 JSON）；基底為空時回傳空字串 */
inline std::string ReadingAiTextUrl(const std::string& base) {
    return base.empty() ? base : base + "/text/explain";
}

/** @brief 閱讀上下文暫存位址（POST，body 為 JSON）；基底為空時回傳空字串 */
inline std::string ReadingAiContextUrl(const std::string& base) {
    return base.empty() ? base : base + "/reading-context";
}

/**
 * @brief 頁面圖整頁問答位址（POST multipart question+file）；基底為空時回傳空字串。
 *
 * 與相機 vision 同一端點（/mcp/vision/explain），但位址由自架基底
 * 推導，不依賴語音會話下發的 vision 設定——閱讀選單入口不在會話內。
 */
inline std::string ReadingAiVisionUrl(const std::string& base) {
    return base.empty() ? base : base + "/vision/explain";
}
