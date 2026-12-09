#pragma once

#include <cstddef>
#include <string>
#include <vector>
#include <lvgl.h>

/** @brief 异步刷新字体列表，可在打开时定位当前字体所在页 */
void StartReadFontScan(bool locate_current = false);

/** @brief 作废字体扫描并清理未发布结果，后台任务自行收尾。 */
void CancelReadFontScan();

/** @brief 当前选中字体在列表中的下标 */
int CurrentFontIndex();

/** @brief 字体列表总页数 */
int FontListPageCount();

/** @brief 格式化字体列表名称，去掉字体扩展名并保证 UTF-8 完整；显示省略由控件处理。 */
void FormatFontListName(const std::string& file, char* out, size_t out_len);

/** @brief 退出字体多选模式 */
void ExitFontMultiMode(bool paint);

/** @brief 进入字体多选 */
void EnterFontMultiModeSelect(int idx);

/** @brief 刷新字体多选底栏 */
void RefreshFontMultiFooter();

/** @brief 字体项是否已选 */
bool FontItemSelected(int idx);

/** @brief 已选字体数量 */
int FontSelectedCount();

/** @brief 切换字体项选中 */
void ToggleFontItemSelected(int idx);

/** @brief 字体多选取消 */
void OnFontMultiCancel(lv_event_t* e);

/** @brief 字体多选全选/反选 */
void OnFontMultiSelectAll(lv_event_t* e);

/** @brief 字体多选批量移除 */
void OnFontMultiRemove(lv_event_t* e);

/** @brief 设置卡字体项长按 */
void OnSheetFontLongPressed(lv_event_t* e);

/** @brief 设置卡点选字体 */
void OnSheetFontSelect(lv_event_t* e);

/** @brief 字型清單項是否為目前使用字型（字族卡以成員判定，89.25） */
bool FontEntryIsCurrent(const struct ReadFontEntry& entry);

/** @brief 目前 EF 字型的名義字號（檔名 _NN_ 解析；失敗回退 line_height） */
int EfCurrentNominalSize();

/** @brief 目前 EF 字族在 SD 上可用的名義字號（升冪去重；非 EF 或掃描失敗回空） */
std::vector<int> EfCurrentFamilySizes();

/** @brief 套用同字族指定名義字號的 EF（PrepareBookFont＋重繪＋定位清單頁） */
bool ApplyEfFontSize(int nominal_size);
