#pragma once

#include <cstdint>
#include <string>
#include <lvgl.h>
#include "business/reader/book_batch.h"
#include "business/reader/reader.h"

// 书架列表 / 批量操作 / 多选（实现分 book_shelf_*.cc）

/** @brief 返回当前书架或移动目标目录。 */
const std::string& ShelfCurrentDir();

/** @brief 在普通浏览或选择移动目标时切换书架目录。 */
void NavigateShelfPath(const std::string& path);

/** @brief 刷新封面/列表视图切换按钮态 */
void RefreshShelfViewToggleUi();

/** @brief 刷新书架标题（当前目录名） */
void UpdateShelfTitleLabel();

/** @brief 重新加载当前目录条目 */
void ReloadShelfDirListing();

/** @brief 确保当前目录页已请求，未就绪时返回 false */
bool EnsureShelfDirectoryPage();

/** @brief 返回当前目录已知页数 */
int ShelfDirectoryPages();

/** @brief 释放目录分页任务和句柄 */
void CancelShelfDirectory();

/** @brief 扫盘 + 刷列表；须在 LVGL/异步任务跑，禁止 touch_feed 同步调用 */
void ShelfReloadAndRenderAsync(void* user_data);

/** @brief 按视图模式应用列表分页大小 */
void ApplyShelfListPageSize();

/** @brief 切换到封面视图 */
void OnShelfViewCoverClicked(lv_event_t* e);

/** @brief 切换到列表视图 */
void OnShelfViewListClicked(lv_event_t* e);

/** @brief 渲染书架列表视图当前页 */
void RenderBookshelfListPage();

/** @brief 切换目标目录选择状态，退出时恢复书架页码。 */
void SetShelfMoveMode(bool moving);

/** @brief 后台执行书架文件操作。 */
void StartShelfBatch(BookBatchOp op);

/** @brief 请求在当前文件操作完成后停止批处理。 */
void CancelShelfBatch();

/** @brief 查询书架批量任务是否尚未完成 */
bool ShelfBatchBusy();

/** @brief 请求刷书架勾选 */
void RequestShelfCheckMarksPaint();

/** @brief 同步书架操作栏、标题和当前页的选择标记 */
void RefreshShelfFooterMode();

/** @brief 退出书架多选 */
void ExitShelfMultiMode();

/** @brief 进入书架多选，索引为负时不预选书籍。 */
void EnterShelfMultiModeSelect(int idx);

/** @brief 书架多选取消 */
void OnShelfMultiCancel(lv_event_t* e);

/** @brief 书架多选全选 */
void OnShelfMultiSelectAll(lv_event_t* e);

/** @brief 书架多选删除 */
void OnShelfMultiRemove(lv_event_t* e);

/** @brief 处理书架列表和封面格的点击与长按。 */
void OnBookRowClicked(lv_event_t* e);

/** @brief 将当前页后台读取的文件属性和进度更新到对应控件 */
void ApplyShelfEntryMetadata(const BookInfo& info, lv_obj_t* host, bool progress_ready);
