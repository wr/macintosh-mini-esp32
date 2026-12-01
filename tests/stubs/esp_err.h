/*
 * The tests' stand-in for ESP-IDF's esp_err.h (see tests/run.sh)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NVS_NOT_FOUND 0x1102
#define ESP_ERR_NVS_INVALID_LENGTH 0x110c

static inline const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "ESP_OK" : "error"; }
