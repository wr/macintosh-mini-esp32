/*
 * net.h - Wi-Fi, the setup hotspot and the clock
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

void net_init(void);	/* starts the radio in the background and joins the saved network */
bool net_wait_ready(int timeout_ms);	/* false if the radio never answered */
bool net_has_saved_network(void);
bool net_saved_network(char *ssid, size_t size);
bool net_set_network(const char *ssid, const char *pass);	/* save and join */
bool net_save_network(const char *ssid, const char *pass);	/* save only */
void net_try_network(const char *ssid, const char *pass);	/* join without saving */
void net_rejoin_saved(void);
bool net_connected(void);
bool net_connected_to(const char *ssid);	/* connected, and to that network */
void net_stop_joining(void);	/* stop trying any network */
void net_set_hostname(const char *name);	/* the name the Mini gives the router, from its next lease */
const char *net_ip(void);	/* "10.0.1.57" while connected, else NULL */
bool net_signal(char *ssid, size_t size, int *rssi);	/* the network joined and its signal; asks the radio */
int net_join_failure(void);	/* Wi-Fi reason code of the last failed join, or 0 */
bool net_set_timezone(const char *tz);	/* POSIX TZ string, e.g. EST5EDT,M3.2.0,M11.1.0 */
bool net_clock_set(void);	/* true once the clock has come from the internet */
int net_status(char *out, int size);

/* The open setup hotspot, "Macintosh Mini XXXX" */
void net_hotspot_name(char *out, size_t size);
bool net_hotspot_start(void);
void net_hotspot_stop(void);
int net_scan(char names[][33], int max);	/* nearby networks, strongest first */

/* Update the C5 radio's ESP-Hosted firmware (see tools/mac.py radio) */
int net_radio_version(char *out, int size);
bool net_radio_update_begin(void);
bool net_radio_update_write(uint8_t *data, uint32_t len);
bool net_radio_update_finish(void);

#ifdef __cplusplus
}
#endif
