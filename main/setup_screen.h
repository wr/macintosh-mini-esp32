/*
 * setup_screen.h - the "Macintosh Mini Setup" window on the Mini's own screen
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SETUP_SCREEN_LINES 8

typedef struct {
	const char *title;	/* headline */
	int step;	/* 1 or 2 shows "Step n of 2"; 0 shows none */
	const char *icon;	/* "wifi", "check", "card" or NULL; ignored when qr is set */
	const char *qr;	/* text for a QR code in the left column, or NULL */
	const char *note;	/* bottom-left line, or NULL */
	/* Lines on the right. One starting "**" is white on black; "++" gets a tick. */
	const char *lines[SETUP_SCREEN_LINES];
} setup_screen_t;

void setup_screen_show(const setup_screen_t *s);	/* draws and flushes to the panel */

#ifdef __cplusplus
}
#endif
