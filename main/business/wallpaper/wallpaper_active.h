#pragma once

#include <cstddef>
#include <string>
#include "business/wallpaper/reading_standby_cover.h"
#include "business/wallpaper/wallpaper_mode.h"

// 壁纸启用状态：NVS 保存文件名和显示方式，UI 读取内存缓存。
// 不要在 LVGL 任务中访问 NVS；缓存由 hydrate / Set* 维护。

/** @brief 当前启用的关机壁纸名；未 hydrate 或文件缺失时返回空。 */
std::string Wallpaper_GetActiveFilename();

/** @brief 当前启用的待机壁纸名；未 hydrate 或文件缺失时返回空。 */
std::string Wallpaper_GetStandbyFilename();

/** @brief 当前阅读背景文件名；未配置或文件缺失时返回空。 */
std::string Wallpaper_GetReadingFilename();

/** @brief 设置阅读背景文件；仅在非 LVGL 任务中调用。 */
bool Wallpaper_SetReadingFromFile(const char* path, std::string& err_out);

/** @brief 清除阅读背景文件选择；仅在非 LVGL 任务中调用。 */
bool Wallpaper_ClearReadingWallpaper();

/** @brief 解析阅读背景路径；仅在后台任务中调用。 */
bool Wallpaper_TryResolveReadingWallpaperPath(char* out_path, size_t out_len);

/** @brief 是否配置待机壁纸；SD 尚未挂载时保留选择，挂载后由 hydrate 校验。 */
bool Wallpaper_HasStandbySelection();

/** @brief 查询指定壁纸是否叠加当前界面；true 表示待机，false 表示关机。 */
bool Wallpaper_IsOverlay(bool for_standby);

/** @brief 查询指定槽位的顯示模式；true 表示待机，false 表示关机。 */
WallpaperDisplayMode Wallpaper_GetDisplayMode(bool for_standby);

/** @brief 待机資訊疊加模式下是否顯示清單卡（A 版）；false 為精簡版 B。 */
bool Wallpaper_StandbyInfoTodosEnabled();

/** @brief 設定待機資訊清單卡開關並持久化；仅在非 LVGL 任务中调用。 */
bool Wallpaper_SetStandbyInfoTodosEnabled(bool enabled, std::string& err_out);

/** @brief 同上但可在 LVGL 任務呼叫（設定＞電源用）；快取立即生效、NVS 背景寫入，與桌布對話框共用同一值。 */
void Wallpaper_SetStandbyInfoTodosEnabledAsync(bool enabled);

/** @brief 閱讀中待機封面版面（關閉／純封面／封面＋資訊卡／封面＋書名進度）；預設封面＋資訊卡。 */
ReadingStandbyCoverMode Wallpaper_ReadingStandbyCoverMode();

/** @brief 設定閱讀待機封面版面；可在 LVGL 任務呼叫，快取立即生效、NVS 由背景寫入。 */
void Wallpaper_SetReadingStandbyCoverMode(ReadingStandbyCoverMode mode);

/**
 * @brief 设置关机壁纸；仅在非 LVGL 任务中调用
 * @param overlay 为 true 时叠加当前界面，否则显示全屏壁纸
 */
bool Wallpaper_SetActiveFromFile(const char* path_or_name, std::string& err_out, bool overlay = false);

/**
 * @brief 设置待机壁纸；仅在非 LVGL 任务中调用
 * @param mode 顯示模式（全螢幕／透明疊加／全螢幕＋資訊）
 */
bool Wallpaper_SetStandbyFromFile(const char* path_or_name, std::string& err_out,
                                  WallpaperDisplayMode mode = WallpaperDisplayMode::Fullscreen);

/** @brief 清除关机壁纸启用状态，并恢复默认关机图。 */
bool Wallpaper_ClearShutdownWallpaper();

/** @brief 清除待机壁纸启用状态，并恢复默认待机页。 */
bool Wallpaper_ClearStandbyWallpaper();

/** @brief 删除壁纸时，同步清理所有引用该文件的启用状态。 */
void Wallpaper_ClearActiveIfMatches(const char* filename);

/** @brief 解析当前启用的关机壁纸路径；文件存在时返回 true。 */
bool Wallpaper_TryResolveActiveWallpaperPath(char* out_path, size_t out_len);

/** @brief 解析当前启用的待机壁纸路径；文件存在时返回 true。 */
bool Wallpaper_TryResolveStandbyWallpaperPath(char* out_path, size_t out_len);

/** @brief 同步灌入缓存；仅允许在非 LVGL 任务中调用。 */
void Wallpaper_HydrateFromNvsNow();
