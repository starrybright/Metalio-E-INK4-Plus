#include <cstdio>
#include <cstring>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_screen.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/apps/standby/standby_classic_todos.h"
#include "assets/lang_config.h"
#include "business/checklist/checklist_cache.h"
#include "ui/apps/standby/standby_classic_priv.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/apps/standby/standby_screen.h"
#include "ui/application_ui.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

void StandbyClassic_OnTodoItemClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "todo item -> task screen");
    if (!ScreenLvAsyncUrgent(StandbyClassic_OpenChecklistScreenAsync)) {
        ESP_LOGW(TAG, "operation=open_task stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}

void StandbyClassic_OpenChecklistScreenAsync(void* /*arg*/) {
    UiOpenApp(UiAppId::Checklist);
}

void StandbyClassic_SetTodoHint(const char* text) {
    if (!StandbyClassic_alive || StandbyClassic_State().todo_host == nullptr) {
        return;
    }
    if (StandbyClassic_State().info_mode) {
        // 資訊疊加：無快取時整卡隱藏，不顯示提示文字。
        if (StandbyClassic_State().info_bottom_card != nullptr) {
            lv_obj_add_flag(StandbyClassic_State().info_bottom_card, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    lv_obj_clean(StandbyClassic_State().todo_host);
    lv_obj_t* hint = lv_label_create(StandbyClassic_State().todo_host);
    lv_label_set_text(hint, text != nullptr ? text : "");
    lv_obj_set_style_text_font(hint, StandbyClassic_TodoFont(), 0);
    lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
    lv_obj_set_width(hint, LV_HOR_RES - 2 * kSidePad - 2 * kTodoRowPad - 2 * kBorderW);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
}

// 資訊疊加下卡列：行程顯示時間＋標題，任務顯示勾選框＋標題（＋計畫備註）；無待辦隱藏整卡。
static void StandbyInfoOverlay_RebuildTodos() {
    auto& st = StandbyClassic_State();
    lv_obj_clean(st.todo_host);
    if (StandbyClassic_todos.empty()) {
        if (st.info_bottom_card != nullptr) {
            lv_obj_add_flag(st.info_bottom_card, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (st.info_bottom_card != nullptr) {
        lv_obj_remove_flag(st.info_bottom_card, LV_OBJ_FLAG_HIDDEN);
    }
    const lv_font_t* font = StandbyClassic_TodoFont();
    const lv_coord_t text_w =
        LV_HOR_RES - 2 * kInfoCardMarginX - 2 * kInfoCardPadX - kInfoTodoTimeW - UiSx(14);
    const int n = static_cast<int>(StandbyClassic_todos.size()) < kMaxTodos
                      ? static_cast<int>(StandbyClassic_todos.size())
                      : kMaxTodos;
    for (int i = 0; i < n; ++i) {
        const TodoItem& item = StandbyClassic_todos[static_cast<size_t>(i)];
        lv_obj_t* row = lv_obj_create(st.todo_host);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, UiSx(14), 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);

        if (item.is_event) {
            char time_buf[8] = {};
            if (item.plan_time[0] != '\0') {
                std::snprintf(time_buf, sizeof(time_buf), "%.5s", item.plan_time);
            }
            lv_obj_t* time_lbl = lv_label_create(row);
            lv_label_set_text(time_lbl, time_buf[0] != '\0' ? time_buf : item.meta);
            lv_label_set_long_mode(time_lbl, LV_LABEL_LONG_DOT);
            lv_obj_set_width(time_lbl, kInfoTodoTimeW);
            lv_obj_set_style_text_font(time_lbl, font, 0);
            lv_obj_set_style_text_color(time_lbl, UiColorForeground(), 0);
            lv_obj_clear_flag(time_lbl, LV_OBJ_FLAG_CLICKABLE);
        } else {
            lv_obj_t* lead = lv_obj_create(row);
            lv_obj_remove_style_all(lead);
            lv_obj_set_size(lead, kInfoTodoTimeW, LV_SIZE_CONTENT);
            lv_obj_set_style_bg_opa(lead, LV_OPA_TRANSP, 0);
            lv_obj_set_flex_flow(lead, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(lead, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
            lv_obj_clear_flag(lead, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_clear_flag(lead, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t* box = lv_obj_create(lead);
            lv_obj_remove_style_all(box);
            lv_obj_set_size(box, kInfoCheckbox, kInfoCheckbox);
            lv_obj_set_style_bg_color(box, UiColorBackground(), 0);
            lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
            lv_obj_set_style_border_color(box, UiColorForeground(), 0);
            lv_obj_set_style_border_width(box, kBorderW, 0);
            lv_obj_set_style_radius(box, UiSx(6), 0);
            lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t* text_col = lv_obj_create(row);
        lv_obj_remove_style_all(text_col);
        lv_obj_set_flex_grow(text_col, 1);
        lv_obj_set_height(text_col, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(text_col, kTodoLineGap, 0);
        lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(text_col, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* name = lv_label_create(text_col);
        lv_label_set_text(name, item.title);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(name, text_w);
        lv_obj_set_style_text_font(name, font, 0);
        lv_obj_set_style_text_color(name, UiColorForeground(), 0);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);

        if (!item.is_event) {
            char meta[72];
            StandbyClassic_FormatTodoPlanMeta(meta, sizeof(meta), item);
            if (meta[0] != '\0') {
                lv_obj_t* hint = lv_label_create(text_col);
                lv_label_set_text(hint, meta);
                lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
                lv_obj_set_width(hint, text_w);
                lv_obj_set_style_text_font(hint, font, 0);
                lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
                lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
            }
        }
    }
}

void StandbyClassic_RebuildTodoList() {
    if (!StandbyClassic_alive || StandbyClassic_State().todo_host == nullptr) {
        return;
    }
    if (StandbyClassic_State().info_mode) {
        StandbyInfoOverlay_RebuildTodos();
        return;
    }
    lv_obj_clean(StandbyClassic_State().todo_host);

    const lv_font_t* font = StandbyClassic_TodoFont();
    const lv_coord_t text_w = LV_HOR_RES - 2 * kSidePad - 2 * kTodoRowPad - 2 * kBorderW;

    if (StandbyClassic_todos.empty()) {
        lv_obj_t* empty = lv_label_create(StandbyClassic_State().todo_host);
        lv_label_set_text(empty, LangString_STANDBY_EMPTY_TODO);
        lv_obj_set_style_text_font(empty, font, 0);
        lv_obj_set_style_text_color(empty, UiColorForeground(), 0);
        lv_obj_set_width(empty, text_w);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_clear_flag(empty, LV_OBJ_FLAG_CLICKABLE);
        return;
    }

    const int n = static_cast<int>(StandbyClassic_todos.size()) < kMaxTodos
                      ? static_cast<int>(StandbyClassic_todos.size())
                      : kMaxTodos;
    for (int i = 0; i < n; ++i) {
        const TodoItem& item = StandbyClassic_todos[static_cast<size_t>(i)];
        lv_obj_t* row = lv_obj_create(StandbyClassic_State().todo_host);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(row, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(row, UiColorForeground(), 0);
        lv_obj_set_style_border_width(row, kBorderW, 0);
        lv_obj_set_style_radius(row, 8, 0);
        lv_obj_set_style_pad_all(row, kTodoRowPad, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        if (!StandbyClassic_as_overlay) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            HapticAttachClick(row);
            lv_obj_add_event_cb(row, StandbyClassic_OnTodoItemClicked, LV_EVENT_CLICKED, nullptr);
        } else {
            lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        }

        lv_obj_t* text_col = lv_obj_create(row);
        lv_obj_remove_style_all(text_col);
        lv_obj_set_flex_grow(text_col, 1);
        lv_obj_set_height(text_col, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(text_col, LV_OPA_TRANSP, 0);
        lv_obj_set_flex_flow(text_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(text_col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(text_col, kTodoLineGap, 0);
        lv_obj_clear_flag(text_col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(text_col, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* name = lv_label_create(text_col);
        lv_label_set_text(name, item.title);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(name, text_w);
        lv_obj_set_style_text_font(name, font, 0);
        lv_obj_set_style_text_color(name, UiColorForeground(), 0);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);

        char meta[72];
        StandbyClassic_FormatTodoPlanMeta(meta, sizeof(meta), item);
        if (meta[0] != '\0') {
            lv_obj_t* hint = lv_label_create(text_col);
            lv_label_set_text(hint, meta);
            lv_label_set_long_mode(hint, LV_LABEL_LONG_DOT);
            lv_obj_set_width(hint, text_w);
            lv_obj_set_style_text_font(hint, font, 0);
            lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
            lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

void StandbyClassic_OnHomeBtnClicked(lv_event_t* /*e*/) {
    ESP_LOGI(TAG, "home btn -> home");
    if (!ScreenLvAsyncUrgent(
            [](void*) {
                if (StandbyClassic_alive && StandbyClassic_as_overlay) {
                    StandbyPresentation::Dismiss();
                    return;
                }
                ESP_LOGI(TAG, "return home");
                ScreenGoHome();
            },
            nullptr)) {
        ESP_LOGW(TAG, "operation=home stage=enqueue result=full");
        ScreenShowToast(LangString_COMMON_MEMORY_RETRY);
    }
}

void StandbyClassic_FormatTodoPlanMeta(char* out, size_t out_sz, const TodoItem& item) {
    if (out == nullptr || out_sz == 0) {
        return;
    }
    if (item.is_event && item.meta[0] != '\0') {
        std::snprintf(out, out_sz, "%s", item.meta);
        return;
    }
    char time_buf[8] = {};
    if (item.plan_time[0] != '\0') {
        std::snprintf(time_buf, sizeof(time_buf), "%.5s", item.plan_time);
    }
    if (item.plan_date[0] != '\0' && time_buf[0] != '\0') {
        std::snprintf(out, out_sz, "%s %s", item.plan_date, time_buf);
    } else if (item.plan_date[0] != '\0') {
        std::snprintf(out, out_sz, "%s", item.plan_date);
    } else if (time_buf[0] != '\0') {
        std::snprintf(out, out_sz, "%s", time_buf);
    } else {
        out[0] = '\0';
    }
}

void StandbyClassic_ApplyTodosFromCache() {
    StandbyClassic_todos.clear();
    if (!checklist_cache_ready()) {
        StandbyClassic_SetTodoHint(LangString_STANDBY_NO_TODO_CACHE);
        return;
    }
    checklist_cache_item_t buf[kMaxTodos];
    const size_t n = checklist_cache_copy_pending(buf, kMaxTodos);
    for (size_t i = 0; i < n; ++i) {
        TodoItem item;
        strlcpy(item.title, buf[i].title, sizeof(item.title));
        strlcpy(item.status, buf[i].status, sizeof(item.status));
        strlcpy(item.plan_date, buf[i].plan_date, sizeof(item.plan_date));
        strlcpy(item.plan_time, buf[i].plan_time, sizeof(item.plan_time));
        strlcpy(item.meta, buf[i].meta, sizeof(item.meta));
        item.is_event = checklist_item_is_event(&buf[i]);
        StandbyClassic_todos.push_back(item);
    }
    StandbyClassic_RebuildTodoList();
}
