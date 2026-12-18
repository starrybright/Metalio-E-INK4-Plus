#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <vector>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "list_thumbnail_cache.h"
#include "thumb_sidecar.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_data_layout.h"
#include "infra/storage/sd_paths.h"
#include "boards/common/storage/sd_access.h"

struct CachedListThumbnail {
    std::string path;           // 文件标识，仅用于缓存匹配，不输出日志
    int width = 0, height = 0;  // 请求的解码边界
    ThumbnailFit fit;           // 同尺寸的完整图和裁切图不能混用
    size_t bytes = 0;           // 文件版本：长度
    int64_t mtime = 0;          // 文件版本：修改时间
    uint64_t used = 0;          // 最近使用次序
    RasterImage image;          // 缓存持有像素，控件使用独立副本
};

static std::mutex s_mutex;
static std::vector<CachedListThumbnail> s_cache;
static uint64_t s_used = 0;
static std::atomic<bool> s_reclaim_pending{false};
static unsigned s_mount_generation = 0;  // 缓存所属介质代次

static void CheckMediumLocked() {
    const unsigned generation = SdAccessMountGeneration();
    const bool reclaim = s_reclaim_pending.exchange(false);
    if (generation != s_mount_generation || reclaim) {
        std::vector<CachedListThumbnail>().swap(s_cache);
        s_mount_generation = generation;
    }
}

static constexpr size_t kCapacity = 2 * 1024 * 1024;  // 书架封面与壁纸缩略图共享的像素缓存上限

static size_t TrimListThumbnails() {
    size_t used = 0;
    for (const auto& item : s_cache) {
        used += item.image.pixels.capacity();
    }
    const size_t budget = std::min(kCapacity, FirmwarePsramCacheBudget(used));
    while (!s_cache.empty() && used > budget) {
        const auto oldest = std::min_element(s_cache.begin(), s_cache.end(),
                                             [](const auto& a, const auto& b) { return a.used < b.used; });
        used -= oldest->image.pixels.capacity();
        s_cache.erase(oldest);
    }
    return budget;
}

static void ReclaimListThumbnails(void*) {
    s_reclaim_pending.store(true);
    std::unique_lock<std::mutex> lock(s_mutex, std::try_to_lock);
    if (lock.owns_lock()) {
        s_reclaim_pending.store(false);
        std::vector<CachedListThumbnail>().swap(s_cache);
    }
}

// 壁紙庫路徑才啟用 SD sidecar；書架封面維持純 RAM 行為。
static bool IsWallpaperThumbPath(const char* path) {
    constexpr char kPrefix[] = SD_PATH_WALLPAPER "/";
    return path != nullptr && std::strncmp(path, kPrefix, sizeof(kPrefix) - 1) == 0;
}

static bool RamLookupLocked(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out,
                            ThumbnailFit fit) {
    CheckMediumLocked();
    TrimListThumbnails();
    for (auto& item : s_cache) {
        if (item.path != path || item.width != width || item.height != height || item.fit != fit ||
            item.bytes != bytes || item.mtime != mtime) {
            continue;
        }
        if (!FirmwarePsramCanAllocate(item.image.pixels.size())) {
            return false;
        }
        out = item.image;
        item.used = ++s_used;
        return true;
    }
    return false;
}

static void RamInsertLocked(const char* path, int width, int height, size_t bytes, int64_t mtime,
                            const RasterImage& image, ThumbnailFit fit) {
    static FirmwareCacheReclaimer reclaimer(ReclaimListThumbnails, nullptr);
    FirmwarePrefetchScope prefetch(image.pixels.size());
    if (!prefetch.Valid()) {
        return;
    }
    CheckMediumLocked();
    const uint32_t reclaim_generation = FirmwareMemoryReclaimGeneration();
    size_t used = 0;
    for (auto it = s_cache.begin(); it != s_cache.end();) {
        if (it->path == path && it->width == width && it->height == height && it->fit == fit) {
            it = s_cache.erase(it);
        } else {
            used += it->image.pixels.capacity();
            ++it;
        }
    }
    const size_t budget = std::min(kCapacity, FirmwarePsramCacheBudget(used));
    if (image.pixels.size() > budget) {
        return;
    }
    while (!s_cache.empty() && (used + image.pixels.size() > budget || s_cache.size() >= 48)) {
        const auto oldest = std::min_element(s_cache.begin(), s_cache.end(),
                                             [](const auto& a, const auto& b) { return a.used < b.used; });
        used -= oldest->image.pixels.capacity();
        s_cache.erase(oldest);
    }
    if (!prefetch.Valid()) {
        return;
    }
    s_cache.push_back({path, width, height, fit, bytes, mtime, ++s_used, image});
    if (reclaim_generation != FirmwareMemoryReclaimGeneration()) {
        s_reclaim_pending.store(false);
        std::vector<CachedListThumbnail>().swap(s_cache);
    }
}

