#include <algorithm>
#include <atomic>
#include <cerrno>
#include <memory>
#include <mutex>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <vector>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "a2ui_image.h"
#include "a2ui_img_cache.h"
#include "infra/tasks/task_create.h"
#include "infra/diagnostics/firmware_memory.h"
#include "boards/common/board/board.h"
#include "infra/image/image_decode.h"
#include "business/reader/reader_types.h"
#include "infra/network/http/api_http.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"
#include "ui/common/runtime/page_lifecycle.h"

static const char* TAG = "a2ui_image";

#define A2UI_IMG_MAX_DOWNLOAD (2 * 1024 * 1024)  // 压缩图片下载大小上限，解码结果统一使用 L8 格式
#define A2UI_IMG_MAX_LOCAL (1024 * 1024)         // mem:// local blobs may be A2L8 (~440×280 L8 ≈ 123KB).
#define A2UI_IMG_TASK_STACK (12 * 1024)
#define A2UI_IMG_TASK_PRIO 4

#pragma pack(push, 1)

typedef struct {
    uint32_t magic; /* A2UI_L8_MAGIC */
    uint16_t width;
    uint16_t height;
} a2ui_l8_hdr_t;

#pragma pack(pop)

typedef struct a2ui_img_job {
    lv_obj_t* img_obj;
    char* url;
    uint32_t generation;  // 提交时绑定，工作者不得重新绑定页面代次
    struct a2ui_img_job* next;
} a2ui_img_job_t;

struct A2uiBitmap {
    lv_image_dsc_t dsc{};
    uint8_t* blob = nullptr;       // A2L8 直接持有原包
    RasterImage::PixelBuffer decoded;  // 其他格式接管解码结果

    ~A2uiBitmap() {
        if (dsc.data) {
            lv_image_cache_drop(&dsc);
        }
        heap_caps_free(blob);
    }
};

struct a2ui_img_surface_t {
    lv_obj_t* img_obj = nullptr;
    std::shared_ptr<A2uiBitmap> bitmap;
    bool local = false; // 本地照片只有缩略图
};

/*
 * Architecture (multi-surface, single-flight FIFO):
 *
 *   LVGL thread                         worker task (at most one)
 *   -----------                         -------------------------
 *   load_async → alloc surface
 *             → enqueue FIFO
 *             → idle? xTaskCreate
 *   abort/clear → gen++, drain queue
 *   clear       → free all surfaces
 *
 *   worker: dequeue → cache/HTTP → apply to that surface → next
 *
 * Rules:
 * - Only LVGL thread calls load_async / clear (via a2ui_render under DisplayLock).
 * - s_worker_alive is the busy flag (not TaskHandle — create can return after
 *   the task already finished on the other core).
 * - gen++ only on abort/clear — never on enqueue (siblings must not cancel each other).
 * - clear(): destroy lv_image objs FIRST, then clear() — never free surface buf
 *   while an object still references its dsc.
 */
static a2ui_img_surface_t s_surfaces[A2UI_IMG_MAX_SURFACES];
static std::atomic<uint32_t> s_job_gen{0};
static lv_display_t* s_disp;
static char s_http_origin[96];

static a2ui_img_job_t* s_queue_head;
static a2ui_img_job_t* s_queue_tail;
static bool s_worker_alive;
static portMUX_TYPE s_job_mux = portMUX_INITIALIZER_UNLOCKED;

#define A2UI_IMG_LOCAL_SLOTS 8  // 内存中的 A2I1 预加载数据，翻页取消与清理时保留

typedef struct {
    char url[128];
    uint8_t* data;
    size_t len;
} a2ui_img_local_t;

static a2ui_img_local_t s_local[A2UI_IMG_LOCAL_SLOTS];
static std::mutex s_local_mu;
static int s_local_rr = 0;

static void free_job(a2ui_img_job_t* job) {
    if (!job) {
        return;
    }
    free(job->url);
    free(job);
}

static void drain_queue(void) {
    portENTER_CRITICAL(&s_job_mux);
    a2ui_img_job_t* head = s_queue_head;
    s_queue_head = NULL;
    s_queue_tail = NULL;
    portEXIT_CRITICAL(&s_job_mux);

    while (head) {
        a2ui_img_job_t* next = head->next;
        free_job(head);
        head = next;
    }
}

