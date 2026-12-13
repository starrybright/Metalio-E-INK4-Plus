#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "sysmgmt/tasks/task_executor.h"
#include "business/reader/list_thumbnail_cache.h"
#include "business/reader/reader.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/apps/wallpaper/wallpaper_screen_priv.h"
#include "ui/apps/wallpaper/wallpaper_ui_helpers.h"
#include "ui/apps/wallpaper/thumbs/wallpaper_thumb_paint_policy.h"
#include "ui/apps/wallpaper/thumbs/wallpaper_thumb_priority.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/widgets/screen_common.h"

struct WallpaperThumbsThumbWorkItem {
    int index = -1;                         // 文件列表索引
    char path[SD_FILE_PATH_CAPACITY] = {};  // 图片文件路径
    int64_t mtime = 0;                      // 文件版本
    size_t bytes = 0;                       // 列表收集的文件长度
    uint64_t cost = 0;                      // 解码成本，零表示已从缓存提交
};

struct WallpaperThumbsThumbFillWork : ScreenUiCompletion {
    uint32_t seq = 0;  // 缩略图任务批次，用于取消旧任务
    uint32_t epoch = 0;
    uint32_t generation = 0;                           // 页面生命周期代数
    int decode_w = 0;                                  // 解码目标宽度
    int decode_h = 0;                                  // 解码目标高度
    std::vector<WallpaperThumbsThumbWorkItem> items;   // 当前批次待解码项目
    StorageError storage_error; // 文件访问错误
    ImageDecodeError error = ImageDecodeError::kNone;  // 批次中断原因，向未完成项目反馈
};

static std::atomic<uint32_t> s_thumb_seq{0};
static std::atomic<WallpaperThumbsThumbFillWork*> s_thumb_posted{nullptr};

// 上墨合併：縮圖完成先標記 dirty，批次 PaintCellThumb 讓 LVGL 同一刷新週期合併上墨。
static std::vector<int> s_paint_dirty;
static int64_t s_paint_dirty_since_us = 0;
static lv_timer_t* s_paint_timer = nullptr;

static void FlushThumbPaints() {
    if (s_paint_timer != nullptr) {
        lv_timer_pause(s_paint_timer);  // 常駐 timer 只暫停，避免在自身 callback 內刪除
    }
    std::vector<int> dirty;
    dirty.swap(s_paint_dirty);
    s_paint_dirty_since_us = 0;
    if (!Wallpaper_State().screen_alive || Wallpaper_State().mode != UiMode::kList) {
        return;  // 離開列表時丟棄待上墨標記，縮圖資料仍在 state，重建頁面時會畫出
    }
    for (const int index : dirty) {
        PaintCellThumb(index, true);  // 灰階補充幀（上游 90 details）
    }
}

static void MarkThumbDirty(int index) {
    if (s_paint_dirty.empty()) {
        s_paint_dirty_since_us = esp_timer_get_time();
    }
    if (std::find(s_paint_dirty.begin(), s_paint_dirty.end(), index) == s_paint_dirty.end()) {
        s_paint_dirty.push_back(index);
    }
    const int64_t elapsed_ms = (esp_timer_get_time() - s_paint_dirty_since_us) / 1000;
    if (ThumbPaintShouldFlush(static_cast<int>(s_paint_dirty.size()), elapsed_ms)) {
        FlushThumbPaints();
        return;
    }
    const uint32_t delay_ms = static_cast<uint32_t>(ThumbPaintNextDelayMs(elapsed_ms));
    if (s_paint_timer == nullptr) {
        s_paint_timer = lv_timer_create([](lv_timer_t*) { FlushThumbPaints(); }, delay_ms, nullptr);
    } else {
        lv_timer_set_period(s_paint_timer, delay_ms);
        lv_timer_reset(s_paint_timer);
        lv_timer_resume(s_paint_timer);
    }
    if (s_paint_timer == nullptr) {
        FlushThumbPaints();  // timer 建立失敗時退回立即上墨，不遺失更新
    }
}

static void ClearThumbPaints() {
    if (s_paint_timer != nullptr) {
        lv_timer_del(s_paint_timer);
        s_paint_timer = nullptr;
    }
    s_paint_dirty.clear();
    s_paint_dirty_since_us = 0;
}

