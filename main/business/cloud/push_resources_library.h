#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "business/cloud/book_cloud_library.h"

enum class PushResourceType : uint8_t {
    kUnknown = 0,
    kBook = 1,
    kBadge = 2,
    kFont = 3,
    kApp = 4,
};

enum class CloudResourceOutcome : uint8_t { Pending, Saved, Acknowledged, Rejected, Skipped };

struct CloudPushResource {
    PushResourceType type = PushResourceType::kUnknown;
    std::string task_id;
    std::string resource_id;      // 资源标识，应用任务使用应用标识
    std::string name;             // 列表展示名（接口 name）
    std::string download_url;     // 下载 URL
    uint64_t file_size = 0;       // 文件大小
    std::string sha256;           // 校验
    std::string format;           // 格式
    std::string status;           // converting/ready/failed；舊項目可無（視為 ready）
    uint64_t page_count = 0;      // 轉換包頁數（伺服器填）
    uint64_t progress_done = 0;   // 轉換進度已完成頁數（progressDone）
    uint64_t progress_total = 0;  // 轉換進度總頁數（progressTotal，0=未知/排隊）
    std::string status_reason;    // failed 原因 token（statusReason），顯示時在地化
    std::string release_id;       // 应用固定版本标识，仅应用任务使用
    std::string version;          // 应用版本号，仅应用任务使用

    /** @brief 获取当前语言的文件类型标签 */
    const char* TypeLabel() const;

    /** @brief 本地落盘路径 */
    std::string LocalPath() const;
};

/** @brief 拉取推送资源列表 */
bool FetchPushResources(std::vector<CloudPushResource>& out, std::string& err_out, DownloadGate* gate = nullptr);

/** @brief 下载单条推送资源 */
bool DownloadPushResource(const CloudPushResource& item, std::string& err_out,
                          CloudDownloadProgressFn on_progress = nullptr, void* progress_user = nullptr,
                          DownloadGate* gate = nullptr, const char* save_path = nullptr, bool overwrite = false);

/**
 * @brief 确认推送任务，返回已确认、已失效或已保存待补发。
 *
 * Drive 項目（書/桌布/字型，清單只來自自架 Drive 代理）回執為 no-op：
 * 直接返回 Acknowledged，Drive 原檔保留、項目留在清單，絕不送上游
 * 推送的 DELETE 遠端任務流程。只有上游 APP 推送任務才走該流程
 * （端點為空時返回 Saved 待補發，不誤連）。
 */
CloudResourceOutcome AckPushResourceDownloaded(PushResourceType type, const std::string& task_id,
                                               std::string& err_out, DownloadGate* gate = nullptr);

// Drive 模式：只刪除裝置本機檔案，Drive 原檔不受影響。
bool DeletePushResourceLocal(const CloudPushResource& item, std::string& err_out);
