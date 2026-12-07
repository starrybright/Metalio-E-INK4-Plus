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

bool AckPushResourceDownloaded(const CloudPushResource& item, std::string& err_out, DownloadGate* gate) {
    // Drive 模式：下載回執為 no-op，Drive 原檔保留，項目留在清單並顯示已下載標記。
    (void)item;
    err_out.clear();
    if (gate && gate->IsCancelled()) {
        err_out = LangString_CLOUD_CANCELLED;
        return false;
    }
    return true;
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
