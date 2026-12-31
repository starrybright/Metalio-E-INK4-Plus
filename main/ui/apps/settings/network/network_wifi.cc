#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <esp_log.h>
#include <wifi_station.h>
#include "ui/apps/settings/network/network_wifi.h"
#include "ui/apps/settings/network/network_keyboard.h"
#include "assets/lang_config.h"
#include "assets/lang_network.h"
#include "assets/lang_screen.h"
#include "business/network/wifi_setup.h"
#include "ui/apps/book/book_text_util.h"
#include "ui/apps/settings/network/network_list.h"
#include "ui/apps/settings/network/network_screen.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/apps/settings/network/network_screen_priv.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/ui_qrcode.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"

static UiPageLifecycle s_page;
static WifiSetupSessionPtr s_session;
static WifiSetupRequest s_request;
static WifiSetupStage s_shown_stage = WifiSetupStage::Queued;
static bool s_suspended = false;

static void ShowConnectionFailure(const char* title, const char* detail) {
    if (Network_ScreenAlive()) {
        Network_State().retry_ssid = Network_State().pending_ssid;
        char buf[192];
        snprintf(buf, sizeof(buf), "%s\n%s", title, detail);
        Network_OpenStatusOverlay(buf);
        Network_State().fail_close_timer = lv_timer_create(
            [](lv_timer_t* timer) {
                Network_State().fail_close_timer = nullptr;
                if (Network_ScreenAlive()) {
                    Network_CloseStatusOverlay();
                }
                lv_timer_delete(timer);
            },
            2500, nullptr);
        lv_timer_set_repeat_count(Network_State().fail_close_timer, 1);
    }
}

