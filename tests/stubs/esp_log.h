/*
 * The tests' stand-in for ESP-IDF's esp_log.h: the log goes nowhere
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "esp_err.h"

#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_LOGD(tag, ...) ((void)(tag))
