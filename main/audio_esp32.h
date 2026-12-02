/*
 * audio_esp32.h - speaker set-up and the startup chime
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void audio_board_init(void);
bool audio_play_chime(const char *path);	/* false if it couldn't play it */
void audio_play_result(bool good);	/* two short notes: rising for good, falling and lower for not */

#ifdef __cplusplus
}
#endif
