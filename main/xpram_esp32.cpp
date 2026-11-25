/*
 * xpram_esp32.cpp - parameter RAM kept in a file on the memory card
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "xpram.h"
#include "board.h"

static char xpram_path[96];

void LoadXPRAM(const char *vmdir)
{
	(void)vmdir;
	snprintf(xpram_path, sizeof(xpram_path), "%s/xpram", BOARD_CARD_DIR);
	FILE *f = fopen(xpram_path, "rb");
	if (f) {
		fread(XPRAM, 1, XPRAM_SIZE, f);
		fclose(f);
	}
}

void SaveXPRAM(void)
{
	FILE *f = fopen(xpram_path, "wb");
	if (f) {
		fwrite(XPRAM, 1, XPRAM_SIZE, f);
		fclose(f);
	}
}

void ZapPRAM(void)
{
	remove(xpram_path);
}
