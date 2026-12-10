#include <atomic>
#include <cstring>
#include <memory>
#include <utility>
#include <cJSON.h>
#include <esp_log.h>
#include "business/conversation/reading_ai.h"
#include "business/conversation/chat_cloud.h"
#include "business/conversation/reading_ai_url.h"
#include "boards/common/board/board.h"
#include "infra/network/http/api_http.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "ReadingAi";
static constexpr int kAskTimeoutMs = 60000;      // LLM 問答等候上限
static constexpr int kContextTimeoutMs = 15000;  // 上下文暫存等候上限
static constexpr size_t kMaxSelectedBytes = 8000;  // 送出的選取／整頁文字上限
static constexpr size_t kMaxAnswerBytes = 16384;   // 答案文字上限
static std::atomic<bool> s_ask_busy{false};
static std::atomic<bool> s_context_busy{false};

/** @brief 由小智自架位址（sh_ota_url，未遷移時沿用 xz_ota_url）推導問答 API 基底；未設定時回傳空字串。 */
static std::string ReadingAiBaseUrl() {
    return ReadingAiBaseUrlFromXiaozhiOtaUrl(ChatCloudSelfhostOtaUrl());
}

/** @brief 在 UTF-8 邊界截斷：退回連續位元組（10xxxxxx）之前，避免切斷多位元組字。 */
static std::string TruncateUtf8(const std::string& text, size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return text;
    }
    size_t end = max_bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

/** @brief 同步 HTTP JSON POST（比照記憶服務：雙標頭、短時聯網、逾時）。 */
static bool HttpJsonPost(const std::string& url, const std::string& json_body, std::string& body_out,
                         ReadingAiError& error, int timeout_ms) {
    body_out.clear();
    if (url.empty()) {
        error = ReadingAiError::kNotConfigured;
        return false;
    }
    PowerNeedHold hold_net(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        ESP_LOGW(TAG, "operation=http stage=network_ready result=unavailable");
        error = ReadingAiError::kNetwork;
        return false;
    }
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGE(TAG, "operation=http stage=network_interface result=missing");
        error = ReadingAiError::kNetwork;
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        ESP_LOGE(TAG, "operation=http stage=create_client result=failed");
        error = ReadingAiError::kNetwork;
        return false;
    }
    http->SetTimeout(timeout_ms);
    ApiApplyJsonHeaders(http);
    // Device-Id（MAC）由 ApiApplyCommonHeaders 帶上；Client-Id 供伺服器閘門驗證，不得記錄其內容。
    http->SetHeader("Client-Id", Board::GetInstance().GetUuid());
    http->SetContent(std::string(json_body));
    if (!http->Open("POST", url)) {
        ESP_LOGW(TAG, "operation=http stage=open error=%d", http->GetLastError());
        error = ReadingAiError::kNetwork;
        return false;
    }
    const int status = http->GetStatusCode();
    body_out = http->ReadAll();
    http->Close();
    if (status < 200 || status >= 300) {
        ESP_LOGW(TAG, "operation=http stage=response status=%d", status);
        error = ReadingAiError::kServer;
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

static bool ResponseOk(const std::string& body) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    return cJSON_IsObject(root) && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "success"));
}

static bool AskSync(const std::string& question, const std::string& selected_text, const std::string& book,
                    const std::string& person_id, std::shared_ptr<ReadingAiResult> result) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> payload(cJSON_CreateObject(), cJSON_Delete);
    if (payload == nullptr) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    cJSON_AddStringToObject(payload.get(), "question", question.c_str());
    cJSON_AddStringToObject(payload.get(), "selected_text", TruncateUtf8(selected_text, kMaxSelectedBytes).c_str());
    cJSON_AddStringToObject(payload.get(), "book", book.c_str());
    cJSON_AddStringToObject(payload.get(), "person_id", person_id.c_str());
    const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(payload.get()), cJSON_free);
    if (text == nullptr) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    std::string body;
    if (!HttpJsonPost(ReadingAiTextUrl(ReadingAiBaseUrl()), text.get(), body, result->error, kAskTimeoutMs)) {
        return false;
    }
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> document(cJSON_Parse(body.c_str()), cJSON_Delete);
    const cJSON* root = document.get();
    if (!cJSON_IsObject(root)) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "success"))) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    result->answer = TruncateUtf8(JsonString(root, "response"), kMaxAnswerBytes);
    if (result->answer.empty()) {
        result->error = ReadingAiError::kEmpty;
        return false;
    }
    return true;
}

static bool ContextSync(const std::string& selected_text, const std::string& book, const std::string& person_id,
                        std::shared_ptr<ReadingAiResult> result) {
    const std::unique_ptr<cJSON, decltype(&cJSON_Delete)> payload(cJSON_CreateObject(), cJSON_Delete);
    if (payload == nullptr) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    cJSON_AddStringToObject(payload.get(), "selected_text", TruncateUtf8(selected_text, kMaxSelectedBytes).c_str());
    cJSON_AddStringToObject(payload.get(), "book", book.c_str());
    cJSON_AddStringToObject(payload.get(), "person_id", person_id.c_str());
    const std::unique_ptr<char, decltype(&cJSON_free)> text(cJSON_PrintUnformatted(payload.get()), cJSON_free);
    if (text == nullptr) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    std::string body;
    if (!HttpJsonPost(ReadingAiContextUrl(ReadingAiBaseUrl()), text.get(), body, result->error,
                      kContextTimeoutMs)) {
        return false;
    }
    if (!ResponseOk(body)) {
        result->error = ReadingAiError::kServer;
        return false;
    }
    return true;
}

bool ReadingAiConfigured() {
    return !ReadingAiBaseUrl().empty();
}

namespace {

enum class ReadingAiOperation { Ask, Context };

ReadingAiRequest Submit(ReadingAiOperation operation, const std::string& question, const std::string& selected_text,
                        const std::string& book, const std::string& person_id) {
    if (selected_text.empty() || !ReadingAiConfigured()) {
        return {};
    }
    std::atomic<bool>& busy = operation == ReadingAiOperation::Ask ? s_ask_busy : s_context_busy;
    if (busy.exchange(true, std::memory_order_acq_rel)) {
        return {};
    }
    try {
        auto result = std::make_shared<ReadingAiResult>();
        const bool scheduled = TaskExecutor::Schedule(
            [result, operation, question, selected_text, book, person_id]() {
                switch (operation) {
                    case ReadingAiOperation::Ask:
                        result->ok = AskSync(question, selected_text, book, person_id, result);
                        break;
                    case ReadingAiOperation::Context:
                        result->ok = ContextSync(selected_text, book, person_id, result);
                        break;
                }
                if (result->ok) {
                    result->error = ReadingAiError::kNone;
                }
                result->completed.store(true, std::memory_order_release);
                (operation == ReadingAiOperation::Ask ? s_ask_busy : s_context_busy)
                    .store(false, std::memory_order_release);
            },
            TaskDomain::NetworkIo);
        if (scheduled) {
            return result;
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=submit stage=allocate result=no_memory");
    }
    busy.store(false, std::memory_order_release);
    return {};
}

}  // namespace

ReadingAiRequest ReadingAiAskSubmit(const std::string& question, const std::string& selected_text,
                                    const std::string& book, const std::string& person_id) {
    if (question.empty()) {
        return {};
    }
    return Submit(ReadingAiOperation::Ask, question, selected_text, book, person_id);
}

ReadingAiRequest ReadingAiContextSubmit(const std::string& selected_text, const std::string& book,
                                        const std::string& person_id) {
    return Submit(ReadingAiOperation::Context, "", selected_text, book, person_id);
}
