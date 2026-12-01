/*
 * The tests' stand-in for FreeRTOS's task.h (see FreeRTOS.h)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "FreeRTOS.h"

static inline void vTaskDelay(TickType_t ticks) { (void)ticks; }
static inline void vTaskDelete(void *task) { (void)task; }
static inline BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name, uint32_t stack, void *arg, int priority,
                                                 void *handle, int core)
{
	(void)fn, (void)name, (void)stack, (void)arg, (void)priority, (void)handle, (void)core;
	return pdFAIL;
}
