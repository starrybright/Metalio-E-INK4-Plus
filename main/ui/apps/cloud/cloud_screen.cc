#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sys/stat.h>
#include "sdkconfig.h"
#include <new>
#include <string>
#include <utility>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <lvgl.h>
#include "assets/lang_config.h"
#include "business/app_store/app_store_icons.h"
#include "business/cloud/push_resources_library.h"
#include "infra/storage/file_size.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_text.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "assets/lang_screen.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_layout.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/runtime/modal.h"
#include "business/cloud/cloud_resource_service.h"
#include "boards/common/storage/sd_access.h"
#include "business/cloud/cloud_convert_merge.h"
#include "business/cloud/cloud_download_queue.h"
#include "infra/storage/sd_paths.h"
#include "ui/apps/wallpaper/wallpaper_list.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "wifi_station.h"
#include "assets/lang_network.h"
#include "boards/common/board/board.h"
#include "boards/common/board/dual_network_board.h"
#include "business/transfer/ap_transfer.h"
#include "business/transfer/transfer_session.h"
#include "ui/common/widgets/ui_qrcode.h"
#include "ui/apps/settings/network/network_screen.h"
#include "ui/apps/cloud/usb/cloud_usb_panel.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/tasks/task_executor.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/apps/cloud/cloud_screen.h"
#include "ui/application_ui.h"
#include "ui/common/drawing/display.h"
#include "ui/common/runtime/input/vk_key_handler.h"
#include "ui/common/runtime/input/vk_page_repeat.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/drawing/ui_scale.h"

static constexpr const char* TAG = "CloudScreen";
static constexpr const char* kScreenId = "cloud";

// 源值对齐 397 cloud_screen；经 UiSx/UiSy 同比例到 470
static constexpr lv_coord_t kPad = UiSx(12);
static constexpr lv_coord_t kCloudRowH = UiSy(80);
static constexpr int kCloudPageSize = 6;
static constexpr lv_coord_t kCloudRowGap = UiSy(4);
static constexpr lv_coord_t kCloudRowLineGap = UiSy(6);
static constexpr lv_coord_t kRowGap = UiSy(8);
static constexpr lv_coord_t kResourceIconW = UiSx(48);
static constexpr lv_coord_t kResourceIconH = UiSy(64);
static constexpr lv_coord_t kResourceIconGap = UiSx(10);
static constexpr lv_coord_t kRowPad = UiSx(10);
static constexpr lv_coord_t kRowBorderW = UiSx(2);
static constexpr lv_coord_t kRowRadius = UiSx(8);
static constexpr int64_t kSyncThrottleUs = 3000000;  // 手动刷新最短间隔 3s
static constexpr lv_coord_t kSyncDividerW = 2;               // 底栏顶部分割线
static constexpr lv_coord_t kSyncUnderlinePadBottom = UiSy(2);
static constexpr lv_coord_t kListFrameBorderW = UiSx(2);  // 列表+页码+刷新细外框
static constexpr lv_coord_t kListFrameRadius = UiSx(10);
static constexpr lv_coord_t kListFramePad = UiSx(10);
static constexpr lv_coord_t kListFramePadBottom = UiSy(4);  // 底栏整体下移，略贴外框
static constexpr lv_coord_t kTabH = UiSy(48);
static constexpr lv_coord_t kTabBorderW = UiSx(3);
static constexpr lv_coord_t kTabInset = UiSx(3);
static constexpr lv_coord_t kHeaderH = UiSy(36);
static constexpr lv_coord_t kHeaderIcon = UiSx(32);
static constexpr lv_coord_t kHeaderGap = UiSx(8);
static constexpr int kTabCount = 4;
static constexpr struct {
    PushResourceType type;
    const char* const* title;
    const char* const* empty;
} kFilters[] = {
    {PushResourceType::kUnknown, &LangString_CLOUD_TAB_ALL, &LangString_CLOUD_EMPTY_ALL},
    {PushResourceType::kBadge, &LangString_CLOUD_TAB_WALLPAPER, &LangString_CLOUD_EMPTY_WALLPAPER},
    {PushResourceType::kBook, &LangString_CLOUD_TAB_BOOK, &LangString_CLOUD_EMPTY_BOOK},
    {PushResourceType::kFont, &LangString_CLOUD_TAB_FONT, &LangString_CLOUD_EMPTY_FONT},
#if !CONFIG_PRODUCT_GLOBAL
    // GLOBAL 隱藏 app 分類分頁：清單來自 Drive 代理、線上商店關閉，
    // 不提供上游 APP 推送安裝入口。
    {PushResourceType::kApp, &LangString_CLOUD_TAB_APPS, &LangString_CLOUD_EMPTY_APP},
#endif
};
static constexpr int kFilterTabCount = std::size(kFilters);
static constexpr lv_coord_t kFilterH = UiSy(40);
static constexpr lv_coord_t kPanelGap = UiSy(12);
static constexpr lv_coord_t kDownloadGap = UiSx(10);
static constexpr lv_coord_t kDialogCardMargin = UiSx(80);
static constexpr lv_coord_t kDialogCardPad = UiSx(18);
static constexpr lv_coord_t kDialogCardPadSmall = UiSx(14);
static constexpr lv_coord_t kDialogRowGapSmall = UiSy(20);
static constexpr lv_coord_t kCancelBtnW = UiSx(160);
static constexpr lv_coord_t kCancelBtnH = UiSy(44);
static constexpr lv_coord_t kActionBtnH = UiSy(44);
static constexpr int64_t kDlProgUiIntervalUs = 2 * 1000 * 1000;  // 与 OTA 进度相同，最多每 2 秒更新一次

enum CloudXferMode : int {
    kCloudModeApp = 0,   // 云端下载，框内按类型筛选
    kCloudModeAp = 1,    // 开放热点文件页
    kCloudModeUsb = 2,   // 模拟 U 盘
    kCloudModeWifi = 3,  // 局域网文件传输
};

struct CloudPageState {
    CloudDownloadQueue downloads; // UI 线程持有队列，后台只访问独立请求
    CloudResourceRequestPtr request; // 当前页面的结果接收，不持有执行状态
    uint32_t request_generation = 0;
    CloudResourceStage painted_stage = CloudResourceStage::Queued;
    int painted_percent = -1;
    int64_t download_painted_us = 0;
    int64_t last_convert_poll_us = 0;   // 上次轉換進度輪詢時刻（5 秒節流）
    bool request_is_convert_poll = false;  // request 為輕量合併輪詢而非完整清單
    bool request_auto_replace = false;     // 更新可用項目：衝突時自動覆寫，不跳對話框
    struct Chrome {
        lv_obj_t* screen = nullptr;
        lv_obj_t* list_body = nullptr;
        lv_obj_t* footer = nullptr;  // 框内：页码 + 下划线刷新（多選時換操作列）
        lv_obj_t* sync_btn = nullptr;
        lv_obj_t* multi_bar = nullptr;  // Drive 多選操作列
        lv_obj_t* page_lbl = nullptr;          // 框内页码，刷新上方
        lv_obj_t* radio_status_lbl = nullptr;  // 贴底：AP打开中 / WiFi连接中 / 失败原因
        lv_obj_t* tab_btns[kTabCount] = {};
        lv_obj_t* tab_lbls[kTabCount] = {};
        lv_obj_t* filter_row = nullptr;  // APP 推送框内类型筛选
        lv_obj_t* filter_lbls[kFilterTabCount] = {};
        lv_obj_t* header_row = nullptr;
        lv_obj_t* list_frame = nullptr;
        lv_obj_t* binding_panel = nullptr;  // App 推送内容区的扫码绑定面板
        lv_obj_t* section_title = nullptr;
        lv_obj_t* status_lbl = nullptr;
        lv_obj_t* wifi_panel = nullptr;  // WIFI 列表、密码与连接信息共用内容区
        lv_obj_t* ap_panel = nullptr;
        lv_obj_t* ap_ssid_lbl = nullptr;
        lv_obj_t* ap_url_lbl = nullptr;
        lv_obj_t* ap_status_lbl = nullptr;
        lv_obj_t* ap_qr_wifi = nullptr;
        lv_obj_t* ap_qr_url = nullptr;
        lv_obj_t* usb_panel = nullptr;
    } chrome;

    struct Data {
        std::vector<CloudPushResource> items;
        std::vector<int> filtered;                // items 下标，按 Tab 筛选
        int mode = kCloudModeApp;  // CloudXferMode
        int filter_tab = 0;
        int page = 0;
        bool loading = false;
        bool waiting_net = false;
        bool fetch_done = false;
        bool refresh_pending = false; // 旧请求结束后重新获取完整列表
        bool rejected_refreshed = false; // 任务失效后已自动刷新，避免反复刷新
        std::string error;
        bool multi = false;               // Drive 多選模式（長按進入）
        std::vector<char> selected;       // 與 items 對齊
    } data;

    struct Xfer {
        uint32_t op_generation = 1;
        int pending_index = -1;
    } xfer;

    struct Dialogs {
        lv_obj_t* storage_error_mask = nullptr;  // 内存卡故障重启弹窗
        lv_obj_t* dialog_mask = nullptr;
    } dialogs;
};

static CloudPageState s_cloud;
static int64_t s_last_user_sync_us = 0;
static ScreenPaintCoalesce s_cloud_paint{};
static UiModal s_resource_modal;
static UiModal s_storage_modal;

static void ScheduleUserCloudSync();
static void OnTabClicked(lv_event_t* e);
static lv_obj_t* MakeTabBtn(lv_obj_t* parent, const char* text, int tab);
static void OnSyncClicked(lv_event_t* e);
static void OnMultiCancel(lv_event_t* e);
static void OnMultiSelectAll(lv_event_t* e);
static void OnMultiDelete(lv_event_t* e);
static void OnMultiDownload(lv_event_t* e);
static void Cloud_OnRowLongPressed(lv_event_t* e);
static void Cloud_OnRowClicked(lv_event_t* e);
static void BuildCloudMainChrome(lv_obj_t* scr, lv_coord_t status_height);
static void EnterCloudMode(int mode);
static void CloudRadioAbandon();
static void ParkApForStandby();
static void ReloadApAfterStandby();
static void PollCloudTransferSession();
static void CloseDialog();
static void ShowSaveConflictDialog(int cloud_index);
static void ShowStorageErrorDialog();
static void ScheduleCloudFetch();
static void RefreshFooterMode();
static void ShowObj(lv_obj_t* obj, bool on);
static int SelectedCount();
static bool LocalFileExists(const CloudPushResource& item);
static void ApplyCloudFetchResult(CloudResourceRequest& result);
static lv_obj_t* FindListRow(int index);
static void StyleFilterBtn(lv_obj_t* lbl, bool on);
static int CloudRowHeight();
static lv_coord_t Cloud_ContentWidth();
static void Cloud_DisableScroll(lv_obj_t* obj);
static void Cloud_ShowMessage(lv_obj_t* parent, const char* msg);
static void RebuildFiltered();
static void RefreshSectionTitle();
static void RefreshFilterUi();
static void StyleTabBtn(lv_obj_t* btn, lv_obj_t* lbl, bool on);
static void RefreshTabUi();
static bool ScreenAlive();
static bool OpStillValid(uint32_t op_gen);
static bool SyncBusy();
static int PageCount();
static void ClampPage();
static void SetPageFooterText(const char* text);
static void RenderListPage();
static void RequestCloudRender();
static void InvalidateSession();
static void RequestStopTransfer();
static bool Cloud_OnVkKey(const char* key);
static bool Cloud_OnVkKeyLongPress(const char* key);
static void Cloud_OnScreenDeleted(lv_event_t* e);
static void Cloud_RebootAfterStorageError();
static void RefreshDownloadSummary();
static void AbortDownloadJobFromUi();
static void StartResourceDownload(int index, CloudSaveChoice choice = CloudSaveChoice::kAsk);
static void RefreshCloudDownload();
static void StartNextCloudDownload();
static void RefreshDownloadRows();
static void Cloud_OnDownloadClicked(lv_event_t* e);
static void ApplyCloudDownloadResult(const CloudResourceRequest& result);
static const char* ConvertFailText(const CloudPushResource& item);
static void MarkItemConvertState(size_t index);
static void RefreshConvertRow(int index);
static void UpdateDownloadButton(lv_obj_t* button, int index);
static void ApplyConvertPollResult(CloudResourceRequest& result);
static void MaybeScheduleConvertPoll();
static bool HasBackgroundDownload();
static bool PageVisible();
static void DetachForBackgroundDownload();
static void StopBackgroundTimer();

