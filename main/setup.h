/*
 * setup.h - getting a Mini ready: card, Wi-Fi, ROM, Mac OS 8.1, settings
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Before Wi-Fi starts: wait, with a screen saying so, until a card is in. */
void setup_wait_for_card(void);

/* After Wi-Fi starts. Returns once the Mac has everything it needs; shows
 * the setup screen and serves the phone pages until then. forced: the left
 * button was held, so offer the setup hotspot even with a network saved. */
void setup_run(bool forced);

/* Ask for setup on the next start (the left button held for 10 s). */
void setup_request_next_start(void);
bool setup_requested(void);	/* and clears the request */

/* ---- shared with setup_web.c */

typedef struct {
	volatile bool active;	/* setup is on screen; the Mac hasn't started */
	volatile bool hotspot;	/* the setup hotspot is up */
	volatile bool joining;	/* trying the network the phone gave */
	volatile bool joined;	/* ...and it worked */
	char join_ssid[33], join_pass[65];
	char join_error[120];
	volatile bool rom_ok, disk_ok;
	volatile bool disk_busy;
	char disk_error[120];
	volatile bool settings_needed, settings_done;
	volatile bool erase_declined;
} setup_state_t;
extern setup_state_t setup_state;

void setup_web_start(void);	/* the phone pages; stays up while the Mac runs, for settings */
void setup_web_scan(void);	/* look for networks to offer */
void setup_dns_start(void);	/* answers every name with the hotspot's address */
void setup_dns_stop(void);
bool setup_rom_present(void);

#ifdef __cplusplus
}
#endif
