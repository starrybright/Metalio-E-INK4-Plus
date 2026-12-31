#include <new>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "boards/common/storage/sd_access.h"
#include "business/reader/book_batch.h"
#include "business/reader/reader.h"
#include "sysmgmt/power/policy/power_policy.h"

static constexpr const char* TAG = "BookBatch";

static SdFileStatus ApplyBookItem(const BookBatchItem& item, BookBatch& batch) {
    const auto& path = item.path;
    if (path.compare(0, sizeof(SD_PATH_BOOKS), SD_PATH_BOOKS "/") != 0 ||
        path.find('\0') != std::string::npos || (!item.folder && DetectFormatByPath(path.c_str()) == BookFormat::kUnknown)) {
        return SdFileStatus::Invalid;
    }
    if (batch.op == BookBatchOp::Move) {
        return SdFileMove(path.c_str(), batch.destination.c_str());
    }
    uint32_t removed = 0;
    return SdFileDelete(path.c_str(), item.folder, &removed, &batch.cancelled, SdFileDeletePolicy::Bookshelf);
}

void RunBookBatch(BookBatch& batch) try {
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    SdAccessTransaction access;
    if (!access || batch.mount != SdAccessMountGeneration()) {
        batch.status = SdFileStatus::NotReady;
        ESP_LOGW(TAG, "operation=%d storage unavailable or changed", int(batch.op));
        return;
    }
    const auto& dir = batch.destination;
    if (batch.op == BookBatchOp::Move && dir != SD_PATH_BOOKS &&
        dir.compare(0, sizeof(SD_PATH_BOOKS), SD_PATH_BOOKS "/") != 0) {
        batch.status = SdFileStatus::Invalid;
        ESP_LOGE(TAG, "operation=%d invalid destination", int(batch.op));
        return;
    }
    for (auto& item : batch.entries) {
        if (batch.cancelled || SdAccessIsQuiescing()) {
            batch.cancelled = true;
            break;
        }
        const auto status = ApplyBookItem(item, batch);
        if (status == SdFileStatus::Ok) {
            item.done = true;
            ++batch.succeeded;
        } else if (status == SdFileStatus::Exists) {
            ++batch.conflicts;
        } else if (!batch.cancelled && !SdAccessIsQuiescing()) {
            ++batch.failed;
            if (batch.failed == 1) {
                ESP_LOGW(TAG, "operation=%d item failed folder=%d status=%d", int(batch.op), item.folder, int(status));
            }
        }
        vTaskDelay(1);
    }
} catch (const std::bad_alloc&) {
    batch.status = SdFileStatus::Memory;
    ESP_LOGE(TAG, "operation=%d allocation failed", int(batch.op));
}
