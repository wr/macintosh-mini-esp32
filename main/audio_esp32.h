/*
 * audio_esp32.h - speaker set-up and the startup chime
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

void audio_board_init(void);
void audio_play_chime(const char *path);
