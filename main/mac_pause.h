/*
 * mac_pause.h - holding the Mac still while its disks are copied
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stop the 68k between instructions and write every disk's pending data to
 * the card, so the disk files are whole. true once it's held (or the Mac
 * isn't running); false if it didn't stop. */
bool mac_pause(void);
void mac_resume(void);	/* carry on where it was */
bool mac_running(void);	/* the Mac has started */

#ifdef __cplusplus
}
#endif
