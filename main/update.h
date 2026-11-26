/*
 * update.h - new versions of this firmware, from the project's GitHub releases
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void update_start(void);	/* once the Mac is running */
void update_keep_running_version(void);	/* this version works: don't go back to the old one */
const char *update_version(void);	/* "0.1.0" */
extern char update_status[96];	/* "Version 0.2.0 installs the next time the Mini starts." or "" */

#ifdef __cplusplus
}
#endif
