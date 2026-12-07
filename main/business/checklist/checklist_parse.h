#pragma once

#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <cJSON.h>
#include "business/checklist/checklist_cache.h"

// 清單 API 回應解析（v2：任務＋行程；相容 v1 僅任務回應）。
// 純解析邏輯只依賴 cJSON，可主機測試；錯誤以種類回報，
// 由服務層對映在地化文案。

enum class ChecklistParseError {
    None,
    ParseFail,   // JSON 解析失敗
    ApiError,    // code != 0（msg_out 帶伺服器訊息，可能為空）
    DataFormat,  // data 非陣列
};

struct ChecklistParseResult {
    ChecklistParseError error = ChecklistParseError::None;
    std::string server_msg;  // ApiError 時的伺服器 msg（可能為空）
    bool stale = false;      // 伺服器以舊快照回退（v2 頂層 stale）
    std::vector<checklist_cache_item_t> items;
};

/** @brief 解析 GET /checklist/items/all?v=2 回應（v1 回應亦可解析，行程欄位缺省為任務） */
inline ChecklistParseResult ChecklistParseItemsJson(const std::string& body) {
    ChecklistParseResult result;
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    cJSON* root = document.get();
    if (root == nullptr) {
        result.error = ChecklistParseError::ParseFail;
        return result;
    }
    cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    if (!cJSON_IsNumber(code) || code->valueint != 0) {
        cJSON* msg = cJSON_GetObjectItemCaseSensitive(root, "msg");
        if (cJSON_IsString(msg) && msg->valuestring != nullptr) {
            result.server_msg = msg->valuestring;
        }
        result.error = ChecklistParseError::ApiError;
        return result;
    }
    cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (!cJSON_IsArray(data)) {
        result.error = ChecklistParseError::DataFormat;
        return result;
    }
    cJSON* stale = cJSON_GetObjectItemCaseSensitive(root, "stale");
    result.stale = cJSON_IsBool(stale) && cJSON_IsTrue(stale);

    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, data) {
        if (!cJSON_IsObject(it) || result.items.size() >= CHECKLIST_CACHE_MAX_ITEMS) {
            continue;
        }
        cJSON* id = cJSON_GetObjectItemCaseSensitive(it, "id");
        cJSON* title = cJSON_GetObjectItemCaseSensitive(it, "title");
        if (!cJSON_IsString(id) || id->valuestring == nullptr || !cJSON_IsString(title) ||
            title->valuestring == nullptr) {
            continue;
        }
        checklist_cache_item_t item{};
        strlcpy(item.id, id->valuestring, sizeof(item.id));
        strlcpy(item.title, title->valuestring, sizeof(item.title));

        cJSON* plan_date = cJSON_GetObjectItemCaseSensitive(it, "planDate");
        if (cJSON_IsString(plan_date) && plan_date->valuestring != nullptr) {
            strlcpy(item.plan_date, plan_date->valuestring, sizeof(item.plan_date));
        }
        cJSON* plan_time = cJSON_GetObjectItemCaseSensitive(it, "planTime");
        if (cJSON_IsString(plan_time) && plan_time->valuestring != nullptr) {
            strlcpy(item.plan_time, plan_time->valuestring, sizeof(item.plan_time));
        }
        cJSON* status = cJSON_GetObjectItemCaseSensitive(it, "status");
        if (cJSON_IsString(status) && status->valuestring != nullptr) {
            strlcpy(item.status, status->valuestring, sizeof(item.status));
        } else {
            strlcpy(item.status, "pending", sizeof(item.status));
        }
        cJSON* kind = cJSON_GetObjectItemCaseSensitive(it, "kind");
        item.kind = (cJSON_IsString(kind) && kind->valuestring != nullptr &&
                     std::strcmp(kind->valuestring, "event") == 0)
                        ? CHECKLIST_KIND_EVENT
                        : CHECKLIST_KIND_TASK;
        cJSON* readonly = cJSON_GetObjectItemCaseSensitive(it, "readonly");
        item.readonly = cJSON_IsBool(readonly) && cJSON_IsTrue(readonly);
        cJSON* meta = cJSON_GetObjectItemCaseSensitive(it, "meta");
        if (cJSON_IsString(meta) && meta->valuestring != nullptr) {
            strlcpy(item.meta, meta->valuestring, sizeof(item.meta));
        }
        cJSON* end_time = cJSON_GetObjectItemCaseSensitive(it, "endTime");
        if (cJSON_IsString(end_time) && end_time->valuestring != nullptr) {
            strlcpy(item.end_time, end_time->valuestring, sizeof(item.end_time));
        }
        cJSON* calendar = cJSON_GetObjectItemCaseSensitive(it, "calendar");
        if (cJSON_IsString(calendar) && calendar->valuestring != nullptr) {
            strlcpy(item.calendar, calendar->valuestring, sizeof(item.calendar));
        }
        result.items.push_back(item);
    }
    return result;
}

/**
 * @brief 組建立項目請求 JSON（供語音工具與主機測試共用）
 * @param end_time 結束時間 HH:MM，可空；非空時寫入 planEndTime 透傳伺服器
 * @return JSON 文字；分配失敗回傳空字串
 */
inline std::string ChecklistBuildCreatePayload(const std::string& title, const std::string& plan_date,
                                               const std::string& plan_time, const std::string& end_time) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> payload(cJSON_CreateObject(), cJSON_Delete);
    if (payload == nullptr || cJSON_AddStringToObject(payload.get(), "title", title.c_str()) == nullptr ||
        (!plan_date.empty() && cJSON_AddStringToObject(payload.get(), "planDate", plan_date.c_str()) == nullptr) ||
        (!plan_time.empty() && cJSON_AddStringToObject(payload.get(), "planTime", plan_time.c_str()) == nullptr) ||
        (!end_time.empty() && cJSON_AddStringToObject(payload.get(), "planEndTime", end_time.c_str()) == nullptr)) {
        return {};
    }
    const std::unique_ptr<char, decltype(&cJSON_free)> printed(cJSON_PrintUnformatted(payload.get()), cJSON_free);
    return printed == nullptr ? std::string() : std::string(printed.get());
}