static void StyleFilterBtn(lv_obj_t* lbl, bool on) {
    if (lbl == nullptr) {
        return;
    }
    lv_obj_set_style_border_side(lbl, on ? LV_BORDER_SIDE_BOTTOM : LV_BORDER_SIDE_NONE, 0);
    lv_obj_set_style_border_width(lbl, on ? kTabBorderW : 0, 0);
    lv_obj_set_style_border_color(lbl, UiColorForeground(), 0);
    lv_obj_set_style_pad_bottom(lbl, on ? kSyncUnderlinePadBottom : 0, 0);
    const lv_font_t* font = UiFont(on ? UiFontRole::Emphasis : UiFontRole::Body);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
}

static int CloudRowHeight() {
    const auto* list = s_cloud.chrome.list_body;
    const int available = list != nullptr ? lv_obj_get_content_height(list) : 0;
    if (available <= 0) {
        return kCloudRowH;
    }
    return std::max<int>(1, (available - (kCloudPageSize - 1) * kCloudRowGap) / kCloudPageSize);
}

static lv_coord_t Cloud_ContentWidth() {
    return LV_HOR_RES - 2 * ScreenPageInset(kPad);
}

static void Cloud_DisableScroll(lv_obj_t* obj) {
    if (obj == nullptr) {
        return;
    }
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(obj, LV_DIR_NONE);
}

static void Cloud_ShowMessage(lv_obj_t* parent, const char* msg) {
    if (parent == nullptr) {
        return;
    }
    lv_obj_clean(parent);
    lv_obj_set_style_layout(parent, LV_LAYOUT_NONE, 0);
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, msg != nullptr ? msg : "");
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(label, lv_pct(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_center(label);
    Cloud_DisableScroll(label);
}

static void RebuildFiltered() {
    auto& st = s_cloud;
    st.data.filtered.clear();
    st.data.filtered.reserve(st.data.items.size());
    const auto type = kFilters[st.data.filter_tab].type;
    for (int i = 0; i < static_cast<int>(st.data.items.size()); ++i) {
#if CONFIG_PRODUCT_GLOBAL
        if (st.data.items[i].type == PushResourceType::kApp) {
            continue; // GLOBAL 不顯示 APP 項目（含「全部」分頁），見 kFilters
        }
#endif
        if (type == PushResourceType::kUnknown || st.data.items[i].type == type) {
            st.data.filtered.push_back(i);
        }
    }
}

static void RefreshSectionTitle() {
    auto& st = s_cloud;
    if (st.chrome.section_title == nullptr) {
        return;
    }
    lv_label_set_text(st.chrome.section_title, LangString_CLOUD_PENDING);
}

static void RefreshFilterUi() {
    auto& st = s_cloud;
    for (int i = 0; i < kFilterTabCount; ++i) {
        StyleFilterBtn(st.chrome.filter_lbls[i], st.data.filter_tab == i);
    }
}

static void StyleTabBtn(lv_obj_t* btn, lv_obj_t* lbl, bool on) {
    if (btn == nullptr) {
        return;
    }
    lv_obj_set_style_bg_color(btn, on ? UiColorForeground() : UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    if (lbl != nullptr) {
        lv_obj_set_style_text_color(lbl, on ? UiColorBackground() : UiColorForeground(), 0);
    }
}

static void RefreshTabUi() {
    auto& st = s_cloud;
    for (int i = 0; i < kTabCount; ++i) {
        StyleTabBtn(st.chrome.tab_btns[i], st.chrome.tab_lbls[i], st.data.mode == i);
    }
    RefreshSectionTitle();
}

static bool ScreenAlive() {
    // 仅认指针：Delete/离页会置空。工作线程禁止 lv_obj_is_valid（无锁会 LoadProhibited）
    return s_cloud.chrome.screen != nullptr;
}

static bool PageVisible() {
    return s_cloud.chrome.screen != nullptr && lv_screen_active() == s_cloud.chrome.screen;
}

// Drive 下載（或落盤後回執）進行中、含完成未套用與衝突等待：
// 離開傳輸頁時保留 items/佇列/request 背景繼續，再進入重新接上。
// 清單拉取不算，下載完成且結果已套用後也不算（再進入走一般重新整理）。
static bool HasBackgroundDownload() {
    auto& st = s_cloud;
    return st.data.mode == kCloudModeApp && st.downloads.Current() >= 0 && st.request &&
           st.request->operation != CloudResourceOperation::Fetch;
}

static bool OpStillValid(uint32_t op_gen) {
    return op_gen != 0 && ScreenAlive() && s_cloud.xfer.op_generation == op_gen;
}

static bool SyncBusy() {
    auto& st = s_cloud;
    return st.data.waiting_net || st.data.loading;
}

static int PageCount() {
    auto& st = s_cloud;
    if (st.data.filtered.empty()) {
        return 1;
    }
    return static_cast<int>((st.data.filtered.size() + static_cast<size_t>(kCloudPageSize) - 1) /
                            static_cast<size_t>(kCloudPageSize));
}

static void ClampPage() {
    auto& st = s_cloud;
    const int pages = PageCount();
    if (st.data.page < 0) {
        st.data.page = 0;
    }
    if (st.data.page >= pages) {
        st.data.page = pages - 1;
    }
}

static void SetPageFooterText(const char* text) {
    auto& st = s_cloud;
    if (st.chrome.page_lbl != nullptr) {
        lv_label_set_text(st.chrome.page_lbl, text != nullptr ? text : "");
    }
}

static lv_obj_t* FindListRow(int index) {
    auto& st = s_cloud;
    if (st.chrome.list_body == nullptr || !lv_obj_is_valid(st.chrome.list_body)) {
        return nullptr;
    }
    const uint32_t n = lv_obj_get_child_count(st.chrome.list_body);
    for (uint32_t i = 0; i < n; ++i) {
        lv_obj_t* row = lv_obj_get_child(st.chrome.list_body, i);
        if (row != nullptr && static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(row))) == index) {
            return row;
        }
    }
    return nullptr;
}

static bool LocalFileExists(const CloudPushResource& item) {
    const std::string path = item.LocalPath();
    if (path.empty()) {
        return false;
    }
    SdAccessTransaction transaction;
    if (!transaction) {
        return false;
    }
    struct stat info {};
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}

static int64_t LocalFileSize(const CloudPushResource& item) {
    const std::string path = item.LocalPath();
    if (path.empty()) {
        return -1;
    }
    SdAccessTransaction transaction;
    if (!transaction) {
        return -1;
    }
    struct stat info {};
    return stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) ? static_cast<int64_t>(info.st_size) : -1;
}

// failed 原因在地化：statusReason token 分類後對應三語字串，
// 未知原因顯示通用轉換失敗，不直接秀伺服器原文。
static const char* ConvertFailText(const CloudPushResource& item) {
    switch (cloud_convert::ClassifyFailReason(item.status_reason)) {
        case cloud_convert::FailReason::kTimeout:
            return LangString_CLOUD_CONVERT_FAILED_TIMEOUT;
        case cloud_convert::FailReason::kUnsupported:
            return LangString_CLOUD_CONVERT_FAILED_UNSUPPORTED;
        case cloud_convert::FailReason::kSourceUnavailable:
            return LangString_CLOUD_CONVERT_FAILED_SOURCE;
        case cloud_convert::FailReason::kTooLarge:
            return LangString_CLOUD_CONVERT_FAILED_TOO_LARGE;
        default:
            return LangString_CLOUD_CONVERT_FAILED;
    }
}

// 依 item.status 與本機檔案狀態標記佇列狀態（完整清單與輕量
// 合併共用）。下載中/等待中/待同步的列不被 ready 重估打斷佇列。
static void MarkItemConvertState(size_t index) {
    auto& state = s_cloud;
    if (index >= state.data.items.size()) {
        return;
    }
    const auto& item = state.data.items[index];
    const int64_t local_size = LocalFileSize(item);
    switch (cloud_convert::ParseStatus(item.status)) {
        case cloud_convert::Status::kConverting:
            state.downloads.MarkConverting(index, local_size >= 0);
            return;
        case cloud_convert::Status::kFailed:
            state.downloads.MarkConvertFailed(index, local_size >= 0, ConvertFailText(item));
            return;
        default:
            break;
    }
    const auto entry_state = state.downloads.Entry(index).state;
    if (entry_state == CloudDownloadState::Waiting ||
        entry_state == CloudDownloadState::Downloading ||
        entry_state == CloudDownloadState::Cancelling ||
        entry_state == CloudDownloadState::SyncPending) {
        return;
    }
    if (local_size >= 0 && item.file_size > 0 &&
        static_cast<uint64_t>(local_size) != item.file_size) {
        // 大小不同視為有更新（sha 全檔比對太貴；同大小不同內容偵測不到）。
        state.downloads.MarkUpdateAvailable(index);
    } else if (local_size >= 0) {
        state.downloads.MarkDownloaded(index);
    } else {
        state.downloads.MarkDownloadable(index);
    }
}

// 只更新變化列的副標與按鈕，不重建清單（頁碼/多選/佇列不動）。
static void RefreshConvertRow(int index) {
    auto& st = s_cloud;
    if (index < 0 || index >= static_cast<int>(st.data.items.size())) {
        return;
    }
    lv_obj_t* row = FindListRow(index);
    if (!row) {
        return;
    }
    const uint32_t count = lv_obj_get_child_count(row);
    if (count < 4) {
        return;
    }
    const auto& item = st.data.items[static_cast<size_t>(index)];
    const auto& entry = st.downloads.Entry(static_cast<size_t>(index));
    lv_obj_t* meta = lv_obj_get_child(row, count - 2);
    const std::string meta_text = entry.error.empty()
                                      ? std::string(item.TypeLabel()) + " · " +
                                            FormatFileSizeString(item.file_size)
                                      : entry.error;
    const std::string line2 =
        ScreenEllipsizeText(meta_text, UiFont(), std::max<lv_coord_t>(1, lv_obj_get_width(meta)));
    if (std::strcmp(lv_label_get_text(meta), line2.c_str()) != 0) {
        lv_label_set_text(meta, line2.c_str());
    }
    UpdateDownloadButton(lv_obj_get_child(row, count - 1), index);
}

static int SelectedCount() {
    int count = 0;
    for (char flag : s_cloud.data.selected) {
        if (flag) {
            ++count;
        }
    }
    return count;
}

