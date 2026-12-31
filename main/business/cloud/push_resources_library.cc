#include <cerrno>
#include <memory>
#include <new>
#include <esp_log.h>
#include <unistd.h>
#include "business/cloud/push_resources_library.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "infra/storage/sd_file_commit.h"
#include "boards/common/board/board.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "infra/storage/sd_paths.h"
#include "business/cloud/push_resources_parse.h"
#include "business/cloud/push_resources_priv.h"
#include "business/cloud/wallpaper_cloud_library.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/api_http.h"
#include "infra/network/http/http_download_file.h"
#include "sysmgmt/power/policy/power_policy.h"

bool DownloadFont(const CloudPushResource& item, std::string& err_out, CloudDownloadProgressFn on_progress,
                  void* progress_user, DownloadGate* gate, const char* save_path, bool overwrite) {
    err_out.clear();
    PowerNeedHold hold_net(PowerNeed::OtaDownload);
    if (gate != nullptr && gate->IsCancelled()) {
        err_out = LangString_CLOUD_CANCELLED;
        return false;
    }
    if (!Board::GetInstance().EnsureNetworkReady()) {
        err_out = LangString_CLOUD_NET_NOT_READY;
        return false;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        err_out = LangString_CLOUD_NO_SD;
        return false;
    }
    if (!SdEnsureAppLayout()) {
        err_out = LangString_CLOUD_STORAGE_UNAVAIL;
        return false;
    }
    if (item.download_url.empty()) {
        err_out = LangString_CLOUD_NO_DOWNLOAD_URL;
        return false;
    }

    const std::string final_path = save_path != nullptr ? save_path : item.LocalPath();
    if (!IsAllowedFontLocalPath(final_path)) {
        err_out = LangString_CLOUD_PATH_INVALID;
        return false;
    }
    const std::string tmp_path = final_path + ".tmp";

    if (!DownloadHttpToFile(item.download_url.c_str(), tmp_path.c_str(),
                            item.sha256.empty() ? nullptr : item.sha256.c_str(), item.file_size, on_progress,
                            progress_user, err_out, gate)) {
        return false;
    }
    if (gate != nullptr && gate->IsCancelled()) {
        unlink(tmp_path.c_str());
        err_out = LangString_CLOUD_CANCELLED;
        return false;
    }

    const auto commit = SdCommitFile(tmp_path, final_path, overwrite);
    if (commit != SdCommitResult::Ok) {
        err_out = commit == SdCommitResult::Conflict ? LangString_CLOUD_FILE_EXISTS : LangString_CLOUD_SAVE_FAIL;
        unlink(tmp_path.c_str());
        return false;
    }
    ESP_LOGI(kPushResourcesTag, "operation=save_font result=success");
    return true;
}

bool DownloadPushResource(const CloudPushResource& item, std::string& err_out, CloudDownloadProgressFn on_progress,
                          void* progress_user, DownloadGate* gate, const char* save_path,
                          bool overwrite) {
    err_out.clear();
    if (item.type == PushResourceType::kBook) {
        return DownloadCloudBook(ToBookTask(item), err_out, on_progress, progress_user, gate, save_path,
                                 overwrite);
    }
    if (item.type == PushResourceType::kBadge) {
        return DownloadCloudWallpaper(ToWallpaperTask(item), err_out, on_progress, progress_user, gate, save_path,
                                      overwrite);
    }
    if (item.type == PushResourceType::kFont) {
        return DownloadFont(item, err_out, on_progress, progress_user, gate, save_path, overwrite);
    }
    err_out = LangString_CLOUD_UNKNOWN_TYPE;
    return false;
}

