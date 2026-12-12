#pragma once

#include <lvgl.h>

/**
 * @brief P2 选区状态机＋动作列（2.0.89.31）
 *
 * 手势：长按正文进选区（命中文字行才进入；S2：未命中／图文页不进入
 * 且吃掉抬起点击、不翻页，图文页 Toast 说明不可选）；
 * 点按移动最近端（起＞终自动交换）；〔扩到句〕〔扩到段〕调范围；
 * 〔问 AI〕复用 P1 入口（固定选区文字为范围）；〔画线〕存 .bmk v2
 * 后退出选区、留在原页。选区内 OnReadContentClicked 开头分流，
 * 不走 3×3 翻页；自动翻页计时停掉，退出后恢复。
 * P3：动作列加〔加备注〕（注音键盘 v3 输入，手写备注存 kNote）；
 * 未进入选区时点中已存画线／备注的文字开备注编辑器（看／改／删），
 * 没点中照常翻页；例外：第 3 项方案 B，菜单格（动作 kMenu）优先于
 * 画线拦截，点中画线也开菜单（分派在 OnReadContentClicked 先行判定）。
 * 点按命中判定复用 P2 的 SelectionHitTest。
 * 不做拖曳、不跨页；label 回退路径（光栅失败）下跳过选区。
 * LVGL 长按后抬起仍会送 CLICKED：长按进选区时立旗标，下一
 * 次 CLICKED 吃掉（沿用字型多选 font_suppress_next_click 的做法）。
 */

/** @brief 是否在选区模式 */
bool BookSelectionIsActive();

/** @brief 正文 LV_EVENT_LONG_PRESSED 处理：命中文字行则进选区 */
void BookSelectionHandleLongPress(lv_event_t* e);

/**
 * @brief 正文 LV_EVENT_CLICKED 处理（OnReadContentClicked 开头调用）
 * @return 选区消费了此次点按（不翻页）时 true；未进入选区时 false
 */
bool BookSelectionHandleTap(lv_event_t* e);

/** @brief 退出选区（恢复自动翻页、清动作列、重光栅去掉选区底线） */
void BookSelectionExit();
