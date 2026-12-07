#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <cJSON.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "checklist_service.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "business/checklist/checklist_cache.h"
#include "business/checklist/checklist_model.h"
#include "business/checklist/checklist_parse.h"
#include "business/checklist/checklist_url.h"
#include "business/conversation/chat_cloud.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/settings.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "Checklist";
static constexpr int kHttpTimeoutMs = 15000;
static constexpr int kMaxItems = CHECKLIST_CACHE_MAX_ITEMS;
static std::atomic<bool> s_busy{false}; // 包括启动同步和异步操作

/** @brief 由小智自架位址（sh_ota_url，未遷移時沿用 xz_ota_url）推導清單 API 基底；未設定時回傳空字串。 */
static std::string ChecklistBaseUrl() {
    return ChecklistBaseUrlFromXiaozhiOtaUrl(ChatCloudSelfhostOtaUrl());
}

/** @brief 同步操作的忙碌互斥：取得失敗回傳 false，解構時自動釋放。 */
struct ChecklistBusyGuard {
    bool acquired = false;
    ChecklistBusyGuard() : acquired(!s_busy.exchange(true, std::memory_order_acq_rel)) {}
    ~ChecklistBusyGuard() {
        if (acquired) {
            s_busy.store(false, std::memory_order_release);
        }
    }
    ChecklistBusyGuard(const ChecklistBusyGuard&) = delete;
    ChecklistBusyGuard& operator=(const ChecklistBusyGuard&) = delete;
};

static bool ParseItemsJson(const std::string& body, std::vector<ChecklistItem>& out, bool& stale,
                           std::string& err) {
    ChecklistParseResult parsed = ChecklistParseItemsJson(body);
    switch (parsed.error) {
        case ChecklistParseError::None:
            out = std::move(parsed.items);
            stale = parsed.stale;
            return true;
        case ChecklistParseError::ParseFail:
            err = LangString_TASK_PARSE_FAIL;
            return false;
        case ChecklistParseError::DataFormat:
            err = LangString_TASK_DATA_FORMAT_ERR;
            return false;
        case ChecklistParseError::ApiError:
            err = parsed.server_msg.empty() ? LangString_TASK_API_ERROR : parsed.server_msg;
            return false;
    }
    err = LangString_TASK_API_ERROR;
    return false;
}

static bool HttpJson(const char* method, const std::string& url, std::string& body_out, std::string& err_out,
                     const std::string* json_body = nullptr) {
    body_out.clear();
    if (url.empty()) {
        ESP_LOGI(TAG, "operation=http method=%s stage=endpoint result=not_configured", method);
        err_out = LangString_TASK_SERVICE_NOT_CONFIGURED;
        return false;
    }
    // 短时联网：等 WiFi → 请求；返回后 Release，WiFi 板可再 pause
    PowerNeedHold hold_net(PowerNeed::OtaDownload);

    if (!Board::GetInstance().EnsureNetworkReady()) {
        ESP_LOGW(TAG, "operation=http method=%s stage=network_ready result=unavailable", method);
        err_out = LangString_TASK_NET_NOT_READY;
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGE(TAG, "operation=http method=%s stage=network_interface result=missing", method);
        err_out = LangString_TASK_NO_NETWORK;
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        ESP_LOGE(TAG, "operation=http method=%s stage=create_client result=failed", method);
        err_out = LangString_TASK_CONN_FAIL;
        return false;
    }
    http->SetTimeout(kHttpTimeoutMs);
    if (json_body != nullptr) {
        ApiApplyJsonHeaders(http);
    } else {
        ApiApplyCommonHeaders(http);
    }
    // 與小智連線相同的裝置識別標頭：Device-Id（MAC）由 ApiApplyCommonHeaders 帶上，
    // Client-Id（硬體亂數 UUID）供自架伺服器閘門驗證，不得記錄其內容。
    http->SetHeader("Client-Id", Board::GetInstance().GetUuid());
    if (json_body != nullptr) {
        http->SetContent(std::string(*json_body));
    } else if (method != nullptr && (std::strcmp(method, "POST") == 0 || std::strcmp(method, "PUT") == 0)) {
        // 空 POST/PUT 必须 SetContent("")，否则 HttpClient 走 chunked 且不发结束块，服务端一直等 body
        http->SetContent(std::string());
    }
    if (!http->Open(method, url)) {
        ESP_LOGW(TAG, "operation=http method=%s stage=open error=%d", method, http->GetLastError());
        err_out = LangString_TASK_REQUEST_FAIL;
        return false;
    }
    const int status = http->GetStatusCode();
    body_out = http->ReadAll();
    http->Close();
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "operation=http method=%s stage=response status=%d", method, status);
        err_out = body_out.empty() ? ("HTTP " + std::to_string(status)) : LangString_TASK_REQUEST_FAIL;
        return false;
    }
    return true;
}