static void ShowConnectionSuccess(const std::string& ssid) {
    if (!Network_ScreenAlive()) {
        return;
    }
    Network_State().retry_ssid.clear();
    Network_ClosePasswordPage();
    if (!Network_State().transfer_mode) {
        Network_CloseStatusOverlay();
        s_session.reset();
        if (Network_State().settings_mode) {
            Network_SettingsBack();
            SettingsScreen::OnWifiConnected();
        } else {
            ScreenNavigateBack();
        }
        char text[96];
        std::snprintf(text, sizeof(text), LangString_NETWORK_CONNECTED_FMT, ssid.c_str());
        ScreenShowToast(text);
        return;
    }
    Network_RebuildListPage();
    Network_OpenStatusOverlay(LangString_NETWORK_TRANSFER_READY);
    auto* card = lv_obj_get_parent(Network_State().ui.status_msg);
    lv_obj_set_style_pad_row(card, UiSy(8), 0);
    if (const auto* font = UiFont(UiFontRole::Emphasis)) {
        lv_obj_set_style_text_font(Network_State().ui.status_msg, font, 0);
    }
    auto add_text = [card](const char* text) {
        auto* label = lv_label_create(card);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(label, Network_UiFont(), 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(label, text);
        return label;
    };
    auto* network = add_text("");
    lv_obj_set_height(network, Network_UiLineH());
    add_text(LangString_NETWORK_TRANSFER_OPEN_HINT);
    auto* qr = UiCreateAutoQrCode(card);
    add_text(Network_State().transfer_info.url);
    add_text(LangString_NETWORK_TRANSFER_STOP_HINT);
    Network_MakeBtn(card, LangString_NETWORK_BACK_TO_LIST, kPwdBtnW, kPwdBtnH,
                    [](lv_event_t*) { Network_CloseStatusOverlay(); });
    char network_name[80];
    snprintf(network_name, sizeof(network_name), LangString_NETWORK_CURRENT_SSID_FMT, ssid.c_str());
    Book_SetFilenameMiddle(network, network_name);
    lv_obj_update_layout(card);
    int fixed = 0;
    const auto* frame = lv_obj_get_parent(qr);
    const int count = lv_obj_get_child_count(card);
    for (int i = 0; i < count; ++i) {
        auto* child = lv_obj_get_child(card, i);
        if (child != frame) {
            fixed += lv_obj_get_height(child);
        }
    }
    fixed += std::max(0, count - 1) * lv_obj_get_style_pad_row(card, LV_PART_MAIN);
    const int side = std::max<int>(
        112, std::min<int>({240, lv_obj_get_content_width(card) - 2 * kUiQrFrameInset,
                            LV_VER_RES - UiSy(32) - 2 * kOverlayCardPad - fixed - 2 * kUiQrFrameInset}));
    UiResizeQrCode(qr, side);
    UiPaintQrCode(qr, Network_State().transfer_info.url);
}

static void Network_SetStatus(const char* text) {
    auto& state = Network_State();
    if (!state.transfer_mode && state.ui.status_lbl) {
        lv_label_set_text(state.ui.status_lbl, text);
    }
}

static void FinishScan(const char* error) {
    auto& state = Network_State();
    state.scan_in_progress = false;
    Network_StyleScanBtn();
    if (state.settings_mode && error) {
        ScreenShowToast(error);
    }
    if (state.ui.status_lbl) {
        char text[64];
        if (!error) {
            std::snprintf(text, sizeof(text), LangString_NETWORK_SCAN_DONE_FMT, int(state.scan_results.size()));
        }
        lv_label_set_text(state.ui.status_lbl, error ? error : text);
        // 传输页沿用扫描中的居中标签，提示结束后再展开列表。
        if (state.transfer_mode) {
            state.transfer_scan_timer = lv_timer_create([](lv_timer_t* timer) {
                Network_State().transfer_scan_timer = nullptr;
                lv_timer_delete(timer);
                Network_RebuildListPage();
            }, 1200, nullptr);
            if (state.transfer_scan_timer) {
                return;
            }
            ESP_LOGW("Network", "operation=scan stage=result_timer result=unavailable");
        }
    }
    Network_RebuildListPage();
}

static bool EnsureSession() {
    if (WifiSetupIsOpen(s_session)) {
        return true;
    }
    s_session.reset();
    if (!WifiSetupIsClosed()) {
        return false;
    }
    s_session = WifiSetupOpen(Network_State().transfer_mode);
    if (!s_session && Network_State().scan_in_progress) {
        ESP_LOGW("Network", "operation=scan stage=open result=unavailable");
        FinishScan(LangString_NETWORK_SCAN_TASK_FAIL);
    }
    return s_session != nullptr;
}

static void ApplySetupResult(WifiSetupResult& result) {
    auto& state = Network_State();
    if (result.operation == WifiSetupOperation::Scan) {
        if (result.ok) {
            state.scan_results = std::move(result.access_points);
            state.nearby_page = 0;
            FinishScan(nullptr);
        } else {
            FinishScan(result.error[0] ? result.error : result.timeout ? LangString_NETWORK_SCAN_TIMEOUT
                                                                        : LangString_NETWORK_SCAN_FAIL);
        }
        return;
    }
    state.connect_in_progress = false;
    if (result.operation == WifiSetupOperation::Connect) {
        if (result.ok) {
            state.transfer_info = result.transfer;
            ShowConnectionSuccess(result.ssid);
        } else {
            Network_RebuildListPage();
            const char* reason = Network_DisconnectReasonText(result.disconnect_reason);
            char detail[96];
            if (result.error[0]) {
                std::snprintf(detail, sizeof(detail), "%s", result.error);
            } else if (reason) {
                std::snprintf(detail, sizeof(detail), "%s", reason);
            } else if (result.disconnect_reason) {
                std::snprintf(detail, sizeof(detail), LangString_NETWORK_ERR_REASON_FMT, result.disconnect_reason);
            } else {
                std::snprintf(detail, sizeof(detail), "%s", result.timeout ? LangString_NETWORK_CONNECT_TIMEOUT_HINT
                                                                         : LangString_NETWORK_CONNECT_FAIL_REFRESH);
            }
            ShowConnectionFailure(result.timeout ? LangString_COMMON_CONNECT_TIMEOUT : LangString_NETWORK_CONNECT_FAIL, detail);
        }
        return;
    }
    if (!result.ok) {
        ESP_LOGE("Network", "operation=change_saved type=%d stage=save result=failed", int(result.operation));
        ScreenShowToast(result.error[0] ? result.error : LangString_COMMON_SAVE_FAILED);
        return;
    }
    state.saved_page = 0;
    // 提交后用户可能已打开其他网络，只有被删除的网络详情需要返回。
    if (result.operation == WifiSetupOperation::Remove && state.pending_ssid == result.ssid && Network_SettingsBack()) {
        return;
    }
    Network_RebuildListPage();
    Network_SetStatus(result.operation == WifiSetupOperation::SetDefault ? LangString_NETWORK_SET_DEFAULT_OK
                      : result.operation == WifiSetupOperation::Remove  ? LangString_NETWORK_DELETED_OK
                                                                       : LangString_NETWORK_CLEARED_OK);
}

static void PollSetup() {
    if (s_suspended) {
        return;
    }
    if (s_request && s_request->completed.load(std::memory_order_acquire)) {
        auto result = std::move(s_request);
        ApplySetupResult(*result);
        return;
    }
    if (Network_State().settings_list_dirty && !TouchUiFingerIsDown()) {
        Network_RebuildListPage();
    }
    if (s_request) {
        const auto stage = s_request->stage.load(std::memory_order_acquire);
        if (stage != s_shown_stage) {
            Network_SetStatus(stage == WifiSetupStage::Initializing ? LangString_NETWORK_WIFI_INIT
                              : stage == WifiSetupStage::Scanning ? LangString_NETWORK_SCANNING : "");
        }
        s_shown_stage = stage;
        return;
    }
    // 有扫描请求但尚未提交时，等待上一个会话关闭。
    if (Network_State().scan_in_progress && EnsureSession()) {
        s_request = WifiSetupSubmit(s_session, WifiSetupOperation::Scan);
        if (!s_request) {
            ESP_LOGW("Network", "operation=scan stage=submit result=unavailable");
            FinishScan(LangString_NETWORK_SCAN_TASK_FAIL);
        }
    }
}

static void CloseSetup(bool resume_station) {
    auto& state = Network_State();
    if (state.transfer_scan_timer) {
        lv_timer_delete(state.transfer_scan_timer);
        state.transfer_scan_timer = nullptr;
    }
    WifiSetupClose(s_session, resume_station);
    s_session.reset();
    s_request.reset();
    state.connect_in_progress = false;
}

void Network_BindWifiSetup(lv_obj_t* root) {
    Network_StopForScreen();
    s_suspended = false;
    s_shown_stage = WifiSetupStage::Queued;
    s_page.Bind(root, {PollSetup, [](UiPagePowerEvent event) {
        auto& state = Network_State();
        if (event == UiPagePowerEvent::StopTransfers) {
            s_suspended = true;
            // 设置页仅续做中断的扫描，独立配网页和传输页沿用原唤醒策略。
            if (!state.settings_mode && (state.transfer_mode || s_session)) {
                state.scan_in_progress = true;
            }
            CloseSetup(false);
            Network_CloseStatusOverlay();
        } else if (event == UiPagePowerEvent::FinishResume) {
            s_suspended = false;
            Network_StyleScanBtn();
        }
    }, [] { Network_OnScreenUnload(nullptr); }, 100}, true);
    Network_ScheduleScan();
}

void Network_StopForScreen() {
    s_page.Unbind();
    Network_State().scan_in_progress = false;
    Network_State().settings_list_dirty = false;
    CloseSetup(true);
}

void Network_ScheduleScan(lv_event_t*) {
    auto& state = Network_State();
    if (s_request || state.scan_in_progress || state.transfer_scan_timer) {
        return;
    }
    if (!WifiStation::GetInstance().IsUserEnabled()) {
        Network_SetStatus(LangString_WIFI_DISABLED_RETRY);
        ScreenShowToast(LangString_WIFI_DISABLED_RETRY);
        Network_RebuildListPage();
        return;
    }
    state.scan_in_progress = true;
    Network_StyleScanBtn();
    Network_SetStatus(LangString_NETWORK_SCANNING);
    Network_RebuildListPage();
    PollSetup();
}

void Network_ScheduleConnect(const std::string& ssid, const std::string& password) {
    if (!WifiStation::GetInstance().IsUserEnabled()) {
        Network_SetStatus(LangString_WIFI_DISABLED_RETRY);
        ScreenShowToast(LangString_WIFI_DISABLED_RETRY);
        return;
    }
    if (s_request || Network_State().scan_in_progress) {
        return;
    }
    if (ssid.empty() || ssid.size() > kMaxSsidLen) {
        Network_SetStatus(LangString_NETWORK_SSID_INVALID);
        return;
    }
    if (password.size() > kMaxPasswordLen) {
        Network_SetStatus(LangString_NETWORK_PWD_TOO_LONG);
        return;
    }
    if (!EnsureSession()) {
        Network_SetStatus(LangString_NETWORK_CONNECT_TASK_FAIL);
        return;
    }
    s_request = WifiSetupSubmit(s_session, WifiSetupOperation::Connect, ssid, password);
    if (!s_request) {
        Network_SetStatus(LangString_NETWORK_CONNECT_TASK_FAIL);
        return;
    }
    Network_State().pending_ssid = ssid;
    Network_State().connect_in_progress = true;
    char text[96];
    std::snprintf(text, sizeof(text), LangString_NETWORK_CONNECTING_FMT, ssid.c_str());
    Network_OpenStatusOverlay(text);
}

void Network_ScheduleSavedChange(WifiSetupOperation operation, const std::string& ssid) {
    if (s_request || Network_State().scan_in_progress || !EnsureSession()) {
        ScreenShowToast(LangString_NETWORK_BUSY_RETRY);
        return;
    }
    s_request = WifiSetupSubmit(s_session, operation, ssid);
    if (!s_request) {
        ESP_LOGW("Network", "operation=change_saved type=%d stage=submit result=rejected", int(operation));
        ScreenShowToast(LangString_COMMON_SAVE_FAILED);
    }
}
