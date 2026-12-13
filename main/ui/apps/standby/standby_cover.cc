#include <atomic>
#include <cstdio>
#include <memory>
#include <new>
#include <string>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <lvgl.h>
#include "assets/lang_config.h"
#include "boards/common/storage/sd_access.h"
#include "business/reader/book_cover_sidecar.h"
#include "business/reader/reader_types.h"
#include "config.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/power/standby_cover.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

static constexpr const char* TAG = "StandbyCover";
static constexpr uint32_t kLoadStack = 12 * 1024;
// C 版面次要文字與進度條用明確灰色值（電子紙局部刷新會吃掉淺灰透明度）。
static constexpr uint32_t kCoverGrayText = 0x595959;
static constexpr uint32_t kCoverGrayTrack = 0xD9D9D9;
static constexpr uint32_t kCoverGrayFill = 0x262626;

enum class StandbyCoverLoadState : uint8_t { Idle = 0, Loading = 1, Ready = 2, Failed = 3 };

static bool s_alive = false;
static uint32_t s_epoch = 0;
static ReadingStandbyCoverMode s_mode = ReadingStandbyCoverMode::Off;
static ReadingStandbySnapshot s_snapshot;
static RasterImage* s_raster = nullptr;
static lv_obj_t* s_text_host = nullptr;
static std::atomic<bool> s_load_busy{false};
static std::atomic<StandbyCoverLoadState> s_load_state{StandbyCoverLoadState::Idle};

struct StandbyCoverLoadResult : ScreenUiCompletion {
    uint32_t epoch = 0;
    bool ok = false;
    std::string book_path;
    RasterImage* img = nullptr;
};

static void FreeDecodedImage() {
    delete s_raster;
    s_raster = nullptr;
}

static void ApplyLoadResult(ScreenUiCompletion* completion) {
    std::unique_ptr<StandbyCoverLoadResult> msg(static_cast<StandbyCoverLoadResult*>(completion));
    s_load_busy.store(false, std::memory_order_release);
    if (!s_alive || msg->epoch != s_epoch) {
        delete msg->img;
        if (s_alive) {
            StandbyCover_StartLoad();
        }
        return;
    }
    if (!msg->ok || msg->img == nullptr || msg->img->empty()) {
        ESP_LOGW(TAG, "cover load failed; fallback to existing standby");
        delete msg->img;
        // 清就緒標記避免退回判定又選封面；同步退回既有 variant，
        // LP 的 paint-ready 查詢只會看到新 variant 的就緒條件。
        BookStandbyCoverInvalidateReady(msg->book_path.c_str());
        s_load_state.store(StandbyCoverLoadState::Failed, std::memory_order_release);
        StandbyCoverLoadFailed();
        return;
    }
    FreeDecodedImage();
    s_raster = msg->img;
    msg->img = nullptr;
    s_load_state.store(StandbyCoverLoadState::Ready, std::memory_order_release);
    ESP_LOGI(TAG, "cover ready %ux%u mode=%u", static_cast<unsigned>(s_raster->width),
             static_cast<unsigned>(s_raster->height), static_cast<unsigned>(s_mode));
}

static void LoadTask(void* arg) {
    auto* msg = static_cast<StandbyCoverLoadResult*>(arg);
    try {
        SdAccessPermit permit;
        auto img = std::make_unique<RasterImage>();
        const int max_w = DISPLAY_WIDTH < DISPLAY_HEIGHT ? DISPLAY_WIDTH : DISPLAY_HEIGHT;
        const int max_h = DISPLAY_WIDTH < DISPLAY_HEIGHT ? DISPLAY_HEIGHT : DISPLAY_WIDTH;
        if (BookStandbyCoverLoad(msg->book_path.c_str(), max_w, max_h, *img) && !img->empty()) {
            msg->ok = true;
            msg->img = img.release();
        }
    } catch (const std::bad_alloc&) {
        msg->ok = false;
        ESP_LOGW(TAG, "cover load no memory");
    }
    ScreenCompleteWork(msg, true);
    vTaskDeleteWithCaps(nullptr);
}

