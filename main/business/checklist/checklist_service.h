#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#include "checklist_cache.h"

using ChecklistItem = checklist_cache_item_t;

enum class ChecklistOperation {
    Refresh, // 拉取完整待办
    Delete, // 删除指定条目
    Complete, // 完成指定条目
};

struct ChecklistResult {
    ChecklistOperation operation = ChecklistOperation::Refresh; // 本次操作
    bool batch = false; // 批量操作保留独立重试和汇总语义
    std::atomic<bool> completed{false}; // 发布后可读取以下结果字段
    int succeeded = 0; // 成功数量，空列表刷新成功也记为1
    int failed = 0; // 失败数量
    char error[80] = {}; // 可展示的错误说明
};

using ChecklistRequest = std::shared_ptr<const ChecklistResult>; // 页面只读结果，离页不终止在途操作

/**
 * @brief 提交待办操作，同一时刻只执行一个请求。
 * @param ids 更新对象；刷新时为空，单项操作仅传一个ID。
 * @param batch 批量更新启用原有重试和部分成功处理。
 * @return 返回只读结果引用；忙碌、参数无效或启动失败返回空。
 */
ChecklistRequest ChecklistSubmit(ChecklistOperation operation, std::vector<std::string> ids = {}, bool batch = false);

/** @brief 查询待办能力是否有在途请求，不依赖页面存在。 */
bool ChecklistIsBusy();

/** @brief 在已联网的启动线程同步更新共享缓存，与异步请求共用互斥和提交逻辑。 */
bool ChecklistSyncCache();

/** @brief 是否已設定自架清單服務（小智自架位址可推導出清單 API 基底）。 */
bool ChecklistServiceConfigured();

/**
 * @brief 同步建立待辦（供語音工具呼叫），成功後刷新共享緩存。
 * @param title 待辦標題，不可為空
 * @param plan_date 計劃日期 YYYY-MM-DD，可空
 * @param plan_time 計劃時間 HH:MM，可空；有時間時伺服器建立行事曆行程
 * @param end_time 結束時間 HH:MM，可空；透傳 planEndTime（建行程時生效）
 * @param created_event_out 非空時寫入是否建立為行程（true=行程、false=待辦）
 * @param error_out 失敗時寫入可展示的錯誤說明
 */
bool ChecklistCreateItem(const std::string& title, const std::string& plan_date, const std::string& plan_time,
                         const std::string& end_time, bool* created_event_out, std::string& error_out);

/**
 * @brief 同步拉取待辦並以 JSON 陣列文字回傳（供語音工具呼叫），同時刷新共享緩存。
 * @param json_out 成功時寫入 [{"id","title","planDate","planTime","status"}]
 * @param error_out 失敗時寫入可展示的錯誤說明
 */
bool ChecklistFetchItemsText(std::string& json_out, std::string& error_out);

/** @brief 同步完成指定待辦（供語音工具呼叫），成功後更新共享緩存。 */
bool ChecklistCompleteItem(const std::string& id, std::string& error_out);

/** @brief 同步刪除指定待辦（供語音工具呼叫），成功後更新共享緩存。 */
bool ChecklistDeleteItem(const std::string& id, std::string& error_out);
