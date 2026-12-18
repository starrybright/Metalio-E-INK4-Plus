#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lvgl.h>
#include "business/weather/weather_cache.h"
#include "ui/common/widgets/weather_view.h"
#include "ui/apps/standby/standby_classic.h"
#include "ui/common/drawing/ui_scale.h"

constexpr const char* TAG = "StandbyClassic";
// 源值对齐 397 standby_classic；经 UiSx/UiSy 同比例到 470
constexpr lv_coord_t kSidePad = UiSx(28);
constexpr lv_coord_t kMetaGap = UiSx(16);
constexpr lv_coord_t kMetaSplitW = UiSx(2);
constexpr lv_coord_t kWeatherIcon = UiSx(70);
constexpr lv_coord_t kWeatherGap = UiSx(12);
constexpr lv_coord_t kCalendarIconW = UiSx(62);
constexpr lv_coord_t kCalendarIconH = UiSy(59);
constexpr lv_coord_t kCalendarGap = UiSx(12);
constexpr lv_coord_t kHomeBtnH = UiSy(60);
constexpr lv_coord_t kTodoRowPad = UiSx(10);
constexpr lv_coord_t kTodoGap = UiSy(8);
constexpr lv_coord_t kTodoLineGap = UiSy(6);
constexpr lv_coord_t kSectionGap = UiSy(48);
constexpr lv_coord_t kHeroSectionGap = UiSy(20);
constexpr lv_coord_t kHeroInnerGap = UiSy(4);
constexpr lv_coord_t kTopPad = UiSy(12);
constexpr lv_coord_t kBubbleW = UiSx(316);
constexpr lv_coord_t kBubbleH = UiSy(94);
// 資訊疊加卡片（89.12）：尺寸比照 mockup（684×1216 座標）
constexpr lv_coord_t kInfoCardMarginX = UiSx(20);
constexpr lv_coord_t kInfoCardMarginTop = UiSy(18);
constexpr lv_coord_t kInfoCardMarginBottom = UiSy(18);
constexpr lv_coord_t kInfoCardPadX = UiSx(28);
constexpr lv_coord_t kInfoCardPadY = UiSy(22);
constexpr lv_coord_t kInfoCardRadius = UiSx(12);  // 小圓角：LVGL 重畫不清除圓角外像素，比照 ShowTopNotice 前例
constexpr lv_coord_t kInfoTodoTimeW = UiSx(84);
constexpr lv_coord_t kInfoCheckbox = UiSx(26);
// 資訊模式上卡固定元件縮小版（89.13）：卡內寬比經典待機窄，沿用經典尺寸會擠壓副行。
constexpr lv_coord_t kInfoMetaGap = UiSx(10);
constexpr lv_coord_t kInfoCalendarIconW = UiSx(52);
constexpr lv_coord_t kInfoCalendarIconH = UiSy(50);
constexpr lv_coord_t kInfoWeatherIcon = UiSx(58);
constexpr lv_coord_t kMenuIcon = UiSx(30);
constexpr lv_coord_t kBorderW = UiSx(2);
constexpr int kMaxTodos = 3;
constexpr int kHttpTimeoutMs = 15000;
constexpr int kWorkerStack = 10 * 1024;
constexpr const char* kWeatherNs = "weather";
constexpr int kMaxWeatherListeners = 2;

struct TodoItem {
    char title[96] = {};
    char status[16] = {};
    char plan_date[16] = {};
    char plan_time[16] = {};
    char meta[96] = {};  // 行程顯示 meta（時間範圍/全天/地點）
    bool is_event = false;
};

struct StandbyClassicUiState {
    lv_obj_t* date_lbl = nullptr;
    lv_obj_t* lunar_lbl = nullptr;
    lv_obj_t* meta_split = nullptr;
    lv_obj_t* weather_row = nullptr;
    lv_obj_t* weather_icon = nullptr;
    lv_obj_t* weather_text = nullptr;
    lv_obj_t* weather_temp = nullptr;
    lv_obj_t* todo_host = nullptr;
    lv_obj_t* home_btn = nullptr;
    // 資訊疊加（89.12）：info_mode 時 todo_host 為下卡列容器
    lv_obj_t* info_top_card = nullptr;
    lv_obj_t* info_bottom_card = nullptr;
    bool info_mode = false;
    bool info_show_todos = true;
};

/** @brief 取经典待机 UI 状态 */
StandbyClassicUiState& StandbyClassic_State();
extern bool StandbyClassic_alive;                                                               // 经典待机是否存活
extern bool StandbyClassic_as_overlay;                                                          // 是否 Overlay 模式
extern std::vector<TodoItem> StandbyClassic_todos;                                              // 待办缓存

/** @brief 天气文案字体 */
const lv_font_t* StandbyClassic_WeatherFont();

/** @brief 待办区字体 */
const lv_font_t* StandbyClassic_TodoFont();

/** @brief 将天气应用到 UI */
void StandbyClassic_ApplyWeatherUi();

/** @brief 从 checklist_cache 填充待办 */
void StandbyClassic_ApplyTodosFromCache();
