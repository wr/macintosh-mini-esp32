/*
 * clip_esp32.h - text pasted on the settings page goes onto the Mac's clipboard
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UTF-8 text for the Mac's clipboard, put there when a Mac program next reads it */
void clip_from_web(const char *text, size_t len);

#ifdef __cplusplus
}
#endif
