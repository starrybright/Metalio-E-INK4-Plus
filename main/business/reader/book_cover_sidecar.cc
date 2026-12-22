#include <algorithm>
#include <cerrno>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <sys/stat.h>
#include <unistd.h>
#include "boards/common/storage/sd_access.h"
#include "business/wallpaper/reading_standby_cover.h"
#include "config.h"
#include "infra/image/image_decode.h"
#include "infra/image/image_geometry.h"
#include "infra/storage/file_write.h"
#include "infra/tasks/task_create.h"
#include "infra/storage/sd_data_layout.h"
#include "infra/storage/sd_paths.h"
#include "book_cover_sidecar.h"
#include "book_library.h"
#include "ebook_document.h"
#include "epub_document.h"
#include "assets/lang_reader.h"
#include "cbz_document.h"
#include "reader_image_budget.h"

static constexpr const char* TAG = "BookCoverSidecar";
static constexpr size_t kSidecarMaxFileBytes = 2 * 1024 * 1024;
static constexpr bool kGrayCover = BOARD_DISPLAY_GRAY_LEVELS > 2;

static bool IsUnderBooksDir(const char* path) {
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    const std::string prefix = std::string(SD_PATH_BOOKS) + "/";
    return std::strncmp(path, prefix.c_str(), prefix.size()) == 0;
}

static bool BuildSidecarPath(const char* book_path, char* out, size_t out_sz, bool gray_only = false) {
    if (book_path == nullptr || out == nullptr || out_sz == 0) {
        return false;
    }
    auto path = SdDataBookPath(book_path, ".a2l8");
    if (path.empty()) {
        return false;
    }
    if (!gray_only && access(path.c_str(), F_OK) != 0) {
        auto legacy = SdDataBookPath(book_path, ".a2i1");
        if (legacy.empty()) {
            return false;
        }
        if (access(legacy.c_str(), F_OK) == 0) {
            path = std::move(legacy);
        }
    }
    if (path.size() + 1 > out_sz) {
        return false;
    }
    std::memcpy(out, path.c_str(), path.size() + 1);
    return true;
}

static bool WriteSidecarBytes(const char* sidecar_path, const std::vector<uint8_t>& bytes) {
    if (sidecar_path == nullptr || bytes.empty() || bytes.size() > kSidecarMaxFileBytes) {
        return false;
    }
    return WriteFileAtomic(sidecar_path, bytes.data(), bytes.size());
}

// 仅当新图像素面积更大时覆盖（只升不降）
static bool ShouldUpgradeSidecar(const char* sidecar_path, int new_w, int new_h) {
    if (std::strstr(sidecar_path, ".a2i1") && access(sidecar_path, F_OK) == 0) {
        return false;
    }
    int old_w = 0;
    int old_h = 0;
    if (!PeekRasterFileSize(sidecar_path, &old_w, &old_h)) {
        return true;
    }
    const uint32_t old_area = static_cast<uint32_t>(old_w) * static_cast<uint32_t>(old_h);
    const uint32_t new_area = static_cast<uint32_t>(new_w) * static_cast<uint32_t>(new_h);
    return new_area > old_area;
}

bool BookCoverSidecarPath(const char* book_path, char* out, size_t out_sz) {
    if (!IsUnderBooksDir(book_path)) {
        return false;
    }
    return BuildSidecarPath(book_path, out, out_sz);
}

bool BookCoverSidecarAdequate(const char* book_path, int need_w, int need_h) {
    char sidecar[SD_FILE_PATH_CAPACITY];
    if (!BookCoverSidecarPath(book_path, sidecar, sizeof(sidecar))) {
        return false;
    }
    int w = 0;
    int h = 0;
    if (!PeekRasterFileSize(sidecar, &w, &h)) {
        return false;
    }
    if (std::strstr(sidecar, ".a2i1")) {
        return !kGrayCover;
    }
    return RasterCoversNeed(w, h, need_w, need_h);
}

