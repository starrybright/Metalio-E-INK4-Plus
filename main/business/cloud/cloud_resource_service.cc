#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <mutex>
#include <utility>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include "cloud_resource_service.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "CloudResources";
static std::mutex s_mutex;
static std::weak_ptr<CloudResourceRequest> s_request; // 执行闭包持有工作，等待冲突时允许接收者放弃

static void DownloadProgress(int percent, void* context) {
    auto* request = static_cast<CloudResourceRequest*>(context);
    request->progress.percent.store(std::clamp(percent, 0, 100), std::memory_order_release);
    if (percent >= 100) {
        request->progress.verifying.store(true);
    }
}

static bool ResolveDestination(const CloudPushResource& item, CloudSaveChoice choice,
                               std::string& path, bool& conflict) {
    conflict = false;
    path = item.LocalPath();
    struct stat info{};
    const int found = stat(path.c_str(), &info);
    if (found == 0 && choice == CloudSaveChoice::kAsk) {
        conflict = true;
        return false;
    }
    if (found != 0 && errno != ENOENT) {
        return false;
    }
    if (found == 0 && choice == CloudSaveChoice::kReplace && !S_ISREG(info.st_mode)) {
        return false;
    }
    if (found != 0 || choice != CloudSaveChoice::kKeepBoth) {
        return true;
    }
    const size_t slash = path.find_last_of('/');
    const size_t dot = path.find_last_of('.');
    const size_t split = dot != std::string::npos && dot > slash + 1 ? dot : path.size();
    const std::string stem = path.substr(0, split), extension = path.substr(split);
    for (unsigned n = 1; n <= 9999; ++n) {
        path = stem + "-" + std::to_string(n) + extension;
        if (path.size() - slash - 1 > SD_FILE_NAME_MAX_BYTES) {
            return false;
        }
        if (stat(path.c_str(), &info) != 0) {
            return errno == ENOENT;
        }
    }
    return false;
}

static void AcknowledgeResource(CloudResourceRequest& request) {
    const auto& resource = request.resource;
    // Drive 項目（非 app）的回執在 AckPushResourceDownloaded 內為 no-op，
    // 不會刪 Drive 原檔；只有上游 APP 推送任務才送 DELETE 回執。
    // 首次确认不随离页取消。仅普通文件的手动确认保留一次重试。
    auto* gate = request.operation == CloudResourceOperation::Acknowledge ? &request.gate : nullptr;
    std::string error;
    request.outcome = AckPushResourceDownloaded(resource.type, resource.task_id, error, gate);
    if (gate && resource.type != PushResourceType::kApp && request.outcome == CloudResourceOutcome::Saved &&
        !gate->IsCancelled()) {
        vTaskDelay(pdMS_TO_TICKS(400));
        request.outcome = AckPushResourceDownloaded(resource.type, resource.task_id, error, gate);
    }
    if (request.outcome == CloudResourceOutcome::Saved && !request.gate.IsCancelled()) {
        ESP_LOGW(TAG, "operation=download stage=ack result=failed action=keep_file");
        if (gate) {
            std::snprintf(request.error, sizeof(request.error), "%s",
                          error.empty() ? LangString_CLOUD_SYNC_FAIL : error.c_str());
        }
    }
}

static bool InstallApp(CloudResourceRequest& request, CloudSaveChoice choice, std::string& error) {
    const auto& resource = request.resource;
    AppStoreItem item;
    item.app_id = resource.resource_id;
    item.installed_name.swap(request.conflict_directory);
    std::vector<AppStoreItem> installed;
    if (!AppStoreScan(installed, error, &item)) {
        request.conflict_version.clear();
        return false;
    }
    if (choice == CloudSaveChoice::kSkip) {
        return !installed.empty() && installed.front().app_id == item.app_id &&
               installed.front().version == request.conflict_version;
    }
    item.installed_name.swap(request.conflict_directory);
    item.id = resource.release_id;
    item.version = resource.version;
    item.sha256 = resource.sha256;
    item.size = static_cast<size_t>(resource.file_size);
    return AppStoreInstall(request.store_server, item, installed, error, request.gate.CancelFlag(),
                           request.progress, &request.conflict_version);
}

static bool RunDownload(CloudResourceRequest& request, CloudSaveChoice choice) {
    if (request.gate.IsCancelled()) {
        return false;
    }
    std::string error;
    const bool app = request.resource.type == PushResourceType::kApp;
    bool saved = false;
    std::string destination; // 一般檔案的實際落盤路徑，app 安裝不使用
    if (app) {
        saved = InstallApp(request, choice, error);
        if (choice != CloudSaveChoice::kSkip && !request.conflict_version.empty()) {
            return true;
        }
    } else if (choice == CloudSaveChoice::kSkip) {
        request.outcome = CloudResourceOutcome::Skipped;
        return false;
    } else {
        SdAccessTransaction transaction;
        bool conflict = false;
        if (!transaction || !ResolveDestination(request.resource, choice, destination, conflict)) {
            if (conflict) {
                return true;
            }
            error = LangString_CLOUD_SAVE_FAIL;
            ESP_LOGE(TAG, "operation=download stage=destination result=failed errno=%d", errno);
        } else {
            saved = DownloadPushResource(request.resource, error, DownloadProgress, &request, &request.gate,
                                         destination.c_str(), choice == CloudSaveChoice::kReplace);
        }
    }
    if (!saved) {
        if (!request.gate.IsCancelled() && error != LangString_CLOUD_CANCELLED) {
            std::snprintf(request.error, sizeof(request.error), "%s",
                          error.empty() ? LangString_CLOUD_DOWNLOAD_FAIL : error.c_str());
            ESP_LOGW(TAG, "operation=download stage=%s result=failed", app ? "install" : "save");
        }
        return false;
    }
    request.saved_path = destination;
    // 文件已提交或用户已确认保留现有应用，随后取消仍需处理回执
    // （Drive 項目回執為 no-op，見 AckPushResourceDownloaded）。
    request.stage.store(CloudResourceStage::Syncing, std::memory_order_release);
    request.outcome = CloudResourceOutcome::Saved;
    AcknowledgeResource(request);
    return false;
}

