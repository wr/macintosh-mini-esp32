/*
 * control.h - the USB control link (screenshots and input over the serial port)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void control_init(void);
int control_adb_for_char(char c);	/* US keyboard: Mac key code, | 0x100 if it needs Shift; -1 if none */

#ifdef __cplusplus
}
#endif