bool SaveBookCoverSidecar(const char* book_path) {
    if (book_path == nullptr || book_path[0] == '\0') {
        return false;
    }
    if (!IsUnderBooksDir(book_path)) {
        ESP_LOGD(TAG, "sidecar skipped reason=outside_books_root");
        return false;
    }

    const BookFormat fmt = DetectFormatByPath(book_path);
    if (fmt != BookFormat::kEbook && fmt != BookFormat::kEpub && fmt != BookFormat::kCbz) {
        return false;
    }

    struct stat st{};
    if (stat(book_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        ESP_LOGW(TAG, "sidecar skipped reason=unavailable_book");
        return false;
    }

    // 已有权威档足够则跳过 Open，加快二次进入
    if (BookCoverSidecarAdequate(book_path, kCoverSidecarTargetW, kCoverSidecarTargetH)) {
        ESP_LOGD(TAG, "sidecar retained reason=adequate");
        return true;
    }

    RasterImage l8;
    if (fmt == BookFormat::kEbook) {
        std::vector<uint8_t> bytes;
        if (!EbookDocument::PeekCoverImageBytes(book_path, bytes)) {
            if constexpr (!kGrayCover) {
                DeleteBookCoverSidecar(book_path);
            }
            ESP_LOGW(TAG, "sidecar cover extraction failed format=ebook");
            return false;
        }
        if (!kGrayCover && ValidateA2i1Bytes(bytes.data(), bytes.size())) {
            char sidecar[SD_FILE_PATH_CAPACITY];
            if (!BuildSidecarPath(book_path, sidecar, sizeof(sidecar))) {
                return false;
            }
            if (access(sidecar, F_OK) == 0) {
                return true;
            }
            const auto mono = SdDataBookPath(book_path, ".a2i1");
            if (mono.empty() || !WriteSidecarBytes(mono.c_str(), bytes)) {
                ESP_LOGW(TAG, "sidecar write failed format=a2i1 bytes=%u", static_cast<unsigned>(bytes.size()));
                return false;
            }
            return true;
        }
        if (!DecodeImageToL8(bytes.data(), bytes.size(), kCoverSidecarTargetW, kCoverSidecarTargetH, l8) || l8.empty()) {
            ESP_LOGW(TAG, "sidecar decode failed bytes=%u", static_cast<unsigned>(bytes.size()));
            return false;
        }
    } else if (fmt == BookFormat::kCbz) {
        CbzDocument doc;
        if (!doc.Open(book_path)) {
            ESP_LOGW(TAG, "sidecar skipped reason=cbz_open_failed");
            return false;
        }
        RasterImage l8;
        const bool ok = doc.DecodeCoverImageToL8(kCoverSidecarTargetW, kCoverSidecarTargetH, l8);
        doc.Close();
        if (!ok || l8.empty()) {
            DeleteBookCoverSidecar(book_path);
            ESP_LOGW(TAG, "sidecar cover extraction failed format=cbz");
            return false;
        }
        return SaveBookCoverSidecarFromL8(book_path, l8);
    } else {
        EpubDocument doc;
        if (!doc.Open(book_path, false)) {
            ESP_LOGW(TAG, "sidecar skipped reason=epub_open_failed");
            return false;
        }
        const bool ok = doc.DecodeCoverImageToL8(kCoverSidecarTargetW, kCoverSidecarTargetH, l8);
        doc.Close();
        if (!ok || l8.empty()) {
            if constexpr (!kGrayCover) {
                DeleteBookCoverSidecar(book_path);
            }
            ESP_LOGW(TAG, "sidecar cover extraction failed format=epub");
            return false;
        }
    }
    return SaveBookCoverSidecarFromL8(book_path, l8);
}

bool SaveBookCoverSidecarFromL8(const char* book_path, const RasterImage& l8) {
    if (book_path == nullptr || book_path[0] == '\0' || l8.empty()) {
        return false;
    }
    if (!IsUnderBooksDir(book_path)) {
        return false;
    }
    char sidecar[SD_FILE_PATH_CAPACITY];
    // 灰阶封面单独写入 A2L8，旧 A2I1 仍可在提取或写入失败时使用。
    if (!BuildSidecarPath(book_path, sidecar, sizeof(sidecar), kGrayCover)) {
        return false;
    }
    if (!ShouldUpgradeSidecar(sidecar, l8.width, l8.height)) {
        ESP_LOGD(TAG, "sidecar retained width=%u height=%u", l8.width, l8.height);
        return true;
    }
    std::vector<uint8_t> file_bytes;
    if (!EncodeL8ToA2l8(l8, file_bytes) || !ValidateA2l8Bytes(file_bytes.data(), file_bytes.size())) {
        ESP_LOGW(TAG, "sidecar encode failed width=%u height=%u", l8.width, l8.height);
        return false;
    }
    if (!WriteSidecarBytes(sidecar, file_bytes)) {
        ESP_LOGW(TAG, "sidecar write failed bytes=%u", static_cast<unsigned>(file_bytes.size()));
        return false;
    }
    ESP_LOGD(TAG, "sidecar saved bytes=%u width=%u height=%u", static_cast<unsigned>(file_bytes.size()), l8.width,
             l8.height);
    return true;
}

void DeleteBookCoverSidecar(const char* book_path) {
    char sidecar[SD_FILE_PATH_CAPACITY];
    if (!BookCoverSidecarPath(book_path, sidecar, sizeof(sidecar))) {
        return;
    }
    const auto remove_cover = [](const std::string& path) {
        if (unlink(path.c_str()) != 0 && errno != ENOENT) {
            ESP_LOGW(TAG, "operation=remove_cover stage=sidecar errno=%d", errno);
        }
        if (unlink((path + ".tmp").c_str()) != 0 && errno != ENOENT) {
            ESP_LOGW(TAG, "operation=remove_cover stage=temporary errno=%d", errno);
        }
    };
    remove_cover(sidecar);
    // 灰階螢幕升級過的書籍可能同時有兩份快取，雲端取代整本書時一併作廢。
    if (kGrayCover && !std::strstr(sidecar, ".a2i1")) {
        const auto legacy = SdDataBookPath(book_path, ".a2i1");
        if (!legacy.empty()) {
            remove_cover(legacy);
        }
    }
    // 我方閱讀待機封面快取一併作廢，避免換書後顯示舊封面。
    char standby_cache[SD_FILE_PATH_CAPACITY];
    if (BookStandbyCoverCachePath(book_path, standby_cache, sizeof(standby_cache))) {
        remove_cover(standby_cache);
    }
    BookStandbyCoverInvalidateReady(book_path);
}

static bool CoverLoadCancelled(void* context) {
    const auto* abort = static_cast<const std::atomic<bool>*>(context);
    return abort && abort->load();
}

static bool LoadCoverFromDocument(BookInfo& info, int max_w, int max_h, RasterImage& auth_out, bool& unavailable,
                                   const std::atomic<bool>* abort) {
    unavailable = info.format == BookFormat::kTxt;
    auth_out.Reset();
    if (info.format == BookFormat::kEpub) {
        EpubDocument doc;
        if (!doc.Open(info.path.c_str(), false) || (abort && abort->load())) {
            return false;
        }
        if (!doc.Title().empty()) {
            info.title = doc.Title();
        }
        if (!doc.Author().empty()) {
            info.author = doc.Author();
        }
        if (doc.CoverHref().empty()) {
            unavailable = true;
            doc.Close();
            return false;
        }
        const bool ok = doc.DecodeCoverImageToL8(max_w, max_h, auth_out, abort);
        if (!ok) {
            auth_out.Reset();
        }
        doc.Close();
        return ok;
    }

    if (info.format == BookFormat::kCbz) {
        CbzDocument doc;
        if (!doc.Open(info.path.c_str()) || (abort && abort->load())) {
            return false;
        }
        // manifest metadata 回填書架顯示名/作者（同 EPUB 路徑）；
        // 封面快取命中時不開文件、不回填，EPUB 同此既有限制。
        const std::string metadata_title = cbz_pages::ComposeMetadataTitle(
            doc.Metadata(), LangString_BOOK_METADATA_VOLUME_FMT,
            LangString_BOOK_METADATA_NUMBER_FMT);
        if (!metadata_title.empty()) {
            info.title = metadata_title;
        }
        if (!doc.Metadata().author.empty()) {
            info.author = doc.Metadata().author;
        }
        const bool ok = doc.DecodeCoverImageToL8(max_w, max_h, auth_out, abort);
        if (!ok) {
            auth_out.Reset();
        }
        doc.Close();
        return ok;
    }

    if (info.format == BookFormat::kEbook) {
        EbookDocument doc;
        if (!doc.Open(info.path.c_str()) || (abort && abort->load())) {
            return false;
        }
        if (!doc.Title().empty()) {
            info.title = doc.Title();
        }
        if (!doc.Author().empty()) {
            info.author = doc.Author();
        }
        std::vector<uint8_t> bytes;
        const bool ok =
            doc.LoadCoverBytes(bytes) && !bytes.empty() && !(abort && abort->load()) &&
            DecodeImageToL8(bytes.data(), bytes.size(), max_w, max_h, auth_out,
                            CoverLoadCancelled, const_cast<std::atomic<bool>*>(abort));
        if (!ok) {
            auth_out.Reset();
        }
        doc.Close();
        return ok;
    }

    return false;
}

static bool HasGrayPixels(const RasterImage& image) {
    return std::any_of(image.pixels.begin(), image.pixels.end(),
                       [](uint8_t value) { return value != 0 && value != 255; });
}

static bool FitBookCover(RasterImage& source, int max_w, int max_h, RasterImage& out,
                         ThumbnailFit fit, const std::atomic<bool>* abort) try {
    const bool fill = fit == ThumbnailFit::Cover;
    const bool binary = kGrayCover && !HasGrayPixels(source);
    if (!fill && !binary) {
        if ((source.width <= max_w && source.height <= max_h) || !ScaleRasterToFit(source, max_w, max_h, out)) {
            out = std::move(source);
        }
        return !out.empty();
    }

    int width = max_w;
    int height = max_h;
    if (!fill && !FitImageSize(source.width, source.height, max_w, max_h, &width, &height)) {
        return false;
    }
    if (!binary && source.width == width && source.height == height) {
        out = std::move(source);
        return true;
    }

    // 铺满时两轴采用相同的源像素步长，以图像中心为原点，保留裁切边界的分数权重。
    int step_x = source.width;
    int step_y = source.height;
    int dx = 2 * width;
    int dy = 2 * height;
    if (fill) {
        if (source.width * height <= source.height * width) {
            step_y = step_x;
            dy = dx;
        } else {
            step_x = step_y;
            dx = dy;
        }
    }
    // 缩小时按覆盖面积加权。放大时灰阶图按相邻像素插值，二值图至少覆盖两个像素以平滑抖点。
    const int half_w = std::max(step_x, binary ? dx : dx / 2);
    const int half_h = std::max(step_y, binary ? dy : dy / 2);
    out.pixels.resize(size_t(width) * height);
    for (int y = 0; y < height; ++y) {
        if (abort && abort->load()) {
            out.Reset();
            return false;
        }
        const int cy = source.height * (dy / 2) + (2 * y + 1 - height) * step_y;
        const int top = std::max(0, cy - half_h);
        const int bottom = std::min(source.height * dy, cy + half_h);
        for (int x = 0; x < width; ++x) {
            const int cx = source.width * (dx / 2) + (2 * x + 1 - width) * step_x;
            const int left = std::max(0, cx - half_w);
            const int right = std::min(source.width * dx, cx + half_w);
            unsigned sum = 0;
            for (int sy = top / dy; sy * dy < bottom; ++sy) {
                const int rows = std::min(bottom, (sy + 1) * dy) - std::max(top, sy * dy);
                const auto* row = source.pixels.data() + size_t(sy) * source.width;
                unsigned row_sum = 0;
                for (int sx = left / dx; sx * dx < right; ++sx) {
                    const int cols = std::min(right, (sx + 1) * dx) - std::max(left, sx * dx);
                    row_sum += row[sx] * cols;
                }
                sum += row_sum * rows;
            }
            const unsigned area = (right - left) * (bottom - top);
            out.pixels[size_t(y) * width + x] = (sum + area / 2) / area;
        }
    }
    out.width = width;
    out.height = height;
    out.BindDsc();
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "operation=scale_cover result=no_memory fallback=placeholder");
    out.Reset();
    return false;
}