struct WallpaperThumbsThumbOneMsg : ScreenUiCompletion {
    uint32_t seq = 0;
    uint32_t epoch = 0;
    uint32_t generation = 0;                           // 页面生命周期代数
    int index = -1;                                    // 文件列表索引
    char path[SD_FILE_PATH_CAPACITY] = {};             // 图片文件路径
    std::unique_ptr<RasterImage> img;                  // 交由 UI 接收的解码结果
    StorageError storage_error; // 文件访问错误
    ImageDecodeError error = ImageDecodeError::kNone;  // 本次缩略图解码错误
};

static void ApplyThumbOne(ScreenUiCompletion* completion) {
    std::unique_ptr<WallpaperThumbsThumbOneMsg> msg(static_cast<WallpaperThumbsThumbOneMsg*>(completion));
    const bool alive = Wallpaper_State().screen_alive && msg->epoch == Wallpaper_State().epoch &&
                       !Wallpaper_State().decode_paused.load() &&
                       msg->generation == Wallpaper_State().decode_generation.load() && msg->seq == s_thumb_seq.load();
    const int per_page = Wallpaper_State().list.list_per_page;
    const int start = 0;
    const bool slot_ok =
        alive && msg->img != nullptr && msg->index >= 0 && msg->index >= start - per_page &&
        msg->index < start + 2 * per_page && msg->index < static_cast<int>(Wallpaper_State().list.thumbs.size()) &&
        msg->index < static_cast<int>(Wallpaper_State().list.files.size()) &&
        std::strcmp(Wallpaper_State().list.files[static_cast<size_t>(msg->index)].path, msg->path) == 0;
    if (!slot_ok) {
        return;
    }
    // 在途结果也遵守当前页及相邻页的缓存范围。
    Wallpaper_State().list.thumbs[static_cast<size_t>(msg->index)] = std::move(msg->img);
    Wallpaper_State().list.files[static_cast<size_t>(msg->index)].thumb_error = msg->error;
    Wallpaper_State().list.files[static_cast<size_t>(msg->index)].thumb_storage_error = msg->storage_error;
    if (Wallpaper_State().mode == UiMode::kList) {
        MarkThumbDirty(msg->index);
    }
}

static void ApplyThumbBatch(ScreenUiCompletion* completion) {
    std::unique_ptr<WallpaperThumbsThumbFillWork> work(static_cast<WallpaperThumbsThumbFillWork*>(completion));
    auto& state = Wallpaper_State();
    if (work->error == ImageDecodeError::kNone || !state.screen_alive.load() || state.decode_paused.load() ||
        work->epoch != state.epoch.load() || work->generation != state.decode_generation.load() ||
        work->seq != s_thumb_seq.load()) {
        return;
    }
    for (const auto& item : work->items) {
        if (item.index < 0 || item.index >= static_cast<int>(state.list.thumbs.size()) ||
            item.index >= static_cast<int>(state.list.files.size()) ||
            state.list.thumbs[static_cast<size_t>(item.index)] != nullptr ||
            std::strcmp(state.list.files[static_cast<size_t>(item.index)].path, item.path) != 0) {
            continue;
        }
        state.list.files[static_cast<size_t>(item.index)].thumb_error = work->error;
        state.list.files[static_cast<size_t>(item.index)].thumb_storage_error =
            work->error == ImageDecodeError::kNoMemory ? StorageError{} : work->storage_error;
        if (state.mode == UiMode::kList) {
            MarkThumbDirty(item.index);
        }
    }
}

static bool PostThumbResult(WallpaperThumbsThumbFillWork& work, const WallpaperThumbsThumbWorkItem& item,
                            std::unique_ptr<RasterImage> image, ImageDecodeError error = ImageDecodeError::kNone,
                            const StorageError& storage_error = {}) {
    auto* msg = new (std::nothrow) WallpaperThumbsThumbOneMsg{};
    if (!msg) {
        work.error = ImageDecodeError::kNoMemory;
        ESP_LOGE(TAG, "thumbnail completion allocation failed: index=%d", item.index);
        return false;
    }
    msg->apply = ApplyThumbOne;
    msg->seq = work.seq;
    msg->epoch = work.epoch;
    msg->generation = work.generation;
    msg->index = item.index;
    std::snprintf(msg->path, sizeof(msg->path), "%s", item.path);
    msg->img = std::move(image);
    msg->error = error;
    msg->storage_error = storage_error;
    ScreenCompleteWork(msg);
    return true;
}

