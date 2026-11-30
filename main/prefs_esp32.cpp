/*
 * prefs_esp32.cpp - settings file on the memory card
 *
 * The file uses Basilisk II's own prefs format, one "name value" per line,
 * so a Mini owner can copy settings over from the Pi build.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "prefs.h"
#include "board.h"

prefs_desc platform_prefs_items[] = {
	{"tzoffset", TYPE_INT32, false, "seconds added to UTC for the Mac's clock"},
	{"idlewait", TYPE_BOOLEAN, false, "sleep when idle"},
	{NULL, TYPE_END, false, NULL}
};

static char prefs_path[96];

void LoadPrefs(const char *vmdir)
{
	(void)vmdir;
	snprintf(prefs_path, sizeof(prefs_path), "%s/prefs", BOARD_CARD_DIR);
	FILE *f = fopen(prefs_path, "r");
	if (f) {
		LoadPrefsFromStream(f);
		fclose(f);
	}
}

void SavePrefs(void)
{
	FILE *f = fopen(prefs_path, "w");
	if (f) {
		SavePrefsToStream(f);
		fclose(f);
	}
}

void AddPlatformPrefsDefaults(void)
{
	PrefsReplaceString("rom", BOARD_CARD_DIR "/ROM");
	PrefsReplaceInt32("ramsize", 24 * 1024 * 1024);
	PrefsReplaceInt32("modelid", 14);   /* Quadra 900, as on the Pi build */
	PrefsReplaceInt32("cpu", 4);
	PrefsReplaceBool("fpu", true);
	PrefsReplaceInt32("frameskip", 0);
	PrefsReplaceString("screen", "win/640/480");
	PrefsReplaceBool("nosound", false);
	PrefsReplaceBool("nocdrom", true);
	PrefsReplaceInt32("tzoffset", 0);
	PrefsReplaceBool("idlewait", true);	/* the 68k sleeps while Mac OS is idle (timer_esp32.cpp) */
	PrefsReplaceBool("udptunnel", true);	/* AppleTalk over Wi-Fi, as on the Pi build */
	PrefsReplaceInt32("udpport", 6066);
	PrefsReplaceBool("udpappletalkonly", true);	/* and the internet through slirp (ether_esp32.cpp) */
}