static void RefreshFooterMode() {
    auto& st = s_cloud;
    ShowObj(st.chrome.sync_btn, !st.data.multi);
    ShowObj(st.chrome.multi_bar, st.data.multi);
    if (st.data.multi) {
        char text[64];
        std::snprintf(text, sizeof(text), LangString_CLOUD_SELECTED_FMT, SelectedCount());
        if (st.chrome.status_lbl != nullptr) {
            lv_label_set_text(st.chrome.status_lbl, text);
            lv_obj_clear_flag(st.chrome.status_lbl, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        RefreshDownloadSummary();
    }
}

static void RefreshDownloadSummary() {
    auto& st = s_cloud;
    if (!PageVisible() || !st.chrome.status_lbl || st.data.multi) {
        return;
    }
    char text[96] = {};
    if (!st.data.items.empty() && !st.data.refresh_pending && !SyncBusy()) {
        std::snprintf(text, sizeof(text), LangString_CLOUD_DOWNLOAD_COUNTS_FMT,
                      static_cast<unsigned>(st.downloads.DownloadedCount()),
                      static_cast<unsigned>(st.downloads.WaitingCount()));
    }
    if (std::strcmp(lv_label_get_text(st.chrome.status_lbl), text) != 0) {
        lv_label_set_text(st.chrome.status_lbl, text);
    }
    if (text[0] == '\0') {
        lv_obj_add_flag(st.chrome.status_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_clear_flag(st.chrome.status_lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static lv_coord_t DownloadButtonWidth() {
    const char* labels[] = {LangString_CLOUD_DOWNLOAD, LangString_TRANSFER_WAITING,
                          LangString_TRANSFER_CANCELLING, LangString_CLOUD_DOWNLOADED, LangString_COMMON_COMPLETED,
                          LangString_CLOUD_PROCESSING, LangString_CLOUD_SYNCING, LangString_CLOUD_SYNC_PENDING,
                          LangString_CLOUD_CONVERTING, LangString_CLOUD_UPDATE_AVAILABLE,
                          LangString_CLOUD_CONVERT_FAILED};
    char converting_sample[32];
    std::snprintf(converting_sample, sizeof(converting_sample),
                  LangString_CLOUD_CONVERTING_FMT, 100);
    int width = UiSx(90);
    for (const char* text : labels) {
        lv_point_t size{};
        lv_text_get_size(&size, text, UiFont(UiFontRole::Caption), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        width = std::max<int>(width, size.x + UiSx(16));
    }
    {
        lv_point_t size{};
        lv_text_get_size(&size, converting_sample, UiFont(UiFontRole::Caption), 0, 0,
                         LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        width = std::max<int>(width, size.x + UiSx(16));
    }
    return width;
}

static void UpdateDownloadButton(lv_obj_t* button, int index) {
    auto& st = s_cloud;
    if (button == nullptr || index < 0 || index >= static_cast<int>(st.data.items.size())) {
        return;
    }
    if (st.data.multi) {
        lv_obj_t* label = lv_obj_get_child(button, 0);
        const bool on = index >= 0 && index < static_cast<int>(st.data.selected.size()) &&
                        st.data.selected[static_cast<size_t>(index)] != 0;
        // U+2713 (✓) is absent from the zh-TW fontpack and renders as a
        // missing-glyph box; U+221A (√) is present at 25@2/30@2/30@4 and
        // matches the bookshelf multi-select mark.
        lv_label_set_text(label, on ? "√" : "");
        lv_obj_center(label);
        lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
        return;
    }
    const auto& entry = st.downloads.Entry(index);
    const char* text = LangString_CLOUD_DOWNLOAD;
    char progress[32];
    bool enabled = true;
    switch (entry.state) {
        case CloudDownloadState::Waiting:
            text = LangString_TRANSFER_WAITING;
            break;
        case CloudDownloadState::Cancelling:
            text = LangString_TRANSFER_CANCELLING;
            enabled = false;
            break;
        case CloudDownloadState::Downloaded:
            text = st.data.items[index].type == PushResourceType::kApp ? LangString_COMMON_COMPLETED
                                                                     : LangString_CLOUD_DOWNLOADED;
            enabled = false;
            break;
        case CloudDownloadState::SyncPending:
            text = LangString_CLOUD_SYNC_PENDING;
            break;
        case CloudDownloadState::Converting: {
            const int percent =
                index >= 0 && index < static_cast<int>(st.data.items.size())
                    ? cloud_convert::Percent(
                          st.data.items[static_cast<size_t>(index)].progress_done,
                          st.data.items[static_cast<size_t>(index)].progress_total)
                    : -1;
            if (percent >= 0) {
                std::snprintf(progress, sizeof(progress), LangString_CLOUD_CONVERTING_FMT,
                              percent);
                text = progress;
            } else {
                text = LangString_CLOUD_CONVERTING;
            }
            enabled = false;
            break;
        }
        case CloudDownloadState::Failed:
            // 轉換失敗顯示失敗態（點按看原因）；下載失敗維持可重試。
            if (index >= 0 && index < static_cast<int>(st.data.items.size()) &&
                cloud_convert::ParseStatus(st.data.items[static_cast<size_t>(index)].status) ==
                    cloud_convert::Status::kFailed) {
                text = LangString_CLOUD_CONVERT_FAILED;
                enabled = false;
            }
            break;
        case CloudDownloadState::UpdateAvailable:
            text = LangString_CLOUD_UPDATE_AVAILABLE;
            break;
        case CloudDownloadState::Downloading:
            if (entry.saved || st.painted_stage == CloudResourceStage::Syncing) {
                text = LangString_CLOUD_SYNCING;
                enabled = false;
            } else if (st.painted_stage == CloudResourceStage::Processing) {
                text = LangString_CLOUD_PROCESSING;
                enabled = false;
            } else {
                std::snprintf(progress, sizeof(progress), "%d%%", std::max(0, st.painted_percent));
                text = progress;
            }
            break;
        default:
            break;
    }
    lv_obj_t* label = lv_obj_get_child(button, 0);
    if (std::strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
        lv_obj_center(label);
    }
    lv_obj_set_style_bg_opa(button, enabled ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

static void RefreshDownloadRows() {
    auto& st = s_cloud;
    if (PageVisible() && st.chrome.list_body && !st.data.refresh_pending && !SyncBusy()) {
        const int begin = st.data.page * kCloudPageSize;
        const int end = std::min(begin + kCloudPageSize, static_cast<int>(st.data.filtered.size()));
        for (int i = begin; i < end; ++i) {
            const int index = st.data.filtered[i];
            lv_obj_t* row = FindListRow(index);
            if (row) {
                const uint32_t count = lv_obj_get_child_count(row);
                if (count > 0) {
                    UpdateDownloadButton(lv_obj_get_child(row, count - 1), index);
                }
            }
        }
    }
    RefreshDownloadSummary();
}

static lv_obj_t* CreateResourceRow(lv_obj_t* parent, const CloudPushResource& item, int index) {
    auto& st = s_cloud;
    lv_obj_t* row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    // 以外框内容宽为准：需扣 list_frame 的 pad + border，否则右边框竖线被裁切
    lv_coord_t row_w = parent != nullptr ? lv_obj_get_content_width(parent) : 0;
    if (row_w <= 0) {
        row_w = Cloud_ContentWidth() - kListFramePad * 2 - kListFrameBorderW * 2;
    }
    lv_obj_set_size(row, row_w, CloudRowHeight());
    lv_obj_set_style_bg_color(row, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(row, kRowBorderW, 0);
    lv_obj_set_style_border_color(row, UiColorForeground(), 0);
    lv_obj_set_style_radius(row, kRowRadius, 0);
    lv_obj_set_style_pad_hor(row, kRowPad, 0);
    lv_obj_set_style_pad_ver(row, 6, 0);
    lv_obj_set_style_layout(row, LV_LAYOUT_NONE, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, Cloud_OnRowLongPressed, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_add_event_cb(row, Cloud_OnRowClicked, LV_EVENT_CLICKED, nullptr);
    Cloud_DisableScroll(row);
    lv_obj_set_user_data(row, reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_t* icon_box = lv_obj_create(row);
    lv_obj_remove_style_all(icon_box);
    const int icon_height = std::min<int>(kResourceIconH, CloudRowHeight() - 12 - 2 * kRowBorderW);
    lv_obj_set_size(icon_box, kResourceIconW, std::max(1, icon_height));
    lv_obj_align(icon_box, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_clear_flag(icon_box, LV_OBJ_FLAG_CLICKABLE);
    Cloud_DisableScroll(icon_box);
    lv_obj_t* icon;
    if (item.type == PushResourceType::kFont) {
        icon = lv_label_create(icon_box);
        lv_label_set_text(icon, "Aa");
        ScreenFitLabel(icon, kResourceIconW, icon_height, UiFont(UiFontRole::LargeEmphasis));
        lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
    } else if (item.type == PushResourceType::kApp) {
        icon = lv_image_create(icon_box);
        const int edge = std::min<int>(kResourceIconW, std::max(1, icon_height));
        lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
        AppStoreIconsSetSource(icon, AppStoreIconsSource(item.resource_id.c_str()), edge);
        lv_obj_set_size(icon, edge, edge);
        lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
    } else {
        icon = lv_image_create(icon_box);
        const auto app = UiGetAppInfo(item.type == PushResourceType::kBook ? UiAppId::Book : UiAppId::Wallpaper);
        if (item.type == PushResourceType::kBook && !HomeIconSetFullSource(icon, app.icon_path)) {
            ESP_LOGW(TAG, "operation=resource_icon stage=decode result=unavailable type=book");
            lv_obj_delete(icon);
            icon = lv_label_create(icon_box);
            lv_label_set_text(icon, item.TypeLabel());
            ScreenFitLabel(icon, kResourceIconW, icon_height, UiFont(UiFontRole::Caption));
            lv_obj_set_style_text_color(icon, UiColorForeground(), 0);
        } else {
            if (item.type != PushResourceType::kBook) {
                lv_image_set_src(icon, HomeIconSource(app.icon_path));
            }
            lv_obj_set_size(icon, kResourceIconW, std::min<int>(kResourceIconW, std::max(1, icon_height)));
            lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
            lv_image_set_antialias(icon, true);
            lv_obj_set_style_image_recolor(icon, UiColorForeground(), 0);
            lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, 0);
        }
    }
    lv_obj_center(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE);
    const lv_coord_t text_x = kResourceIconW + kResourceIconGap;

    const lv_font_t* item_font = UiFont();
    const lv_coord_t line_h = (item_font != nullptr && item_font->line_height > 0) ? item_font->line_height : 30;
    const lv_coord_t text_y = std::max<int>(
        0, (CloudRowHeight() - 12 - 2 * kRowBorderW - 2 * line_h - kCloudRowLineGap) / 2);
    const lv_coord_t trail_reserve = DownloadButtonWidth() + kDownloadGap;
    const lv_coord_t text_w = row_w - 2 * (kRowPad + kRowBorderW) - text_x - trail_reserve;
    const std::string line1 = ScreenEllipsizeText(item.name, item_font, text_w);

    lv_obj_t* title = lv_label_create(row);
    lv_obj_set_style_text_font(title, item_font, 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_set_size(title, text_w, line_h);
    lv_label_set_long_mode(title, LV_LABEL_LONG_CLIP);
    lv_label_set_text(title, line1.c_str());
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, text_x, text_y);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    const auto& entry = st.downloads.Entry(index);
    const std::string meta_text = entry.error.empty()
                                      ? std::string(item.TypeLabel()) + " · " + FormatFileSizeString(item.file_size)
                                      : entry.error;
    const std::string line2 = ScreenEllipsizeText(meta_text, item_font, text_w);
    lv_obj_t* meta = lv_label_create(row);
    lv_obj_set_style_text_font(meta, item_font, 0);
    lv_obj_set_style_text_color(meta, UiColorForeground(), 0);
    lv_obj_set_size(meta, text_w, line_h);
    lv_label_set_long_mode(meta, LV_LABEL_LONG_CLIP);
    lv_label_set_text(meta, line2.c_str());
    lv_obj_align(meta, LV_ALIGN_TOP_LEFT, text_x, text_y + line_h + kCloudRowLineGap);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* button = ScreenCreateSelectableOption(row, "", Cloud_OnDownloadClicked, 0);
    lv_obj_set_user_data(button, reinterpret_cast<void*>(static_cast<intptr_t>(index)));
    lv_obj_set_size(button, DownloadButtonWidth(), std::max<int>(UiSy(44), UiFont(UiFontRole::Caption)->line_height + UiSy(12)));
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, kRowBorderW, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_radius(button, kRowRadius, 0);
    lv_obj_align(button, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t* label = lv_obj_get_child(button, 0);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Caption), 0);
    lv_obj_center(label);
    UpdateDownloadButton(button, index);
    return row;
}

static void RenderListPage() {
    auto& st = s_cloud;
    if (!PageVisible() || st.chrome.list_body == nullptr) {
        return;
    }
    RefreshDownloadSummary();
    lv_obj_set_style_layout(st.chrome.list_body, LV_LAYOUT_FLEX, 0);
    lv_obj_set_flex_flow(st.chrome.list_body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(st.chrome.list_body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(st.chrome.list_body, kCloudRowGap, 0);
    lv_obj_clean(st.chrome.list_body);
    Cloud_DisableScroll(st.chrome.list_body);

    if (st.data.refresh_pending || st.data.waiting_net || st.data.loading) {
        Cloud_ShowMessage(st.chrome.list_body, LangString_CLOUD_REFRESHING);
        SetPageFooterText("");
        return;
    }
    if (!st.data.error.empty() && st.data.items.empty()) {
        Cloud_ShowMessage(st.chrome.list_body, st.data.error.c_str());
        SetPageFooterText("1 / 1");
        return;
    }

    RebuildFiltered();
    if (st.data.filtered.empty()) {
        Cloud_ShowMessage(st.chrome.list_body, *kFilters[st.data.filter_tab].empty);
        SetPageFooterText("1 / 1");
        return;
    }

    ClampPage();
    const int start = st.data.page * kCloudPageSize;
    const int end = std::min(start + kCloudPageSize, static_cast<int>(st.data.filtered.size()));
    for (int fi = start; fi < end; ++fi) {
        const int i = st.data.filtered[static_cast<size_t>(fi)];
        CreateResourceRow(st.chrome.list_body, st.data.items[static_cast<size_t>(i)], i);
    }

    {
        char foot[48];
        std::snprintf(foot, sizeof(foot), "%d / %d", st.data.page + 1, PageCount());
        SetPageFooterText(foot);
    }
}

static void RequestCloudRender() {
    if (s_cloud_paint.paint == nullptr) {
        s_cloud_paint.paint = RenderListPage;
    }
    ScreenPaintCoalesceRequest(&s_cloud_paint);
}

static void ShowSaveConflictDialog(int cloud_index) {
    auto& st = s_cloud;
    if (!ScreenAlive() || st.dialogs.dialog_mask || cloud_index < 0 ||
        cloud_index >= static_cast<int>(st.data.items.size())) {
        return;
    }
    st.xfer.pending_index = cloud_index;
    const lv_coord_t card_w = LV_HOR_RES - kDialogCardMargin;
    const lv_coord_t text_w = card_w - 2 * (kDialogCardPadSmall + kRowBorderW);
    const auto& item = st.data.items[cloud_index];
    const bool app = item.type == PushResourceType::kApp;
    const auto& current = st.request->conflict_version;
    const auto path = app ? item.name : item.LocalPath();
    const auto name = ScreenEllipsizeText(app ? path : path.substr(path.find_last_of('/') + 1),
                                         UiFont(UiFontRole::Title), text_w);
    lv_obj_t* mask = lv_obj_create(st.chrome.screen);
    st.dialogs.dialog_mask = mask;
    s_resource_modal.Bind(mask, [](void*) { AbortDownloadJobFromUi(); });
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_HOR_RES, LV_VER_RES);
    ScreenApplyDotBackdrop(mask);
    Cloud_DisableScroll(mask);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(mask);
    lv_obj_add_event_cb(mask, [](lv_event_t*) { AbortDownloadJobFromUi(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* card = lv_obj_create(mask);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, card_w, LV_SIZE_CONTENT);
    lv_obj_center(card);
    ScreenStyleDialogCard(card, kDialogCardPadSmall);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, [](lv_event_t* event) { lv_event_stop_bubbling(event); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(card, kDialogRowGapSmall, 0);
    lv_obj_t* label = lv_label_create(card);
    if (app) {
        lv_label_set_text_fmt(label, LangString_CLOUD_APP_CONFLICT_FMT, name.c_str(), current.c_str(), item.version.c_str());
    } else {
        lv_label_set_text_fmt(label, LangString_CLOUD_CONFLICT_FMT, name.c_str());
    }
    lv_obj_set_width(label, lv_pct(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Title), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    auto option = [&](const char* text, CloudSaveChoice choice) {
        auto* button = ScreenCreateSelectableOption(card, text, [](lv_event_t* event) {
            const auto choice = static_cast<CloudSaveChoice>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
            const int index = s_cloud.xfer.pending_index;
            CloseDialog();
            StartResourceDownload(index, choice);
        }, static_cast<int>(choice));
        lv_obj_set_width(button, text_w);
        lv_obj_set_style_min_height(button, kActionBtnH, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(button, 0), UiFont(UiFontRole::Title), 0);
    };
    if (app) {
        option(LangString_CLOUD_REINSTALL, CloudSaveChoice::kReplace);
        option(LangString_CLOUD_KEEP_CURRENT, CloudSaveChoice::kSkip);
    } else {
        option(LangString_CLOUD_KEEP_BOTH, CloudSaveChoice::kKeepBoth);
        option(LangString_CLOUD_REPLACE_FILE, CloudSaveChoice::kReplace);
        option(LangString_CLOUD_SKIP_FILE, CloudSaveChoice::kSkip);
    }
    auto* cancel = ScreenCreateSelectableOption(card, LangString_COMMON_CANCEL,
                                               [](lv_event_t*) { AbortDownloadJobFromUi(); }, 0);
    lv_obj_set_width(cancel, text_w);
    lv_obj_set_style_min_height(cancel, kActionBtnH, 0);
    HapticSetZoneEarlyPulseEnabled(false);
}

static void CloseDialog() {
    auto& st = s_cloud;
    if (st.dialogs.dialog_mask != nullptr && PageVisible()) {
        lv_obj_delete(st.dialogs.dialog_mask);
    }
    st.dialogs.dialog_mask = nullptr;
    st.xfer.pending_index = -1;
    HapticSetZoneEarlyPulseEnabled(true);
}

static void ShowStorageErrorDialog() {
    auto& st = s_cloud;
    if (!ScreenAlive() || st.dialogs.storage_error_mask != nullptr) {
        return;
    }
    lv_obj_t* mask = lv_obj_create(st.chrome.screen);
    st.dialogs.storage_error_mask = mask;
    s_storage_modal.Bind(mask, nullptr, nullptr, UiModalPolicy::Locked);
    lv_obj_remove_style_all(mask);
    lv_obj_set_size(mask, LV_HOR_RES, LV_VER_RES);
    ScreenApplyDotBackdrop(mask);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_foreground(mask);

    lv_obj_t* card = lv_obj_create(mask);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_HOR_RES - kDialogCardMargin, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_set_style_pad_row(card, kDialogRowGapSmall, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    ScreenStyleDialogCard(card, kDialogCardPad);

    lv_obj_t* text = lv_label_create(card);
    lv_label_set_text(text, LangString_STORAGE_RESTART_REQUIRED);
    lv_obj_set_width(text, lv_pct(100));
    lv_obj_set_style_text_font(text, UiFont(UiFontRole::Title), 0);
    lv_obj_set_style_text_color(text, UiColorForeground(), 0);
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* button = lv_obj_create(card);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, kCancelBtnW, kCancelBtnH);
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, kRowBorderW, 0);
    lv_obj_set_style_radius(button, kRowRadius, 0);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(button);
    lv_obj_add_event_cb(
        button,
        [](lv_event_t* e) {
            lv_obj_remove_flag(static_cast<lv_obj_t*>(lv_event_get_target(e)), LV_OBJ_FLAG_CLICKABLE);
            Cloud_RebootAfterStorageError();
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_t* label = lv_label_create(button);
    lv_label_set_text(label, LangString_COMMON_RESTART);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Title), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_center(label);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
}

static void ScheduleCloudFetch() {
    auto& state = s_cloud;
    if (!ScreenAlive() || state.data.mode != kCloudModeApp || state.request) {
        return;
    }
    if (CloudResourcesBusy()) {
        state.data.waiting_net = true;
        return;
    }
    state.request = CloudFetchResources();
    state.request_is_convert_poll = false;
    state.data.waiting_net = false;
    state.data.refresh_pending = false;
    state.data.loading = state.request != nullptr;
    state.data.error = state.request ? "" : LangString_CLOUD_TASK_FAIL;
    if (state.request) {
        state.request_generation = state.xfer.op_generation;
    }
    RenderListPage();
}

static void ApplyCloudFetchResult(CloudResourceRequest& result) try {
    auto& state = s_cloud;
    state.data.loading = false;
    state.data.waiting_net = false;
    if (result.gate.IsCancelled()) {
        return;
    }
    state.downloads.Reset(result.items.size());
    state.data.items = std::move(result.items);
    // Drive 是書庫清單而非待辦佇列：不自動下載全部，只標記本機已存在的檔案。
    state.downloads.Stop();
    for (size_t i = 0; i < state.data.items.size(); ++i) {
        MarkItemConvertState(i);
    }
    state.last_convert_poll_us = esp_timer_get_time();
    state.data.selected.assign(state.data.items.size(), 0);
    state.data.multi = false;
    RefreshFooterMode();
    state.data.page = 0;
    state.data.error = result.error;
    state.data.fetch_done = true;
    RenderListPage();
} catch (const std::bad_alloc&) {
    auto& state = s_cloud;
    state.downloads.Reset(0);
    state.data.items.clear();
    state.data.filtered.clear();
    state.data.error = LangString_COMMON_MEMORY_RETRY;
    ESP_LOGE(TAG, "operation=fetch stage=queue result=no_memory");
    RenderListPage();
}

// 輕量合併輪詢結果：以 task_id 對齊只更新變化列；失敗/取消
// 靜默保留現況（下一輪再試），不打擾頁碼/多選/下載佇列。
static void ApplyConvertPollResult(CloudResourceRequest& result) try {
    auto& state = s_cloud;
    if (result.error[0] != '\0' || result.gate.IsCancelled()) {
        return;
    }
    const auto changes = cloud_convert::Merge(state.data.items, result.items);
    for (const auto& change : changes) {
        if (change.to != cloud_convert::Status::kConverting || change.status_changed) {
            MarkItemConvertState(change.index);
        }
        RefreshConvertRow(static_cast<int>(change.index));
    }
    if (!changes.empty()) {
        RefreshDownloadSummary();
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=convert_poll stage=merge result=no_memory");
}

// 有 converting 且傳輸頁可見時每 5 秒輕量輪詢；下載中/對話框
// 開啟/已有請求在途時暫停，無 converting 即停。
static void MaybeScheduleConvertPoll() {
    auto& state = s_cloud;
    const int64_t now = esp_timer_get_time();
    cloud_convert::PollContext ctx;
    ctx.has_converting = cloud_convert::HasConverting(state.data.items);
    ctx.mode_app = state.data.mode == kCloudModeApp && state.data.fetch_done &&
                   !state.data.refresh_pending && ScreenAlive();
    ctx.downloading = state.downloads.Current() >= 0 || CloudResourcesBusy();
    ctx.dialog_open = state.dialogs.dialog_mask != nullptr ||
                      state.dialogs.storage_error_mask != nullptr;
    ctx.request_inflight = state.request != nullptr;
    ctx.elapsed_ms = (now - state.last_convert_poll_us) / 1000;
    if (!cloud_convert::ShouldPoll(ctx)) {
        return;
    }
    state.last_convert_poll_us = now;
    state.request = CloudFetchResources();
    state.request_is_convert_poll = state.request != nullptr;
    if (state.request) {
        state.request_generation = state.xfer.op_generation;
    }
}

static void AbortDownloadJobFromUi() {
    auto& state = s_cloud;
    const int current = state.downloads.Current();
    if (current < 0 || !state.request) {
        return;
    }
    state.downloads.Cancel(current);
    CloudCancelResourceRequest(state.request);
    CloseDialog();
    RefreshDownloadRows();
}

static void StartNextCloudDownload() try {
    auto& state = s_cloud;
    // 不要求頁面可見：背景下載完成後由背景輪詢接續佇列下一項。
    if (state.data.mode != kCloudModeApp || state.request || state.data.refresh_pending || SyncBusy() ||
        CloudResourcesBusy()) {
        return;
    }
    const int index = state.downloads.StartNext();
    if (index < 0) {
        return;
    }
    // 已落盤且無新版：只補回執（Drive 項目回執為 no-op，不刪遠端檔）；
    // 更新可用（replace_saved）：重新下載並在衝突時自動覆寫，不跳對話框。
    const auto& entry = state.downloads.Entry(index);
    state.request_auto_replace = entry.replace_saved;
    state.request = CloudTransferResource(state.data.items[index], entry.saved && !entry.replace_saved);
    if (!state.request) {
        state.request_auto_replace = false;
        state.downloads.Finish(false, false, LangString_CLOUD_TASK_FAIL);
        RenderListPage();
        return;
    }
    state.request_generation = state.xfer.op_generation;
    state.painted_percent = -1;
    state.painted_stage = CloudResourceStage::Queued;
    state.download_painted_us = 0;
    RefreshDownloadRows();
} catch (const std::bad_alloc&) {
    s_cloud.downloads.Finish(false, false, LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=download stage=submit result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void StartResourceDownload(int index, CloudSaveChoice choice) try {
    auto& state = s_cloud;
    if (state.request && state.request->operation == CloudResourceOperation::Download &&
        state.request->Stage() == CloudResourceStage::Conflict) {
        if (!CloudResolveSaveConflict(state.request, choice)) {
            ScreenShowToast(LangString_CLOUD_TASK_FAIL);
        }
        return;
    }
    if (index < 0 || index >= static_cast<int>(state.data.items.size()) || SyncBusy() || state.data.refresh_pending) {
        return;
    }
    const auto entry_state = state.downloads.Entry(static_cast<size_t>(index)).state;
    if (entry_state == CloudDownloadState::Downloading || entry_state == CloudDownloadState::Waiting ||
        entry_state == CloudDownloadState::Cancelling) {
        return;  // 已在佇列中，不重複啟動同一項
    }
    const auto convert_status =
        cloud_convert::ParseStatus(state.data.items[static_cast<size_t>(index)].status);
    if (convert_status == cloud_convert::Status::kConverting ||
        convert_status == cloud_convert::Status::kFailed) {
        return;  // 轉換中/失敗不可下載（避免吃伺服器 409）
    }
    if (state.downloads.Enqueue(index)) {
        StartNextCloudDownload();
        if (state.downloads.Entry(index).state == CloudDownloadState::Waiting) {
            RefreshDownloadRows();
        }
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=download stage=enqueue result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
}

static void ExitMultiMode() {
    auto& st = s_cloud;
    st.data.multi = false;
    std::fill(st.data.selected.begin(), st.data.selected.end(), 0);
    RefreshFooterMode();
    RenderListPage();
}

static void Cloud_OnRowLongPressed(lv_event_t* e) {
    auto& st = s_cloud;
    if (st.data.mode != kCloudModeApp || st.data.multi || st.dialogs.dialog_mask) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    if (index < 0 || index >= static_cast<int>(st.data.selected.size())) {
        return;
    }
    st.data.multi = true;
    st.data.selected[static_cast<size_t>(index)] = 1;
    RefreshFooterMode();
    RenderListPage();
}

static void Cloud_OnRowClicked(lv_event_t* e) {
    auto& st = s_cloud;
    if (!st.data.multi) {
        return;
    }
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    if (index < 0 || index >= static_cast<int>(st.data.selected.size())) {
        return;
    }
    auto& flag = st.data.selected[static_cast<size_t>(index)];
    flag = flag ? 0 : 1;
    RefreshDownloadRows();
    RefreshFooterMode();
}

static void OnMultiCancel(lv_event_t* /*e*/) {
    ExitMultiMode();
}

static void OnMultiSelectAll(lv_event_t* /*e*/) {
    auto& st = s_cloud;
    const bool all = SelectedCount() == static_cast<int>(st.data.selected.size());
    std::fill(st.data.selected.begin(), st.data.selected.end(), all ? 0 : 1);
    RefreshDownloadRows();
    RefreshFooterMode();
}

static void OnMultiDelete(lv_event_t* /*e*/) {
    auto& st = s_cloud;
    if (SelectedCount() == 0) {
        ScreenShowToast(LangString_CLOUD_SELECT_FIRST);
        return;
    }
    int removed = 0;
    bool failed = false;
    for (size_t i = 0; i < st.data.items.size(); ++i) {
        if (!st.data.selected[i] || !LocalFileExists(st.data.items[i])) {
            continue;
        }
        const auto entry_state = st.downloads.Entry(i).state;
        if (entry_state == CloudDownloadState::Downloading || entry_state == CloudDownloadState::Waiting ||
            entry_state == CloudDownloadState::Cancelling) {
            failed = true;  // 下載中不刪本機檔，避免與落盤 commit 衝突
            continue;
        }
        std::string error;
        if (DeletePushResourceLocal(st.data.items[i], error)) {
            st.downloads.MarkRemoved(i);
            ++removed;
        } else {
            failed = true;
        }
    }
    ExitMultiMode();
    if (removed == 0 && !failed) {
        ScreenShowToast(LangString_CLOUD_NOT_DOWNLOADED);
    } else if (failed) {
        ScreenShowToast(LangString_CLOUD_DELETE_FAIL);
    } else {
        char text[96];
        std::snprintf(text, sizeof(text), LangString_CLOUD_LOCAL_REMOVED_N_FMT, removed);
        ScreenShowToast(text);
    }
}

static void OnMultiDownload(lv_event_t* /*e*/) {
    auto& st = s_cloud;
    if (SelectedCount() == 0) {
        ScreenShowToast(LangString_CLOUD_SELECT_FIRST);
        return;
    }
    for (size_t i = 0; i < st.data.items.size(); ++i) {
        if (!st.data.selected[i]) {
            continue;
        }
        const auto convert_status = cloud_convert::ParseStatus(st.data.items[i].status);
        if (convert_status == cloud_convert::Status::kConverting ||
            convert_status == cloud_convert::Status::kFailed) {
            continue;
        }
        st.downloads.Enqueue(i);
    }
    ExitMultiMode();
    StartNextCloudDownload();
    RefreshDownloadRows();
}

static void Cloud_OnDownloadClicked(lv_event_t* e) {
    auto& state = s_cloud;
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(e))));
    if (state.data.multi) {
        if (index >= 0 && index < static_cast<int>(state.data.selected.size())) {
            auto& flag = state.data.selected[static_cast<size_t>(index)];
            flag = flag ? 0 : 1;
            RefreshDownloadRows();
            RefreshFooterMode();
        }
        return;
    }
    if (SyncBusy() || state.data.refresh_pending || state.dialogs.dialog_mask) {
        return;
    }
    if (index < 0 || index >= static_cast<int>(state.data.items.size())) {
        return;
    }
    const auto status = state.downloads.Entry(static_cast<size_t>(index)).state;
    if (status == CloudDownloadState::Converting) {
        const auto& item = state.data.items[static_cast<size_t>(index)];
        const int percent = cloud_convert::Percent(item.progress_done, item.progress_total);
        if (percent >= 0) {
            char text[32];
            std::snprintf(text, sizeof(text), LangString_CLOUD_CONVERTING_FMT, percent);
            ScreenShowToast(text);
        } else {
            ScreenShowToast(LangString_CLOUD_CONVERTING);
        }
        return;
    }
    if (index >= 0 && index < static_cast<int>(state.data.items.size()) &&
        cloud_convert::ParseStatus(state.data.items[static_cast<size_t>(index)].status) ==
            cloud_convert::Status::kFailed) {
        ScreenShowToast(ConvertFailText(state.data.items[static_cast<size_t>(index)]));
        return;
    }
    if (status == CloudDownloadState::Downloading) {
        const auto stage = state.request ? state.request->Stage() : CloudResourceStage::Queued;
        if (stage == CloudResourceStage::Processing || stage == CloudResourceStage::Syncing ||
            (state.downloads.Entry(index).saved && !state.downloads.Entry(index).replace_saved)) {
            return;
        } else {
            AbortDownloadJobFromUi();
        }
    } else if (status == CloudDownloadState::Waiting) {
        state.downloads.Cancel(index);
        RefreshDownloadRows();
    } else {
        StartResourceDownload(index);
    }
}

static void RefreshCloudDownload() {
    auto& state = s_cloud;
    const auto& request = state.request;
    if (!request || state.downloads.Current() < 0) {
        return;
    }
    const auto stage = request->Stage();
    const int percent = std::max(0, request->progress.percent.load());
    const int64_t now = esp_timer_get_time();
    if (stage != state.painted_stage || state.painted_percent < 0 ||
        (percent != state.painted_percent && (percent >= 100 || now - state.download_painted_us >= kDlProgUiIntervalUs))) {
        state.download_painted_us = now;
        state.painted_percent = percent;
        state.painted_stage = stage;
        RefreshDownloadRows();
    }
    if (stage == CloudResourceStage::Conflict && !state.dialogs.dialog_mask) {
        if (state.request_auto_replace) {
            if (CloudResolveSaveConflict(state.request, CloudSaveChoice::kReplace)) {
                state.request_auto_replace = false;
            }
        } else {
            ShowSaveConflictDialog(state.downloads.Current());
        }
    }
}

static void ApplyCloudDownloadResult(const CloudResourceRequest& result) try {
    auto& state = s_cloud;
    const bool rejected = result.outcome == CloudResourceOutcome::Rejected;
    const bool acknowledged = rejected || result.outcome == CloudResourceOutcome::Acknowledged;
    const bool saved = acknowledged || result.outcome == CloudResourceOutcome::Saved;
    if (result.outcome == CloudResourceOutcome::Skipped) {
        state.downloads.Cancel(state.downloads.Current());
    }
    state.request_auto_replace = false;
    state.downloads.Finish(saved, acknowledged, result.error);
    // 桌布下載落地後背景預產縮圖 sidecar，進桌布頁免現場解碼；失敗不影響下載結果。
    if (saved && result.saved_path.rfind(std::string(SD_PATH_WALLPAPER) + "/", 0) == 0) {
        Wallpaper_PrebuildThumbnail(result.saved_path.c_str());
    }
    CloseDialog();
    if (rejected && !state.data.rejected_refreshed && !state.data.refresh_pending) {
        state.data.rejected_refreshed = true;
        ScheduleUserCloudSync();
        return;
    }
    RenderListPage();
} catch (const std::bad_alloc&) {
    CloseDialog();
    ESP_LOGE(TAG, "operation=download stage=apply_result result=no_memory");
    ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    RenderListPage();
}

static bool ShowBindingPanel();

static void ScheduleUserCloudSync() {
    auto& st = s_cloud;
    if (HasBackgroundDownload()) {
        return;  // 下載中不重新整理清單，避免取消下載或打亂佇列對齊
    }
#if CONFIG_PRODUCT_GLOBAL
    // Drive 傳輸走自架代理，不依賴 CloudZao 綁定；綁定提示閘門不得擋下同步。
    if (ShowBindingPanel()) {
        return;
    }
#else
    if (ShowBindingPanel() || BindingPromptIfNeeded()) {
        return;
    }
#endif
    if (Board::GetInstance().IsWifiConfigMode()) {
        st.data.error = LangString_CLOUD_NEED_WIFI_CFG;
        RenderListPage();
        return;
    }
    st.downloads.Stop();
    st.data.refresh_pending = true;
    st.data.fetch_done = false;
    CloudCancelResourceRequest(st.request);
    CloseDialog();
    RenderListPage();
}

static void ShowObj(lv_obj_t* obj, bool on) {
    if (obj == nullptr) {
        return;
    }
    if (on) {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void ShowAppBody(bool on) {
    auto& st = s_cloud;
    ShowObj(st.chrome.header_row, on);
    ShowObj(st.chrome.filter_row, on);
    ShowObj(st.chrome.list_body, on);
    ShowObj(st.chrome.footer, on);
    ShowObj(st.chrome.page_lbl, on);
}

static bool ShowBindingPanel() {
    // Drive 模式不需要 Yunxin 綁定，永遠不顯示綁定面板。
    return false;
}

static void PaintApPanel(const ApTransferInfo& info) {
    auto& st = s_cloud;
    if (st.chrome.ap_ssid_lbl != nullptr) {
        char line[64];
        std::snprintf(line, sizeof(line), LangString_CLOUD_AP_SSID_FMT, info.ssid);
        lv_label_set_text(st.chrome.ap_ssid_lbl, line);
    }
    if (st.chrome.ap_url_lbl != nullptr) {
        lv_label_set_text(st.chrome.ap_url_lbl, info.url);
    }
    if (st.chrome.ap_status_lbl != nullptr) {
        ShowObj(st.chrome.ap_status_lbl, false);
    }
    UiFitQrSteps(st.chrome.ap_panel, st.chrome.ap_qr_wifi, st.chrome.ap_qr_url);
    char wifi_qr[64];
    std::snprintf(wifi_qr, sizeof(wifi_qr), "WIFI:T:nopass;S:%s;;", info.ssid);
    UiPaintQrCode(st.chrome.ap_qr_wifi, wifi_qr);
    UiPaintQrCode(st.chrome.ap_qr_url, info.url);
}

static void LeaveUsbMode() {
    CloudUsbPanelReset();
    auto& st = s_cloud;
    if (st.chrome.usb_panel != nullptr) {
        lv_obj_clean(st.chrome.usb_panel);
    }
}

static constexpr int kRadioClosed = static_cast<int>(TransferSessionMode::Closed);
static constexpr int kRadioStandby = static_cast<int>(TransferSessionMode::Standby);
static_assert(kCloudModeApp == static_cast<int>(TransferSessionMode::Cloud) &&
              kCloudModeAp == static_cast<int>(TransferSessionMode::Hotspot) &&
              kCloudModeUsb == static_cast<int>(TransferSessionMode::Usb) &&
              kCloudModeWifi == static_cast<int>(TransferSessionMode::Wifi));
static uint32_t s_radio_generation = 0;
static uint32_t s_radio_applied = 0;

static void SetRadioStatus(const char* text) {
    if (text == LangString_WIFI_DISABLED_RETRY) {
        ScreenShowToast(text);
    }
    auto& st = s_cloud;
    if (st.chrome.radio_status_lbl == nullptr) {
        return;
    }
    const bool on = text != nullptr && text[0] != '\0';
    if (on) {
        lv_label_set_text(st.chrome.radio_status_lbl, text);
        lv_obj_align(st.chrome.radio_status_lbl, LV_ALIGN_CENTER, 0, 0);
        lv_obj_move_foreground(st.chrome.radio_status_lbl);
    }
    ShowObj(st.chrome.radio_status_lbl, on);
}

static void PollCloudTransferSession() {
    const auto local = TransferSessionRead();
    if (!local.ready || local.generation != s_radio_generation || local.generation == s_radio_applied ||
        !ScreenAlive()) {
        return;
    }
    s_radio_applied = local.generation;
    const int mode = static_cast<int>(local.mode);
    auto& st = s_cloud;
    if (st.data.mode != mode) {
        return;
    }
    if (mode == kCloudModeAp) {
        if (!local.ok) {
            ShowObj(st.chrome.ap_panel, false);
            const char* fail = local.info.fail != nullptr ? local.info.fail : LangString_CLOUD_AP_FAIL;
            SetRadioStatus(fail);
            return;
        }
        ShowObj(st.chrome.ap_panel, true);
        SetRadioStatus(nullptr);
        PaintApPanel(local.info);
        return;
    }
    if (mode == kCloudModeWifi) {
        SetRadioStatus(nullptr);
        ShowObj(st.chrome.wifi_panel, true);
        NetworkScreen::BuildTransfer(st.chrome.wifi_panel);
        return;
    }
    if (mode != kCloudModeApp) {
        return;
    }
    if (!local.ok && !HasBackgroundDownload()) {
        ShowAppBody(false);
        const char* fail = local.info.fail != nullptr ? local.info.fail : LangString_CLOUD_NET_NOT_READY;
        SetRadioStatus(fail);
        return;
    }
    SetRadioStatus(nullptr);
    if (ShowBindingPanel()) {
        return;
    }
    ShowAppBody(true);
    if (!HasBackgroundDownload() && !st.data.fetch_done && !st.data.loading && !st.data.waiting_net) {
        ScheduleUserCloudSync();
    } else {
        RenderListPage();
    }
}

static void KickRadio(int mode) {
    if ((mode == kCloudModeAp || mode == kCloudModeWifi) && !WifiStation::GetInstance().IsUserEnabled()) {
        SetRadioStatus(LangString_WIFI_DISABLED_RETRY);
        return;
    }
    s_radio_generation = TransferSessionRequest(static_cast<TransferSessionMode>(mode));
    if (s_radio_generation == 0) {
        SetRadioStatus(LangString_CLOUD_TASK_FAIL);
    }
}

static void CloudRadioAbandon() {
    KickRadio(kRadioClosed);
}

static void ParkApForStandby() {
    auto& st = s_cloud;
    if (st.chrome.screen == nullptr || st.data.mode != kCloudModeAp) {
        return;
    }
    // 待机先阻止旧启动继续接收请求，关闭和任务回收仍由射频任务完成。
    KickRadio(kRadioStandby);
}

static void ReloadApAfterStandby() {
    auto& st = s_cloud;
    if (st.chrome.screen == nullptr || st.data.mode != kCloudModeAp) {
        ApTransferAllowStart();
        return;
    }
    ApTransferAllowStart();
    EnterCloudMode(kCloudModeAp);
}

static void EnterCloudMode(int mode) {
    auto& st = s_cloud;
    const int prev = st.data.mode;
    if (prev != mode && prev == kCloudModeApp) {
        RequestStopTransfer();
        st.data.fetch_done = false;
        st.data.multi = false;
        std::fill(st.data.selected.begin(), st.data.selected.end(), 0);
        RefreshFooterMode();
    }
    if (prev == kCloudModeWifi) {
        NetworkScreen::CloseTransfer();
    }
    if (prev == kCloudModeUsb && mode != kCloudModeUsb) {
        LeaveUsbMode();
    }
    if (st.chrome.binding_panel) {
        lv_obj_delete(st.chrome.binding_panel);
        st.chrome.binding_panel = nullptr;
    }
    st.data.mode = mode;
    ShowAppBody(false);
    ShowObj(st.chrome.ap_panel, false);
    ShowObj(st.chrome.wifi_panel, false);
    ShowObj(st.chrome.usb_panel, mode == kCloudModeUsb);
    RefreshTabUi();
    auto* dual = dynamic_cast<DualNetworkBoard*>(&Board::GetInstance());
    if ((mode == kCloudModeAp || mode == kCloudModeWifi) && dual != nullptr &&
        dual->GetNetworkType() == NetworkType::CELLULAR) {
        CloudRadioAbandon();
        SetRadioStatus(LangString_CLOUD_CELLULAR_NEED_WIFI);
        return;
    }
    if (mode == kCloudModeAp || mode == kCloudModeWifi) {
        SetRadioStatus(mode == kCloudModeAp ? LangString_CLOUD_AP_OPENING : LangString_CLOUD_WIFI_PREPARING);
        KickRadio(mode);
        return;
    }
    if (mode == kCloudModeUsb) {
        SetRadioStatus(nullptr);
        if (st.chrome.usb_panel != nullptr && prev != kCloudModeUsb) {
            lv_obj_clean(st.chrome.usb_panel);
            CloudUsbPanelBuild(st.chrome.usb_panel);
        }
        KickRadio(mode);
        return;
    }
    SetRadioStatus(LangString_CLOUD_CONNECTING_NET);
    ShowBindingPanel();
    KickRadio(mode);
}

static void OnTabClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto& st = s_cloud;
    // 冲突弹窗处理完成后再切换传输方式
    if (st.dialogs.dialog_mask != nullptr) {
        return;
    }
    const int tab = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (tab < 0 || tab >= kTabCount || tab == st.data.mode) {
        return;
    }
    EnterCloudMode(tab);
}

static void OnFilterClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto& st = s_cloud;
    if (st.data.mode != kCloudModeApp || st.dialogs.dialog_mask != nullptr) {
        return;
    }
    const int tab = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
    if (tab < 0 || tab >= kFilterTabCount || tab == st.data.filter_tab) {
        return;
    }
    st.data.filter_tab = tab;
    st.data.page = 0;
    RefreshFilterUi();
    RefreshSectionTitle();
    RenderListPage();
}

static lv_obj_t* MakeTabBtn(lv_obj_t* parent, const char* text, int tab) {
    auto& st = s_cloud;
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_height(btn, lv_pct(100));
    lv_obj_set_style_pad_all(btn, 0, 0);
    Cloud_DisableScroll(btn);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, OnTabClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(tab)));
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    st.chrome.tab_btns[tab] = btn;
    st.chrome.tab_lbls[tab] = lbl;
    return btn;
}

static void OnSyncClicked(lv_event_t* e) {
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    auto& st = s_cloud;
    if (st.data.refresh_pending || SyncBusy()) {
        return;
    }
    if (HasBackgroundDownload()) {
        ScreenShowToast(LangString_CLOUD_PLEASE_WAIT);
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_last_user_sync_us != 0 && (now - s_last_user_sync_us) < kSyncThrottleUs) {
        ScreenShowToast(LangString_CLOUD_PLEASE_WAIT);
        return;
    }
    s_last_user_sync_us = now;
    st.data.rejected_refreshed = false;
    ScheduleUserCloudSync();
}

static void BuildCloudMainChrome(lv_obj_t* scr, lv_coord_t status_height) {
    auto& st = s_cloud;
    // 页码已收入列表外框底栏，主体可用到屏底
    const lv_coord_t body_h = LV_VER_RES - status_height;

    lv_obj_t* body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, LV_HOR_RES, body_h);
    lv_obj_align(body, LV_ALIGN_TOP_MID, 0, status_height);
    lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_hor(body, ScreenPageInset(kPad), 0);
    lv_obj_set_style_pad_top(body, kPad, 0);
    lv_obj_set_style_pad_bottom(body, UiSy(4), 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(body, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(body, kRowGap, 0);
    Cloud_DisableScroll(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* tab_row = lv_obj_create(body);
    lv_obj_remove_style_all(tab_row);
    lv_obj_set_width(tab_row, Cloud_ContentWidth());
    lv_obj_set_height(tab_row, std::max<int>(kTabH, ScreenTextHeight(UiFont(UiFontRole::Title)) + UiSy(16)));
    lv_obj_set_style_bg_color(tab_row, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(tab_row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(tab_row, UiColorForeground(), 0);
    lv_obj_set_style_border_width(tab_row, kTabBorderW, 0);
    lv_obj_set_style_radius(tab_row, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(tab_row, true, 0);
    lv_obj_set_flex_flow(tab_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tab_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(tab_row, kTabInset, 0);
    lv_obj_set_style_pad_column(tab_row, 0, 0);
    Cloud_DisableScroll(tab_row);
    lv_obj_clear_flag(tab_row, LV_OBJ_FLAG_CLICKABLE);
    MakeTabBtn(tab_row, LangString_CLOUD_TAB_APP, kCloudModeApp);
    MakeTabBtn(tab_row, LangString_CLOUD_TAB_AP, kCloudModeAp);
    MakeTabBtn(tab_row, LangString_CLOUD_TAB_WIFI, kCloudModeWifi);
    MakeTabBtn(tab_row, LangString_CLOUD_TAB_USB, kCloudModeUsb);
    RefreshTabUi();

    lv_obj_t* header_row = lv_obj_create(body);
    st.chrome.header_row = header_row;
    lv_obj_remove_style_all(header_row);
    lv_obj_set_width(header_row, Cloud_ContentWidth());
    lv_obj_set_height(header_row, std::max<int>({kHeaderH, ScreenListTitleFont()->line_height,
                                              2 * UiFont(UiFontRole::Caption)->line_height + UiSy(4)}));
    lv_obj_set_style_bg_opa(header_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(header_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(header_row, kHeaderGap, 0);
    Cloud_DisableScroll(header_row);
    lv_obj_clear_flag(header_row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* star_wrap = lv_obj_create(header_row);
    lv_obj_remove_style_all(star_wrap);
    lv_obj_set_size(star_wrap, kHeaderIcon, kHeaderIcon);
    lv_obj_set_style_bg_color(star_wrap, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(star_wrap, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(star_wrap, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(star_wrap, 0, 0);
    Cloud_DisableScroll(star_wrap);
    lv_obj_clear_flag(star_wrap, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* star = lv_label_create(star_wrap);
    lv_label_set_text(star, "\xE2\x98\x85");  // ★
    lv_obj_set_style_text_color(star, UiColorBackground(), 0);
    lv_obj_set_style_text_font(star, UiFont(), 0);
    lv_obj_center(star);
    lv_obj_clear_flag(star, LV_OBJ_FLAG_CLICKABLE);

    st.chrome.section_title = lv_label_create(header_row);
    lv_label_set_text(st.chrome.section_title, LangString_CLOUD_PENDING);
    lv_obj_set_style_text_font(st.chrome.section_title, ScreenListTitleFont(), 0);
    lv_obj_set_style_text_color(st.chrome.section_title, UiColorForeground(), 0);
    lv_obj_clear_flag(st.chrome.section_title, LV_OBJ_FLAG_CLICKABLE);

    st.chrome.status_lbl = lv_label_create(header_row);
    lv_label_set_text(st.chrome.status_lbl, "");
    lv_obj_set_width(st.chrome.status_lbl, 0);
    lv_label_set_long_mode(st.chrome.status_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(st.chrome.status_lbl, 1);
    lv_obj_set_style_text_align(st.chrome.status_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(st.chrome.status_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(st.chrome.status_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(st.chrome.status_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(st.chrome.status_lbl, LV_OBJ_FLAG_HIDDEN);

    // 传输内容共用细外框；App 列表的页码贴底放在框外
    lv_obj_t* list_frame = lv_obj_create(body);
    st.chrome.list_frame = list_frame;
    lv_obj_remove_style_all(list_frame);
    lv_obj_set_width(list_frame, Cloud_ContentWidth());
    lv_obj_set_flex_grow(list_frame, 1);
    lv_obj_set_style_bg_color(list_frame, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(list_frame, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(list_frame, kListFrameBorderW, 0);
    lv_obj_set_style_border_color(list_frame, UiColorForeground(), 0);
    lv_obj_set_style_radius(list_frame, kListFrameRadius, 0);
    lv_obj_set_style_pad_all(list_frame, kListFramePad, 0);
    lv_obj_set_style_pad_bottom(list_frame, kListFramePadBottom, 0);
    lv_obj_set_flex_flow(list_frame, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list_frame, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list_frame, 0, 0);
    Cloud_DisableScroll(list_frame);
    lv_obj_clear_flag(list_frame, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* filter_row = lv_obj_create(list_frame);
    st.chrome.filter_row = filter_row;
    lv_obj_remove_style_all(filter_row);
    lv_obj_set_width(filter_row, lv_pct(100));
    const auto* selected_font = UiFont(UiFontRole::Emphasis);
    const int filter_height = (selected_font ? selected_font : UiFont())->line_height + kTabBorderW +
                              kSyncUnderlinePadBottom + 2 * UiSy(6) + kSyncDividerW;
    lv_obj_set_height(filter_row, std::max<int>(kFilterH, filter_height));
    lv_obj_set_style_border_side(filter_row, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(filter_row, kSyncDividerW, 0);
    lv_obj_set_style_border_color(filter_row, UiColorForeground(), 0);
    lv_obj_set_flex_flow(filter_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(filter_row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    Cloud_DisableScroll(filter_row);
    lv_obj_clear_flag(filter_row, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < kFilterTabCount; ++i) {
        lv_obj_t* btn = lv_obj_create(filter_row);
        lv_obj_remove_style_all(btn);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_height(btn, lv_pct(100));
        Cloud_DisableScroll(btn);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, OnFilterClicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, *kFilters[i].title);
        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        lv_obj_center(lbl);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        st.chrome.filter_lbls[i] = lbl;
    }
    RefreshFilterUi();

    lv_obj_t* list_body = lv_obj_create(list_frame);
    lv_obj_remove_style_all(list_body);
    lv_obj_set_width(list_body, lv_pct(100));
    lv_obj_set_style_pad_top(list_body, 2, 0);
    lv_obj_set_height(list_body, 0);
    lv_obj_set_flex_grow(list_body, 1);
    Cloud_DisableScroll(list_body);
    st.chrome.list_body = list_body;

    const auto footer = ScreenCreateSyncFooter(list_frame, LangString_CLOUD_REFRESH, OnSyncClicked);
    st.chrome.footer = footer.container;
    st.chrome.page_lbl = footer.page_label;
    st.chrome.sync_btn = footer.refresh_button;

    // Drive 多選操作列：長按清單列進入，取代刷新底欄
    lv_obj_t* multi_bar = lv_obj_create(st.chrome.footer);
    st.chrome.multi_bar = multi_bar;
    lv_obj_remove_style_all(multi_bar);
    lv_obj_set_width(multi_bar, lv_pct(100));
    lv_obj_set_height(multi_bar, kScreenSyncButtonHeight);
    lv_obj_set_style_bg_opa(multi_bar, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(multi_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(multi_bar, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    Cloud_DisableScroll(multi_bar);
    lv_obj_clear_flag(multi_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(multi_bar, LV_OBJ_FLAG_HIDDEN);
    auto make_multi_action = [](lv_obj_t* parent, const char* text, lv_event_cb_t cb) {
        lv_obj_t* btn = lv_obj_create(parent);
        lv_obj_remove_style_all(btn);
        lv_obj_set_flex_grow(btn, 1);
        lv_obj_set_height(btn, lv_pct(100));
        lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
        Cloud_DisableScroll(btn);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, nullptr);
        lv_obj_t* lbl = lv_label_create(btn);
        lv_label_set_text(lbl, text);
        lv_obj_set_style_text_font(lbl, UiFont(), 0);
        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        lv_obj_center(lbl);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    };
    make_multi_action(multi_bar, LangString_COMMON_CANCEL, OnMultiCancel);
    make_multi_action(multi_bar, LangString_COMMON_SELECT_ALL, OnMultiSelectAll);
    make_multi_action(multi_bar, LangString_COMMON_DELETE, OnMultiDelete);
    make_multi_action(multi_bar, LangString_CLOUD_DOWNLOAD, OnMultiDownload);

    st.chrome.radio_status_lbl = lv_label_create(list_frame);
    lv_label_set_text(st.chrome.radio_status_lbl, "");
    lv_label_set_long_mode(st.chrome.radio_status_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(st.chrome.radio_status_lbl, Cloud_ContentWidth() - kListFramePad * 2);
    lv_obj_set_style_text_align(st.chrome.radio_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(st.chrome.radio_status_lbl, UiFont(), 0);
    lv_obj_set_style_text_color(st.chrome.radio_status_lbl, UiColorForeground(), 0);
    lv_obj_add_flag(st.chrome.radio_status_lbl, LV_OBJ_FLAG_FLOATING);
    lv_obj_align(st.chrome.radio_status_lbl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(st.chrome.radio_status_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(st.chrome.radio_status_lbl, LV_OBJ_FLAG_HIDDEN);
    Cloud_DisableScroll(st.chrome.radio_status_lbl);

    // 本地传输面板共用列表外框
    lv_obj_t* ap_panel = lv_obj_create(list_frame);
    st.chrome.ap_panel = ap_panel;
    lv_obj_remove_style_all(ap_panel);
    lv_obj_set_width(ap_panel, lv_pct(100));
    lv_obj_set_height(ap_panel, 0);
    lv_obj_set_flex_grow(ap_panel, 1);
    lv_obj_set_flex_flow(ap_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(ap_panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(ap_panel, 0, 0);
    Cloud_DisableScroll(ap_panel);
    lv_obj_add_flag(ap_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ap_panel, LV_DIR_VER);
    lv_obj_add_flag(ap_panel, LV_OBJ_FLAG_HIDDEN);

    auto add_center = [](lv_obj_t* parent, const char* text, bool bold) {
        lv_obj_t* lbl = lv_label_create(parent);
        lv_label_set_text(lbl, text);
        lv_obj_set_width(lbl, lv_pct(100));
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
        const auto* font = UiFont(bold ? UiFontRole::Emphasis : UiFontRole::Body);
        lv_obj_set_style_text_font(lbl, font, 0);
        lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
        lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
        return lbl;
    };
    lv_obj_t* ap_top = UiCreateQrStep(ap_panel, false);
    add_center(ap_top, LangString_CLOUD_AP_STEP1, true);
    add_center(ap_top, LangString_CLOUD_AP_JOIN, false);
    st.chrome.ap_qr_wifi = UiCreateAutoQrCode(ap_top);
    st.chrome.ap_ssid_lbl = add_center(ap_top, "", false);
    st.chrome.ap_status_lbl = add_center(ap_top, "", false);
    lv_obj_add_flag(st.chrome.ap_status_lbl, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* ap_bot = UiCreateQrStep(ap_panel, true);
    add_center(ap_bot, LangString_CLOUD_AP_STEP2, true);
    add_center(ap_bot, LangString_CLOUD_AP_OPEN, false);
    st.chrome.ap_url_lbl = add_center(ap_bot, "", false);
    add_center(ap_bot, LangString_CLOUD_AP_HINT, false);
    st.chrome.ap_qr_url = UiCreateAutoQrCode(ap_bot);

    lv_obj_t* wifi_panel = lv_obj_create(list_frame);
    st.chrome.wifi_panel = wifi_panel;
    lv_obj_remove_style_all(wifi_panel);
    lv_obj_set_width(wifi_panel, lv_pct(100));
    lv_obj_set_height(wifi_panel, 0);
    lv_obj_set_flex_grow(wifi_panel, 1);
    Cloud_DisableScroll(wifi_panel);
    lv_obj_clear_flag(wifi_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(wifi_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t* usb_panel = lv_obj_create(list_frame);
    st.chrome.usb_panel = usb_panel;
    lv_obj_remove_style_all(usb_panel);
    lv_obj_set_width(usb_panel, lv_pct(100));
    lv_obj_set_flex_grow(usb_panel, 1);
    lv_obj_set_flex_flow(usb_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(usb_panel, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(usb_panel, kPanelGap, 0);
    lv_obj_set_style_pad_hor(usb_panel, UiSx(24), 0);
    Cloud_DisableScroll(usb_panel);
    lv_obj_add_flag(usb_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_update_layout(scr);
}

static UiPageLifecycle s_page;
static lv_timer_t* s_background_timer = nullptr;

static void StopBackgroundTimer() {
    if (s_background_timer != nullptr) {
        lv_timer_delete(s_background_timer);
        s_background_timer = nullptr;
    }
}

// 離開傳輸頁後在 UI 執行緒輪詢背景下載：完成套用結果並接續佇列
// 下一項，排空後關閉傳輸會話。頁面可見時由 PollCloudPage 負責，
// 這裡只在佇列排空後收掉計時器，不與頁面輪詢重複套用。
static void BackgroundDownloadTick(lv_timer_t* /*timer*/) {
    auto& state = s_cloud;
    if (PageVisible()) {
        if (!state.request && !state.downloads.HasPendingWork()) {
            StopBackgroundTimer();
        }
        return;
    }
    if (state.request && state.request->Stage() == CloudResourceStage::Conflict &&
        state.request_auto_replace &&
        CloudResolveSaveConflict(state.request, CloudSaveChoice::kReplace)) {
        state.request_auto_replace = false;
    }
    if (state.request && state.request->Stage() == CloudResourceStage::Finished &&
        state.downloads.Current() >= 0) {
        const auto request = std::move(state.request);
        state.request_is_convert_poll = false;
        ApplyCloudDownloadResult(*request);
    }
    if (!state.request) {
        StartNextCloudDownload();
    }
    if (!state.request && !state.downloads.HasPendingWork()) {
        ESP_LOGI(TAG, "operation=download stage=background result=drained");
        StopBackgroundTimer();
        CloudRadioAbandon();
    }
}

static void EnsureBackgroundTimer() {
    if (s_background_timer == nullptr) {
        s_background_timer = lv_timer_create(BackgroundDownloadTick, 200, nullptr);
        if (s_background_timer == nullptr) {
            ESP_LOGW(TAG, "operation=download stage=background result=no_timer");
        }
    }
}

// 離開傳輸頁但下載繼續：保留 items/佇列/request 與 op_generation，
// 只收掉頁面專屬狀態（多選、對話框、拉取旗標）。
static void DetachForBackgroundDownload() {
    auto& st = s_cloud;
    st.data.multi = false;
    std::fill(st.data.selected.begin(), st.data.selected.end(), 0);
    st.data.loading = false;
    st.data.waiting_net = false;
    st.data.refresh_pending = false;
    CloseDialog();
    EnsureBackgroundTimer();
    ESP_LOGI(TAG, "operation=download stage=background index=%d percent=%d", st.downloads.Current(),
             st.request ? st.request->progress.percent.load(std::memory_order_acquire) : -1);
}

static void CancelCloudRequest() {
    auto& state = s_cloud;
    StopBackgroundTimer();
    state.downloads.Stop();
    CloudCancelResourceRequest(state.request);
    state.request.reset();
    state.request_is_convert_poll = false;
    state.request_auto_replace = false;
    state.downloads.Finish(false, false, "");
    state.data.waiting_net = false;
    state.data.loading = false;
    state.data.refresh_pending = false;
}

static void PollCloudPage() {
    auto& state = s_cloud;
    PollCloudTransferSession();
    if (ApTransferNeedsStorageRestart()) {
        ShowStorageErrorDialog();
    }
    if (state.request) {
        if (state.request->Stage() != CloudResourceStage::Finished) {
            RefreshCloudDownload();
            return;
        }
        const auto request = std::move(state.request);
        const bool convert_poll = state.request_is_convert_poll;
        state.request_is_convert_poll = false;
        if (OpStillValid(state.request_generation)) {
            if (convert_poll) {
                // 對話框開啟/下載中暫停合併：丟棄本輪，下一輪再抓。
                if (!state.data.refresh_pending && state.data.mode == kCloudModeApp &&
                    state.downloads.Current() < 0 && !state.dialogs.dialog_mask &&
                    !state.dialogs.storage_error_mask) {
                    ApplyConvertPollResult(*request);
                }
            } else if (state.downloads.Current() >= 0) {
                ApplyCloudDownloadResult(*request);
            } else if (request->operation == CloudResourceOperation::Fetch && !state.data.refresh_pending) {
                ApplyCloudFetchResult(*request);
            }
        }
    }
    if (state.data.refresh_pending || state.data.waiting_net) {
        if (!CloudResourcesBusy()) {
            state.downloads.Reset(0);
            state.data.items.clear();
            state.data.filtered.clear();
            ScheduleCloudFetch();
        }
    } else {
        StartNextCloudDownload();
        MaybeScheduleConvertPoll();
    }
}

static void InvalidateSession() {
    auto& st = s_cloud;
    if (HasBackgroundDownload()) {
        DetachForBackgroundDownload();
        return;
    }
    CancelCloudRequest();
    if (st.chrome.list_body) {
        lv_obj_clean(st.chrome.list_body);
    }
    NetworkScreen::CloseTransfer();
    CloudRadioAbandon();
    CloudUsbPanelReset();
    ++st.xfer.op_generation;
    st.data.rejected_refreshed = false;
    st.downloads.Reset(0);
    st.data.items.clear();
    st.data.filtered.clear();
    CloseDialog();
}

static void RequestStopTransfer() {
    CancelCloudRequest();
    ++s_cloud.xfer.op_generation;
    CloseDialog();
    if (ScreenAlive()) {
        RenderListPage();
    }
}

static bool Cloud_OnVkKey(const char* key) {
    if (key == nullptr) {
        return true;
    }
    auto& st = s_cloud;

    const bool home = std::strcmp(key, "vk_home") == 0;
    if (st.data.mode == kCloudModeWifi) {
        if (NetworkScreen::OnVkKey(key)) {
            return true;
        }
        if (home || std::strcmp(key, "vk_prev") == 0) {
            RequestStopTransfer();
            ScreenLvAsync([](void*) {
                if (ScreenAlive()) {
                    ScreenNavigateBack();
                }
            });
        }
        return true;
    }
    if (st.xfer.pending_index >= 0) {
        if (home || std::strcmp(key, "vk_prev") == 0) {
            AbortDownloadJobFromUi();
        }
        return true;
    }
    if (home) {
        if (HasBackgroundDownload()) {
            DetachForBackgroundDownload();
        } else {
            RequestStopTransfer();
        }
        ScreenNavigateBack();
        return true;
    }
    // 等网/拉列表中仍可翻页看已有数据；离页再 StopTransfer（下載中改背景繼續）

    if (std::strcmp(key, "vk_prev") == 0) {
        if (st.data.page > 0) {
            --st.data.page;
            RequestCloudRender();
            return true;
        }
        if (HasBackgroundDownload()) {
            DetachForBackgroundDownload();
        } else {
            RequestStopTransfer();
        }
        ScreenLvAsync([](void*) {
            if (!ScreenAlive()) {
                return;
            }
            const char* active = VkKey_ActiveScreen();
            if (active == nullptr || std::strcmp(active, kScreenId) != 0) {
                ESP_LOGI(TAG, "vk_prev skip stale back: active=%s screen=%s", active != nullptr ? active : "null",
                         kScreenId);
                return;
            }
            ScreenNavigateBack();
        });
        return true;
    }
    if (std::strcmp(key, "vk_next") == 0) {
        if (st.data.page + 1 < PageCount()) {
            ++st.data.page;
            RequestCloudRender();
        }
        return true;
    }
    return true;
}

static bool CloudPageRepeatStep(int page_delta) {
    auto& st = s_cloud;
    // 翻页看已有列表，不依赖 SyncBusy；等网中空列表 PageCount=1 自然不动
    if (page_delta == 0 || st.dialogs.dialog_mask != nullptr) {
        return false;
    }
    const int last = std::max(0, PageCount() - 1);
    int next = st.data.page + page_delta;
    if (next < 0) {
        next = 0;
    } else if (next > last) {
        next = last;
    }
    if (next == st.data.page) {
        return false;
    }
    st.data.page = next;
    RequestCloudRender();
    return page_delta < 0 ? st.data.page > 0 : st.data.page < last;
}

static bool Cloud_OnPageKey(const char* key, bool long_press) {
    auto& st = s_cloud;
    if (st.data.mode != kCloudModeApp || st.xfer.pending_index >= 0) {
        return false;
    }
    if (long_press) {
        VkPageRepeatTryStart(key, CloudPageRepeatStep);
    } else {
        CloudPageRepeatStep(std::strcmp(key, "vk_prev") == 0 ? -1 : 1);
    }
    return true;
}

static bool Cloud_OnVkKeyLongPress(const char* key) {
    if (s_cloud.data.mode != kCloudModeApp) {
        return false;
    }
    return VkPageRepeatTryStart(key, CloudPageRepeatStep);
}

static void Cloud_OnScreenDeleted(lv_event_t* e) {
    auto& st = s_cloud;
    if (lv_event_get_target(e) != st.chrome.screen) {
        return;
    }

    ScreenPaintCoalesceReset(&s_cloud_paint);
    InvalidateSession();
    if (auto* disp = Board::GetInstance().GetDisplay()) {
        disp->SetIdleStatusMode(IdleStatusMode::kClock);
    }
    st.chrome.screen = nullptr;
    st.chrome.list_body = nullptr;
    st.chrome.footer = nullptr;
    st.chrome.sync_btn = nullptr;
    st.chrome.multi_bar = nullptr;
    st.chrome.page_lbl = nullptr;
    st.chrome.radio_status_lbl = nullptr;
    st.chrome.section_title = nullptr;
    st.chrome.status_lbl = nullptr;
    st.chrome.header_row = nullptr;
    st.chrome.list_frame = nullptr;
    st.chrome.binding_panel = nullptr;
    st.chrome.wifi_panel = nullptr;
    st.chrome.ap_panel = nullptr;
    st.chrome.ap_ssid_lbl = nullptr;
    st.chrome.ap_url_lbl = nullptr;
    st.chrome.ap_status_lbl = nullptr;
    st.chrome.ap_qr_wifi = nullptr;
    st.chrome.ap_qr_url = nullptr;
    st.chrome.usb_panel = nullptr;
    st.chrome.filter_row = nullptr;
    for (int i = 0; i < kTabCount; ++i) {
        st.chrome.tab_btns[i] = nullptr;
        st.chrome.tab_lbls[i] = nullptr;
    }
    for (int i = 0; i < kFilterTabCount; ++i) {
        st.chrome.filter_lbls[i] = nullptr;
    }
    st.dialogs.storage_error_mask = nullptr;
    st.dialogs.dialog_mask = nullptr;
}

static void Cloud_RebootAfterStorageError() {
    TaskExecutor::Schedule([] {
        ApTransferStop(false);
        SystemRequestReboot();
    });
}

lv_obj_t* CloudScreen::Create() {
    auto& st = s_cloud;
    const bool resume_download = HasBackgroundDownload();
    if (resume_download) {
        // 背景下載進行中再進入：保留清單/佇列/request，停背景輪詢
        // 改由頁面輪詢接手，進度以 request 當下值顯示。
        StopBackgroundTimer();
        st.data.multi = false;
        std::fill(st.data.selected.begin(), st.data.selected.end(), 0);
        st.painted_percent = st.request->progress.percent.load(std::memory_order_acquire);
        st.painted_stage = st.request->stage.load(std::memory_order_acquire);
        st.download_painted_us = esp_timer_get_time();
        ESP_LOGI(TAG, "operation=download stage=reattach index=%d percent=%d", st.downloads.Current(),
                 st.painted_percent);
    } else {
        InvalidateSession();
        st.data.items.clear();
        st.data.filtered.clear();
        st.data.error.clear();
        st.data.page = 0;
        st.data.fetch_done = false;
    }
    st.data.mode = kCloudModeApp;
    st.chrome.list_body = nullptr;
    st.chrome.footer = nullptr;
    st.chrome.sync_btn = nullptr;
    st.chrome.multi_bar = nullptr;
    st.chrome.page_lbl = nullptr;
    st.chrome.radio_status_lbl = nullptr;
    st.chrome.section_title = nullptr;
    st.chrome.status_lbl = nullptr;
    st.chrome.header_row = nullptr;
    st.chrome.list_frame = nullptr;
    st.chrome.binding_panel = nullptr;
    st.chrome.wifi_panel = nullptr;
    st.chrome.ap_panel = nullptr;
    st.chrome.ap_ssid_lbl = nullptr;
    st.chrome.ap_url_lbl = nullptr;
    st.chrome.ap_status_lbl = nullptr;
    st.chrome.ap_qr_wifi = nullptr;
    st.chrome.ap_qr_url = nullptr;
    st.chrome.usb_panel = nullptr;
    st.chrome.filter_row = nullptr;
    for (int i = 0; i < kTabCount; ++i) {
        st.chrome.tab_btns[i] = nullptr;
        st.chrome.tab_lbls[i] = nullptr;
    }
    for (int i = 0; i < kFilterTabCount; ++i) {
        st.chrome.filter_lbls[i] = nullptr;
    }
    st.dialogs.storage_error_mask = nullptr;
    st.dialogs.dialog_mask = nullptr;

    ScreenSetIsHome(false);

    lv_obj_t* scr = lv_obj_create(nullptr);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(scr, UiFont(), 0);
    lv_obj_set_style_text_color(scr, UiColorForeground(), 0);
    st.chrome.screen = scr;
    lv_obj_add_event_cb(scr, Cloud_OnScreenDeleted, LV_EVENT_DELETE, nullptr);

    EpdStatusBar status = ScreenCreateStatusBar(scr);
    // 顶栏保持时钟（勿改成「传输」）
    if (auto* disp = Board::GetInstance().GetDisplay()) {
        disp->SetIdleStatusMode(IdleStatusMode::kClock);
    }

    s_last_user_sync_us = 0;
    BuildCloudMainChrome(scr, status.height);
    EnterCloudMode(kCloudModeApp);

    VkKey_AttachScreen(scr, kScreenId,
                       VkKeyScreenDesc{CloudScreen::Create, Cloud_OnVkKey, nullptr, nullptr, nullptr, nullptr,
                                       Cloud_OnVkKeyLongPress, nullptr, Cloud_OnPageKey});
    s_page.Bind(scr, {PollCloudPage, [](UiPagePowerEvent event) {
        if (event == UiPagePowerEvent::StopTransfers) {
            CloudScreen::StopTransfer();
        } else if (event == UiPagePowerEvent::FinishResume) {
            CloudScreen::ReloadApAfterStandby();
            if (s_cloud.data.mode == kCloudModeApp && !s_cloud.data.fetch_done) {
                ScheduleCloudFetch();
            }
        }
    }, InvalidateSession, 100});
    return scr;
}

void CloudScreen::StopTransfer() {
    RequestStopTransfer();
}

void CloudScreen::ParkApForStandby() {
    ::ParkApForStandby();
}

void CloudScreen::ReloadApAfterStandby() {
    ::ReloadApAfterStandby();
}
