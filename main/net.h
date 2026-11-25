/*
 * net.h - Wi-Fi and the clock
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void net_init(void);
bool net_set_network(const char *ssid, const char *pass);
bool net_set_timezone(const char *tz);	/* POSIX TZ string, e.g. EST5EDT,M3.2.0,M11.1.0 */
int net_status(char *out, int size);

#ifdef __cplusplus
}
#endif