// 取出队首任务；队列为空时清除工作任务存活标志
static a2ui_img_job_t* dequeue_job_or_idle(void) {
    a2ui_img_job_t* job = NULL;
    portENTER_CRITICAL(&s_job_mux);
    job = s_queue_head;
    if (job) {
        s_queue_head = job->next;
        if (s_queue_head == NULL) {
            s_queue_tail = NULL;
        }
        job->next = NULL;
    } else {
        s_worker_alive = false;
    }
    portEXIT_CRITICAL(&s_job_mux);
    return job;
}

static bool job_cancelled(uint32_t gen) {
    return gen != s_job_gen.load(std::memory_order_acquire);
}

static a2ui_img_surface_t* surface_find(lv_obj_t* img_obj) {
    if (!img_obj) {
        return NULL;
    }
    for (int i = 0; i < A2UI_IMG_MAX_SURFACES; i++) {
        if (s_surfaces[i].img_obj == img_obj) {
            return &s_surfaces[i];
        }
    }
    return NULL;
}

// 绑定空闲槽位或返回已有槽位，仅供 LVGL 线程调用
static a2ui_img_surface_t* surface_get_or_alloc(lv_obj_t* img_obj) {
    a2ui_img_surface_t* existing = surface_find(img_obj);
    if (existing) {
        return existing;
    }
    for (int i = 0; i < A2UI_IMG_MAX_SURFACES; i++) {
        if (s_surfaces[i].img_obj == NULL) {
            s_surfaces[i].img_obj = img_obj;
            return &s_surfaces[i];
        }
    }
    return NULL;
}

static bool host_is_loopback(const char* host, size_t host_len) {
    if (host_len == 9 && strncasecmp(host, "localhost", 9) == 0) {
        return true;
    }
    if (host_len == 9 && strncmp(host, "127.0.0.1", 9) == 0) {
        return true;
    }
    if (host_len == 3 && strncmp(host, "::1", 3) == 0) {
        return true;
    }
    return false;
}

// 使用配置的来源解析相对地址或本地地址，返回值由调用方释放
static char* resolve_image_url(const char* url) {
    if (!url || !url[0]) {
        return NULL;
    }

    /* Local schemes / absolute SD paths: never rewrite to http_origin. */
    if (strncmp(url, "file://", 7) == 0 || strncmp(url, "mem://", 6) == 0) {
        return strdup(url);
    }

    if (url[0] == '/' && s_http_origin[0]) {
        size_t need = strlen(s_http_origin) + strlen(url) + 1;
        char* out = static_cast<char*>(malloc(need));
        if (!out) {
            return NULL;
        }
        snprintf(out, need, "%s%s", s_http_origin, url);
        return out;
    }

    const char* scheme_end = strstr(url, "://");
    if (!scheme_end || !s_http_origin[0]) {
        return strdup(url);
    }

    const char* host = scheme_end + 3;
    const char* path = strchr(host, '/');
    size_t host_len = path ? static_cast<size_t>(path - host) : strlen(host);
    const char* colon = static_cast<const char*>(memchr(host, ':', host_len));
    size_t name_len = colon ? static_cast<size_t>(colon - host) : host_len;

    if (!host_is_loopback(host, name_len)) {
        return strdup(url);
    }

    if (!path) {
        return strdup(s_http_origin);
    }

    size_t need = strlen(s_http_origin) + strlen(path) + 1;
    char* out = static_cast<char*>(malloc(need));
    if (!out) {
        return NULL;
    }
    snprintf(out, need, "%s%s", s_http_origin, path);
    return out;
}

