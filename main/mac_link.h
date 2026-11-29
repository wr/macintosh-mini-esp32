/*
 * mac_link.h - the Mini's status and settings for software in Mac OS
 *
 * Kept fresh by a task on core 0, so the 68k can read it at any time without
 * waiting for the radio or the flash. Changes from Mac OS are saved by that task.
 * Brightness isn't kept here: it's the dial's level, read and set directly.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	bool wifi;	/* connected */
	char ssid[33];
	int rssi;	/* dBm */
	char ip[16];
	int battery;	/* percent, or -1 with no reading */
	bool charging;
	bool battery_made_up;	/* no fuel gauge yet: a fixed reading */
	int chime;	/* 1 to mac_link_chime_count() in settings_chimes' order, 0 for none */
	bool dim_on;
	int dim_from, dim_until;	/* minutes after midnight, or DIM_SUNSET and DIM_SUNRISE */
	int dim_level;	/* brightness while dimmed, 0-100, 0 for the screen off */
	int tz;	/* settings_tz_name(tz), or -1 when none is set */
	bool tz_has_place;	/* so sunset and sunrise are known */
	int sunset, sunrise;	/* tonight's and tomorrow's, minutes after midnight, or -1 */
} mac_link_state_t;

void mac_link_start(void);
void mac_link_get(mac_link_state_t *out);
int mac_link_chime_count(void);
void mac_link_chime_name(int chime, char *out, size_t size);	/* "Macintosh II (1987)" */
void mac_link_set_chime(int chime);	/* a chime not on the card downloads for the next start */
void mac_link_set_dim(bool on);
void mac_link_set_dim_times(int from, int until);	/* from may be DIM_SUNSET, until DIM_SUNRISE */
void mac_link_set_dim_level(int level);
void mac_link_set_tz(int tz);
void mac_link_play_chime(int chime);	/* downloads it first if it isn't on the card */

#ifdef __cplusplus
}
#endif
