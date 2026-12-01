/*
 * web_screen.h - the Mac's screen on the settings page, and the mouse and
 * keys that come back from it
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Add the page's WebSocket to the web server; call before its catch-all handler */
void web_screen_register(httpd_handle_t server);
bool web_screen_ready(void);	/* the Mac's screen exists: show it on the settings page */

/* ---- from sys_esp32.cpp: the Mac's disk reads and writes so far, for the page's
 * activity light (wraps) */
uint32_t web_screen_disk_count(void);

/* ---- from video_esp32.cpp */

#define WEB_SCREEN_ROW_WORDS 15	/* one bit per row, 480 rows */

typedef struct {
	int w, h, bits, row_bytes;
	bool rgb565;			/* 16 bits as RGB565, little-endian (a picture of the Mini's own) */
	const uint8_t *pixels;		/* the screen as last drawn on the panel, Mac format */
	const uint8_t *palette;		/* 256 RGB triples */
	uint32_t palette_version;	/* changes whenever the palette does */
} web_screen_frame_t;

bool video_web_frame(web_screen_frame_t *f);	/* false before the Mac's screen exists */
void video_web_take_rows(uint32_t rows[WEB_SCREEN_ROW_WORDS]);	/* rows drawn since the last call */
void video_show_instead(const uint16_t *rgb565);	/* while the Mac is paused; NULL: the Mac's screen */

#ifdef __cplusplus
}
#endif
