#pragma once
#include <atomic>
#include <memory>
#include <vector>
#include "business/app_store/app_store.h"
#include "business/cloud/push_resources_library.h"
#include "infra/network/http/download_gate.h"

enum class CloudResourceOperation : uint8_t { Fetch, Acknowledge, Download };
enum class CloudResourceStage : uint8_t { Queued, Running, Processing, Syncing, Conflict, Finished };
enum class CloudSaveChoice : uint8_t { kAsk, kReplace, kKeepBoth, kSkip };

struct CloudResourceRequest {
    CloudResourceOperation operation = CloudResourceOperation::Fetch;
    std::atomic<CloudResourceStage> stage{CloudResourceStage::Queued};
    AppStoreProgress progress; // 文件与应用共用下载百分比和校验状态
    CloudPushResource resource; // 接纳后不再修改的单项输入
    std::string saved_path;     // 下载成功提交后的实际落盘路径（含冲突改名）
    std::vector<CloudPushResource> items; // 拉取结果
    CloudResourceOutcome outcome = CloudResourceOutcome::Pending;
    std::string store_server; // 应用任务的商店地址，提交时读取
    std::string conflict_directory; // 弹窗确认后优先复核的安装目录
    std::string conflict_version; // 等待用户确认的本机应用版本
    char error[96] = {};
    DownloadGate gate; // 能力持有请求和取消，不借用页面状态

    /** @brief Finished 发布后才可读取结果，校验期间禁止取消。 */
    CloudResourceStage Stage() const {
        const auto value = stage.load(std::memory_order_acquire);
        return value == CloudResourceStage::Running && progress.verifying.load() ? CloudResourceStage::Processing : value;
    }
};

using CloudResourceRequestPtr = std::shared_ptr<CloudResourceRequest>;

/** @brief 提交列表请求；忙碌或执行通道未接纳时返回空。 */
CloudResourceRequestPtr CloudFetchResources();

/** @brief 提交传输任务，已保存的条目仅确认接收。 */
CloudResourceRequestPtr CloudTransferResource(const CloudPushResource& resource, bool saved);

/** @brief 提交当前冲突的处理选择；投递失败保留冲突及原请求责任。 */
bool CloudResolveSaveConflict(const CloudResourceRequestPtr& request, CloudSaveChoice choice);

/** @brief 请求取消；已提交的文件及成功回执保留，阻塞HTTP由清理通道中断。 */
void CloudCancelResourceRequest(const CloudResourceRequestPtr& request);

/** @brief 查询云资源能力是否仍持有在途作业或冲突等待。 */
bool CloudResourcesBusy();
