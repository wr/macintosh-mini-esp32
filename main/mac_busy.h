/*
 * mac_busy.h - how busy the Mac is, and the board's other core
 *
 * When Mac OS is idle the 68k sleeps until the Mac's next interrupt
 * (timer_esp32.cpp). How much of the time it was awake is how busy the Mac is.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

int mac_busy_percent(void);	/* 0-100, over the last few seconds; 0 before the Mac starts */
int board_busy_percent(void);	/* the same for core 0, which runs everything but the 68k */
void mac_busy_update(void);	/* once a second, from the 1 Hz tick */

#ifdef __cplusplus
}
#endif
