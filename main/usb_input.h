/*
 * usb_input.h - a USB mouse and keyboard on the NANO's USB-A port
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void usb_input_init(void);	/* once the Mac's ADB is set up */
int usb_usage_to_mac(int usage);	/* USB key code (modifiers 0xe0-0xe7 too) -> Mac key code, or -1 */

#ifdef __cplusplus
}
#endif
