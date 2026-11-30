/*
 * settings.h - the owner's settings: the Mini's name, startup chime, time zone,
 * night dimming
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Night dimming can start at sunset and end at sunrise, at the time zone's
 * place: these stand for them in dim_from and dim_until */
#define DIM_SUNSET (24 * 60)
#define DIM_SUNRISE (24 * 60 + 1)

#define SETTINGS_NAME_DEFAULT "macintosh-mini"
#define SETTINGS_NAME_MAX 32	/* what a router takes; .local names may be longer */

typedef struct {
	char hostname[64];	/* the Mini's name on the network: its page is at hostname.local */
	char chime[40];	/* file name without .wav ("StartupMacII"), or "" for none */
	char tz_name[48];	/* "America/New_York" */
	bool dim_on;
	int dim_from, dim_until;	/* minutes after midnight, or DIM_SUNSET and DIM_SUNRISE */
	int dim_level;	/* brightness while dimmed, 0-100; 0 turns the screen off */
	bool saved;	/* false until the owner has saved them once */
} settings_t;

typedef struct {
	const char *name, *year, *file;
} chime_t;
extern const chime_t settings_chimes[];	/* ends with a NULL name */

void settings_load(settings_t *s);
bool settings_save(const settings_t *s);	/* also applies the time zone and dimming */
/* Makes a name the owner typed into a host name, in place: no spaces at the
 * ends, lower case, other spaces and underscores as hyphens. False if it still
 * isn't one (empty, over SETTINGS_NAME_MAX, other characters, or a hyphen at
 * either end). */
bool settings_hostname_clean(char *name);
const char *settings_tz_rule(const char *tz_name);	/* POSIX rule, or NULL if unknown */
int settings_tz_count(void);	/* the zones the Mini knows, in alphabetical order */
const char *settings_tz_name(int i);	/* "America/New_York", or NULL past the end */
int settings_tz_index(const char *tz_name);	/* -1 if unknown */
bool settings_set_timezone(const char *tz_name);	/* the phone's zone, before settings are saved */
bool settings_tz_has_place(const char *tz_name);	/* so sunset and sunrise can be worked out */
/* Tonight's sunset and tomorrow's sunrise at the zone's place, in local minutes
 * after midnight; false (and -1s) when the zone has no place, the clock isn't
 * set yet, or the sun doesn't set or rise there that day */
bool settings_sun_times(const char *tz_name, int *sunset, int *sunrise);

/* The chime to play at start-up: the chosen one, or the card's own chime.wav if
 * settings were never saved. If the chosen chime isn't on the card, wait
 * downloads it now (NULL and why if that can't be done); otherwise it downloads
 * in the background once Wi-Fi is up, for the next start, and this returns NULL. */
const char *settings_chime_path(char *path, size_t size, bool wait, char *why, size_t why_size);
bool settings_fetch_chime(const char *file, char *why, size_t why_size);

void settings_start_dimmer(void);	/* dims and brightens on schedule */

#ifdef __cplusplus
}
#endif
