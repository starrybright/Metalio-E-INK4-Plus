#include <cstdio>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/sd_access.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/shelf/book_shelf_ops.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_common.h"

struct ShelfBatchWork : ScreenUiCompletion {
    uint32_t generation = 0;
    BookBatch batch;
    int64_t started_us = esp_timer_get_time();
};

static std::unique_ptr<ShelfBatchWork> s_work;
static UiPageLifecycle s_lifecycle;
static ScreenBusyDialog s_dialog;

bool ShelfBatchBusy() { return s_work != nullptr; }

void CancelShelfBatch() {
    if (s_work && !s_work->batch.cancelled.exchange(true)) {
        s_dialog.SetText(LangString_BOOK_STOPPING);
    }
}

static void FinishShelfBatch(ScreenUiCompletion*) try {
    auto work = std::move(s_work);
    s_dialog.Close();
    const bool current = s_lifecycle.IsCurrent(work->generation);
    s_lifecycle.Unbind();
    auto& batch = work->batch;
    ESP_LOGI(TAG, "batch op=%d success=%d conflicts=%d failed=%d status=%d cancelled=%d elapsed_ms=%lld",
             int(batch.op), batch.succeeded, batch.conflicts, batch.failed, int(batch.status),
             batch.cancelled.load(), (esp_timer_get_time() - work->started_us) / 1000);
    auto& shelf = Book_State().shelf;
    if (!current || !shelf.list_scr || shelf.back_root != BookUiState::NavRoot::kShelf) {
        return;
    }
    const bool active = lv_screen_active() == shelf.list_scr && !StandbyPresentation::IsActive();
    const char* message = nullptr;
    char result[128];
    std::erase_if(batch.entries, [](const BookBatchItem& item) { return item.done; });
    shelf.shelf_selected = std::move(batch.entries);
    if (batch.mount != SdAccessMountGeneration() || batch.status == SdFileStatus::NotReady) {
        shelf.shelf_selected.clear();
        message = LangString_TRANSFER_PATH_UNAVAILABLE;
    } else if (batch.status == SdFileStatus::Memory) {
        message = LangString_COMMON_MEMORY_RETRY;
    } else if (batch.status == SdFileStatus::Invalid) {
        message = LangString_TRANSFER_DEST_UNAVAILABLE;
    } else if (batch.op == BookBatchOp::Move) {
        std::snprintf(result, sizeof(result), LangString_FILES_MOVE_RESULT_FMT,
                      batch.succeeded, batch.conflicts, batch.failed);
        message = result;
    } else if (batch.failed) {
        message = LangString_BOOK_DELETE_FAILED;
    }
    shelf.shelf_multi = !shelf.shelf_selected.empty();
    shelf.selected = -1;
    if (batch.op == BookBatchOp::Move) {
        SetShelfMoveMode(false);
    } else {
        RefreshShelfFooterMode();
    }
    if (active) {
        ShelfReloadAndRenderAsync(nullptr);
        if (message) {
            ScreenShowToast(message);
        }
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "batch refresh failed stage=allocate");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

void StartShelfBatch(BookBatchOp op) try {
    auto& shelf = Book_State().shelf;
    const bool moving = op == BookBatchOp::Move;
    if (ShelfBatchBusy() || shelf.directory_loading || shelf.shelf_selected.empty() || !shelf.list_scr ||
        StandbyPresentation::IsActive() ||
        (moving ? shelf.move_dir.empty() || shelf.directory_failed : !shelf.move_dir.empty())) {
        return;
    }
    auto work = std::make_unique<ShelfBatchWork>();
    work->apply = FinishShelfBatch;
    auto& batch = work->batch;
    batch.op = op;
    batch.mount = shelf.selection_mount;
    batch.destination = shelf.move_dir;
    std::function<void()> run = [context = work.get()] {
        RunBookBatch(context->batch);
        ScreenCompleteWork(context);
    };
    const char* text = op == BookBatchOp::Delete ? LangString_BOOK_DELETING : LangString_BOOK_WORKING;
    if (!s_dialog.Show(shelf.list_scr, text, Book_ItemFont(), [](void*) { CancelShelfBatch(); })) {
        ESP_LOGE(TAG, "batch dialog creation failed");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    ScreenPaintCoalesceReset(&s_shelf_check_paint);
    CancelListCoverFill();
    CancelShelfDirectory();
    // 勾选路径由任务独占，投递失败时直接归还，避免跨页多选时复制整批路径。
    const auto count = shelf.shelf_selected.size();
    batch.entries.swap(shelf.shelf_selected);
    if (!TaskExecutor::Schedule(std::move(run), TaskDomain::Image)) {
        batch.entries.swap(shelf.shelf_selected);
        s_dialog.Close();
        ESP_LOGE(TAG, "batch submit failed op=%d", int(op));
        ShelfReloadAndRenderAsync(nullptr);
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
        return;
    }
    s_work = std::move(work);
    s_lifecycle.Bind(shelf.list_scr, {{}, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::PauseApplications) {
            CancelShelfBatch();
            s_dialog.Close();
        }
    }, []() {
        CancelShelfBatch();
        s_dialog.Close();
    }});
    s_work->generation = s_lifecycle.Generation();
    ESP_LOGI(TAG, "batch started op=%d selected=%u", int(op), unsigned(count));
} catch (const std::bad_alloc&) {
    s_dialog.Close();
    ESP_LOGE(TAG, "batch preparation failed stage=allocate");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}
