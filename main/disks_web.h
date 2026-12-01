/*
 * disks_web.h - the Disks window's side on the Mini
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Add /disks.json and /disks/… to the web server; call before its catch-all handler */
void disks_web_register(httpd_handle_t server);

/* ---- from setup_web.c */
char *web_read_body(httpd_req_t *req, size_t max, size_t *len);	/* NUL-terminated, PSRAM; caller frees */
bool web_form_get(const char *body, const char *key, char *out, size_t size);	/* a form field, decoded */

#ifdef __cplusplus
}
#endif
