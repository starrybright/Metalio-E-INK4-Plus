#include <string>
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "business/conversation/activation_polling.h"
#include "business/conversation/conversation_controller.h"
#include "business/yunxin_binding/yunxin_binding.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_network_tab.h"
#include "ui/apps/settings/settings_device_binding.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/widgets/ui_qrcode.h"

enum class BindingState {
    Initial,
    Offline,
    Checking,
    Unlinked,
    Linked,
    Retry,
};

struct DeviceBindingUi {
    lv_obj_t* root = nullptr; // 当前可见的摘要或绑定面板
    lv_obj_t* summary = nullptr; // 仅列表行显示
    lv_obj_t* credential = nullptr; // 数字绑定码标签或动态二维码
    lv_event_cb_t connect = nullptr;
    bool retry_qr = false; // 本地编码失败，允许原内容重试
    uint32_t failed_at = 0;
    BindingState state = BindingState::Initial;
    YunxinBinding::Snapshot snapshot;
    std::string code; // 当前页面已显示的数字绑定码
};

static DeviceBindingUi s_binding;
static UiPageLifecycle s_view;

static BindingState ReadState() {
    if (!Board::GetInstance().IsNetworkReady()) {
        return BindingState::Offline;
    }
    if (YunxinBinding::Enabled()) {
        if (!YunxinBinding::NeedsBinding()) {
            return BindingState::Linked;
        }
        if (s_binding.snapshot.request_failed) {
            return BindingState::Retry;
        }
        return s_binding.snapshot.qr_content.empty() ? BindingState::Checking : BindingState::Unlinked;
    }
    if (!s_binding.code.empty() || ConversationController::GetInstance().NeedsBinding()) {
        return BindingState::Unlinked;
    }
    return ConversationController::GetInstance().IsConfigured() ? BindingState::Linked : BindingState::Checking;
}

static const char* StatusText(BindingState state) {
    switch (state) {
        case BindingState::Offline:
            return LangString_COMMON_NO_NETWORK;
        case BindingState::Linked:
            return LangString_DEVICE_BOUND;
        case BindingState::Unlinked:
            return LangString_DEVICE_UNBOUND;
        default:
            return LangString_COMMON_CHECKING;
    }
}

static lv_obj_t* AddQrCaption(lv_obj_t* step, const char* text) {
    auto* label = SettingsCreateText(step, text, UiFont(UiFontRole::Caption));
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    return label;
}

static void PaintBindingQr(lv_obj_t* qr, const char* content) {
    if (!UiPaintQrCode(qr, content)) {
        auto* frame = lv_obj_get_parent(qr);
        lv_obj_add_flag(frame, LV_OBJ_FLAG_HIDDEN);
        AddQrCaption(lv_obj_get_parent(frame), LangString_COMMON_QR_DISPLAY_FAILED);
        s_binding.retry_qr = true;
        s_binding.failed_at = lv_tick_get();
    }
}

static void BuildDetails(BindingState state) {
    auto* body = s_binding.root;
    s_binding.credential = nullptr;
    s_binding.retry_qr = false;
    lv_obj_clean(body);
    const bool scan = YunxinBinding::Enabled();
    const bool offline = state == BindingState::Offline;
    const char* title = offline ? LangString_DEVICE_BIND_TITLE : LangString_DEVICE_BIND_STATUS;
    auto* group = SettingsCreateListGroup(body);
    SettingsCreateListRow(group, title, StatusText(state), offline ? s_binding.connect : nullptr, 0, offline);
    if (state == BindingState::Unlinked && !scan && !s_binding.code.empty()) {
        auto* row = SettingsCreateListRow(group, LangString_DEVICE_CODE, s_binding.code.c_str(), nullptr, 0, false);
        s_binding.credential = lv_obj_get_child(row, 1);
        SettingsCreateText(body, LangString_DEVICE_CODE_HINT, UiFont(UiFontRole::Caption));
    }

    // 按双码说明的实际换行高度定尺寸，只有拿到有效绑定码时才分配第二块画布。
    auto* first = UiCreateQrStep(body, false);
    auto* download = UiCreateAutoQrCode(first);
    auto* caption = AddQrCaption(first, scan ? LangString_DEVICE_DOWNLOAD_APP_STEP : LangString_DEVICE_DOWNLOAD_CLOUDZAO);
    auto* second = scan ? UiCreateQrStep(body, true) : nullptr;
    auto* link = scan && state == BindingState::Unlinked ? UiCreateAutoQrCode(second) : nullptr;
    if (second) {
        AddQrCaption(second, LangString_DEVICE_SCAN_LINK);
    }
    UiFitQrSteps(lv_obj_get_parent(body), download, link, scan);
    if (second && !link) {
        lv_obj_add_flag(second, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(caption, LangString_DEVICE_DOWNLOAD_APP);
    }
    PaintBindingQr(download, kApiAppDownloadUrl);
    if (state == BindingState::Retry) {
        lv_obj_add_flag(group, LV_OBJ_FLAG_HIDDEN);
        AddQrCaption(body, LangString_YUNXIN_BINDING_RETRY);
    }
    if (link) {
        s_binding.credential = link;
        PaintBindingQr(link, s_binding.snapshot.qr_content.c_str());
    }
}

static void RefreshBinding() {
    const bool scan = YunxinBinding::Enabled();
    const bool had_code = !s_binding.code.empty();
    const bool changed = scan ? YunxinBinding::ReadChanges(s_binding.snapshot)
                              : ActivationPolling::GetInstance().ReadCodeChanges(s_binding.code);
    const auto state = ReadState();
    const bool retry = s_binding.retry_qr && lv_tick_elaps(s_binding.failed_at) >= 5000;
    const bool has_code = !s_binding.code.empty();
    if (state != s_binding.state || retry || had_code != has_code) {
        s_binding.state = state;
        if (s_binding.summary) {
            lv_label_set_text(s_binding.summary, StatusText(state));
        } else {
            BuildDetails(state);
        }
    } else if (changed && s_binding.credential && !s_binding.retry_qr) {
        if (scan) {
            PaintBindingQr(s_binding.credential, s_binding.snapshot.qr_content.c_str());
        } else {
            lv_label_set_text(s_binding.credential, s_binding.code.c_str());
        }
    }
}

static void AttachView(lv_obj_t* root) {
    s_binding = {};
    s_binding.root = root;
    s_view.Bind(root, {RefreshBinding, nullptr, [] { s_binding = {}; }, 400}, true);
}

lv_obj_t* DeviceBindingCreateRow(lv_obj_t* parent, const char* title, lv_event_cb_t click, intptr_t data) {
    auto* row = SettingsCreateListRow(parent, title, LangString_COMMON_CHECKING, click, data, click != nullptr);
    AttachView(row);
    s_binding.summary = lv_obj_get_child(row, 1);
    RefreshBinding();
    return row;
}

void DeviceBindingBuild(lv_obj_t* parent, lv_event_cb_t connect) {
    auto* body = SettingsCreateSection(parent, nullptr);
    AttachView(body);
    SettingsNetworkTab_KeepConnected(body);
    s_binding.connect = connect;
    lv_obj_set_style_pad_row(body, UiSy(8), 0);
    ActivationPolling::GetInstance().RequestCheck();
    RefreshBinding();
}
