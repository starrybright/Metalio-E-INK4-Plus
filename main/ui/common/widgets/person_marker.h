#pragma once

#include <lvgl.h>
#include "business/conversation/person_store_core.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

/** @brief 人員標記色（電子紙灰階色階，索引對應 PersonEntry.color） */
inline lv_color_t PersonMarkerColor(int index) {
    static constexpr uint8_t kShades[kPersonColorCount] = {0, 51, 102, 153, 204, 255};
    const int clamped = ((index % kPersonColorCount) + kPersonColorCount) % kPersonColorCount;
    const uint8_t shade = kShades[clamped];
    return lv_color_make(shade, shade, shade);
}

/** @brief 建立人員標記圓點（淺色階以邊框保持可辨） */
inline lv_obj_t* PersonMarkerCreate(lv_obj_t* parent, int index) {
    auto* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    const lv_coord_t size = UiSx(18);
    lv_obj_set_size(dot, size, size);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, PersonMarkerColor(index), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, UiSx(2), 0);
    lv_obj_set_style_border_color(dot, UiColorForeground(), 0);
    lv_obj_clear_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    return dot;
}
