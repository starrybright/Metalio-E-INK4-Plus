#include <atomic>
#include <cstring>
#include <memory>
#include <utility>
#include <cJSON.h>
#include <esp_log.h>
#include "business/conversation/memory_service.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "business/conversation/memory_url.h"
#include "infra/network/http/api_http.h"
#include "infra/storage/settings.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "Memory";
static constexpr int kHttpTimeoutMs = 15000;
static std::atomic<bool> s_busy{false};

/** @brief 由已儲存的小智自架位址推導記憶 API 基底；未設定時回傳空字串。 */
static std::string MemoryBaseUrl() {
    Settings settings("chat_cloud");
    return MemoryBaseUrlFromXiaozhiOtaUrl(settings.GetString("xz_ota_url", ""));
}

/** @brief 同步 HTTP JSON 請求（比照清單服務：雙標頭、短時聯網、逾時 15 秒）。 */
static bool HttpJson(const char* method, const std::string& url, std::string& body_out, std::string& err_out,
                     const std::string* json_body = nullptr) {
    body_out.clear();
    if (url.empty()) {
        ESP_LOGI(TAG, "operation=http method=%s stage=endpoint result=not_configured", method);
        err_out = LangString_TASK_SERVICE_NOT_CONFIGURED;
        return false;
    }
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
    // Device-Id（MAC）由 ApiApplyCommonHeaders 帶上；Client-Id 供伺服器閘門驗證，不得記錄其內容。
    http->SetHeader("Client-Id", Board::GetInstance().GetUuid());
    if (json_body != nullptr) {
        http->SetContent(std::string(*json_body));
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
        err_out = LangString_TASK_REQUEST_FAIL;
        return false;
    }
    return true;
}

static std::string JsonString(const cJSON* object, const char* key) {
    const cJSON* value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (cJSON_IsString(value) && value->valuestring != nullptr) {
        return value->valuestring;
    }
    return {};
}

static bool FetchMemorySync(const std::string& person_id, PersonMemoryInfo& out, std::string& error) {
    std::string body;
    if (!HttpJson("GET", MemoryGetUrl(MemoryBaseUrl(), person_id), body, error)) {
        return false;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    if (!cJSON_IsObject(root)) {
        error = LangString_TASK_DATA_FORMAT_ERR;
        return false;
    }
    out.summary = JsonString(root, "summary");
    out.last_topic = JsonString(root, "last_topic");
    out.updated_at = JsonString(root, "updated_at");
    out.found = !out.summary.empty() || !out.last_topic.empty() || !out.updated_at.empty();
    return true;
}

static bool FetchTopicsSync(std::map<std::string, std::string>& out, std::string& error) {
    std::string body;
    if (!HttpJson("GET", MemoryListUrl(MemoryBaseUrl()), body, error)) {
        return false;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    const cJSON* persons = cJSON_IsObject(root) ? cJSON_GetObjectItemCaseSensitive(root, "persons") : nullptr;
    if (!cJSON_IsObject(persons)) {
        error = LangString_TASK_DATA_FORMAT_ERR;
        return false;
    }
    out.clear();
    const cJSON* entry = nullptr;
    cJSON_ArrayForEach(entry, persons) {
        if (entry->string == nullptr || !cJSON_IsObject(entry)) {
            continue;
        }
        const std::string topic = JsonString(entry, "last_topic");
        if (!topic.empty()) {
            out[entry->string] = topic;
        }
    }
    return true;
}

static bool ClearMemorySync(const std::string& person_id, std::string& error) {
    if (!MemoryPersonIdValid(person_id) || person_id == "guest") {
        error = LangString_TASK_INVALID;
        return false;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> payload(cJSON_CreateObject(), cJSON_Delete);
    cJSON_AddStringToObject(payload.get(), "person_id", person_id.c_str());
    const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(payload.get()), cJSON_free);
    if (text == nullptr) {
        error = LangString_TASK_INVALID;
        return false;
    }
    const std::string json_body = text.get();
    std::string body;
    if (!HttpJson("POST", MemoryClearUrl(MemoryBaseUrl()), body, error, &json_body)) {
        return false;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    const cJSON* ok = cJSON_IsObject(root) ? cJSON_GetObjectItemCaseSensitive(root, "ok") : nullptr;
    if (!cJSON_IsTrue(ok)) {
        error = LangString_TASK_REQUEST_FAIL;
        return false;
    }
    return true;
}

bool MemoryServiceConfigured() {
    return !MemoryBaseUrl().empty();
}

namespace {

enum class MemoryOperation { Fetch, Topics, Clear };

MemoryRequest Submit(MemoryOperation operation, const std::string& person_id) {
    if ((operation == MemoryOperation::Fetch || operation == MemoryOperation::Clear) &&
        !MemoryPersonIdValid(person_id)) {
        return {};
    }
    if (s_busy.exchange(true, std::memory_order_acq_rel)) {
        return {};
    }
    try {
        auto result = std::make_shared<MemoryResult>();
        const bool scheduled = TaskExecutor::Schedule(
            [result, operation, person_id]() {
                std::string error;
                switch (operation) {
                    case MemoryOperation::Fetch:
                        result->ok = FetchMemorySync(person_id, result->info, error);
                        break;
                    case MemoryOperation::Topics:
                        result->ok = FetchTopicsSync(result->topics, error);
                        break;
                    case MemoryOperation::Clear:
                        result->ok = ClearMemorySync(person_id, error);
                        break;
                }
                std::snprintf(result->error, sizeof(result->error), "%s", error.c_str());
                result->completed.store(true, std::memory_order_release);
                s_busy.store(false, std::memory_order_release);
            },
            TaskDomain::NetworkIo);
        if (scheduled) {
            return result;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=submit stage=allocate result=no_memory");
    }
    s_busy.store(false, std::memory_order_release);
    return {};
}

}  // namespace

MemoryRequest MemoryFetchSubmit(const std::string& person_id) {
    return Submit(MemoryOperation::Fetch, person_id);
}

MemoryRequest MemoryTopicsSubmit() {
    return Submit(MemoryOperation::Topics, "");
}

MemoryRequest MemoryClearSubmit(const std::string& person_id) {
    return Submit(MemoryOperation::Clear, person_id);
}
