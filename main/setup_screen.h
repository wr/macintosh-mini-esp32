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

#define SETUP_SCREEN_ROWS 2
#define SETUP_NONE (-2)	/* for download and install: don't show that bar */

typedef struct {
	const char *icon;	/* header icon: "wifi", "rom", "cd", "card" or "sound" */
	const char *title;	/* the step's name, in the window's header */
	const char *text;	/* what to do; wraps */
	const char *group;	/* title of the box with the code and details, or NULL for no box */
	const char *qr;	/* text for the QR code in that box */
	struct {
		const char *label, *value;
		bool field;	/* value in a text field rather than plain */
	} rows[SETUP_SCREEN_ROWS];
	const char *note;	/* smaller text under the rows */
	int download;	/* Mac OS 8.1 at the window's bottom left: 0-100, -1 starting, SETUP_NONE */
	int install;	/* the last step's bar inside the window: 0-100, -1 starting, SETUP_NONE */
	const char *status;	/* the line above the last step's bar */
	const char *clock;	/* menu bar clock, or NULL before the time is known */
	bool card;	/* show the SD Card on the desktop */
} setup_screen_t;

void setup_screen_show(const setup_screen_t *s);	/* draws and flushes to the panel */
void setup_screen_done(void);	/* frees the drawing buffer before the Mac takes its RAM */

#ifdef __cplusplus
}
#endif