bool BookCoverLoader_LoadBookDetailCover(BookInfo& info, int max_w, int max_h, RasterImage& out,
                                        ThumbnailFit fit, const std::atomic<bool>* abort) {
    out.Reset();
    if (max_w <= 0 || max_h <= 0 || info.path.empty() || (abort && abort->load())) {
        return false;
    }
    if (ListThumbnailUnavailable(info.path.c_str(), info.file_size, info.mtime)) {
        return false;
    }

    // 文件解码中途失败时可能已分配部分像素，不能将其作为完整封面回退。
    const auto decode = [abort](const char* path, int width, int height, RasterImage& image) {
        if (DecodeImageFileToL8(path, width, height, image, CoverLoadCancelled,
                                const_cast<std::atomic<bool>*>(abort)) && !image.empty()) {
            return true;
        }
        image.Reset();
        return false;
    };
    char sidecar[SD_FILE_PATH_CAPACITY];
    const bool in_library = IsUnderBooksDir(info.path.c_str());
    RasterImage source;
    if constexpr (kGrayCover) {
        if (in_library && BuildSidecarPath(info.path.c_str(), sidecar, sizeof(sidecar), true) &&
            access(sidecar, R_OK) == 0 &&
            decode(sidecar, kCoverSidecarTargetW, kCoverSidecarTargetH, source)) {
            // 达到旁路尺寸上限或原图为二值时，重新提取无法提高分辨率。
            const bool enough = fit == ThumbnailFit::Cover
                                    ? source.width >= max_w && source.height >= max_h
                                    : RasterCoversNeed(source.width, source.height, max_w, max_h);
            if (enough || source.width >= kCoverSidecarTargetW || source.height >= kCoverSidecarTargetH ||
                !HasGrayPixels(source)) {
                return FitBookCover(source, max_w, max_h, out, fit, abort);
            }
        }
    } else if (BookCoverSidecarAdequate(info.path.c_str(), max_w, max_h) &&
               BookCoverSidecarPath(info.path.c_str(), sidecar, sizeof(sidecar)) &&
               decode(sidecar, max_w, max_h, out)) {
        return true;
    }
    if (abort && abort->load()) {
        return false;
    }

    // 旁路仅保存完整封面。提取失败或原书封面更小时，仍从已有旁路生成目标尺寸。
    RasterImage auth;
    bool unavailable = false;
    // 我方 LoadCoverFromDocument 保留尺寸參數（待機封面需較大目標框）；
    // 此處比照上游以旁路目標尺寸提取，且僅在原書封面較大時才取代旁路來源。
    const bool loaded =
        LoadCoverFromDocument(info, kCoverSidecarTargetW, kCoverSidecarTargetH, auth, unavailable, abort);
    if (abort && abort->load()) {
        return false;
    }
    if (loaded && !auth.empty() && auth.pixels.size() > source.pixels.size()) {
        SaveBookCoverSidecarFromL8(info.path.c_str(), auth);
        source = std::move(auth);
    }
    if (kGrayCover && source.empty() && in_library) {
        const auto legacy = SdDataBookPath(info.path.c_str(), ".a2i1");
        if (!legacy.empty() && access(legacy.c_str(), R_OK) == 0) {
            decode(legacy.c_str(), kCoverSidecarTargetW, kCoverSidecarTargetH, source);
        }
    }
    if (!source.empty()) {
        return FitBookCover(source, max_w, max_h, out, fit, abort);
    }
    if (unavailable && !(abort && abort->load())) {
        CacheListThumbnail(info.path.c_str(), max_w, max_h, info.file_size, info.mtime, out, fit);
        ESP_LOGD(TAG, "book has no embedded cover format=%u", static_cast<unsigned>(info.format));
    }
    return false;
}

