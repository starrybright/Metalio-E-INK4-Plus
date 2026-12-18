#pragma once

#include <lvgl.h>

/** @brief 注册 touch_feed 采样回调（盖板键 / 屏内早震） */
void LvAdapterEpdiy_TouchBind(void);

/** @brief LVGL indev 读点（锁存，无 I2C） */
void LvAdapterEpdiy_TouchReadCb(lv_indev_t* indev, lv_indev_data_t* data);

/** @brief 螢幕內手指按下至今的毫秒數；未按下回傳 -1（按下幀合併判定用） */
int TouchUiPressAgeMs(void);

/** @brief 本次按下後手指是否已移動超過拖曳門檻（捲動/選取不延後渲染） */
bool TouchUiFingerMoved(void);
