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
#include <stdint.h>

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
	char hostname[64];	/* the Mini's name on the network: hostname.local */
	bool web_password;	/* the web pages ask for a password (web_auth.h) */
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
void mac_link_web_password_off(void);	/* Mac OS can turn it off, not set one: the way back in when it's forgotten */
bool mac_link_set_name(const char *typed);	/* cleaned as the settings page does; false if it can't be used */

/* Restart (the left button, the settings page) asks Mac OS first when Maclock
 * Status can restart it (flag 64 and 'Mr' in mac/MiniLink.h), so each
 * application quits and can ask to save; restart_now, given to
 * mac_link_start_restarts, restarts the Mini once Mac OS has shut down. It's
 * called at once when nothing in Mac OS can restart it, Mac OS doesn't take the
 * restart within 10 s, or Restart is pressed again in the 20 s after it did. */
enum { MAC_RESTART_NOW, MAC_RESTART_ASKS, MAC_RESTART_BUSY };
void mac_link_start_restarts(void (*restart_now)(void));
void mac_link_restart(void);
int mac_link_restart_mode(void);	/* what Restart does now: MAC_RESTART_... */

/* Mac OS's memory, as Maclock Status reports it with each 'MS' (p1 and p2 in
 * mac/MiniLink.h), for System Stats. MAC_MEM_OK fills in all of it and what's
 * free, in bytes. Otherwise: MAC_MEM_STARTING in Mac OS's first minute,
 * MAC_MEM_OLD when what asks for the status doesn't say (an older Maclock
 * Status), MAC_MEM_NONE when nothing asks (no Maclock Status). */
enum { MAC_MEM_OK, MAC_MEM_STARTING, MAC_MEM_OLD, MAC_MEM_NONE };
int mac_link_memory(uint64_t *all, uint64_t *free);

/* From the modem port (the 68k task) */
void mac_link_heard_restarter(void);	/* an 'MS' from software that restarts Mac OS */
void mac_link_heard_memory(unsigned all, unsigned free);	/* every 'MS': 64 KB units, 0 when not said */
bool mac_link_restart_asked(void);	/* flag 64 */
void mac_link_restarting(bool ok, int err, int where);	/* 'Mr': the Mac OS error when not ok */
void mac_link_mac_reset(void);	/* the Mac is starting again */

#ifdef __cplusplus
}
#endif
