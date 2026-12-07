#pragma once

#include <lvgl.h>
#include "assets/lang_config.h"
#include "business/conversation/person_store_core.h"
#include "ui/common/drawing/ui_scale.h"
#include "ui/common/drawing/ui_theme.h"

/**
 * @brief 人員標記呈現層。
 *
 * 索引 0..kPersonMarkerCount-1 的實際畫法集中在 PersonMarkerRender() 一處，
 * 呼叫端（人員清單、選人層、對話人員列、挑選卡）只傳索引。
 * 裝置 UI 為 1-bit 黑白，呈現方式（形狀／抖動圖案）定案後只需替換本函式。
 */

/** @brief 標記名稱（挑選卡標籤；與呈現方式一併定案） */
inline const char* PersonMarkerName(int index) {
    static const char* const kNames[kPersonMarkerCount] = {
        LangString_PERSON_MARKER_0, LangString_PERSON_MARKER_1, LangString_PERSON_MARKER_2,
        LangString_PERSON_MARKER_3, LangString_PERSON_MARKER_4, LangString_PERSON_MARKER_5,
        LangString_PERSON_MARKER_6, LangString_PERSON_MARKER_7,
    };
    return kNames[ClampPersonMarker(index)];
}

namespace person_marker_detail {

inline lv_obj_t* Child(lv_obj_t* parent, lv_coord_t w, lv_coord_t h) {
    auto* obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_size(obj, w, h);
    lv_obj_clear_flag(obj, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    return obj;
}

inline void Filled(lv_obj_t* obj, lv_coord_t radius) {
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
}

inline void Hollow(lv_obj_t* obj, lv_coord_t radius, lv_coord_t border) {
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, border, 0);
    lv_obj_set_style_border_color(obj, UiColorForeground(), 0);
}

}  // namespace person_marker_detail

/**
 * @brief 將標記物件繪製為指定索引（暫定形狀實作，待呈現方式定案）。
 *
 * 0 實心圓、1 空心圓、2 實心方、3 空心方、4 半圓（左半實心）、
 * 5 圓環加中心點、6 菱形（旋轉方）、7 方框加中心點。
 * 尺寸以 UiSx(18) 為基準，各形狀視覺大小一致；前景/背景隨主題反轉仍可辨。
 */
inline void PersonMarkerRender(lv_obj_t* dot, int index) {
    using namespace person_marker_detail;
    lv_obj_clean(dot);
    const lv_coord_t size = UiSx(18);
    const lv_coord_t border = UiSx(3);
    const lv_coord_t sq_radius = UiSx(3);
    switch (ClampPersonMarker(index)) {
        case 0:
            Filled(dot, LV_RADIUS_CIRCLE);
            break;
        case 1:
            Hollow(dot, LV_RADIUS_CIRCLE, border);
            break;
        case 2:
            Filled(dot, sq_radius);
            break;
        case 3:
            Hollow(dot, sq_radius, border);
            break;
        case 4: {
            // 半圓：外框圓＋左半實心（子圓左移半寬，靠父層圓角裁切）。
            Hollow(dot, LV_RADIUS_CIRCLE, UiSx(2));
            lv_obj_set_style_clip_corner(dot, true, 0);
            auto* half = Child(dot, size, size);
            Filled(half, LV_RADIUS_CIRCLE);
            lv_obj_align(half, LV_ALIGN_CENTER, -size / 2, 0);
            break;
        }
        case 5: {
            Hollow(dot, LV_RADIUS_CIRCLE, border);
            auto* center = Child(dot, UiSx(6), UiSx(6));
            Filled(center, LV_RADIUS_CIRCLE);
            lv_obj_center(center);
            break;
        }
        case 6: {
            // 菱形：縮小實心方旋轉 45 度，對角線約等於基準尺寸。
            lv_obj_set_style_bg_opa(dot, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(dot, 0, 0);
            auto* diamond = Child(dot, UiSx(13), UiSx(13));
            Filled(diamond, UiSx(2));
            lv_obj_center(diamond);
            lv_obj_set_style_transform_rotation(diamond, 450, 0);  // 0.1 度單位，45 度
            break;
        }
        case 7: {
            Hollow(dot, sq_radius, border);
            auto* center = Child(dot, UiSx(6), UiSx(6));
            Filled(center, UiSx(1));
            lv_obj_center(center);
            break;
        }
    }
}

/** @brief 建立人員標記物件（尺寸 UiSx(18)） */
inline lv_obj_t* PersonMarkerCreate(lv_obj_t* parent, int index) {
    auto* dot = lv_obj_create(parent);
    lv_obj_remove_style_all(dot);
    const lv_coord_t size = UiSx(18);
    lv_obj_set_size(dot, size, size);
    lv_obj_clear_flag(dot, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
    PersonMarkerRender(dot, index);
    return dot;
}

/** @brief 就地更新既有標記物件的索引（人員列刷新用） */
inline void PersonMarkerSetIndex(lv_obj_t* dot, int index) {
    if (dot != nullptr && lv_obj_is_valid(dot)) {
        PersonMarkerRender(dot, index);
    }
}
