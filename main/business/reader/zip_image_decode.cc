#include <algorithm>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <memory>
#include "zip_image_decode.h"
#include "infra/image/image_stream.h"

static constexpr const char* TAG = "ZipImage";
static constexpr size_t kChunkIo = 8 * 1024;  // ZIP 条目的分块读取大小

static bool StreamReadExact(ZipReader& zip, uint8_t* dst, size_t n) {
    size_t got = 0;
    while (got < n) {
        const size_t r = zip.EntryStreamRead(dst + got, n - got);
        if (r == 0) {
            return false;
        }
        got += r;
    }
    return true;
}

static bool AbortRequested(const std::atomic<bool>* abort) {
    return abort != nullptr && abort->load(std::memory_order_relaxed);
}

// TJpgDec 輸入緩衝固定 512B，逐次 fread 會把 SD 讀取切成 sector 粒度；
// 這層以 16KB 大塊補充、逐小塊供應，CRC 仍在 EntryStreamRead 內對大塊計算。
struct BufferedZipInput {
    ZipReader* zip = nullptr;
    uint8_t buffer[16 * 1024];
    size_t pos = 0;
    size_t len = 0;
};

static size_t ReadZipImage(void* context, uint8_t* bytes, size_t count) {
    auto& input = *static_cast<BufferedZipInput*>(context);
    size_t done = 0;
    while (done < count) {
        if (input.pos >= input.len) {
            input.len = input.zip->EntryStreamRead(input.buffer, sizeof(input.buffer));
            input.pos = 0;
            if (input.len == 0) {
                break;
            }
        }
        const size_t take = std::min(count - done, input.len - input.pos);
        if (bytes) {
            std::memcpy(bytes + done, input.buffer + input.pos, take);
        }
        input.pos += take;
        done += take;
    }
    return done;
}

static bool ZipImageCancelled(void* context) {
    return AbortRequested(static_cast<const std::atomic<bool>*>(context));
}

static void SetError(ImageDecodeError* error, ImageDecodeError value) {
    if (error) {
        *error = value;
    }
}

// ZipReader 的 BookReadError 映射到解码分类；条目不存在等结构问题归
// kInvalidData（可重试一次），压缩方式不支持归 kUnsupported（不重试）。
static ImageDecodeError MapZipError(BookReadError zip_error) {
    switch (zip_error) {
        case BookReadError::kUnsupported:
            return ImageDecodeError::kUnsupported;
        case BookReadError::kNoMemory:
            return ImageDecodeError::kNoMemory;
        case BookReadError::kFileIo:
        case BookReadError::kCacheIo:
            return ImageDecodeError::kFileIo;
        case BookReadError::kCancelled:
            return ImageDecodeError::kCancelled;
        default:
            return ImageDecodeError::kInvalidData;
    }
}

static bool DecodeImageBuffered(ZipReader& zip, int max_w, int max_h, RasterImage& out,
                                const std::atomic<bool>* abort, ImageDecodeError* error) {
    out.Reset();
    const size_t size = zip.EntryStreamUncompSize();
    if (AbortRequested(abort)) {
        SetError(error, ImageDecodeError::kCancelled);
        return false;
    }
    if (!size) {
        SetError(error, ImageDecodeError::kInvalidData);
        return false;
    }
    if (size > 4 * 1024 * 1024) {
        SetError(error, ImageDecodeError::kUnsupported);
        return false;
    }
    auto* compressed = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!compressed) {
        SetError(error, ImageDecodeError::kNoMemory);
        return false;
    }
    size_t read = 0;
    while (read < size && !AbortRequested(abort)) {
        const size_t n = zip.EntryStreamRead(compressed + read, std::min(kChunkIo, size - read));
        if (!n) {
            break;
        }
        read += n;
    }
    bool ok = false;
    if (read != size || zip.EntryStreamError()) {
        SetError(error, AbortRequested(abort) ? ImageDecodeError::kCancelled : ImageDecodeError::kFileIo);
    } else if (AbortRequested(abort)) {
        SetError(error, ImageDecodeError::kCancelled);
    } else {
        ok = DecodeImageToL8(
            compressed, size, max_w, max_h, out,
            [](void* p) { return AbortRequested(static_cast<const std::atomic<bool>*>(p)); },
            const_cast<std::atomic<bool>*>(abort), error);
    }
    heap_caps_free(compressed);
    ESP_LOGI(TAG, "decode=image software fit bytes=%u ok=%d", static_cast<unsigned>(size), ok);
    return ok;
}