static void BuildProgressText(lv_obj_t* root) {
    const ReadingStandbyLayout layout =
        ReadingStandbyCoverLayout(s_mode, LV_HOR_RES, LV_VER_RES, 3, 4);  // 文字區與封面實際長寬比無關
    const ReadingStandbyRect& text = layout.text;
    if (text.w <= 0 || text.h <= 0) {
        return;
    }
    lv_obj_t* host = lv_obj_create(root);
    s_text_host = host;
    lv_obj_remove_style_all(host);
    lv_obj_set_pos(host, text.x, text.y);
    lv_obj_set_size(host, text.w, text.h);
    lv_obj_set_style_bg_color(host, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(host, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(host, 0, 0);
    lv_obj_set_flex_flow(host, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(host, UiSy(14), 0);
    lv_obj_clear_flag(host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(host, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title = lv_label_create(host);
    lv_obj_set_width(title, text.w);
    lv_obj_set_style_max_height(title, UiSy(120), 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, s_snapshot.title.c_str());
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::Large), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    char page_text[64] = {};
    if (s_snapshot.pages_known) {
        std::snprintf(page_text, sizeof(page_text), LangString_STANDBY_COVER_PAGE_FMT, s_snapshot.page_current,
                      s_snapshot.page_total);
    } else {
        std::snprintf(page_text, sizeof(page_text), "-- / --");
    }
    char percent_text[24] = {};
    if (s_snapshot.percent_x10 >= 0) {
        std::snprintf(percent_text, sizeof(percent_text), "%d.%d%%", s_snapshot.percent_x10 / 10,
                      s_snapshot.percent_x10 % 10);
    } else {
        std::snprintf(percent_text, sizeof(percent_text), "--%%");
    }
    char line[96] = {};
    std::snprintf(line, sizeof(line), "%s · %s", page_text, percent_text);
    lv_obj_t* meta = lv_label_create(host);
    lv_label_set_text(meta, line);
    lv_obj_set_style_text_font(meta, UiFont(), 0);
    lv_obj_set_style_text_color(meta, lv_color_hex(kCoverGrayText), 0);
    lv_obj_set_style_text_align(meta, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_CLICKABLE);

    const lv_coord_t bar_w = text.w * 72 / 100;
    lv_obj_t* track = lv_obj_create(host);
    lv_obj_remove_style_all(track);
    lv_obj_set_size(track, bar_w, UiSy(8));
    lv_obj_set_style_bg_color(track, lv_color_hex(kCoverGrayTrack), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(track, UiSy(4), 0);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(track, LV_OBJ_FLAG_CLICKABLE);
    if (s_snapshot.percent_x10 > 0) {
        lv_obj_t* fill = lv_obj_create(track);
        lv_obj_remove_style_all(fill);
        const lv_coord_t fill_w = static_cast<lv_coord_t>(bar_w * s_snapshot.percent_x10 / 1000);
        lv_obj_set_size(fill, fill_w > 0 ? fill_w : 1, UiSy(8));
        lv_obj_set_pos(fill, 0, 0);
        lv_obj_set_style_bg_color(fill, lv_color_hex(kCoverGrayFill), 0);
        lv_obj_set_style_bg_opa(fill, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(fill, UiSy(4), 0);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(fill, LV_OBJ_FLAG_CLICKABLE);
    }
}

void StandbyCover_Build(lv_obj_t* root, ReadingStandbyCoverMode mode, const ReadingStandbySnapshot& snapshot) {
    if (root == nullptr) {
        return;
    }
    ++s_epoch;
    s_alive = true;
    s_mode = mode;
    s_snapshot = snapshot;
    s_text_host = nullptr;
    s_load_state.store(StandbyCoverLoadState::Idle, std::memory_order_release);

    // 透明底：封面由 Park 直接寫入幀緩衝，文字區以外像素不被 LVGL 觸碰。
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    if (mode == ReadingStandbyCoverMode::CoverProgress) {
        BuildProgressText(root);
    }
}

void StandbyCover_StartLoad() try {
    if (!s_alive) {
        return;
    }
    if (s_load_busy.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    s_load_state.store(StandbyCoverLoadState::Loading, std::memory_order_release);
    auto* msg = new StandbyCoverLoadResult{};
    msg->apply = ApplyLoadResult;
    msg->epoch = s_epoch;
    msg->book_path = s_snapshot.book_path;
    if (FirmwareCreateTask(LoadTask, "stb_cover_load", kLoadStack, msg, 5, nullptr, 0,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        delete msg;
        s_load_busy.store(false, std::memory_order_release);
        s_load_state.store(StandbyCoverLoadState::Failed, std::memory_order_release);
        ESP_LOGW(TAG, "cover load task create failed; fallback");
        BookStandbyCoverInvalidateReady(s_snapshot.book_path.c_str());
        StandbyCoverLoadFailed();
    }
} catch (const std::bad_alloc&) {
    s_load_busy.store(false, std::memory_order_release);
    s_load_state.store(StandbyCoverLoadState::Failed, std::memory_order_release);
    ESP_LOGW(TAG, "cover load allocate failed; fallback");
    StandbyCoverLoadFailed();
}

bool StandbyCover_IsContentReady() {
    const StandbyCoverLoadState st = s_load_state.load(std::memory_order_acquire);
    return st == StandbyCoverLoadState::Ready || st == StandbyCoverLoadState::Failed;
}

const RasterImage* StandbyCover_DecodedImage() {
    return s_alive && s_load_state.load(std::memory_order_acquire) == StandbyCoverLoadState::Ready ? s_raster
                                                                                                    : nullptr;
}

ReadingStandbyCoverMode StandbyCover_Mode() {
    return s_alive ? s_mode : ReadingStandbyCoverMode::Off;
}

bool StandbyCover_TextArea(lv_area_t* out) {
    if (out == nullptr || !s_alive || s_mode != ReadingStandbyCoverMode::CoverProgress || s_text_host == nullptr) {
        return false;
    }
    lv_obj_update_layout(s_text_host);
    lv_obj_get_coords(s_text_host, out);
    return true;
}

void StandbyCover_InvalidateText() {
    if (s_alive && s_text_host != nullptr) {
        lv_obj_invalidate(s_text_host);
    }
}

void StandbyCover_ReleasePixels() {
    FreeDecodedImage();
}

void StandbyCover_Teardown() {
    ++s_epoch;  // 丟棄在途載入結果，避免 UAF
    s_alive = false;
    s_mode = ReadingStandbyCoverMode::Off;
    s_snapshot = ReadingStandbySnapshot{};
    s_text_host = nullptr;
    FreeDecodedImage();
    s_load_state.store(StandbyCoverLoadState::Idle, std::memory_order_release);
}