static bool ReadThumbSidecar(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out) {
    if (SdAccessIsQuiescing()) {
        return false;
    }
    const std::string sidecar = SdDataWallpaperThumbPath(path);
    if (sidecar.empty()) {
        return false;
    }
    std::unique_ptr<FILE, decltype(&fclose)> file(fopen(sidecar.c_str(), "rb"), fclose);
    if (!file) {
        return false;
    }
    if (fseek(file.get(), 0, SEEK_END) != 0) {
        return false;
    }
    const long file_size = ftell(file.get());
    if (file_size <= static_cast<long>(kThumbSidecarHeaderSize) ||
        file_size > static_cast<long>(kThumbSidecarHeaderSize + size_t(std::max(0, width)) * std::max(0, height))) {
        return false;
    }
    std::rewind(file.get());
    uint8_t header[kThumbSidecarHeaderSize];
    if (fread(header, 1, sizeof(header), file.get()) != sizeof(header)) {
        return false;
    }
    int img_w = 0, img_h = 0;
    if (!ThumbSidecarValidate(header, sizeof(header), static_cast<size_t>(file_size), bytes, mtime, width, height,
                              img_w, img_h)) {
        return false;
    }
    const size_t pixel_bytes = static_cast<size_t>(img_w) * static_cast<size_t>(img_h);
    if (!FirmwarePsramCanAllocate(pixel_bytes)) {
        return false;
    }
    RasterImage image;
    image.pixels.resize(pixel_bytes);
    if (fread(image.pixels.data(), 1, pixel_bytes, file.get()) != pixel_bytes) {
        return false;
    }
    image.width = static_cast<uint16_t>(img_w);
    image.height = static_cast<uint16_t>(img_h);
    image.BindDsc();
    out = std::move(image);
    return true;
}

static void WriteThumbSidecar(const char* path, int width, int height, size_t bytes, int64_t mtime,
                              const RasterImage& image) {
    if (image.empty() || image.pixels.size() != static_cast<size_t>(image.width) * image.height ||
        SdAccessIsQuiescing()) {
        return;
    }
    const std::string sidecar = SdDataWallpaperThumbPath(path);
    if (sidecar.empty()) {
        return;
    }
    std::vector<uint8_t> body(kThumbSidecarHeaderSize + image.pixels.size());
    ThumbSidecarPack(body.data(), bytes, mtime, width, height, image.width, image.height);
    std::memcpy(body.data() + kThumbSidecarHeaderSize, image.pixels.data(), image.pixels.size());
    if (!WriteFileAtomic(sidecar.c_str(), body.data(), body.size())) {
        ESP_LOGD("ListThumbCache", "sidecar write failed");
    }
}

bool GetListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out,
                      ThumbnailFit fit) try {
    if (!path) {
        return false;
    }
    FirmwareMemoryDemand demand(size_t(std::max(0, width)) * std::max(0, height));
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (RamLookupLocked(path, width, height, bytes, mtime, out, fit)) {
            return true;
        }
    }
    // RAM 未命中：壁紙縮圖改讀 SD sidecar（小檔），命中後回填 RAM。
    // sidecar 未區分 fit，僅 Contain 可用，避免 Cover 請求拿到完整圖。
    if (fit == ThumbnailFit::Contain && IsWallpaperThumbPath(path) &&
        ReadThumbSidecar(path, width, height, bytes, mtime, out)) {
        std::lock_guard<std::mutex> lock(s_mutex);
        RamInsertLocked(path, width, height, bytes, mtime, out, fit);
        return true;
    }
    return false;
} catch (const std::bad_alloc&) {
    ESP_LOGD("ListThumbCache", "cache copy unavailable");
    return false;
}

bool ListThumbnailUnavailable(const char* path, size_t bytes, int64_t mtime) {
    if (!path) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    CheckMediumLocked();
    for (auto& item : s_cache) {
        if (item.path == path && item.bytes == bytes && item.mtime == mtime && item.image.empty()) {
            item.used = ++s_used;
            return true;
        }
    }
    return false;
}

void CacheListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime,
                        const RasterImage& image, ThumbnailFit fit) try {
    if (!path) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        RamInsertLocked(path, width, height, bytes, mtime, image, fit);
    }
    // 壁紙縮圖同步寫 SD sidecar，重開機後免重解；空圖（無封面標記）不寫，Cover 圖不寫入（sidecar 未區分 fit）。
    if (!image.empty() && fit == ThumbnailFit::Contain && IsWallpaperThumbPath(path)) {
        WriteThumbSidecar(path, width, height, bytes, mtime, image);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGD("ListThumbCache", "cache storage unavailable");
}

void ClearListThumbnailCache() {
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<CachedListThumbnail>().swap(s_cache);
    s_mount_generation = SdAccessMountGeneration();
    s_reclaim_pending.store(false);
}