CloudResourceOutcome AckPushResourceDownloaded(PushResourceType type, const std::string& task_id,
                                               std::string& err_out, DownloadGate* gate) try {
    err_out.clear();
    if (gate && gate->IsCancelled()) {
        err_out = LangString_CLOUD_CANCELLED;
        return CloudResourceOutcome::Saved;
    }
    // Drive 項目（書/桌布/字型，清單只來自自架 Drive 代理）回執為 no-op：
    // Drive 原檔保留、項目留在清單並顯示已下載標記，絕不走下方上游推送的
    // DELETE 遠端任務流程。只有上游 APP 推送任務才送回執刪除遠端任務；
    // 其端點為空時下方返回 Saved 待補發，不誤連。取消時上方已返回 Saved，
    // 維持待同步可重試的舊語意。
    if (type != PushResourceType::kApp) {
        return CloudResourceOutcome::Acknowledged;
    }
    if (task_id.empty()) {
        err_out = LangString_CLOUD_MISSING_TASK_ID;
        return CloudResourceOutcome::Saved;
    }

    PowerNeedHold hold_net(PowerNeed::OtaDownload);
    if (!Board::GetInstance().EnsureNetworkReady()) {
        err_out = LangString_CLOUD_NET_NOT_READY;
        return CloudResourceOutcome::Saved;
    }

    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        err_out = LangString_CLOUD_NO_NETWORK;
        return CloudResourceOutcome::Saved;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        err_out = LangString_CLOUD_CONN_FAIL;
        return CloudResourceOutcome::Saved;
    }

    DownloadGate::Binding binding(gate, http.get(), true);
    if (!binding) {
        err_out = LangString_CLOUD_CANCELLED;
        return CloudResourceOutcome::Saved;
    }

    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        ESP_LOGE(kPushResourcesTag, "operation=acknowledge_resource stage=create_json result=failed");
        err_out = LangString_CLOUD_JSON_CREATE_FAIL;
        return CloudResourceOutcome::Saved;
    }
    const bool valid = cJSON_AddStringToObject(root, "taskId", task_id.c_str()) != nullptr;
    std::unique_ptr<char, decltype(&cJSON_free)> printed(valid ? cJSON_PrintUnformatted(root) : nullptr, cJSON_free);
    cJSON_Delete(root);
    if (!printed) {
        ESP_LOGE(kPushResourcesTag, "operation=acknowledge_resource stage=serialize_json result=failed");
        err_out = LangString_CLOUD_JSON_SERIALIZE_FAIL;
        return CloudResourceOutcome::Saved;
    }
    std::string body(printed.get());

    const std::string url = ApiPushResourcesUrl();
    if (url.empty()) {
        ESP_LOGI(kPushResourcesTag, "operation=acknowledge_resource result=skipped reason=endpoints_blank");
        return type == PushResourceType::kApp ? CloudResourceOutcome::Saved : CloudResourceOutcome::Acknowledged;
    }
    http->SetTimeout(kPushResourcesHttpTimeoutMs);
    ApiApplyJsonHeaders(http);
    http->SetContent(std::move(body));
    if (!http->Open("DELETE", url)) {
        err_out = LangString_CLOUD_REQUEST_FAIL;
        return CloudResourceOutcome::Saved;
    }

    const int status = http->GetStatusCode();
    const std::string resp = http->ReadAll();
    http->Close();
    const bool app = type == PushResourceType::kApp;
    if (status < 200 || status >= 300) {
        err_out = LangString_CLOUD_REQUEST_FAIL;
        ESP_LOGW(kPushResourcesTag, "operation=acknowledge_resource stage=http status=%d", status);
        if (app && status >= 400 && status < 500 && status != 408 && status != 429) {
            return CloudResourceOutcome::Rejected;
        }
        return CloudResourceOutcome::Saved;
    }

    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> reply(resp.empty() ? nullptr : cJSON_Parse(resp.c_str()), cJSON_Delete);
    const auto* code = cJSON_GetObjectItemCaseSensitive(reply.get(), "code");
    // 普通文件允许空响应，应用任务必须收到明确的成功码。
    if (app ? (!cJSON_IsNumber(code) || code->valuedouble != 0) : (cJSON_IsNumber(code) && code->valueint != 0)) {
        const auto* msg = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply.get(), "msg"));
        err_out = msg && *msg ? msg : LangString_CLOUD_API_ERROR;
        const int value = cJSON_IsNumber(code) ? code->valueint : 0;
        ESP_LOGW(kPushResourcesTag, "operation=acknowledge_resource stage=response result=unconfirmed code=%d", value);
        if (app && value && value != 408 && value != 429 && (value < 500 || value > 599)) {
            return CloudResourceOutcome::Rejected;
        }
        return CloudResourceOutcome::Saved;
    }

    ESP_LOGI(kPushResourcesTag, "operation=acknowledge_resource result=success type=%u", unsigned(type));
    return CloudResourceOutcome::Acknowledged;
} catch (const std::bad_alloc&) {
    err_out.clear();
    ESP_LOGE(kPushResourcesTag, "operation=acknowledge_resource stage=allocate result=no_memory");
    return CloudResourceOutcome::Saved;
}

bool DeletePushResourceLocal(const CloudPushResource& item, std::string& err_out) try {
    // Drive 模式下「刪除」只刪裝置本機檔案，Drive 原檔不受影響。
    err_out.clear();
    const std::string path = item.LocalPath();
    if (path.empty()) {
        err_out = LangString_CLOUD_PATH_INVALID;
        return false;
    }
    SdAccessTransaction transaction;
    if (!transaction) {
        err_out = LangString_CLOUD_STORAGE_UNAVAIL;
        return false;
    }
    if (unlink(path.c_str()) != 0 && errno != ENOENT) {
        ESP_LOGW(kPushResourcesTag, "operation=delete_local result=failed errno=%d", errno);
        err_out = LangString_CLOUD_DELETE_FAIL;
        return false;
    }
    ESP_LOGI(kPushResourcesTag, "operation=delete_local result=success type=%u", unsigned(item.type));
    return true;
} catch (const std::bad_alloc&) {
    err_out = LangString_COMMON_MEMORY_RETRY;
    return false;
}
