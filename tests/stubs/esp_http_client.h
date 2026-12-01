/*
 * The tests' stand-in for ESP-IDF's esp_http_client.h: nothing here goes
 * online, so every request fails to open
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct esp_http_client *esp_http_client_handle_t;

typedef struct {
	const char *url;
	esp_err_t (*crt_bundle_attach)(void *conf);
	int timeout_ms, buffer_size, buffer_size_tx;
	bool disable_auto_redirect;
} esp_http_client_config_t;

static inline esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c) { (void)c; return NULL; }
static inline esp_err_t esp_http_client_open(esp_http_client_handle_t c, int len) { (void)c, (void)len; return ESP_FAIL; }
static inline int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c) { (void)c; return -1; }
static inline int esp_http_client_get_status_code(esp_http_client_handle_t c) { (void)c; return 0; }
static inline esp_err_t esp_http_client_set_redirection(esp_http_client_handle_t c) { (void)c; return ESP_FAIL; }
static inline int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len) { (void)c, (void)buf, (void)len; return -1; }
static inline bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c) { (void)c; return false; }
static inline esp_err_t esp_http_client_close(esp_http_client_handle_t c) { (void)c; return ESP_OK; }
static inline esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c) { (void)c; return ESP_OK; }
