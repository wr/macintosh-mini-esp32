/*
 * mac_pause.h - holding the Mac still while its disks are copied, and what
 * the Mac is
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Stop the 68k between instructions and write every disk's pending data to
 * the card, so the disk files are whole. true once it's held (or the Mac
 * isn't running); false if it didn't stop. */
bool mac_pause(void);
void mac_resume(void);	/* carry on where it was */
bool mac_running(void);	/* the Mac has started */

/* For About This Mini: the 680x0 (2 to 4), the Mac's RAM in bytes, and its
 * millions of instructions a second over the last 10 s; all 0 until known */
void mac_about(int *cpu, uint32_t *ram, float *mips);

#ifdef __cplusplus
}
#endif
