/*
 * The tests' stand-in for FreeRTOS's semphr.h (see FreeRTOS.h)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "FreeRTOS.h"

typedef void *SemaphoreHandle_t;
static inline SemaphoreHandle_t xSemaphoreCreateMutex(void) { static int lock; return &lock; }
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) { (void)s, (void)wait; return pdTRUE; }
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { (void)s; return pdTRUE; }
