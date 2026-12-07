#pragma once

#include <mutex>
#include <string>
#include "business/conversation/person_store_core.h"

/**
 * @brief 對話人員設定的 NVS 持久層與本次工作階段人員狀態。
 *
 * 人員清單、預設對話與訪客開關存 NVS 命名空間 "person" 的單一字串；
 * v1 不進 UserConfig SD 鏡像（後續考量，避免鏡像欄位擴充風險）。
 * 目前人員（current）僅為執行期狀態：進對話依預設解析，選人後更新。
 */
class PersonStore {
public:
    static PersonStore& GetInstance();

    /** @brief 讀取快照（已載入時直接回傳） */
    PersonStoreCore Snapshot();

    /** @brief 以新核心狀態覆寫並寫入 NVS；寫入失敗回傳 false（記憶體狀態仍更新） */
    bool Save(const PersonStoreCore& core);

    /** @brief 進對話時解析目前人員：固定預設直接用預設；每次詢問先以預設占位，選人後更新 */
    void BeginEntry();

    /** @brief 選人完成（人員 ID 或 guest）；回傳解析後的協定 person_id */
    std::string SelectCurrent(const std::string& person_id);

    /** @brief 目前工作階段要送給伺服器的 person_id */
    std::string CurrentProtocolPersonId();

    /** @brief 目前人員 ID（guest 或人員 ID；未選人時為解析後預設） */
    std::string CurrentPersonId();

private:
    PersonStore() = default;
    void EnsureLoadedLocked();

    std::mutex mutex_;
    bool loaded_ = false;
    PersonStoreCore core_;
    std::string current_id_;  // 空表示尚未選人（解析時回退預設）
};
