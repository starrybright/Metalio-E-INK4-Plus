#include "business/reader/page_vision_image.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "boards/common/storage/sd_access.h"
#include "business/conversation/page_vision_plan.h"
#include "business/reader/cbz_document.h"
#include "business/reader/ebook_document.h"
#include "business/reader/epub_document.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/image/image_decode.h"
#include "soc/soc_caps.h"
#if SOC_JPEG_ENCODE_SUPPORTED
#include "boards/common/bus/flash_access.h"
#include "driver/jpeg_encode.h"
#endif

static constexpr const char* TAG = "PageVision";

namespace {

/** @brief 自開文件讀當前頁條目原始 bytes；先查宣告大小再讀，避免超大條目整檔入記憶體 */
bool LoadEntryBytes(const std::string& book_path, BookFormat format, const std::string& href,
                    std::vector<uint8_t>& out, PageVisionImageError& error) {
    SdAccessPermit permit;
    size_t declared = 0;
    bool have_declared = false;
    bool loaded = false;
    if (format == BookFormat::kCbz) {
        auto doc = std::make_unique<CbzDocument>();
        if (!doc->Open(book_path.c_str())) {
            error = PageVisionImageError::kLoadFailed;
            return false;
        }
        have_declared = doc->GetEntrySize(href.c_str(), &declared);
        if (have_declared && declared > kPageVisionEntryMaxBytes) {
            error = PageVisionImageError::kTooLarge;
            return false;
        }
        loaded = doc->LoadEntryBytes(href.c_str(), out, kPageVisionEntryMaxBytes);
    } else if (format == BookFormat::kEpub) {
        auto doc = std::make_unique<EpubDocument>();
        if (!doc->Open(book_path.c_str(), false)) {
            error = PageVisionImageError::kLoadFailed;
            return false;
        }
        have_declared = doc->GetItemUncompressedSize(href.c_str(), &declared);
        if (have_declared && declared > kPageVisionEntryMaxBytes) {
            error = PageVisionImageError::kTooLarge;
            return false;
        }
        loaded = doc->LoadItemBytes(href.c_str(), out, kPageVisionEntryMaxBytes);
    } else if (format == BookFormat::kEbook) {
        auto doc = std::make_unique<EbookDocument>();
        uint32_t offset = 0;
        if (!doc->Open(book_path.c_str()) || !EbookDocument::ParseImageHref(href, offset)) {
            error = PageVisionImageError::kLoadFailed;
            return false;
        }
        loaded = doc->LoadImageBlockBytes(offset, out);
        if (loaded && out.size() > kPageVisionEntryMaxBytes) {
            error = PageVisionImageError::kTooLarge;
            return false;
        }
    } else {
        error = PageVisionImageError::kUnsupported;
        return false;
    }
    if (!loaded || out.empty()) {
        // 宣告大小超限已在讀前擋下；走到這裡的失敗是讀取問題，
        // 不誤報格式不支援（比照頁面圖載入失敗文案分流）。
        error = PageVisionImageError::kLoadFailed;
        return false;
    }
    return true;
}

#if SOC_JPEG_ENCODE_SUPPORTED
/** @brief L8 灰階以 S31 硬體 JPEG 編碼（GRAY 輸入、q85）；寬高白邊補齊 8 的倍數 */
bool EncodeGrayJpegHw(const RasterImage& image, std::vector<uint8_t>& jpeg_out) {
    const int width = PageVisionPaddedDim(image.width);
    const int height = PageVisionPaddedDim(image.height);
    if (width <= 0 || height <= 0) {
        return false;
    }
    const size_t frame_bytes = size_t(width) * size_t(height);
    if (!FirmwarePsramCanAllocate(frame_bytes * 2)) {
        ESP_LOGW(TAG, "operation=encode stage=psram result=insufficient");
        return false;
    }
    // 輸入／輸出緩衝須為 16-byte 對齊 PSRAM（驅動 DMA 要求），
    // 一律經 jpeg_alloc_encoder_mem 配置，不直接餵 vector 像素。
    jpeg_encode_memory_alloc_cfg_t in_cfg{JPEG_ENC_ALLOC_INPUT_BUFFER};
    size_t in_alloc = 0;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> input(
        static_cast<uint8_t*>(jpeg_alloc_encoder_mem(frame_bytes, &in_cfg, &in_alloc)), heap_caps_free);
    jpeg_encode_memory_alloc_cfg_t out_cfg{JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    size_t out_alloc = 0;
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> output(
        static_cast<uint8_t*>(jpeg_alloc_encoder_mem(frame_bytes, &out_cfg, &out_alloc)), heap_caps_free);
    if (!input || !output || in_alloc < frame_bytes) {
        return false;
    }
    std::memset(input.get(), 0xFF, frame_bytes);
    for (int y = 0; y < image.height; ++y) {
        std::memcpy(input.get() + size_t(y) * width,
                    image.pixels.data() + size_t(y) * image.width, image.width);
    }
    jpeg_encode_cfg_t config{};
    config.width = static_cast<uint32_t>(width);
    config.height = static_cast<uint32_t>(height);
    config.src_type = JPEG_ENCODE_IN_FORMAT_GRAY;
    config.sub_sample = JPEG_DOWN_SAMPLING_GRAY;
    config.image_quality = 85;
    // PSRAM DMA 與刷屏互斥（比照相機編碼路徑）；編碼器序列化，
    // 避免與其他硬體 JPEG 工作同時佔用全幅緩衝。
    static std::mutex encode_mutex;
    std::lock_guard<std::mutex> lock(encode_mutex);
    FlashCacheGuard flash_guard;
    jpeg_encode_engine_cfg_t engine_config{};
    engine_config.timeout_ms = 2000;
    jpeg_encoder_handle_t encoder = nullptr;
    if (jpeg_new_encoder_engine(&engine_config, &encoder) != ESP_OK) {
        ESP_LOGW(TAG, "operation=encode stage=engine result=create_failed");
        return false;
    }
    uint32_t length = 0;
    const int64_t started = esp_timer_get_time();
    const esp_err_t err = jpeg_encoder_process(encoder, &config, input.get(),
                                               static_cast<uint32_t>(frame_bytes), output.get(),
                                               static_cast<uint32_t>(out_alloc), &length);
    jpeg_del_encoder_engine(encoder);
    ESP_LOGI(TAG, "operation=encode hw jpeg %dx%d -> %u bytes ok=%d cost=%lldms", width, height,
             static_cast<unsigned>(length), err == ESP_OK ? 1 : 0,
             static_cast<long long>((esp_timer_get_time() - started) / 1000));
    if (err != ESP_OK || length == 0 || length > out_alloc) {
        return false;
    }
    try {
        jpeg_out.assign(output.get(), output.get() + length);
    } catch (const std::bad_alloc&) {
        return false;
    }
    return true;
}
#endif  // SOC_JPEG_ENCODE_SUPPORTED

}  // namespace

bool LoadPageVisionJpeg(const std::string& book_path, BookFormat format, const std::string& href,
                        std::vector<uint8_t>& jpeg_out, PageVisionImageError& error) {
    jpeg_out.clear();
    error = PageVisionImageError::kNone;
    std::vector<uint8_t> entry;
    if (!LoadEntryBytes(book_path, format, href, entry, error)) {
        return false;
    }
    const PageImageKind kind = SniffPageImageKind(entry.data(), entry.size());
    const PageVisionAction action = PlanPageVision(kind, entry.size());
    ESP_LOGI(TAG, "operation=load_page kind=%d entry=%u action=%d", static_cast<int>(kind),
             static_cast<unsigned>(entry.size()), static_cast<int>(action));
    switch (action) {
        case PageVisionAction::kSendRawJpeg:
            jpeg_out = std::move(entry);
            return true;
        case PageVisionAction::kTooLarge:
            error = PageVisionImageError::kTooLarge;
            return false;
        case PageVisionAction::kUnsupported:
            error = PageVisionImageError::kUnsupported;
            return false;
        case PageVisionAction::kReencodeGray:
            break;
    }
#if SOC_JPEG_ENCODE_SUPPORTED
    RasterImage image;
    ImageDecodeError decode_error = ImageDecodeError::kFailed;
    if (!DecodeImageToL8(entry.data(), entry.size(), kPageVisionReencodeMaxW,
                         kPageVisionReencodeMaxH, image, nullptr, nullptr, &decode_error) ||
        image.empty()) {
        ESP_LOGW(TAG, "operation=reencode stage=decode result=failed error=%d",
                 static_cast<int>(decode_error));
        error = decode_error == ImageDecodeError::kUnsupported
                    ? PageVisionImageError::kUnsupported
                    : PageVisionImageError::kLoadFailed;
        return false;
    }
    entry.clear();
    entry.shrink_to_fit();
    if (!EncodeGrayJpegHw(image, jpeg_out)) {
        error = PageVisionImageError::kLoadFailed;
        return false;
    }
    return true;
#else
    error = PageVisionImageError::kUnsupported;
    return false;
#endif
}

bool LoadPageThumbnailL8(const std::string& book_path, BookFormat format, const std::string& href,
                         int max_w, int max_h, RasterImage& out) {
    out.Reset();
    if (book_path.empty() || href.empty() || max_w <= 0 || max_h <= 0) {
        return false;
    }
    SdAccessPermit permit;
    bool ok = false;
    if (format == BookFormat::kCbz) {
        auto doc = std::make_unique<CbzDocument>();
        ok = doc->Open(book_path.c_str()) &&
             doc->DecodeItemImageToL8(href.c_str(), max_w, max_h, out, nullptr, nullptr);
    } else if (format == BookFormat::kEpub) {
        auto doc = std::make_unique<EpubDocument>();
        ok = doc->Open(book_path.c_str(), false) &&
             doc->DecodeItemImageToL8(href.c_str(), max_w, max_h, out, nullptr, nullptr);
    } else if (format == BookFormat::kEbook) {
        auto doc = std::make_unique<EbookDocument>();
        uint32_t offset = 0;
        std::vector<uint8_t> bytes;
        ok = doc->Open(book_path.c_str()) && EbookDocument::ParseImageHref(href, offset) &&
             doc->LoadImageBlockBytes(offset, bytes) &&
             DecodeImageToL8(bytes.data(), bytes.size(), max_w, max_h, out, nullptr, nullptr,
                             nullptr);
    }
    if (!ok || out.empty()) {
        out.Reset();
        ESP_LOGW(TAG, "operation=page_thumb stage=decode result=failed format=%d",
                 static_cast<int>(format));
        return false;
    }
    return true;
}