// ---- 閱讀待機封面快取 -------------------------------------------------
// 與書架旁路（320x428）分開保存待機尺寸版本，避免全螢幕顯示放大糊掉，
// 也避免書架每次載入大圖。快取只存 SD、不常駐 RAM；就緒登錄只記路徑。

static constexpr const char* kStandbyCoverSuffix = ".stb.a2l8";
static constexpr uint32_t kStandbyPrepareDelayMs = 4000;  // 等首頁與鄰頁預取先行
static constexpr uint32_t kStandbyPrepareStack = 12 * 1024;

static std::mutex s_standby_cover_mutex;
static std::string s_standby_ready_path;
static std::string s_standby_unavailable_path;
static std::string s_standby_preparing_path;
static uint32_t s_standby_prepare_generation = 0;
static std::atomic<bool> s_standby_prepare_abort{false};

bool BookStandbyCoverCachePath(const char* book_path, char* out, size_t out_sz) {
    if (out == nullptr || out_sz == 0 || !IsUnderBooksDir(book_path)) {
        return false;
    }
    const std::string path = SdDataBookPath(book_path, kStandbyCoverSuffix);
    if (path.empty() || path.size() + 1 > out_sz) {
        return false;
    }
    std::memcpy(out, path.c_str(), path.size() + 1);
    return true;
}

