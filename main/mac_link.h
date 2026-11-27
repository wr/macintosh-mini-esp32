/*
 * mac_link.h - the Mini's status and settings for software in Mac OS
 *
 * Kept fresh by a task on core 0, so the 68k can read it at any time without
 * waiting for the radio or the flash. Changes from Mac OS are saved by that task.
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
} mac_link_state_t;

void mac_link_start(void);
void mac_link_get(mac_link_state_t *out);
int mac_link_chime_count(void);
void mac_link_chime_name(int chime, char *out, size_t size);	/* "Macintosh II (1987)" */
void mac_link_set_chime(int chime);	/* a chime not on the card downloads for the next start */
void mac_link_set_dim(bool on);

#ifdef __cplusplus
}
#endif