bool DecodeZipEntryImageToL8(ZipReader& zip, const char* entry_name, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort, ImageDecodeError* error) {
    out.Reset();
    SetError(error, ImageDecodeError::kFailed);
    if (entry_name == nullptr || max_w <= 0 || max_h <= 0) {
        SetError(error, ImageDecodeError::kInvalidArgument);
        return false;
    }
    if (AbortRequested(abort)) {
        SetError(error, ImageDecodeError::kCancelled);
        return false;
    }
    if (!zip.OpenEntryStream(entry_name)) {
        SetError(error, MapZipError(zip.Error()));
        return false;
    }

    uint8_t head[8];
    if (!StreamReadExact(zip, head, 8)) {
        SetError(error, AbortRequested(abort) ? ImageDecodeError::kCancelled
                                              : MapZipError(zip.Error()));
        zip.CloseEntryStream();
        return false;
    }
    zip.CloseEntryStream();
    if (AbortRequested(abort)) {
        SetError(error, ImageDecodeError::kCancelled);
        return false;
    }
    if (!zip.OpenEntryStream(entry_name)) {
        SetError(error, MapZipError(zip.Error()));
        return false;
    }

    bool ok = false;
    auto buffered = std::make_unique<BufferedZipInput>();
    buffered->zip = &zip;
    if (head[0] == 0xFF && head[1] == 0xD8) {
        ok = DecodeJpegStreamToL8({buffered.get(), ReadZipImage}, max_w, max_h, out, ZipImageCancelled,
                                  const_cast<std::atomic<bool>*>(abort), error);
        if (!ok && !AbortRequested(abort)) {
            // 缓冲回退是更强的解码器（渐进式 JPEG 等）；其分类覆盖流式
            // 结果，例如流式 kUnsupported 但回退因内存失败应归 kNoMemory
            // 以便上层重试，而不是误报格式不支持。
            zip.CloseEntryStream();
            if (zip.OpenEntryStream(entry_name)) {
                ok = DecodeImageBuffered(zip, max_w, max_h, out, abort, error);
            } else {
                SetError(error, MapZipError(zip.Error()));
            }
        }
    } else if (std::memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
        ok = DecodePngStreamToL8({buffered.get(), ReadZipImage}, max_w, max_h, out, ZipImageCancelled,
                                 const_cast<std::atomic<bool>*>(abort), error);
    } else {
        ESP_LOGW(TAG, "operation=decode_zip result=unsupported");
        SetError(error, ImageDecodeError::kUnsupported);
    }

    if (AbortRequested(abort)) {
        ESP_LOGI(TAG, "operation=decode_zip result=cancelled");
        SetError(error, ImageDecodeError::kCancelled);
        ok = false;
        out.Reset();
        std::vector<uint8_t>().swap(out.pixels);
    } else if (zip.EntryStreamError()) {
        ESP_LOGW(TAG, "operation=decode_zip result=read_error");
        if (ok) {
            SetError(error, MapZipError(zip.Error()));
        }
        ok = false;
        out.Reset();
        std::vector<uint8_t>().swap(out.pixels);
    }
    if (ok) {
        SetError(error, ImageDecodeError::kNone);
    }
    zip.CloseEntryStream();
    if (ok) {
        ESP_LOGI(TAG, "operation=decode_zip result=ok out=%ux%u", out.width, out.height);
    }
    return ok;
}