static bool StandbyCoverCacheAdequate(const char* book_path, int target_w, int target_h) {
    char cache[SD_FILE_PATH_CAPACITY];
    if (!BookStandbyCoverCachePath(book_path, cache, sizeof(cache))) {
        return false;
    }
    int w = 0;
    int h = 0;
    return PeekRasterFileSize(cache, &w, &h) && RasterCoversNeed(w, h, target_w, target_h);
}

// 小封面雙線性放大到 fit 矩形尺寸，讓 Park blit 1:1 貼上、不再縮放。
static bool UpscaleRasterToFitBox(const RasterImage& src, int target_w, int target_h, RasterImage& out) {
    out.Reset();
    const ReadingStandbyRect rect = ReadingStandbyFitRect(src.width, src.height, {0, 0, target_w, target_h});
    if (rect.w <= 0 || rect.h <= 0) {
        return false;
    }
    if (rect.w == src.width && rect.h == src.height) {
        out = src;
        return !out.empty();
    }
    try {
        out.pixels.assign(static_cast<size_t>(rect.w) * rect.h, 0xFF);
    } catch (const std::bad_alloc&) {
        out.Reset();
        return false;
    }
    out.width = static_cast<uint16_t>(rect.w);
    out.height = static_cast<uint16_t>(rect.h);
    for (int y = 0; y < rect.h; ++y) {
        const float sy = rect.h > 1 ? static_cast<float>(y) * (src.height - 1) / (rect.h - 1) : 0.0f;
        const int y0 = static_cast<int>(sy);
        const int y1 = std::min(y0 + 1, src.height - 1);
        const float fy = sy - y0;
        const uint8_t* row0 = src.pixels.data() + static_cast<size_t>(y0) * src.width;
        const uint8_t* row1 = src.pixels.data() + static_cast<size_t>(y1) * src.width;
        uint8_t* dst = out.pixels.data() + static_cast<size_t>(y) * rect.w;
        for (int x = 0; x < rect.w; ++x) {
            const float sx = rect.w > 1 ? static_cast<float>(x) * (src.width - 1) / (rect.w - 1) : 0.0f;
            const int x0 = static_cast<int>(sx);
            const int x1 = std::min(x0 + 1, src.width - 1);
            const float fx = sx - x0;
            const float top = row0[x0] * (1.0f - fx) + row0[x1] * fx;
            const float bottom = row1[x0] * (1.0f - fx) + row1[x1] * fx;
            dst[x] = static_cast<uint8_t>(top * (1.0f - fy) + bottom * fy + 0.5f);
        }
        if ((y & 63) == 0) {
            taskYIELD();
        }
    }
    out.BindDsc();
    return !out.empty();
}

