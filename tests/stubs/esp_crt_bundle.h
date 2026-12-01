/*
 * The tests' stand-in for ESP-IDF's esp_crt_bundle.h: nothing here goes online
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "esp_err.h"

static inline esp_err_t esp_crt_bundle_attach(void *conf) { (void)conf; return ESP_FAIL; }
