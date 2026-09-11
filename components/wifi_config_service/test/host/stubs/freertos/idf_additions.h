// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "task.h"
inline int xTaskCreatePinnedToCoreWithCaps(void(*)(void*),const char*,unsigned,void*,int,TaskHandle_t* out,int,int) { *out=(void*)1; return pdPASS; }
inline void vTaskDeleteWithCaps(TaskHandle_t) {}