struct StandbyCoverPrepareArg {
    std::string book_path;
    BookFormat format = BookFormat::kUnknown;
    int target_w = 0;
    int target_h = 0;
    uint32_t generation = 0;
};

static bool StandbyPrepareStillCurrent(const StandbyCoverPrepareArg& arg) {
    if (s_standby_prepare_abort.load(std::memory_order_acquire) || SdAccessIsQuiescing()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
    return arg.generation == s_standby_prepare_generation;
}

static void StandbyCoverPrepareTask(void* raw) {
    std::unique_ptr<StandbyCoverPrepareArg> arg(static_cast<StandbyCoverPrepareArg*>(raw));
    bool ready = false;
    bool unavailable = false;
    try {
        {
            SdAccessPermit permit;
            ready = StandbyCoverCacheAdequate(arg->book_path.c_str(), arg->target_w, arg->target_h);
        }
        if (!ready) {
            // 重解碼延後：先讓首頁顯示與鄰頁預取跑完，期間換書／進待機即放棄。
            uint32_t waited = 0;
            while (waited < kStandbyPrepareDelayMs && StandbyPrepareStillCurrent(*arg)) {
                vTaskDelay(pdMS_TO_TICKS(200));
                waited += 200;
            }
        }
        if (!ready && StandbyPrepareStillCurrent(*arg)) {
            SdAccessPermit permit;
            // 延遲期間可能已有其他路徑備好快取，重查一次免重解。
            ready = StandbyCoverCacheAdequate(arg->book_path.c_str(), arg->target_w, arg->target_h);
            if (!ready) {
                BookInfo info;
                info.path = arg->book_path;
                info.format = arg->format;
                RasterImage cover;
                if (LoadCoverFromDocument(info, arg->target_w, arg->target_h, cover, unavailable,
                                          &s_standby_prepare_abort) &&
                    !cover.empty() && StandbyPrepareStillCurrent(*arg)) {
                    RasterImage fitted;
                    char cache[SD_FILE_PATH_CAPACITY];
                    std::vector<uint8_t> file_bytes;
                    if (UpscaleRasterToFitBox(cover, arg->target_w, arg->target_h, fitted) &&
                        BookStandbyCoverCachePath(arg->book_path.c_str(), cache, sizeof(cache)) &&
                        EncodeL8ToA2l8(fitted, file_bytes) &&
                        ValidateA2l8Bytes(file_bytes.data(), file_bytes.size()) &&
                        WriteSidecarBytes(cache, file_bytes)) {
                        ready = true;
                        ESP_LOGI(TAG, "standby cover cached %ux%u bytes=%u",
                                 static_cast<unsigned>(fitted.width), static_cast<unsigned>(fitted.height),
                                 static_cast<unsigned>(file_bytes.size()));
                    } else {
                        ESP_LOGW(TAG, "standby cover cache write failed");
                    }
                }
            }
        }
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "standby cover prepare no memory");
        ready = false;
    }
    {
        std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
        if (arg->generation == s_standby_prepare_generation) {
            s_standby_preparing_path.clear();
            if (ready) {
                s_standby_ready_path = arg->book_path;
                s_standby_unavailable_path.clear();
            } else if (unavailable) {
                s_standby_unavailable_path = arg->book_path;
                if (s_standby_ready_path == arg->book_path) {
                    s_standby_ready_path.clear();
                }
            }
        }
    }
    vTaskDeleteWithCaps(nullptr);
}

