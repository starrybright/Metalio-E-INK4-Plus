#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <string>

/**
 * @brief 分人記憶管理服務（第 3 期）：經家中伺服器 memory 端點
 * 讀取/清除分人記憶與上次話題。
 *
 * 比照清單服務模式：Submit 回傳 shared result，背景執行緒完成後
 * 以 completed 旗標發布結果，UI 以 lv_timer 輪詢讀取（business 層
 * 不直接碰 LVGL）。同一時刻只執行一個請求。
 * 服務未設定（未填自架小智位址）或連線失敗時 ok=false，
 * UI 顯示離線提示即可，不阻擋選人與對話。
 */
struct PersonMemoryInfo {
    bool found = false;  // 伺服器有此人員的記憶
    std::string summary;
    std::string last_topic;
    std::string updated_at;
};

struct MemoryResult {
    std::atomic<bool> completed{false};  // 發布後可讀取以下欄位
    bool ok = false;
    PersonMemoryInfo info;                       // Fetch 結果
    std::map<std::string, std::string> topics;   // Topics 結果（person_id → last_topic）
    char error[96] = {};                         // 可展示的錯誤說明
};

using MemoryRequest = std::shared_ptr<const MemoryResult>;

/** @brief 記憶服務是否已設定（自架小智位址存在） */
bool MemoryServiceConfigured();

/** @brief 提交取得單一人員記憶（GET /memory/get）；忙碌或參數無效回傳空 */
MemoryRequest MemoryFetchSubmit(const std::string& person_id);

/** @brief 提交取得全體人員上次話題（GET /memory/list） */
MemoryRequest MemoryTopicsSubmit();

/** @brief 提交清除單一人員記憶（POST /memory/clear）；呼叫端須先取得使用者確認 */
MemoryRequest MemoryClearSubmit(const std::string& person_id);
