#pragma once
#include "nvs.h"
void SettingsConfigureMirror(bool (*changed)(nvs_handle_t, const char*, const char*),
                             void (*committed)(nvs_handle_t),
                             void (*discarded)(nvs_handle_t));
