/*
 * setup_img.h - image and bitmap-font types for the setup screen's data
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once
#include <stdint.h>

/* An image: palette indices, row by row; index 0 is transparent. */
typedef struct {
	int w, h;
	const uint8_t *px;
	const uint16_t *pal;	/* RGB565 as the panel shows it */
} setup_img_t;

/* A bitmap font indexed by Mac Roman code. Glyph rows are 1 bit a pixel,
 * leftmost in the top bit, (w + 7) / 8 bytes a row; yoff is the top row's
 * offset from the baseline. */
typedef struct {
	int8_t adv, xoff, yoff;
	uint8_t w, h;
	uint16_t bits;	/* offset into the font's bits */
} setup_glyph_t;

typedef struct {
	const setup_glyph_t *g;	/* 256 entries */
	const uint8_t *bits;
	int ascent, descent;
} setup_mfont_t;
