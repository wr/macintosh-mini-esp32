/*
 * net.h - Wi-Fi and the clock
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void net_init(void);
bool net_set_network(const char *ssid, const char *pass);
bool net_set_timezone(const char *tz);	/* POSIX TZ string, e.g. EST5EDT,M3.2.0,M11.1.0 */
int net_status(char *out, int size);

/* Update the C5 radio's ESP-Hosted firmware (see tools/mac.py radio) */
int net_radio_version(char *out, int size);
bool net_radio_update_begin(void);
bool net_radio_update_write(uint8_t *data, uint32_t len);
bool net_radio_update_finish(void);

#ifdef __cplusplus
}
#endif