static void RunThumbWork(WallpaperThumbsThumbFillWork* work) {
    struct CancelContext {
        WallpaperThumbsThumbFillWork* work;  // 缩略图批次
        WallpaperDecodeToken token;          // 页面解码生命周期
    };

    CancelContext cancel{work, {work->epoch, work->generation}};
    auto cancelled = [](void* p) {
        auto* ctx = static_cast<CancelContext*>(p);
        return s_thumb_seq.load() != ctx->work->seq || Wallpaper_DecodeCancelled(&ctx->token);
    };
    for (auto& item : work->items) {
        if (cancelled(&cancel)) {
            return;
        }
        auto image = std::make_unique<RasterImage>();
        if (GetListThumbnail(item.path, work->decode_w, work->decode_h, item.bytes, item.mtime, *image) &&
            !image->empty()) {
            if (!PostThumbResult(*work, item, std::move(image))) {
                return;
            }
        } else {
            item.cost = Wallpaper_EstimateThumbCost(item.path, item.bytes, cancelled, &cancel);
        }
    }
    std::sort(work->items.begin(), work->items.end(),
              [](const WallpaperThumbsThumbWorkItem& a, const WallpaperThumbsThumbWorkItem& b) {
                  return a.cost != b.cost ? a.cost < b.cost : a.index < b.index;
              });
    for (const auto& item : work->items) {
        if (cancelled(&cancel)) {
            return;
        }
        if (item.cost == 0) {
            continue;
        }
        auto img = std::make_unique<RasterImage>();
        StorageError storage_error; // 文件访问错误
        ImageDecodeError error = ImageDecodeError::kNone;
        // 解碼前先查快取（RAM→SD sidecar）：命中直接交付，不重解也不重寫 sidecar。
        const bool from_cache =
            GetListThumbnail(item.path, work->decode_w, work->decode_h, item.bytes, item.mtime, *img) && !img->empty();
        bool ok = from_cache;
        if (!ok) {
            ok = DecodeImageFileToL8(item.path, work->decode_w, work->decode_h, *img, cancelled, &cancel, &error,
                                     &storage_error) &&
                 !img->empty();
        }
        if (cancelled(&cancel)) {
            return;
        }
        if (!ok) {
            img->Reset();
        } else if (!from_cache) {
            CacheListThumbnail(item.path, work->decode_w, work->decode_h, item.bytes, item.mtime, *img);
        }
        if (storage_error && !work->storage_error) {
            work->storage_error = storage_error;
            LogStorageError(TAG, storage_error);
        }
        if (!PostThumbResult(*work, item, std::move(img), error, storage_error)) {
            return;
        }
    }
}

static void ThumbFillTask() {
    for (;;) {
        std::unique_ptr<WallpaperThumbsThumbFillWork> work(s_thumb_posted.exchange(nullptr, std::memory_order_acq_rel));
        if (work == nullptr) {
            Wallpaper_State().workers.thumb_busy.store(false, std::memory_order_release);
            if (s_thumb_posted.load(std::memory_order_acquire) != nullptr &&
                !Wallpaper_State().workers.thumb_busy.exchange(true, std::memory_order_acq_rel)) {
                continue;
            }
            return;
        }
        try {
            RunThumbWork(work.get());
        } catch (const std::bad_alloc&) {
            work->error = ImageDecodeError::kNoMemory;
            ESP_LOGE(TAG, "thumbnail batch failed: no memory");
        }
        ScreenCompleteWork(work.release());
    }
}

void CancelThumbFill() {
    s_thumb_seq.fetch_add(1, std::memory_order_acq_rel);
    auto* old = s_thumb_posted.exchange(nullptr, std::memory_order_acq_rel);
    delete old;
    ClearThumbPaints();
}

