#pragma once
#include "infra/ime/ime_mode_cycle.h"

// 輸入法勾選偏好（設定＞語言＞輸入法）：NVS 持久化＋SD 鏡像（user_config ime 欄位）。
// 預設全勾；至少保留一種由設定層保證，讀取時防禦性修正全關組合。

ImeEnabled ImePrefsGet();
void ImePrefsSet(ImeEnabled enabled);