static bool FetchChecklist(std::vector<ChecklistItem>& out, bool& stale, std::string& error) {
    std::string body;
    if (!HttpJson("GET", ChecklistItemsAllUrl(ChecklistBaseUrl()), body, error)) {
        return false;
    }
    if (!ParseItemsJson(body, out, stale, error)) {
        ESP_LOGE(TAG, "operation=fetch stage=response result=invalid");
        return false;
    }
    return true;
}

static bool UpdateChecklist(const char* id, ChecklistOperation operation, std::string& error) {
    error.clear();
    if (!id || !*id) {
        error = LangString_TASK_INVALID;
        return false;
    }
    if (checklist_cache_is_readonly(id)) {
        // 行程唯讀：裝置端先擋下（伺服器另回 400 readonly 雙保險）
        error = LangString_TASK_EVENT_READONLY;
        return false;
    }
    const bool complete = operation == ChecklistOperation::Complete;
    const char* fallback = complete ? LangString_TASK_COMPLETE_FAIL : LangString_TASK_DELETE_FAIL;
    const std::string base = ChecklistBaseUrl();
    std::string body;
    if (!HttpJson(complete ? "POST" : "DELETE",
                  complete ? ChecklistItemCompleteUrl(base, id) : ChecklistItemUrl(base, id), body, error)) {
        return false;
    }
    if (body.empty()) {
        return true;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const bool ok = cJSON_IsObject(root) && cJSON_IsNumber(code) && code->valueint == 0;
    if (!ok) {
        const cJSON* message = cJSON_GetObjectItemCaseSensitive(root, "msg");
        error = cJSON_IsString(message) ? message->valuestring : fallback;
        ESP_LOGE(TAG, "operation=update stage=response complete=%d result=invalid", complete);
    }
    return ok;
}

static void SortChecklistItems(std::vector<ChecklistItem>& items) {
    // 排序權威在伺服器（行程全天→定時、任務逾期組時間序）；裝置端只做穩定分區保險
    ChecklistSortForDisplay(items);
}

static void RunChecklistRequest(const std::shared_ptr<ChecklistResult>& result, std::vector<std::string>& ids) {
    try {
        if (result->operation == ChecklistOperation::Refresh) {
            PowerNeedHold hold(PowerNeed::OtaDownload);
            std::vector<ChecklistItem> items;
            std::string error;
            bool stale = false;
            if (FetchChecklist(items, stale, error)) {
                SortChecklistItems(items);
                if (checklist_cache_replace_ex(items.data(), items.size(), stale)) {
                    result->succeeded = 1;
                } else {
                    error = LangString_COMMON_MEMORY_RETRY;
                }
            }
            if (result->succeeded == 0) {
                result->failed = 1;
                strlcpy(result->error, error.c_str(), sizeof(result->error));
            }
        } else {
            // 批量请求持有整批网络占用，单项请求沿用HTTP层的作用域占用。
            std::optional<PowerNeedHold> batch_hold;
            if (result->batch) {
                batch_hold.emplace(PowerNeed::OtaDownload);
            }
            if (result->batch && !Board::GetInstance().EnsureNetworkReady()) {
                ESP_LOGW(TAG, "operation=batch stage=network_ready result=unavailable");
                result->failed = static_cast<int>(ids.size());
                strlcpy(result->error, LangString_TASK_NET_NOT_READY, sizeof(result->error));
            } else {
                for (size_t i = 0; i < ids.size(); ++i) {
                    std::string error;
                    bool ok = UpdateChecklist(ids[i].c_str(), result->operation, error);
                    if (!ok && result->batch) {
                        vTaskDelay(pdMS_TO_TICKS(400));
                        Board::GetInstance().EnsureNetworkReady();
                        error.clear();
                        ok = UpdateChecklist(ids[i].c_str(), result->operation, error);
                    }
                    if (ok) {
                        // 将成功ID移到已处理前缀，避免再分配一份批量结果数组。
                        if (static_cast<size_t>(result->succeeded) != i) {
                            ids[result->succeeded] = std::move(ids[i]);
                        }
                        ++result->succeeded;
                    } else {
                        ++result->failed;
                        if (result->error[0] == '\0') {
                            strlcpy(result->error, error.c_str(), sizeof(result->error));
                        }
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        result->failed = result->operation == ChecklistOperation::Refresh ? 1 :
                             static_cast<int>(ids.size()) - result->succeeded;
        strlcpy(result->error, LangString_COMMON_MEMORY_RETRY, sizeof(result->error));
        ESP_LOGE(TAG, "operation=run stage=allocate result=no_memory");
    }
    if (result->operation != ChecklistOperation::Refresh) {
        for (int i = 0; i < result->succeeded; ++i) {
            checklist_cache_apply_action(ids[i].c_str(), result->operation == ChecklistOperation::Delete);
        }
    }
    result->completed.store(true, std::memory_order_release);
    s_busy.store(false, std::memory_order_release);
}

ChecklistRequest ChecklistSubmit(ChecklistOperation operation, std::vector<std::string> ids, bool batch) {
    if (operation != ChecklistOperation::Refresh && operation != ChecklistOperation::Delete &&
        operation != ChecklistOperation::Complete) {
        return {};
    }
    if (operation == ChecklistOperation::Refresh) {
        if (!ids.empty() || batch) {
            return {};
        }
    } else if (ids.empty() || ids.size() > kMaxItems || (!batch && ids.size() != 1)) {
        return {};
    }
    for (const auto& id : ids) {
        if (id.empty() || id.size() >= CHECKLIST_CACHE_ID_LEN) {
            return {};
        }
        if (checklist_cache_is_readonly(id.c_str())) {
            return {};  // 行程唯讀：完成/刪除不受理
        }
    }
    if (s_busy.exchange(true, std::memory_order_acq_rel)) {
        return {};
    }
    try {
        auto result = std::make_shared<ChecklistResult>();
        result->operation = operation;
        result->batch = batch;
        if (TaskExecutor::Schedule([result, ids = std::move(ids)]() mutable {
                RunChecklistRequest(result, ids);
            }, TaskDomain::NetworkIo)) {
            return result;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=submit stage=allocate result=no_memory");
    }
    s_busy.store(false, std::memory_order_release);
    return {};
}

bool ChecklistIsBusy() {
    return s_busy.load(std::memory_order_acquire);
}

bool ChecklistSyncCache() {
    if (!Board::GetInstance().IsNetworkReady() || s_busy.exchange(true, std::memory_order_acq_rel)) {
        return false;
    }
    try {
        auto result = std::make_shared<ChecklistResult>();
        std::vector<std::string> ids;
        RunChecklistRequest(result, ids);
        return result->succeeded != 0;
    } catch (const std::bad_alloc&) {
        s_busy.store(false, std::memory_order_release);
        ESP_LOGE(TAG, "operation=sync_cache stage=allocate result=no_memory");
        return false;
    }
}

bool ChecklistServiceConfigured() {
    return !ChecklistBaseUrl().empty();
}

/** @brief 拉取完整清單、排序並寫入共享緩存；呼叫端須已持有忙碌互斥。 */
static bool RefreshCacheFromServer(std::vector<ChecklistItem>& items, std::string& error) {
    bool stale = false;
    if (!FetchChecklist(items, stale, error)) {
        return false;
    }
    SortChecklistItems(items);
    if (!checklist_cache_replace_ex(items.data(), items.size(), stale)) {
        error = LangString_COMMON_MEMORY_RETRY;
        return false;
    }
    return true;
}

bool ChecklistCreateItem(const std::string& title, const std::string& plan_date, const std::string& plan_time,
                         const std::string& end_time, bool* created_event_out, std::string& error_out) {
    error_out.clear();
    if (created_event_out != nullptr) {
        *created_event_out = false;
    }
    if (title.empty()) {
        error_out = LangString_TASK_INVALID;
        return false;
    }
    ChecklistBusyGuard guard;
    if (!guard.acquired) {
        error_out = LangString_TASK_PLEASE_WAIT;
        return false;
    }
    try {
        const std::string request_body = ChecklistBuildCreatePayload(title, plan_date, plan_time, end_time);
        if (request_body.empty()) {
            error_out = LangString_COMMON_MEMORY_RETRY;
            return false;
        }
        std::string body;
        if (!HttpJson("POST", ChecklistItemsCreateUrl(ChecklistBaseUrl()), body, error_out, &request_body)) {
            return false;
        }
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(document.get(), "code");
        if (!cJSON_IsNumber(code) || code->valueint != 0) {
            const cJSON* message = cJSON_GetObjectItemCaseSensitive(document.get(), "msg");
            error_out = cJSON_IsString(message) && message->valuestring != nullptr ? message->valuestring
                                                                                    : LangString_TASK_API_ERROR;
            ESP_LOGE(TAG, "operation=create stage=response result=invalid");
            return false;
        }
        if (created_event_out != nullptr) {
            const cJSON* data = cJSON_GetObjectItemCaseSensitive(document.get(), "data");
            const cJSON* kind = cJSON_GetObjectItemCaseSensitive(data, "kind");
            *created_event_out = cJSON_IsString(kind) && kind->valuestring != nullptr &&
                                 std::strcmp(kind->valuestring, "event") == 0;
        }
        // 建立成功後刷新緩存，讓清單頁與待機頁立即看到新項目；刷新失敗不推翻建立結果。
        std::vector<ChecklistItem> items;
        std::string refresh_error;
        if (!RefreshCacheFromServer(items, refresh_error)) {
            ESP_LOGW(TAG, "operation=create stage=refresh_cache result=failed");
        }
        return true;
    } catch (const std::bad_alloc&) {
        error_out = LangString_COMMON_MEMORY_RETRY;
        ESP_LOGE(TAG, "operation=create stage=allocate result=no_memory");
        return false;
    }
}

bool ChecklistFetchItemsText(std::string& json_out, std::string& error_out) {
    json_out.clear();
    error_out.clear();
    ChecklistBusyGuard guard;
    if (!guard.acquired) {
        error_out = LangString_TASK_PLEASE_WAIT;
        return false;
    }
    try {
        std::vector<ChecklistItem> items;
        if (!RefreshCacheFromServer(items, error_out)) {
            return false;
        }
        const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> array(cJSON_CreateArray(), cJSON_Delete);
        if (array == nullptr) {
            error_out = LangString_COMMON_MEMORY_RETRY;
            return false;
        }
        for (const auto& item : items) {
            std::unique_ptr<cJSON, decltype(&cJSON_Delete)> entry(cJSON_CreateObject(), cJSON_Delete);
            if (entry == nullptr || cJSON_AddStringToObject(entry.get(), "id", item.id) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "title", item.title) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "planDate", item.plan_date) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "planTime", item.plan_time) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "status", item.status) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "kind",
                                        checklist_item_is_event(&item) ? "event" : "task") == nullptr ||
                cJSON_AddBoolToObject(entry.get(), "readonly", checklist_item_readonly(&item)) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "meta", item.meta) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "endTime", item.end_time) == nullptr ||
                cJSON_AddStringToObject(entry.get(), "calendar", item.calendar) == nullptr ||
                !cJSON_AddItemToArray(array.get(), entry.get())) {
                error_out = LangString_COMMON_MEMORY_RETRY;
                return false;
            }
            entry.release();
        }
        const std::unique_ptr<char, decltype(&cJSON_free)> printed(cJSON_PrintUnformatted(array.get()), cJSON_free);
        if (printed == nullptr) {
            error_out = LangString_COMMON_MEMORY_RETRY;
            return false;
        }
        json_out = printed.get();
        return true;
    } catch (const std::bad_alloc&) {
        error_out = LangString_COMMON_MEMORY_RETRY;
        ESP_LOGE(TAG, "operation=list stage=allocate result=no_memory");
        return false;
    }
}

static bool ChecklistUpdateItemSync(const std::string& id, ChecklistOperation operation, std::string& error_out) {
    error_out.clear();
    if (!ChecklistIdValid(id)) {
        error_out = LangString_TASK_INVALID;
        return false;
    }
    ChecklistBusyGuard guard;
    if (!guard.acquired) {
        error_out = LangString_TASK_PLEASE_WAIT;
        return false;
    }
    try {
        if (!UpdateChecklist(id.c_str(), operation, error_out)) {
            return false;
        }
        checklist_cache_apply_action(id.c_str(), operation == ChecklistOperation::Delete);
        return true;
    } catch (const std::bad_alloc&) {
        error_out = LangString_COMMON_MEMORY_RETRY;
        ESP_LOGE(TAG, "operation=update_sync stage=allocate result=no_memory");
        return false;
    }
}

bool ChecklistCompleteItem(const std::string& id, std::string& error_out) {
    return ChecklistUpdateItemSync(id, ChecklistOperation::Complete, error_out);
}

bool ChecklistDeleteItem(const std::string& id, std::string& error_out) {
    return ChecklistUpdateItemSync(id, ChecklistOperation::Delete, error_out);
}