static void RunRequest(const CloudResourceRequestPtr& request, CloudSaveChoice choice) {
    bool conflict = false;
    {
        PowerNeedHold network(PowerNeed::OtaDownload);
        request->stage.store(CloudResourceStage::Running, std::memory_order_release);
        try {
            if (!request->gate.IsCancelled()) {
                if (request->operation == CloudResourceOperation::Fetch) {
                    std::string error;
                    if (!FetchPushResources(request->items, error, &request->gate) && !request->gate.IsCancelled()) {
                        std::snprintf(request->error, sizeof(request->error), "%s",
                                      error.empty() ? LangString_CLOUD_SYNC_FAIL : error.c_str());
                        ESP_LOGW(TAG, "operation=fetch result=failed");
                    }
                } else if (request->operation == CloudResourceOperation::Download) {
                    conflict = RunDownload(*request, choice);
                } else {
                    AcknowledgeResource(*request);
                }
            }
        } catch (const std::bad_alloc&) {
            std::snprintf(request->error, sizeof(request->error), "%s", LangString_COMMON_MEMORY_RETRY);
            ESP_LOGE(TAG, "operation=run kind=%u stage=allocate result=no_memory", unsigned(request->operation));
        }
    }
    if (conflict) {
        request->stage.store(CloudResourceStage::Conflict, std::memory_order_release);
        if (!request->gate.IsCancelled()) {
            return;
        }
    }
    request->stage.store(CloudResourceStage::Finished, std::memory_order_release);
}

static bool ScheduleRequest(const CloudResourceRequestPtr& request, CloudSaveChoice choice) {
    // 应用安装与商店共用串行网络通道，避免并发安装，并满足安装流程的栈需求。
    const bool file_download = request->operation == CloudResourceOperation::Download &&
                               request->resource.type != PushResourceType::kApp;
    const auto domain = file_download ? TaskDomain::Transfer : TaskDomain::NetworkIo;
    return TaskExecutor::Schedule([request, choice] { RunRequest(request, choice); }, domain);
}

static CloudResourceRequestPtr SubmitRequest(CloudResourceRequestPtr request) {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto previous = s_request.lock();
    if (previous && previous->Stage() != CloudResourceStage::Finished) {
        return {};
    }
    if (!ScheduleRequest(request, CloudSaveChoice::kAsk)) {
        ESP_LOGW(TAG, "operation=submit kind=%u stage=schedule result=rejected", unsigned(request->operation));
        return {};
    }
    s_request = request;
    return request;
}

CloudResourceRequestPtr CloudFetchResources() try {
    return SubmitRequest(std::make_shared<CloudResourceRequest>());
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=fetch stage=submit result=no_memory");
    return {};
}

CloudResourceRequestPtr CloudTransferResource(const CloudPushResource& resource, bool saved) try {
    auto request = std::make_shared<CloudResourceRequest>();
    request->operation = saved ? CloudResourceOperation::Acknowledge : CloudResourceOperation::Download;
    request->resource = resource;
    if (!saved && resource.type == PushResourceType::kApp) {
        // 网络通道使用 PSRAM 栈，不能访问 NVS，须在提交线程读取地址。
        request->store_server = AppStoreConfiguredServer();
    }
    return SubmitRequest(std::move(request));
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=transfer stage=submit result=no_memory");
    return {};
}

bool CloudResolveSaveConflict(const CloudResourceRequestPtr& request, CloudSaveChoice choice) {
    if (!request || request->operation != CloudResourceOperation::Download || choice == CloudSaveChoice::kAsk ||
        choice > CloudSaveChoice::kSkip || request->gate.IsCancelled() ||
        (request->resource.type == PushResourceType::kApp && choice == CloudSaveChoice::kKeepBoth)) {
        return false;
    }
    auto expected = CloudResourceStage::Conflict;
    if (!request->stage.compare_exchange_strong(expected, CloudResourceStage::Queued, std::memory_order_acq_rel)) {
        return false;
    }
    try {
        if (ScheduleRequest(request, choice)) {
            return true;
        }
        ESP_LOGW(TAG, "operation=resolve_conflict stage=schedule result=rejected action=keep_conflict");
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=resolve_conflict stage=submit result=no_memory");
    }
    request->stage.store(CloudResourceStage::Conflict, std::memory_order_release);
    if (request->gate.IsCancelled()) {
        request->stage.store(CloudResourceStage::Finished, std::memory_order_release);
    }
    return false;
}

void CloudCancelResourceRequest(const CloudResourceRequestPtr& request) try {
    if (!request || request->Stage() == CloudResourceStage::Finished) {
        return;
    }
    request->gate.RequestCancel();
    auto expected = CloudResourceStage::Conflict;
    if (request->stage.compare_exchange_strong(expected, CloudResourceStage::Finished, std::memory_order_acq_rel)) {
        return;
    }
    if (request->Stage() != CloudResourceStage::Finished &&
        !TaskExecutor::Schedule([request] { request->gate.AbortBoundHttp(); }, TaskDomain::Cleanup)) {
        ESP_LOGW(TAG, "operation=cancel stage=abort_submit result=rejected action=retain_cancel_until_timeout");
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=cancel stage=allocate result=no_memory action=retain_cancel_until_timeout");
}

bool CloudResourcesBusy() {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto request = s_request.lock();
    return request && request->Stage() != CloudResourceStage::Finished;
}
