#pragma once

#include <lvgl.h>

/**
 * @brief P2 选区状态机＋动作列（2.0.89.31）
 *
 * 手势：长按正文进选区（命中文字行才进入；S2：未命中／图文页不进入
 * 且吃掉抬起点击、不翻页，图文页 Toast 说明不可选）；
 * 点按移动最近端（起＞终自动交换）；〔扩到句〕〔扩到段〕调范围；
 * S14：擴選／移端點前保留一格上一步快照，〔復原〕退回（無快照
 * 變灰、復原後清除）；〔取消〕維持一次離開（Abel 定案 B）；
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

/**
 * @brief S4：文字問答面板關閉回閱讀頁時，恢復進問 AI 前的選取。
 *
 * 只有從選取模式按〔問 AI〕才有暫存（編輯器入口、整頁問皆無，
 * 本函式為 no-op，編輯器維持回編輯器的既有行為）。同書同頁且
 * 閱讀畫面就緒才恢復（範圍、動作列、書名列隱藏、遲滯位置一併
 * 回到進問 AI 前的狀態，可直接接著畫線／加備註）；頁面已變則
 * 丟棄暫存並恢復自動翻頁原狀態，不留錯位選區。
 */
void BookSelectionRestoreAfterAskAi();

/**
 * @brief S4：語音問已啟動回書（關覆蓋頁／對話介面返回鍵），標記
 * 暫存選取等閱讀器重開完成後恢復。無暫存時 no-op（一般對話、
 * 整頁語音問、編輯器入口語音問皆不恢復）。
 */
void BookSelectionMarkAwaitingResume();

/**
 * @brief S4：書重開完成（AsyncOpenDone 成功）時處理暫存選取。
 *
 * 已標記回書（語音路徑）且同書同頁才恢復；仍在問 AI 階段就遇
 * 重開（中途離開語音、另開書）則丟棄暫存並恢復自動翻頁原狀態，
 * 不讓選取在日後重開同書時突然冒出來。無暫存時 no-op。
 */
void BookSelectionRestoreAfterBookReopen();

/**
 * @brief S4：丟棄暫存選取（離開閱讀器等確定不恢復的路徑）。
 * @param resume_auto_turn true＝人還在閱讀畫面，恢復進選取前的
 *        自動翻頁狀態；false＝離開閱讀器，自動翻頁照離開路徑收尾，
 *        不在此重啟計時器。
 */
void BookSelectionDiscardPendingRestore(bool resume_auto_turn);
