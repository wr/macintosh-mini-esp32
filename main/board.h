/*
 * board.h - the Waveshare ESP32-P4-NANO and the Pi's 2.8inch DPI screen
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Where the memory card is mounted. The ROM, disk images, prefs and PRAM
 * all live in its root folder. (The tests in tests/ make it a folder.) */
#ifndef BOARD_CARD_DIR
#define BOARD_CARD_DIR "/sd"
#endif

/* The panel is 480x640 portrait; the Mac sees it as 640x480 landscape. */
#define BOARD_PANEL_W 480
#define BOARD_PANEL_H 640
#define BOARD_SCREEN_W 640
#define BOARD_SCREEN_H 480

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { CARD_OK, CARD_MISSING, CARD_UNUSABLE } card_state_t;
card_state_t board_card_init(void);	/* call again to look for a card that wasn't there */
card_state_t board_card_state(void);
bool board_card_erase(void);	/* make a FAT32 card of it; everything on it is lost */
uint64_t board_card_size_mb(void);
uint64_t board_card_free_mb(void);
const char *board_card_format_name(void);
bool board_lcd_init(void);
uint16_t *board_lcd_framebuffer(void);	/* panel layout, RGB565, PSRAM */
void board_lcd_flush(int first_row, int last_row);	/* write cached rows back for scanout */
void board_backlight(int percent);
void board_backlight_fraction(float duty);	/* 0..1 of full PWM */

/* The speaker runs at 22050 Hz: the ES8311 has no clock setting for the
 * Mac's own 22254.5 Hz. Mac sound plays 0.9% slow, which nobody can hear. */
#define BOARD_AUDIO_RATE 22050
bool board_audio_init(void);
void board_audio_write(const int16_t *stereo, int frames);
void board_audio_volume(int percent);

#ifdef __cplusplus
}
#endif