void BookStandbyCoverPrepareAsync(const char* book_path, BookFormat format, int target_w, int target_h) {
    if (book_path == nullptr || book_path[0] == '\0' || target_w <= 0 || target_h <= 0) {
        return;
    }
    if (format != BookFormat::kEpub && format != BookFormat::kEbook && format != BookFormat::kCbz) {
        std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
        s_standby_unavailable_path = book_path;
        if (s_standby_ready_path == book_path) {
            s_standby_ready_path.clear();
        }
        return;
    }
    auto arg = std::make_unique<StandbyCoverPrepareArg>();
    arg->book_path = book_path;
    arg->format = format;
    arg->target_w = target_w;
    arg->target_h = target_h;
    {
        std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
        if (s_standby_ready_path == book_path || s_standby_unavailable_path == book_path ||
            s_standby_preparing_path == book_path) {
            return;
        }
        arg->generation = ++s_standby_prepare_generation;
        s_standby_preparing_path = book_path;
    }
    s_standby_prepare_abort.store(false, std::memory_order_release);
    // 低優先（與鄰頁預取同級）＋延遲重解碼，不搶首頁與翻頁。
    if (FirmwareCreateTask(StandbyCoverPrepareTask, "stb_cover_prep", kStandbyPrepareStack, arg.get(), 1, nullptr, 0,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
        if (s_standby_preparing_path == book_path) {
            s_standby_preparing_path.clear();
        }
        ESP_LOGW(TAG, "standby cover prepare task create failed");
        return;
    }
    arg.release();
}

void BookStandbyCoverPrepareCancel() {
    s_standby_prepare_abort.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
    ++s_standby_prepare_generation;
    s_standby_preparing_path.clear();
}

bool BookStandbyCoverReady(const char* book_path) {
    if (book_path == nullptr || book_path[0] == '\0') {
        return false;
    }
    std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
    return s_standby_ready_path == book_path;
}

void BookStandbyCoverInvalidateReady(const char* book_path) {
    if (book_path == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(s_standby_cover_mutex);
    if (s_standby_ready_path == book_path) {
        s_standby_ready_path.clear();
    }
}

bool BookStandbyCoverLoad(const char* book_path, int max_w, int max_h, RasterImage& out) {
    out.Reset();
    char cache[SD_FILE_PATH_CAPACITY];
    if (!BookStandbyCoverCachePath(book_path, cache, sizeof(cache))) {
        return false;
    }
    if (!DecodeImageFileToL8(cache, max_w, max_h, out) || out.empty()) {
        out.Reset();
        return false;
    }
    return true;
}