void ScheduleThumbFill() try {
    if (Wallpaper_State().decode_paused.load() || Wallpaper_State().list.loading) {
        return;
    }
    if (!Wallpaper_State().screen_alive || Wallpaper_State().list.files.empty()) {
        CancelThumbFill();
        return;
    }
    if (Wallpaper_State().mode != UiMode::kList) {
        return;
    }
    Wallpaper_ClampListPage();
    const int start = 0;
    const int end =
        std::min(start + Wallpaper_State().list.list_per_page, static_cast<int>(Wallpaper_State().list.files.size()));
    auto work = std::make_unique<WallpaperThumbsThumbFillWork>();
    work->apply = ApplyThumbBatch;
    work->epoch = Wallpaper_State().epoch;
    work->generation = Wallpaper_State().decode_generation.load();
    work->decode_w = FrameInner(Wallpaper_State().list.grid_cell_w, kGridFrameBorder);
    work->decode_h = FrameInner(Wallpaper_State().list.grid_cover_h, kGridFrameBorder);
    work->items.reserve(static_cast<size_t>(end - start));
    for (int i = start; i < end; ++i) {
        if (i >= static_cast<int>(Wallpaper_State().list.thumbs.size())) {
            break;
        }
        if (Wallpaper_State().list.thumbs[static_cast<size_t>(i)] != nullptr) {
            continue;
        }
        WallpaperThumbsThumbWorkItem item;
        item.index = i;
        item.bytes = Wallpaper_State().list.files[static_cast<size_t>(i)].size_bytes;
        item.mtime = Wallpaper_State().list.files[i].mtime;
        std::snprintf(item.path, sizeof(item.path), "%s", Wallpaper_State().list.files[static_cast<size_t>(i)].path);
        work->items.push_back(item);
    }
    if (work->items.empty()) {
        CancelThumbFill();
        return;
    }
    work->seq = s_thumb_seq.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto* old = s_thumb_posted.exchange(work.release(), std::memory_order_acq_rel);
    delete old;
    if (Wallpaper_State().workers.thumb_busy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    if (!TaskExecutor::Schedule(ThumbFillTask, TaskDomain::Image)) {
        auto* leftover = s_thumb_posted.exchange(nullptr, std::memory_order_acq_rel);
        if (leftover != nullptr) {
            leftover->error = ImageDecodeError::kFailed;
            leftover->storage_error = {StorageErrorCode::Rejected, StorageStage::Submit};
            ScreenCompleteWork(leftover);
        }
        Wallpaper_State().workers.thumb_busy.store(false, std::memory_order_release);
    }
} catch (const std::bad_alloc&) {
    CancelThumbFill();
    ESP_LOGE(TAG, "thumbnail scheduling allocation failed");
    auto& state = Wallpaper_State();
    for (size_t i = 0; i < state.list.files.size() && i < state.list.thumbs.size(); ++i) {
        if (state.list.thumbs[i] == nullptr) {
            state.list.files[i].thumb_error = ImageDecodeError::kNoMemory;
            state.list.files[i].thumb_storage_error = {};
            MarkThumbDirty(static_cast<int>(i));
        }
    }
    FlushThumbPaints();
}

// 與桌布畫面建格相同的目標尺寸公式（wallpaper_screen 建格處），避免硬編碼錯誤尺寸。
static void WallpaperThumbTargetSize(int& width, int& height) {
    const lv_coord_t body_h = LV_VER_RES - ScreenStatusBarHeight() - kFooterH;
    const lv_coord_t cell_w = (Wallpaper_ContentWidth() - kGridColGap * (kGridCols - 1)) / kGridCols;
    const lv_coord_t usable = body_h - kPad * 2;
    lv_coord_t cover_h = (usable - kGridRowGap * (kGridRows - 1)) / kGridRows;
    if (cover_h < 72) {
        cover_h = 72;
    }
    width = FrameInner(cell_w, kGridFrameBorder);
    height = FrameInner(cover_h, kGridFrameBorder);
}

void Wallpaper_PrebuildThumbnail(const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return;
    }
    const std::string target(path);
    const bool scheduled = TaskExecutor::Schedule(
        [target] {
            struct stat info {};
            if (stat(target.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
                ESP_LOGD(TAG, "thumb prebuild skipped: stat failed");
                return;
            }
            int width = 0, height = 0;
            WallpaperThumbTargetSize(width, height);
            if (width <= 0 || height <= 0) {
                return;
            }
            RasterImage image;
            if (GetListThumbnail(target.c_str(), width, height, static_cast<size_t>(info.st_size), info.st_mtime,
                                 image) &&
                !image.empty()) {
                return;  // 已有可用縮圖（RAM 或 sidecar）
            }
            ImageDecodeError error = ImageDecodeError::kNone;
            StorageError storage_error;
            if (DecodeImageFileToL8(target.c_str(), width, height, image, nullptr, nullptr, &error, &storage_error) &&
                !image.empty()) {
                CacheListThumbnail(target.c_str(), width, height, static_cast<size_t>(info.st_size), info.st_mtime,
                                   image);
                ESP_LOGI(TAG, "thumb prebuild done");
            } else {
                ESP_LOGD(TAG, "thumb prebuild failed err=%d", static_cast<int>(error));
            }
        },
        TaskDomain::Image);
    if (!scheduled) {
        ESP_LOGD(TAG, "thumb prebuild not scheduled");
    }
}
