#include "ui/common/widgets/pin_pad.h"
#include "assets/lang_config.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_options.h"

namespace {

struct PinPadState {
    PinPadConfig config;
    std::string entered;
    bool completed = false;  // 已滿 4 位並排程完成回呼，忽略後續按鍵
    lv_obj_t* dots[4] = {};
    lv_obj_t* error_label = nullptr;
};

struct PinCompleteArgs {
    std::function<void(const std::string&)> on_complete;
    std::string pin;
};

void CompleteAsync(void* data) {
    auto* args = static_cast<PinCompleteArgs*>(data);
    if (args->on_complete) {
        args->on_complete(args->pin);
    }
    delete args;
}

void StripContainer(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

void RefreshDots(PinPadState* state) {
    for (int i = 0; i < 4; ++i) {
        lv_obj_t* dot = state->dots[i];
        if (dot == nullptr) {
            continue;
        }
        const bool filled = static_cast<int>(state->entered.size()) > i;
        lv_obj_set_style_bg_color(dot, filled ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
}

void OnKey(lv_event_t* event) {
    auto* state = static_cast<PinPadState*>(lv_event_get_user_data(event));
    if (state->completed) {
        return;
    }
    const int key = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(lv_event_get_current_target_obj(event))));
    if (key >= 0 && key <= 9) {
        if (state->entered.size() < 4) {
            state->entered += static_cast<char>('0' + key);
            RefreshDots(state);
            if (state->entered.size() == 4 && state->config.on_complete) {
                // 第 4 位按下當下完成；回呼延到下一輪事件迴圈執行，
                // 避免在按鍵事件中銷毀按鍵本身（完成流程常關閉對話方塊）。
                state->completed = true;
                auto* args = new PinCompleteArgs{state->config.on_complete, state->entered};
                if (lv_async_call(CompleteAsync, args) != LV_RESULT_OK) {
                    CompleteAsync(args);
                }
            }
        }
    } else if (key == 10) {  // 清除
        state->entered.clear();
        RefreshDots(state);
    } else if (key == 11) {  // 退格
        if (!state->entered.empty()) {
            state->entered.pop_back();
            RefreshDots(state);
        }
    }
}

lv_obj_t* MakeKey(lv_obj_t* parent, const char* label, int key, PinPadState* state) {
    auto* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_height(btn, kScreenOptionH);
    lv_obj_set_style_radius(btn, kScreenOptionRadius, 0);
    lv_obj_set_style_border_width(btn, kScreenBorderW, 0);
    lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(btn, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(btn, reinterpret_cast<void*>(static_cast<intptr_t>(key)));
    HapticAttachClick(btn);
    // 輸入鍵按下即反應（比照 screen_keyboard）：電子紙刷新期間 CLICKED 的
    // 按下/放開配對容易遺失而吞鍵；PRESSED 每按只觸發一次、無長按重複路徑。
    lv_obj_add_event_cb(btn, OnKey, LV_EVENT_PRESSED, state);
    auto* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_text_color(lbl, UiColorForeground(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    return btn;
}

}  // namespace

lv_obj_t* PinPadCreate(lv_obj_t* parent, PinPadConfig config) {
    auto* state = new PinPadState();
    state->config = std::move(config);

    auto* root = lv_obj_create(parent);
    StripContainer(root);
    lv_obj_set_width(root, lv_pct(100));
    lv_obj_set_height(root, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(root, UiSy(12), 0);
    lv_obj_set_user_data(root, state);
    lv_obj_add_event_cb(
        root, [](lv_event_t* e) { delete static_cast<PinPadState*>(lv_event_get_user_data(e)); }, LV_EVENT_DELETE,
        state);

    if (state->config.title != nullptr && state->config.title[0] != '\0') {
        auto* title = lv_label_create(root);
        lv_label_set_text(title, state->config.title);
        lv_obj_set_width(title, lv_pct(100));
        lv_label_set_long_mode(title, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(title, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
        lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    }
    if (state->config.hint != nullptr && state->config.hint[0] != '\0') {
        auto* hint = lv_label_create(root);
        lv_label_set_text(hint, state->config.hint);
        lv_obj_set_width(hint, lv_pct(100));
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(hint, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    }

    auto* dots_row = lv_obj_create(root);
    StripContainer(dots_row);
    lv_obj_set_size(dots_row, lv_pct(100), UiSy(28));
    lv_obj_set_flex_flow(dots_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dots_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dots_row, UiSx(18), 0);
    for (int i = 0; i < 4; ++i) {
        auto* dot = lv_obj_create(dots_row);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, UiSx(22), UiSy(22));
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(dot, kScreenBorderW, 0);
        lv_obj_set_style_border_color(dot, UiColorForeground(), 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        state->dots[i] = dot;
    }
    RefreshDots(state);

    state->error_label = lv_label_create(root);
    lv_label_set_text(state->error_label, "");
    lv_obj_set_width(state->error_label, lv_pct(100));
    lv_label_set_long_mode(state->error_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(state->error_label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(state->error_label, UiColorForeground(), 0);
    lv_obj_clear_flag(state->error_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(state->error_label, LV_OBJ_FLAG_HIDDEN);

    const char* keys[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", LangString_PERSON_PIN_CLEAR, "0",
                            LangString_PERSON_PIN_BACKSPACE};
    const int key_codes[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 11};
    for (int row = 0; row < 4; ++row) {
        auto* row_obj = lv_obj_create(root);
        StripContainer(row_obj);
        lv_obj_set_size(row_obj, lv_pct(100), kScreenOptionH);
        lv_obj_set_flex_flow(row_obj, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row_obj, kScreenOptionGap, 0);
        for (int col = 0; col < 3; ++col) {
            const int index = row * 3 + col;
            auto* btn = MakeKey(row_obj, keys[index], key_codes[index], state);
            lv_obj_set_width(btn, 0);
            lv_obj_set_flex_grow(btn, 1);
        }
    }

    auto* cancel = lv_obj_create(root);
    lv_obj_remove_style_all(cancel);
    lv_obj_set_size(cancel, lv_pct(100), kScreenOptionH);
    lv_obj_clear_flag(cancel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(cancel);
    lv_obj_add_event_cb(
        cancel,
        [](lv_event_t* e) {
            auto* s = static_cast<PinPadState*>(lv_event_get_user_data(e));
            if (s->config.on_cancel) {
                s->config.on_cancel();
            }
        },
        LV_EVENT_CLICKED, state);
    auto* cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, LangString_COMMON_CANCEL);
    lv_obj_set_style_text_font(cancel_label, UiFont(), 0);
    lv_obj_center(cancel_label);
    lv_obj_clear_flag(cancel_label, LV_OBJ_FLAG_CLICKABLE);
    ScreenStyleSelectable(cancel, cancel_label, false);
    return root;
}

void PinPadSetError(lv_obj_t* pad, const char* text) {
    if (pad == nullptr || !lv_obj_is_valid(pad)) {
        return;
    }
    auto* state = static_cast<PinPadState*>(lv_obj_get_user_data(pad));
    if (state == nullptr) {
        return;
    }
    state->entered.clear();
    state->completed = false;
    RefreshDots(state);
    if (state->error_label != nullptr) {
        lv_label_set_text(state->error_label, text != nullptr ? text : "");
        if (text != nullptr && text[0] != '\0') {
            lv_obj_clear_flag(state->error_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(state->error_label, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void PinPadReset(lv_obj_t* pad) {
    PinPadSetError(pad, "");
}