static esp_err_t local_blob_load(const char* url, uint8_t** out_buf, int* out_len) {
    *out_buf = NULL;
    *out_len = 0;
    if (!url || !url[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    std::lock_guard<std::mutex> lock(s_local_mu);
    for (int i = 0; i < A2UI_IMG_LOCAL_SLOTS; ++i) {
        if (s_local[i].data && s_local[i].url[0] && strcmp(s_local[i].url, url) == 0) {
            uint8_t* copy =
                static_cast<uint8_t*>(FirmwareAllocatePsram(s_local[i].len));
            if (!copy) {
                return ESP_ERR_NO_MEM;
            }
            memcpy(copy, s_local[i].data, s_local[i].len);
            *out_buf = copy;
            *out_len = static_cast<int>(s_local[i].len);
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

// 从本地文件分块读取图片到 PSRAM
static esp_err_t file_load(const char* url, uint8_t** out_buf, int* out_len) {
    *out_buf = NULL;
    *out_len = 0;
    if (!url || !url[0]) {
        return ESP_ERR_INVALID_ARG;
    }

    const char* path = url;
    if (strncmp(url, "file://", 7) == 0) {
        path = url + 7;
        if (path[0] == '/' && path[1] == '/') {
            path += 1;
        } else if (path[0] != '/') {
            return ESP_ERR_INVALID_ARG;
        }
    } else if (url[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }

    FILE* f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "image file open failed errno=%d", errno);
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return ESP_FAIL;
    }
    long sz = ftell(f);
    if (sz <= 0 || sz > A2UI_IMG_MAX_LOCAL) {
        fclose(f);
        ESP_LOGW(TAG, "image file has invalid size=%ld", sz);
        return ESP_ERR_INVALID_SIZE;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return ESP_FAIL;
    }
    uint8_t* buf =
        static_cast<uint8_t*>(FirmwareAllocatePsram(static_cast<size_t>(sz)));
    if (!buf) {
        fclose(f);
        return ESP_ERR_NO_MEM;
    }
    const size_t n = fread(buf, 1, static_cast<size_t>(sz), f);
    fclose(f);
    if (n != static_cast<size_t>(sz)) {
        heap_caps_free(buf);
        return ESP_FAIL;
    }
    *out_buf = buf;
    *out_len = static_cast<int>(sz);
    ESP_LOGD(TAG, "image file loaded bytes=%d", *out_len);
    return ESP_OK;
}

static bool url_is_local_path(const char* url) {
    if (!url || !url[0]) {
        return false;
    }
    if (strncmp(url, "file://", 7) == 0) {
        return true;
    }
    if (url[0] == '/' && strstr(url, "://") == NULL) {
        return true;
    }
    return false;
}

// 逐块检查任务代次，使翻页可及时取消下载
static esp_err_t http_download(const char* url, uint8_t** out_buf, int* out_len, uint32_t gen) {
    *out_buf = NULL;
    *out_len = 0;

    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGE(TAG, "no network");
        return ESP_ERR_INVALID_STATE;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        ESP_LOGE(TAG, "CreateHttp failed");
        return ESP_ERR_NO_MEM;
    }

    http->SetTimeout(15000);
    http->SetKeepAlive(false);
    ApiApplyCommonHeaders(http.get());

    if (!http->Open("GET", url)) {
        ESP_LOGE(TAG, "http open failed err=0x%x", http->GetLastError());
        return ESP_FAIL;
    }

    const int status = http->GetStatusCode();
    if (status < 200 || status >= 300) {
        ESP_LOGE(TAG, "http status %d", status);
        http->Close();
        return ESP_FAIL;
    }

    size_t content_length = http->GetBodyLength();
    if (content_length > static_cast<size_t>(A2UI_IMG_MAX_DOWNLOAD)) {
        ESP_LOGW(TAG, "skip download: Content-Length %u > max %d", static_cast<unsigned>(content_length),
                 A2UI_IMG_MAX_DOWNLOAD);
        http->Close();
        return ESP_ERR_INVALID_SIZE;
    }
    int cap = content_length > 0 ? static_cast<int>(content_length) : A2UI_IMG_MAX_DOWNLOAD;
    if (cap > A2UI_IMG_MAX_DOWNLOAD) {
        cap = A2UI_IMG_MAX_DOWNLOAD;
    }

    uint8_t* buf = static_cast<uint8_t*>(FirmwareAllocatePsram(cap));
    if (!buf) {
        http->Close();
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_OK;
    int total = 0;
    while (total < cap) {
        if (job_cancelled(gen)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        int n = http->Read(reinterpret_cast<char*>(buf) + total, static_cast<size_t>(cap - total));
        if (n < 0) {
            err = ESP_FAIL;
            break;
        }
        if (n == 0) {
            break;
        }
        total += n;
    }
    http->Close();

    if (err != ESP_OK || total < 8) {
        heap_caps_free(buf);
        return err != ESP_OK ? err : ESP_FAIL;
    }

    *out_buf = buf;
    *out_len = total;
    ESP_LOGD(TAG, "downloaded %d bytes", total);
    return ESP_OK;
}

// 异步任务先解码再加显示锁，仅已绑定的图像需要在锁内清理 LVGL 缓存。
static bool apply_image(lv_obj_t* img_obj, uint8_t* owned_blob, int blob_len, uint32_t gen, bool already_locked) try {
    std::unique_ptr<uint8_t, decltype(&heap_caps_free)> data(owned_blob, heap_caps_free);
    if (!img_obj || !data || blob_len < 4 || job_cancelled(gen)) {
        return false;
    }

    auto bitmap = std::make_shared<A2uiBitmap>();
    int width = 0, height = 0;
    const uint8_t* pixels = nullptr;
    if (ValidateA2l8Bytes(data.get(), blob_len)) {
        const auto* header = reinterpret_cast<const a2ui_l8_hdr_t*>(data.get());
        width = header->width;
        height = header->height;
        bitmap->blob = data.release();
        pixels = bitmap->blob + sizeof(a2ui_l8_hdr_t);
    } else {
        RasterImage raster;
        if (!DecodeImageToL8(data.get(), blob_len, 640, 640, raster) || raster.empty()) {
            ESP_LOGW(TAG, "operation=apply_image stage=decode bytes=%d", blob_len);
            return false;
        }
        data.reset();
        width = raster.width;
        height = raster.height;
        bitmap->decoded = std::move(raster.pixels);
        pixels = bitmap->decoded.data();
    }

    auto* adapter = LVAdapterDisplay::Instance();
    if (!already_locked && (!adapter || !adapter->IsReady() || !adapter->LockUi(-1))) {
        ESP_LOGW(TAG, "operation=apply_image stage=lock_ui");
        return false;
    }
    const auto unlock = [](LVAdapterDisplay* display) { display->UnlockUi(); };
    std::unique_ptr<LVAdapterDisplay, decltype(unlock)> guard(already_locked ? nullptr : adapter, unlock);
    if (job_cancelled(gen) || !lv_obj_is_valid(img_obj)) {
        return false;
    }
    auto* surface = surface_find(img_obj);
    if (!surface) {
        return false;
    }

    auto& dsc = bitmap->dsc;
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_L8;
    dsc.header.w = width;
    dsc.header.h = height;
    dsc.header.stride = width;
    dsc.data_size = size_t(width) * height;
    dsc.data = pixels;
    lv_image_set_src(img_obj, &dsc);
    surface->bitmap = std::move(bitmap);
    // 保留分页预留的框，避免异步回填时移动后续正文。
    const bool fits = width <= lv_obj_get_style_width(img_obj, LV_PART_MAIN) &&
                      height <= lv_obj_get_style_height(img_obj, LV_PART_MAIN);
    lv_image_set_inner_align(img_obj, fits ? LV_IMAGE_ALIGN_CENTER : LV_IMAGE_ALIGN_CONTAIN);
    EpdSetContentRole(img_obj, EpdContentRole::AssistantImage);
    lv_obj_remove_flag(img_obj, LV_OBJ_FLAG_HIDDEN);
    if (!already_locked) {
        UiPageLifecycle::MarkDetails(img_obj);
    }
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=apply_image stage=allocate bytes=%d", blob_len);
    return false;
}

// 下载和缓存读取共用同一套格式校验与转换。
static esp_err_t normalize_payload(uint8_t*& buffer, int& length) {
    if (!buffer || length < 4) {
        return ESP_FAIL;
    }
    if (!memcmp(buffer, "A2L8", 4)) {
        return length <= A2UI_IMG_MAX_LOCAL && ValidateA2l8Bytes(buffer, length) ? ESP_OK : ESP_FAIL;
    }
    if (!memcmp(buffer, "A2I1", 4)) {
        if (!ValidateA2i1Bytes(buffer, length)) {
            ESP_LOGW(TAG, "invalid A2I1 payload bytes=%d", length);
            return ESP_FAIL;
        }
        // 仅将百问的黑白调色板转为 ARGB，避免黑色被解码为透明色。
        static constexpr uint8_t kBaiwenPalette[] = {0, 0, 0, 255, 255, 255, 255, 255};
        uint8_t* palette = buffer + 12;
        if (memcmp(palette, kBaiwenPalette, sizeof(kBaiwenPalette)) == 0) {
            std::swap(palette[0], palette[3]);
        }
        return ESP_OK;
    }
    RasterImage raster;
    std::vector<uint8_t> encoded;
    if (!DecodeImageToL8(buffer, length, 640, 640, raster) || !EncodeL8ToA2l8(raster, encoded) ||
        encoded.size() > A2UI_IMG_MAX_LOCAL) {
        return ESP_FAIL;
    }
    auto* converted = static_cast<uint8_t*>(FirmwareAllocatePsram(encoded.size()));
    if (!converted) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(converted, encoded.data(), encoded.size());
    heap_caps_free(buffer);
    buffer = converted;
    length = encoded.size();
    return ESP_OK;
}

static void image_task(void* arg) {
    a2ui_img_job_t* job = static_cast<a2ui_img_job_t*>(arg);

    while (job) {
        const uint32_t gen = job->generation;
        uint8_t* buf = NULL;
        size_t len_sz = 0;
        int len = 0;
        bool from_cache = false;

        esp_err_t err = ESP_FAIL;
        if (job_cancelled(gen)) {
            goto next_job;
        }
        /* 1) RAM put_local (mem:// / preloaded file://) */
        err = local_blob_load(job->url, &buf, &len);
        if (err == ESP_OK && buf && len > 0) {
            from_cache = true;
        } else {
            buf = NULL;
            len = 0;
            err = ESP_FAIL;
        }

        /* 2) SD session cache */
        if (err != ESP_OK && a2ui_img_cache_is_ready()) {
            err = a2ui_img_cache_load(job->url, &buf, &len_sz);
            if (err == ESP_OK && buf && len_sz > 0) {
                len = static_cast<int>(len_sz);
                from_cache = true;
            } else {
                buf = NULL;
                len_sz = 0;
                err = ESP_FAIL;
            }
        }

        /* 3) Local file path / HTTP */
        if (err != ESP_OK) {
            if (job_cancelled(gen)) {
                goto next_job;
            }
            if (url_is_local_path(job->url)) {
                err = file_load(job->url, &buf, &len);
            } else {
                err = http_download(job->url, &buf, &len, gen);
            }
            if (err != ESP_OK || job_cancelled(gen)) {
                goto next_job;
            }
            from_cache = false;
        } else if (job_cancelled(gen)) {
            goto next_job;
        }

        err = normalize_payload(buf, len);
        if (err != ESP_OK && from_cache) {
            a2ui_img_cache_invalidate(job->url);
            heap_caps_free(buf);
            buf = nullptr;
            len = 0;
            if (job_cancelled(gen)) {
                goto next_job;
            }
            if (url_is_local_path(job->url)) {
                err = file_load(job->url, &buf, &len);
            } else if (strncmp(job->url, "mem://", 6)) {
                err = http_download(job->url, &buf, &len, gen);
            } else {
                err = ESP_FAIL;
            }
            from_cache = false;
            if (err == ESP_OK) {
                err = normalize_payload(buf, len);
            }
        }
        if (err != ESP_OK || job_cancelled(gen)) {
            goto next_job;
        }

        {
            /* Cache both lossless gray payloads and legacy binary payloads. */
            const bool do_store = !from_cache && a2ui_img_cache_is_ready();
            if (do_store) {
                a2ui_img_cache_store(job->url, buf, static_cast<size_t>(len));
            }
            apply_image(job->img_obj, buf, len, gen, false);
            buf = NULL;
        }

    next_job:
        if (buf) {
            heap_caps_free(buf);
            buf = NULL;
        }
        free_job(job);
        job = dequeue_job_or_idle();
        if (job) {
            ESP_LOGD(TAG, "run next queued image job");
        }
    }

    vTaskDelete(NULL);
}

void a2ui_image_set_disp(lv_display_t* disp) {
    s_disp = disp;
}

void a2ui_image_set_http_origin(const char* origin) {
    s_http_origin[0] = '\0';
    if (!origin || !origin[0]) {
        return;
    }
    size_t n = 0;
    while (origin[n] && n + 1 < sizeof(s_http_origin)) {
        s_http_origin[n] = origin[n];
        n++;
    }
    while (n > 0 && s_http_origin[n - 1] == '/') {
        n--;
    }
    s_http_origin[n] = '\0';
    ESP_LOGD(TAG, "image origin configured");
}

esp_err_t a2ui_image_load_async(lv_obj_t* img_obj, const char* url, int max_w, int max_h) {
    ESP_RETURN_ON_FALSE(img_obj && url && url[0], ESP_ERR_INVALID_ARG, TAG, "bad args");
    lv_obj_set_size(img_obj, max_w, max_h);

    /* Reserve surface before HTTP so we never download into a full table. */
    auto* surface = surface_get_or_alloc(img_obj);
    if (!surface) {
        ESP_LOGW(TAG, "Image skipped: surface table full (%d)", A2UI_IMG_MAX_SURFACES);
        return ESP_ERR_NO_MEM;
    }

    char* resolved = resolve_image_url(url);
    ESP_RETURN_ON_FALSE(resolved, ESP_ERR_NO_MEM, TAG, "resolve url");

    /*
     * mem://：put_local / put_local_l8 已就绪。须在当前 LVGL 锁内同步上屏，
     * 否则墨水屏会先局刷空占位，异步上图后不一定再刷。
     * A2L8 直挂 L8；A2I1 则解码为 L8。调用方已持 Display/adapter lock。
     */
    surface->local = strncmp(resolved, "mem://", 6) == 0;
    if (surface->local) {
        uint8_t* buf = NULL;
        int len = 0;
        size_t len_sz = 0;
        esp_err_t err = local_blob_load(resolved, &buf, &len);
        if (err != ESP_OK && a2ui_img_cache_is_ready()) {
            err = a2ui_img_cache_load(resolved, &buf, &len_sz);
            if (err == ESP_OK && buf && len_sz > 0) {
                len = static_cast<int>(len_sz);
            } else {
                buf = NULL;
                err = ESP_ERR_NOT_FOUND;
            }
        }
        if (err != ESP_OK || buf == NULL || len <= 0) {
            ESP_LOGW(TAG, "local image cache miss");
            free(resolved);
            return err != ESP_OK ? err : ESP_ERR_NOT_FOUND;
        }

        const bool ok = apply_image(img_obj, buf, len, s_job_gen.load(std::memory_order_acquire), true);
        free(resolved);
        return ok ? ESP_OK : ESP_FAIL;
    }

    a2ui_img_job_t* job = static_cast<a2ui_img_job_t*>(calloc(1, sizeof(*job)));
    if (!job) {
        free(resolved);
        return ESP_ERR_NO_MEM;
    }
    job->img_obj = img_obj;
    job->url = resolved;
    job->generation = s_job_gen.load(std::memory_order_acquire);

    bool start_new = false;
    portENTER_CRITICAL(&s_job_mux);
    if (s_worker_alive) {
        /* Append to FIFO — do not bump gen (would cancel sibling downloads). */
        if (s_queue_tail) {
            s_queue_tail->next = job;
            s_queue_tail = job;
        } else {
            s_queue_head = job;
            s_queue_tail = job;
        }
    } else {
        s_worker_alive = true;
        start_new = true;
    }
    portEXIT_CRITICAL(&s_job_mux);

    if (!start_new) {
        ESP_LOGD(TAG, "image worker busy — queued FIFO");
        return ESP_OK;
    }

    // 任务内可能写 SD 缓存：栈须 INTERNAL
    if (FirmwareCreateTask(image_task, "a2ui_img", A2UI_IMG_TASK_STACK, job, A2UI_IMG_TASK_PRIO, NULL, tskNO_AFFINITY, 0) != pdPASS) {
        free_job(job);
        portENTER_CRITICAL(&s_job_mux);
        s_worker_alive = false;
        a2ui_img_job_t* head = s_queue_head;
        s_queue_head = NULL;
        s_queue_tail = NULL;
        portEXIT_CRITICAL(&s_job_mux);
        while (head) {
            a2ui_img_job_t* next = head->next;
            free_job(head);
            head = next;
        }
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

std::shared_ptr<const lv_image_dsc_t> a2ui_image_pick(const lv_point_t& point) {
    for (const auto& surface : s_surfaces) {
        auto* obj = surface.img_obj;
        if (!surface.bitmap || surface.local || !lv_obj_is_valid(obj)) {
            continue;
        }
        // 只命中实际像素区域，等比显示留下的空白仍用于翻页。
        const auto& dsc = surface.bitmap->dsc;
        const int scale = lv_image_get_scale(obj);
        const int w = int(dsc.header.w) * scale / LV_SCALE_NONE;
        const int h = int(dsc.header.h) * scale / LV_SCALE_NONE;
        lv_area_t area;
        lv_obj_get_coords(obj, &area);
        area.x1 += (lv_area_get_width(&area) - w) / 2;
        area.y1 += (lv_area_get_height(&area) - h) / 2;
        area.x2 = area.x1 + w - 1;
        area.y2 = area.y1 + h - 1;
        if (lv_obj_area_is_visible(obj, &area) && point.x >= area.x1 && point.x <= area.x2 &&
            point.y >= area.y1 && point.y <= area.y2) {
            return {surface.bitmap, &dsc};
        }
    }
    return {};
}

esp_err_t a2ui_image_put_local_l8(const char* url, uint16_t w, uint16_t h, const uint8_t* pixels, size_t pixels_len) {
    if (!url || !url[0] || !pixels || w == 0 || h == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t need_px = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (pixels_len < need_px) {
        return ESP_ERR_INVALID_SIZE;
    }
    const size_t total = sizeof(a2ui_l8_hdr_t) + need_px;
    if (total > A2UI_IMG_MAX_LOCAL) {
        return ESP_ERR_INVALID_SIZE;
    }

    uint8_t* blob = static_cast<uint8_t*>(FirmwareAllocatePsram(total));
    if (!blob) {
        return ESP_ERR_NO_MEM;
    }

    a2ui_l8_hdr_t* hdr = reinterpret_cast<a2ui_l8_hdr_t*>(blob);
    hdr->magic = A2UI_L8_MAGIC;
    hdr->width = w;
    hdr->height = h;
    memcpy(blob + sizeof(a2ui_l8_hdr_t), pixels, need_px);

    uint8_t* old = NULL;
    int slot = -1;
    {
        std::lock_guard<std::mutex> lock(s_local_mu);
        for (int i = 0; i < A2UI_IMG_LOCAL_SLOTS; ++i) {
            if (s_local[i].url[0] && strcmp(s_local[i].url, url) == 0) {
                slot = i;
                break;
            }
            if (slot < 0 && s_local[i].data == NULL) {
                slot = i;
            }
        }
        if (slot < 0) {
            slot = s_local_rr % A2UI_IMG_LOCAL_SLOTS;
            s_local_rr = (s_local_rr + 1) % A2UI_IMG_LOCAL_SLOTS;
        }
        old = s_local[slot].data;
        s_local[slot].data = blob;
        s_local[slot].len = total;
        strncpy(s_local[slot].url, url, sizeof(s_local[slot].url) - 1);
        s_local[slot].url[sizeof(s_local[slot].url) - 1] = '\0';
    }
    if (old) {
        heap_caps_free(old);
    }
    return ESP_OK;
}

void a2ui_image_abort_loads(void) {
    s_job_gen.fetch_add(1, std::memory_order_acq_rel);
    drain_queue();
}

void a2ui_image_clear(void) {
    a2ui_image_abort_loads();
    for (auto& surface : s_surfaces) {
        surface = {};
    }
}

void a2ui_image_clear_local(void) {
    std::lock_guard<std::mutex> lock(s_local_mu);
    for (auto& entry : s_local) {
        heap_caps_free(entry.data);
        entry = {};
    }
    s_local_rr = 0;
}
