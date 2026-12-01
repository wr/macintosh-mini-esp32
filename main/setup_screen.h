/*
 * setup_screen.h - the "Macintosh Mini Setup" window on the Mini's own screen
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SETUP_SCREEN_ROWS 2
#define SETUP_NONE (-2)	/* for download and install: don't show that bar */

typedef struct setup_screen_s {
	const char *window;	/* the window's title; NULL: "Macintosh Mini Setup" */
	const char *icon;	/* header icon: "wifi", "rom", "cd", "card", "sound" or "disk" */
	const char *title;	/* the step's name, in the window's header */
	const char *text;	/* what to do; wraps */
	const char *group;	/* title of the box with the code and details, or NULL for no box */
	const char *qr;	/* text for the QR code in that box */
	struct {
		const char *label, *value;
		bool field;	/* value in a text field rather than plain */
	} rows[SETUP_SCREEN_ROWS];
	const char *note;	/* smaller text under the rows */
	int download;	/* a download at the window's bottom left: 0-100, -1 starting, SETUP_NONE */
	const char *download_label;	/* above that bar; NULL: "Downloading Mac OS 8.1…" */
	int install;	/* the last step's bar inside the window: 0-100, -1 starting, SETUP_NONE */
	const char *status;	/* the line above the last step's bar */
	const char *from;	/* the last step reads from a disk of this name; NULL: the Internet Archive */
	const char *onto;	/* the line under it; NULL: Installing onto the disk “SD Card” */
	bool no_buttons;	/* no Go Back and Continue: nothing to do but wait */
	const char *clock;	/* menu bar clock, or NULL before the time is known */
	bool card;	/* show the SD Card on the desktop */
} setup_screen_t;

void setup_screen_show(const setup_screen_t *s);	/* draws and flushes to the panel */
void setup_screen_done(void);	/* frees the drawing buffer before the Mac takes its RAM */
const uint16_t *setup_screen_pixels(void);	/* what was last shown, 640x480 RGB565, or NULL */

#ifdef __cplusplus
}
#endif
