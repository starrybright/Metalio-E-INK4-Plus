#include <algorithm>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <memory>
#include <mutex>
#include "zip_image_decode.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/image/image_geometry.h"
#include "reader_types.h"
#include "infra/image/image_stream.h"
#include "infra/image/jpeg_hw_plan.h"
#include "soc/soc_caps.h"
#if SOC_JPEG_DECODE_SUPPORTED
#include "driver/jpeg_decode.h"
#endif

static constexpr const char* TAG = "ZipImage";
static constexpr size_t kChunkIo = 64 * 1024;  // ZIP 条目的分块读取大小（8KB 時 FatFS 交易次數主導延遲）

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
    uint8_t buffer[64 * 1024];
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

#if SOC_JPEG_DECODE_SUPPORTED
// S31 硬體 JPEG：基線灰階單分量頁（伺服器正規化包正是此形狀）整檔讀入
// PSRAM 後硬體解出全幅灰階，再 box 平均降採樣到顯示尺寸。任何不合資格
// 或失敗都回 false，由呼叫端重開條目走既有 TJpgDec 串流路徑，錯誤分類
// 語意不變。引擎單例＋mutex 序列化：當前頁與預取共用，硬體解碼快，
// 序列化不會餓死當前頁，反而避免兩份全幅緩衝同時佔 PSRAM。
static bool DecodeJpegHw(ZipReader& zip, int max_w, int max_h, RasterImage& out,
                         const std::atomic<bool>* abort) {
    const size_t size = zip.EntryStreamUncompSize();
    if (!size || size > 4 * 1024 * 1024 || AbortRequested(abort)) {
        return false;
    }
    jpeg_decode_memory_alloc_cfg_t in_cfg{JPEG_DEC_ALLOC_INPUT_BUFFER};
    size_t in_alloc = 0;
    auto* input = static_cast<uint8_t*>(jpeg_alloc_decoder_mem(size, &in_cfg, &in_alloc));
    if (!input) {
        return false;
    }
    const int64_t read_started = esp_timer_get_time();
    size_t read = 0;
    while (read < size && !AbortRequested(abort)) {
        const size_t n = zip.EntryStreamRead(input + read, std::min(kChunkIo, size - read));
        if (!n) {
            break;
        }
        read += n;
    }
    const int64_t read_ms = (esp_timer_get_time() - read_started) / 1000;
    JpegHwPlan plan;
    bool ok = false;
    if (read == size && !zip.EntryStreamError() && PlanJpegHwDecode(input, size, &plan)) {
        // 輸出尺寸與軟體路徑一致（fit -> scale -> fit），快取鍵不變
        int fit_w = 0;
        int fit_h = 0;
        if (FitImageSize(plan.src_w, plan.src_h, max_w, max_h, &fit_w, &fit_h)) {
            int scale = 0;
            for (int s = 0; s <= 3; ++s) {
                if (std::max(1, plan.src_w >> s) >= fit_w && std::max(1, plan.src_h >> s) >= fit_h) {
                    scale = s;
                } else {
                    break;
                }
            }
            int out_w = 0;
            int out_h = 0;
            FitImageSize(std::max(1, plan.src_w >> scale), std::max(1, plan.src_h >> scale), max_w, max_h,
                         &out_w, &out_h);
            const size_t frame_bytes = size_t(plan.stride) * plan.rows;
            // 全幅緩衝配置也在鎖內：當前頁與預取不會同時佔兩份全幅 PSRAM
            static std::mutex hw_mutex;
            std::lock_guard<std::mutex> lock(hw_mutex);
            const size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (out_w > 0 && out_h > 0 &&
                free_psram > frame_bytes + size_t(out_w) * out_h + kFirmwarePsramReserveBytes) {
                jpeg_decode_memory_alloc_cfg_t out_cfg{JPEG_DEC_ALLOC_OUTPUT_BUFFER};
                size_t out_alloc = 0;
                auto* frame = static_cast<uint8_t*>(jpeg_alloc_decoder_mem(frame_bytes, &out_cfg, &out_alloc));
                if (frame) {
                    static jpeg_decoder_handle_t engine = nullptr;
                    if (!engine) {
                        jpeg_decode_engine_cfg_t eng_cfg{};
                        eng_cfg.intr_priority = 0;
                        eng_cfg.timeout_ms = 2000;
                        if (jpeg_new_decoder_engine(&eng_cfg, &engine) != ESP_OK) {
                            engine = nullptr;
                            ESP_LOGW(TAG, "decode=hw jpeg engine create fail, fallback sw");
                        }
                    }
                    if (engine && !AbortRequested(abort)) {
                        jpeg_decode_cfg_t cfg{};
                        cfg.output_format = JPEG_DECODE_OUT_FORMAT_GRAY;
                        cfg.rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_RGB;
                        cfg.conv_std = JPEG_YUV_RGB_CONV_STD_BT601;
                        uint32_t out_size = 0;
                        const int64_t started = esp_timer_get_time();
                        const esp_err_t err = jpeg_decoder_process(
                            engine, &cfg, input, static_cast<uint32_t>(size), frame,
                            static_cast<uint32_t>(out_alloc), &out_size);
                        const int64_t cost_ms = (esp_timer_get_time() - started) / 1000;
                        int64_t down_ms = 0;
                        if (err == ESP_OK && out_size >= frame_bytes && !AbortRequested(abort)) {
                            try {
                                // resize 為 default-init 不填值，box 寫滿每像素。
                                out.pixels.resize(size_t(out_w) * out_h);
                                out.width = static_cast<uint16_t>(out_w);
                                out.height = static_cast<uint16_t>(out_h);
                                const int64_t down_started = esp_timer_get_time();
                                // 邊界表快取僅在此 hw_mutex 序列化路徑使用。
                                static gray_box::BoundaryTable box_table_x;
                                static gray_box::BoundaryTable box_table_y;
                                DownsampleGrayBox(frame, plan.src_w, plan.src_h, plan.stride,
                                                  out.pixels.data(), out_w, out_h, &box_table_x,
                                                  &box_table_y);
                                down_ms = (esp_timer_get_time() - down_started) / 1000;
                                out.BindDsc();
                                ok = true;
                            } catch (const std::bad_alloc&) {
                                out.Reset();
                            }
                        }
                        ESP_LOGI(TAG,
                                 "decode=hw jpeg %dx%d -> %dx%d ok=%d err=%d cost=%lldms read=%lldms "
                                 "down=%lldms bytes=%u",
                                 plan.src_w, plan.src_h, out_w, out_h, ok, static_cast<int>(err), cost_ms,
                                 read_ms, down_ms, static_cast<unsigned>(size));
                    }
                    heap_caps_free(frame);
                }
            }
        }
    }
    heap_caps_free(input);
    if (!ok) {
        out.Reset();
    }
    return ok;
}
#endif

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
    if (!zip.OpenEntryStream(entry_name, /*skip_crc=*/true)) {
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
    if (!zip.OpenEntryStream(entry_name, /*skip_crc=*/true)) {
        SetError(error, MapZipError(zip.Error()));
        return false;
    }
    bool ok = false;
    bool used_hw = false;
    auto buffered = std::make_unique<BufferedZipInput>();
    buffered->zip = &zip;
    const ImageDecodeInput input{buffered.get(), ReadZipImage};
    if (head[0] == 0xFF && head[1] == 0xD8) {
#if SOC_JPEG_DECODE_SUPPORTED
        // 硬體優先（基線灰階頁）；不合資格/失敗重開條目回退軟體串流
        ok = DecodeJpegHw(zip, max_w, max_h, out, abort);
        used_hw = ok;
        if (!ok && !AbortRequested(abort)) {
            zip.CloseEntryStream();
            if (!zip.OpenEntryStream(entry_name, /*skip_crc=*/true)) {
                SetError(error, MapZipError(zip.Error()));
                return false;
            }
        }
#endif
        if (!ok && !AbortRequested(abort)) {
            const int64_t started = esp_timer_get_time();
            ok = DecodeJpegStreamToL8(input, max_w, max_h, out, ZipImageCancelled,
                                      const_cast<std::atomic<bool>*>(abort), error);
            ESP_LOGI(TAG, "decode=sw jpeg ok=%d cost=%lldms", ok, (esp_timer_get_time() - started) / 1000);
        }
        if (!ok && !AbortRequested(abort)) {
            // 缓冲回退是更强的解码器（渐进式 JPEG 等）；其分类覆盖流式
            // 结果，例如流式 kUnsupported 但回退因内存失败应归 kNoMemory
            // 以便上层重试，而不是误报格式不支持。
            zip.CloseEntryStream();
            if (zip.OpenEntryStream(entry_name, /*skip_crc=*/true)) {
                ok = DecodeImageBuffered(zip, max_w, max_h, out, abort, error);
            } else {
                SetError(error, MapZipError(zip.Error()));
            }
        }
    } else if (std::memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
        ok = DecodePngStreamToL8(input, max_w, max_h, out, ZipImageCancelled,
                                 const_cast<std::atomic<bool>*>(abort), error);
    } else {
        ESP_LOGW(TAG, "operation=decode_zip result=unsupported");
        SetError(error, ImageDecodeError::kUnsupported);
    }

    if (AbortRequested(abort) && !ok) {
        ESP_LOGI(TAG, "operation=decode_zip result=cancelled");
        SetError(error, ImageDecodeError::kCancelled);
        out.Reset();
        out.ReleasePixels();
    } else if (zip.EntryStreamError()) {
        ESP_LOGW(TAG, "operation=decode_zip result=read_error");
        if (ok) {
            SetError(error, MapZipError(zip.Error()));
        }
        ok = false;
        out.Reset();
        out.ReleasePixels();
    }
    if (ok) {
        SetError(error, ImageDecodeError::kNone);
    }
    zip.CloseEntryStream();
    if (ok) {
        ESP_LOGI(TAG, "operation=decode_zip result=ok path=%s out=%ux%u", used_hw ? "hw" : "sw", out.width,
                 out.height);
    }
    return ok;
}
