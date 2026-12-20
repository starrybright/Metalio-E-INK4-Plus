#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include "download_gate.h"
#include "infra/storage/storage_error.h"

void HttpDownloadConfigureActivity(void (*begin)(),
                                   void (*end)());  // 在启动工作任务前绑定下载活动协作，两个回调须成对提供

using HttpDownloadProgressFn = void (*)(int percent, void* user);

enum class HttpDownloadIdentity { Device, Anonymous };

/**
 * @brief HTTP 落盘下载（边收边写 SD；PSRAM 大块缓冲）
 * @param identity 外部资源使用 Anonymous，避免发送设备标识。
 * @param expected_sha256 空或 nullptr 则跳过比较；哈希值不一致仅警告，不阻止保存
 * @param expected_total 推送长度，仅用于进度与差异警告；HTTP Content-Length 用于长度校验并优先用于进度
 * @param resume true 時以 Range 續傳 tmp_path 既有 partial（呼叫端須以內容雜湊版本化 tmp 名）；
 *               失敗保留 partial，sha256 不符視為壞檔刪除並失敗
 */
bool DownloadHttpToFile(const char* url, const char* tmp_path, const char* expected_sha256, uint64_t expected_total,
                        HttpDownloadProgressFn on_progress, void* progress_user, std::string& err_out,
                        DownloadGate* gate, StorageError* storage_error = nullptr,
                        HttpDownloadIdentity identity = HttpDownloadIdentity::Device, bool resume = false);

// 續傳呼叫端（我方既有簽名）轉接：身分固定 Device。
inline bool DownloadHttpToFile(const char* url, const char* tmp_path, const char* expected_sha256,
                               uint64_t expected_total, HttpDownloadProgressFn on_progress, void* progress_user,
                               std::string& err_out, DownloadGate* gate, StorageError* storage_error, bool resume) {
    return DownloadHttpToFile(url, tmp_path, expected_sha256, expected_total, on_progress, progress_user, err_out,
                              gate, storage_error, HttpDownloadIdentity::Device, resume);
}
