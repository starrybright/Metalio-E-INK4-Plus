#include <cstdio>
#include <cstring>
#include <ctime>
#include <esp_log.h>
#include <lvgl.h>
#include "ui/common/drawing/font/ui_fonts.h"
#include "assets/lang_config.h"
#include "ui/apps/standby/standby_classic_priv.h"
#include "ui/apps/standby/standby_info_layout.h"
#include "ui/apps/standby/standby_classic_todos.h"
#include "ui/apps/standby/standby_classic_ui.h"
#include "ui/common/widgets/weather_view.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/drawing/rendering/home_icon_source.h"
#include "ui/common/drawing/ui_layout.h"
#include "ui/common/drawing/ui_theme.h"

bool StandbyClassic_alive = false;
bool StandbyClassic_as_overlay = false;
std::vector<TodoItem> StandbyClassic_todos;

StandbyClassicUiState& StandbyClassic_State() {
    static StandbyClassicUiState s;
    return s;
}

const lv_font_t* StandbyClassic_WeatherFont() {
    return UiFont(UiFontRole::Large);
}

const lv_font_t* StandbyClassic_TodoFont() {
    return UiFont();
}

// 資訊疊加副行：星期·農曆（中文）；天氣無資料時只顯示星期，日期無效時清空。
static void StandbyInfoOverlay_RefreshSubLine() {
    auto& st = StandbyClassic_State();
    if (!st.info_mode || st.lunar_lbl == nullptr) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_info = {};
    if (localtime_r(&now, &tm_info) == nullptr || tm_info.tm_year < (2020 - 1900)) {
        lv_label_set_text(st.lunar_lbl, "");
        return;
    }
    const char* weekday = WeatherView_WeekdayShortName(tm_info.tm_wday);
    char lunar[24] = {};
    const WeatherSnap snap = WeatherCacheSnapshot();
    if (snap.valid) {
        WeatherView_FormatLunarOrWeekday(lunar, sizeof(lunar), snap.lunar);
    }
    char sub[64];
    if (LangIsChinese() && lunar[0] != '\0') {
        std::snprintf(sub, sizeof(sub), LangString_STANDBY_INFO_LUNAR_FMT, weekday, lunar);
    } else {
        std::snprintf(sub, sizeof(sub), "%s", weekday);
    }
    // 副行防重疊（89.13）：量測可用寬度，Body 放不下時降為 Caption，
    // 避免長農曆（如閏十二月三十）擠進分隔線與天氣區。僅資訊模式走此函式，經典版面不受影響。
    const lv_font_t* font = UiFont();
    if (st.info_top_card != nullptr) {
        lv_obj_update_layout(st.info_top_card);
        StandbyInfoSublineSpace space;
        space.content_w = lv_obj_get_content_width(st.info_top_card);
        space.cal_icon_w = kInfoCalendarIconW;
        space.cal_gap = kCalendarGap;
        space.weather_visible = st.weather_row != nullptr && !lv_obj_has_flag(st.weather_row, LV_OBJ_FLAG_HIDDEN);
        space.meta_gap = kInfoMetaGap;
        space.split_w = kMetaSplitW;
        space.weather_icon_w = kInfoWeatherIcon;
        space.weather_gap = kWeatherGap;
        space.safety = 2;
        if (space.weather_visible) {
            lv_point_t text_size{};
            lv_point_t temp_size{};
            if (st.weather_text != nullptr) {
                lv_text_get_size(&text_size, lv_label_get_text(st.weather_text), StandbyClassic_WeatherFont(), 0, 0,
                                 LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            }
            if (st.weather_temp != nullptr) {
                lv_text_get_size(&temp_size, lv_label_get_text(st.weather_temp), UiFont(), 0, 0, LV_COORD_MAX,
                                 LV_TEXT_FLAG_NONE);
            }
            space.weather_meta_w = text_size.x > temp_size.x ? text_size.x : temp_size.x;
        }
        const int avail = StandbyInfoSublineAvailWidth(space);
        lv_point_t sub_size{};
        lv_text_get_size(&sub_size, sub, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (StandbyInfoSublineNeedsCaption(sub_size.x, avail)) {
            font = UiFont(UiFontRole::Caption);
        }
    }
    lv_obj_set_style_text_font(st.lunar_lbl, font, 0);
    lv_label_set_text(st.lunar_lbl, sub);
}

void StandbyClassic_RefreshDateOnce() {
    if (StandbyClassic_State().date_lbl == nullptr) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_info = {};
    if (localtime_r(&now, &tm_info) == nullptr || tm_info.tm_year < (2020 - 1900)) {
        lv_label_set_text(StandbyClassic_State().date_lbl, LangString_STANDBY_DATE_PLACEHOLDER);
        StandbyInfoOverlay_RefreshSubLine();
        return;
    }
    char date_str[48];
    std::snprintf(date_str, sizeof(date_str), LangString_STANDBY_DATE_FMT, tm_info.tm_mon + 1, tm_info.tm_mday);
    lv_label_set_text(StandbyClassic_State().date_lbl, date_str);
    StandbyInfoOverlay_RefreshSubLine();
}

void StandbyClassic_ApplyWeatherUi() {
    if (!StandbyClassic_alive || StandbyClassic_State().weather_row == nullptr) {
        return;
    }
    const WeatherSnap snap = WeatherCacheSnapshot();
    if (!snap.valid) {
        lv_obj_add_flag(StandbyClassic_State().weather_row, LV_OBJ_FLAG_HIDDEN);
        if (StandbyClassic_State().meta_split != nullptr) {
            lv_obj_add_flag(StandbyClassic_State().meta_split, LV_OBJ_FLAG_HIDDEN);
        }
        if (StandbyClassic_State().lunar_lbl != nullptr) {
            lv_label_set_text(StandbyClassic_State().lunar_lbl, "");
        }
        StandbyInfoOverlay_RefreshSubLine();
        return;
    }

    if (StandbyClassic_State().lunar_lbl != nullptr) {
        char sub[24];
        WeatherView_FormatLunarOrWeekday(sub, sizeof(sub), snap.lunar);
        lv_label_set_text(StandbyClassic_State().lunar_lbl, sub);
    }
    if (StandbyClassic_State().weather_text != nullptr) {
        lv_label_set_text(StandbyClassic_State().weather_text, WeatherView_LocalizedPhenomText(snap));
    }
    if (StandbyClassic_State().weather_temp != nullptr) {
        if (snap.has_temp) {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%d℃", snap.temp);
            lv_label_set_text(StandbyClassic_State().weather_temp, buf);
        } else {
            lv_label_set_text(StandbyClassic_State().weather_temp, "");
        }
    }
    if (StandbyClassic_State().weather_icon != nullptr) {
        if (snap.icon_code[0] != '\0') {
            char path[48];
            std::snprintf(path, sizeof(path), "A:ic_s_weather_%s.spng", snap.icon_code);
            if (HomeIconSetFullSource(StandbyClassic_State().weather_icon, path)) {
                lv_obj_remove_flag(StandbyClassic_State().weather_icon, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(StandbyClassic_State().weather_icon, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            lv_obj_add_flag(StandbyClassic_State().weather_icon, LV_OBJ_FLAG_HIDDEN);
        }
    }
    lv_obj_remove_flag(StandbyClassic_State().weather_row, LV_OBJ_FLAG_HIDDEN);
    if (StandbyClassic_State().meta_split != nullptr) {
        lv_obj_remove_flag(StandbyClassic_State().meta_split, LV_OBJ_FLAG_HIDDEN);
    }
    StandbyInfoOverlay_RefreshSubLine();
}

static lv_obj_t* BuildMetaRow(lv_obj_t* parent, bool info_fonts) {
    lv_obj_t* meta_row = lv_obj_create(parent);
    lv_obj_remove_style_all(meta_row);
    lv_obj_set_width(meta_row, lv_pct(100));
    lv_obj_set_height(meta_row, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(meta_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meta_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(meta_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(meta_row, info_fonts ? kInfoMetaGap : kMetaGap, 0);
    lv_obj_clear_flag(meta_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(meta_row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* date_row = lv_obj_create(meta_row);
    lv_obj_remove_style_all(date_row);
    lv_obj_set_size(date_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(date_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(date_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(date_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(date_row, kCalendarGap, 0);
    lv_obj_clear_flag(date_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(date_row, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* cal_icon = lv_image_create(date_row);
    lv_image_set_src(cal_icon, HomeIconSource("A:ic_s_standby_calendar.spng"));
    lv_obj_set_size(cal_icon, info_fonts ? kInfoCalendarIconW : kCalendarIconW,
                    info_fonts ? kInfoCalendarIconH : kCalendarIconH);
    lv_image_set_inner_align(cal_icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_clear_flag(cal_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* date_col = lv_obj_create(date_row);
    lv_obj_remove_style_all(date_col);
    lv_obj_set_size(date_col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(date_col, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(date_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(date_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(date_col, 4, 0);
    lv_obj_clear_flag(date_col, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(date_col, LV_OBJ_FLAG_CLICKABLE);

    const lv_font_t* wfont = StandbyClassic_WeatherFont();
    StandbyClassic_State().date_lbl = lv_label_create(date_col);
    lv_label_set_text(StandbyClassic_State().date_lbl, LangString_STANDBY_DATE_PLACEHOLDER);
    lv_obj_set_style_text_font(StandbyClassic_State().date_lbl, wfont, 0);
    lv_obj_set_style_text_color(StandbyClassic_State().date_lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(StandbyClassic_State().date_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_clear_flag(StandbyClassic_State().date_lbl, LV_OBJ_FLAG_CLICKABLE);

    StandbyClassic_State().lunar_lbl = lv_label_create(date_col);
    lv_label_set_text(StandbyClassic_State().lunar_lbl, "");
    lv_obj_set_style_text_font(StandbyClassic_State().lunar_lbl, info_fonts ? UiFont() : wfont, 0);
    lv_obj_set_style_text_color(StandbyClassic_State().lunar_lbl, UiColorForeground(), 0);
    lv_obj_set_style_text_align(StandbyClassic_State().lunar_lbl, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_clear_flag(StandbyClassic_State().lunar_lbl, LV_OBJ_FLAG_CLICKABLE);

    StandbyClassic_State().meta_split = lv_obj_create(meta_row);
    lv_obj_remove_style_all(StandbyClassic_State().meta_split);
    lv_obj_set_size(StandbyClassic_State().meta_split, kMetaSplitW, info_fonts ? kInfoWeatherIcon : kWeatherIcon);
    lv_obj_set_style_bg_color(StandbyClassic_State().meta_split, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(StandbyClassic_State().meta_split, LV_OPA_COVER, 0);
    lv_obj_clear_flag(StandbyClassic_State().meta_split, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(StandbyClassic_State().meta_split, LV_OBJ_FLAG_HIDDEN);

    StandbyClassic_State().weather_row = lv_obj_create(meta_row);
    lv_obj_remove_style_all(StandbyClassic_State().weather_row);
    lv_obj_set_size(StandbyClassic_State().weather_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(StandbyClassic_State().weather_row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(StandbyClassic_State().weather_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(StandbyClassic_State().weather_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(StandbyClassic_State().weather_row, kWeatherGap, 0);
    lv_obj_clear_flag(StandbyClassic_State().weather_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(StandbyClassic_State().weather_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(StandbyClassic_State().weather_row, LV_OBJ_FLAG_HIDDEN);

    StandbyClassic_State().weather_icon = lv_image_create(StandbyClassic_State().weather_row);
    lv_obj_set_size(StandbyClassic_State().weather_icon, info_fonts ? kInfoWeatherIcon : kWeatherIcon,
                    info_fonts ? kInfoWeatherIcon : kWeatherIcon);
    lv_image_set_inner_align(StandbyClassic_State().weather_icon, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_clear_flag(StandbyClassic_State().weather_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* meta = lv_obj_create(StandbyClassic_State().weather_row);
    lv_obj_remove_style_all(meta);
    lv_obj_set_size(meta, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(meta, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(meta, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(meta, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(meta, 4, 0);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(meta, LV_OBJ_FLAG_CLICKABLE);

    StandbyClassic_State().weather_text = lv_label_create(meta);
    lv_label_set_text(StandbyClassic_State().weather_text, "");
    lv_obj_set_style_text_font(StandbyClassic_State().weather_text, wfont, 0);
    lv_obj_set_style_text_color(StandbyClassic_State().weather_text, UiColorForeground(), 0);
    lv_obj_clear_flag(StandbyClassic_State().weather_text, LV_OBJ_FLAG_CLICKABLE);

    StandbyClassic_State().weather_temp = lv_label_create(meta);
    lv_label_set_text(StandbyClassic_State().weather_temp, "");
    lv_obj_set_style_text_font(StandbyClassic_State().weather_temp, info_fonts ? UiFont() : wfont, 0);
    lv_obj_set_style_text_color(StandbyClassic_State().weather_temp, UiColorForeground(), 0);
    lv_obj_clear_flag(StandbyClassic_State().weather_temp, LV_OBJ_FLAG_CLICKABLE);
    return meta_row;
}

void StandbyClassic_BuildUi(lv_obj_t* root) {
    lv_obj_set_style_bg_color(root, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    StandbyClassic_todos.clear();

    const lv_coord_t content_w = LV_HOR_RES - 2 * kSidePad;
    const lv_coord_t content_h = LV_VER_RES - kTopPad;

    lv_obj_t* center = lv_obj_create(root);
    lv_obj_remove_style_all(center);
    lv_obj_set_size(center, content_w, content_h);
    lv_obj_align(center, LV_ALIGN_TOP_MID, 0, kTopPad);
    lv_obj_set_style_bg_opa(center, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(center, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(center, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(center, 0, 0);
    lv_obj_clear_flag(center, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(center, LV_OBJ_FLAG_CLICKABLE);
    // 猫图宽=可绘区，略宽于 center 侧边距；允许溢出绘制
    lv_obj_add_flag(center, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    lv_obj_t* spacer = lv_obj_create(center);
    lv_obj_remove_style_all(spacer);
    lv_obj_set_width(spacer, lv_pct(100));
    lv_obj_set_flex_grow(spacer, 1);
    lv_obj_set_style_bg_opa(spacer, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(spacer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(spacer, LV_OBJ_FLAG_SCROLLABLE);

    const auto widgets = WeatherView_CreateDateRow(center, StandbyClassic_WeatherFont(), LangString_STANDBY_DATE_PLACEHOLDER);
    lv_obj_set_width(widgets.row, lv_pct(100));
    lv_obj_set_flex_align(widgets.row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_margin_bottom(widgets.row, kSectionGap, 0);
    StandbyClassic_State().date_lbl = widgets.date_lbl;
    StandbyClassic_State().lunar_lbl = widgets.lunar_lbl;
    StandbyClassic_State().meta_split = widgets.meta_split;
    StandbyClassic_State().weather_row = widgets.weather_row;
    StandbyClassic_State().weather_icon = widgets.weather_icon;
    StandbyClassic_State().weather_text = widgets.weather_text;
    StandbyClassic_State().weather_temp = widgets.weather_temp;

    StandbyClassic_State().todo_host = lv_obj_create(center);
    lv_obj_remove_style_all(StandbyClassic_State().todo_host);
    lv_obj_set_width(StandbyClassic_State().todo_host, lv_pct(100));
    lv_obj_set_height(StandbyClassic_State().todo_host, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(StandbyClassic_State().todo_host, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(StandbyClassic_State().todo_host, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(StandbyClassic_State().todo_host, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(StandbyClassic_State().todo_host, kTodoGap, 0);
    lv_obj_set_style_margin_bottom(StandbyClassic_State().todo_host, kSectionGap, 0);
    lv_obj_clear_flag(StandbyClassic_State().todo_host, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(StandbyClassic_State().todo_host, LV_OBJ_FLAG_CLICKABLE);

    StandbyClassic_State().home_btn = lv_obj_create(center);
    lv_obj_remove_style_all(StandbyClassic_State().home_btn);
    lv_obj_set_size(StandbyClassic_State().home_btn, content_w, kHomeBtnH);
    lv_obj_set_style_bg_color(StandbyClassic_State().home_btn, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(StandbyClassic_State().home_btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(StandbyClassic_State().home_btn, UiColorForeground(), 0);
    lv_obj_set_style_border_width(StandbyClassic_State().home_btn, kBorderW, 0);
    lv_obj_set_style_radius(StandbyClassic_State().home_btn, 8, 0);
    lv_obj_set_style_margin_bottom(StandbyClassic_State().home_btn, kHeroSectionGap, 0);
    lv_obj_clear_flag(StandbyClassic_State().home_btn, LV_OBJ_FLAG_SCROLLABLE);
    if (!StandbyClassic_as_overlay) {
        lv_obj_add_flag(StandbyClassic_State().home_btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(StandbyClassic_State().home_btn);
        lv_obj_add_event_cb(StandbyClassic_State().home_btn, StandbyClassic_OnHomeBtnClicked, LV_EVENT_CLICKED,
                            nullptr);
    } else {
        lv_obj_add_flag(StandbyClassic_State().home_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(StandbyClassic_State().home_btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_margin_bottom(StandbyClassic_State().home_btn, 0, 0);
    }

    lv_obj_t* menu_icon = lv_image_create(StandbyClassic_State().home_btn);
    lv_image_set_src(menu_icon, "A:ic_s_standby_menu.spng");
    lv_obj_set_size(menu_icon, kMenuIcon, kMenuIcon);
    lv_obj_center(menu_icon);
    lv_obj_clear_flag(menu_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* hero = lv_obj_create(center);
    lv_obj_remove_style_all(hero);
    lv_obj_set_width(hero, content_w);
    lv_obj_set_height(hero, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(hero, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(hero, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(hero, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(hero, kHeroInnerGap, 0);
    lv_obj_clear_flag(hero, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(hero, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(hero, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    lv_obj_t* bubble = lv_image_create(hero);
    lv_image_set_src(bubble, "A:ic_s_standby_bubble.spng");
    lv_obj_set_size(bubble, kBubbleW, kBubbleH);
    lv_obj_clear_flag(bubble, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* cat = lv_image_create(hero);
    lv_image_set_src(cat, "A:ic_s_standby_cat.spng");
    const auto cat_size = UiLayoutFitImage({content_w, content_h / 3}, {424, 202});
    lv_obj_set_size(cat, cat_size.width, cat_size.height);
    lv_image_set_inner_align(cat, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_clear_flag(cat, LV_OBJ_FLAG_CLICKABLE);
}

void StandbyClassic_StartOverlayRuntime() {
    WeatherView_AddListener(StandbyClassic_ApplyWeatherUi);
    StandbyClassic_RefreshDateOnce();
    StandbyClassic_ApplyWeatherUi();
    StandbyClassic_ApplyTodosFromCache();
    WeatherView_RequestEnsure();
}

void StandbyClassic_Build(lv_obj_t* root, bool as_overlay) {
    if (root == nullptr) {
        return;
    }
    StandbyClassic_as_overlay = as_overlay;
    StandbyClassic_alive = true;
    StandbyClassic_State() = StandbyClassicUiState{};
    StandbyClassic_BuildUi(root);
}

void StandbyInfoOverlay_Build(lv_obj_t* root, bool show_todos) {
    if (root == nullptr) {
        return;
    }
    StandbyClassic_as_overlay = true;  // 清單列不可點，喚醒語意與桌布待機一致
    StandbyClassic_alive = true;
    StandbyClassic_State() = StandbyClassicUiState{};
    StandbyClassic_State().info_mode = true;
    StandbyClassic_State().info_show_todos = show_todos;
    StandbyClassic_todos.clear();

    // 透明底：桌布由 Park 直接寫入緩衝，卡片以外像素不被 LVGL 觸碰。
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    const lv_coord_t card_w = LV_HOR_RES - 2 * kInfoCardMarginX;
    auto make_card = [&](lv_align_t align, lv_coord_t y_off) {
        lv_obj_t* card = lv_obj_create(root);
        lv_obj_remove_style_all(card);
        lv_obj_set_size(card, card_w, LV_SIZE_CONTENT);
        lv_obj_align(card, align, 0, y_off);
        lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(card, UiColorForeground(), 0);
        lv_obj_set_style_border_width(card, kBorderW, 0);
        lv_obj_set_style_radius(card, kInfoCardRadius, 0);
        lv_obj_set_style_pad_hor(card, kInfoCardPadX, 0);
        lv_obj_set_style_pad_ver(card, kInfoCardPadY, 0);
        lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);
        return card;
    };

    StandbyClassic_State().info_top_card = make_card(LV_ALIGN_TOP_MID, kInfoCardMarginTop);
    BuildMetaRow(StandbyClassic_State().info_top_card, true);

    if (!show_todos) {
        return;
    }
    lv_obj_t* bottom = make_card(LV_ALIGN_BOTTOM_MID, -kInfoCardMarginBottom);
    StandbyClassic_State().info_bottom_card = bottom;
    lv_obj_set_style_pad_row(bottom, UiSy(10), 0);

    lv_obj_t* header = lv_label_create(bottom);
    lv_label_set_text(header, LangString_STANDBY_INFO_TODAY);
    lv_obj_set_style_text_font(header, UiFont(UiFontRole::Large), 0);
    lv_obj_set_style_text_color(header, UiColorForeground(), 0);
    lv_obj_set_width(header, lv_pct(100));
    lv_obj_clear_flag(header, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* rows = lv_obj_create(bottom);
    lv_obj_remove_style_all(rows);
    lv_obj_set_width(rows, lv_pct(100));
    lv_obj_set_height(rows, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(rows, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(rows, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(rows, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(rows, kTodoGap, 0);
    lv_obj_clear_flag(rows, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(rows, LV_OBJ_FLAG_CLICKABLE);
    StandbyClassic_State().todo_host = rows;

    // 資料套用前先隱藏，RebuildTodoList 依待辦有無決定顯示。
    lv_obj_add_flag(bottom, LV_OBJ_FLAG_HIDDEN);
}

void StandbyInfoOverlay_InvalidateCard(int index) {
    auto& st = StandbyClassic_State();
    if (!StandbyClassic_alive || !st.info_mode) {
        return;
    }
    lv_obj_t* card = index == 0 ? st.info_top_card : st.info_bottom_card;
    if (card != nullptr && !lv_obj_has_flag(card, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_invalidate(card);
    }
}

bool StandbyInfoOverlay_GetCardArea(int index, lv_area_t* out) {
    auto& st = StandbyClassic_State();
    if (out == nullptr || !StandbyClassic_alive || !st.info_mode) {
        return false;
    }
    lv_obj_t* card = index == 0 ? st.info_top_card : st.info_bottom_card;
    if (card == nullptr || lv_obj_has_flag(card, LV_OBJ_FLAG_HIDDEN)) {
        return false;
    }
    lv_obj_update_layout(card);
    lv_obj_get_coords(card, out);
    return true;
}

int StandbyInfoOverlay_CardRadius() {
    return static_cast<int>(kInfoCardRadius);
}

void StandbyClassic_StartRuntime() {
    if (!StandbyClassic_alive) {
        return;
    }
    StandbyClassic_StartOverlayRuntime();
}

void StandbyClassic_StopRuntime() {
    WeatherView_RemoveListener(StandbyClassic_ApplyWeatherUi);
}

void StandbyClassic_Teardown() {
    StandbyClassic_StopRuntime();
    StandbyClassic_alive = false;
    StandbyClassic_as_overlay = false;
    StandbyClassic_todos.clear();
    StandbyClassic_State() = StandbyClassicUiState{};
}
