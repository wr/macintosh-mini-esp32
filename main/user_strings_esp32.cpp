/*
 * user_strings_esp32.cpp - platform strings
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "user_strings.h"

user_string_def platform_strings[] = {
	{STR_NO_SD_CARD_ERR, "No memory card found. Insert a FAT32 card with the ROM and disk."},
	{STR_NO_PSRAM_ERR, "Not enough PSRAM for the Mac's memory."},
	{-1, NULL}
};

static const char *get_string(int num, user_string_def *table)
{
	for (int i = 0; table[i].num >= 0; i++)
		if (table[i].num == num)
			return table[i].str;
	return NULL;
}

const char *GetString(int num)
{
	const char *s = get_string(num, platform_strings);
	if (!s) s = get_string(num, common_strings);
	return s ? s : "";
}
