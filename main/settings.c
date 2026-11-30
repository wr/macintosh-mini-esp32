/*
 * settings.c - the owner's settings: startup chime, time zone, night dimming
 *
 * Kept in the board's flash (NVS), so they survive a new card. Chimes come
 * from the Macintosh Mini repository (emulators/chimes) the first time
 * they're needed and are kept on the card in /chimes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "settings.h"
#include "board.h"
#include "board_controls.h"
#include "downloads.h"
#include "net.h"
#include "tz_zones.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/lock.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "settings";
#define NVS_NS "settings"
#define CHIME_URL "https://raw.githubusercontent.com/wr/macintosh-mini/main/emulators/chimes/"

const chime_t settings_chimes[] = {
	{"Macintosh I", "1984", "StartupMacI"},
	{"Macintosh II", "1987", "StartupMacII"},
	{"Macintosh LC", "1990", "StartupMacLC"},
	{"Quadra", "1991", "StartupMacQuadra"},
	{"Quadra AV", "1993", "StartupMacQuadraAV"},
	{"Power Mac", "1994", "StartupPowerMac"},
	{"Power Mac PCI", "", "StartupPowerMacCard"},
	{"Twentieth Anniversary", "1997", "StartupTwentiethAnniversaryMac"},
	{NULL, NULL, NULL},
};

static volatile bool dim_changed;

bool settings_hostname_clean(char *name)
{
	char *p = name;
	while (*p == ' ') p++;
	memmove(name, p, strlen(p) + 1);
	size_t n = strlen(name);
	while (n && name[n - 1] == ' ') name[--n] = 0;
	if (n == 0 || n > SETTINGS_NAME_MAX) return false;
	for (size_t i = 0; i < n; i++) {
		char c = name[i];
		if (c == ' ' || c == '_') c = '-';
		else if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
		else if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-') return false;
		name[i] = c;
	}
	return name[0] != '-' && name[n - 1] != '-';
}

void settings_load(settings_t *s)
{
	memset(s, 0, sizeof(*s));
	strcpy(s->hostname, SETTINGS_NAME_DEFAULT);
	strcpy(s->chime, "StartupMacII");
	s->dim_on = true;
	s->dim_from = 22 * 60;
	s->dim_until = 7 * 60;
	s->dim_level = 20;
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
	size_t n = sizeof(s->hostname);
	if (nvs_get_str(h, "hostname", s->hostname, &n) != ESP_OK || !settings_hostname_clean(s->hostname))
		strcpy(s->hostname, SETTINGS_NAME_DEFAULT);
	n = sizeof(s->chime);
	nvs_get_str(h, "chime", s->chime, &n);
	n = sizeof(s->tz_name);
	nvs_get_str(h, "tz_name", s->tz_name, &n);
	uint8_t u8;
	uint16_t u16;
	if (nvs_get_u8(h, "dim_on", &u8) == ESP_OK) s->dim_on = u8;
	if (nvs_get_u16(h, "dim_from", &u16) == ESP_OK) s->dim_from = u16;
	if (nvs_get_u16(h, "dim_until", &u16) == ESP_OK) s->dim_until = u16;
	if (nvs_get_u8(h, "dim_level", &u8) == ESP_OK) s->dim_level = u8;
	if (nvs_get_u8(h, "saved", &u8) == ESP_OK) s->saved = u8;
	nvs_close(h);
	if (s->dim_from >= 24 * 60 && s->dim_from != DIM_SUNSET) s->dim_from = 22 * 60;
	if (s->dim_until >= 24 * 60 && s->dim_until != DIM_SUNRISE) s->dim_until = 7 * 60;
	if (s->dim_level > 100) s->dim_level = 20;
}

const char *settings_tz_rule(const char *tz_name)
{
	for (size_t i = 0; i < sizeof(tz_zones) / sizeof(tz_zones[0]); i++)
		if (strcmp(tz_zones[i][0], tz_name) == 0) return tz_zones[i][1];
	return NULL;
}

int settings_tz_count(void)
{
	return sizeof(tz_zones) / sizeof(tz_zones[0]);
}

const char *settings_tz_name(int i)
{
	return i >= 0 && i < settings_tz_count() ? tz_zones[i][0] : NULL;
}

int settings_tz_index(const char *tz_name)
{
	for (int i = 0; i < settings_tz_count(); i++)
		if (strcmp(tz_zones[i][0], tz_name) == 0) return i;
	return -1;
}

/* "22:00", "sunset" or "sunrise", for the log */
static const char *dim_time(int t, char *out, size_t size)
{
	if (t == DIM_SUNSET) return "sunset";
	if (t == DIM_SUNRISE) return "sunrise";
	snprintf(out, size, "%02d:%02d", t / 60 % 24, t % 60);
	return out;
}

bool settings_save(const settings_t *s)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok = nvs_set_str(h, "hostname", s->hostname) == ESP_OK &&
	          nvs_set_str(h, "chime", s->chime) == ESP_OK && nvs_set_str(h, "tz_name", s->tz_name) == ESP_OK &&
	          nvs_set_u8(h, "dim_on", s->dim_on) == ESP_OK && nvs_set_u16(h, "dim_from", s->dim_from) == ESP_OK &&
	          nvs_set_u16(h, "dim_until", s->dim_until) == ESP_OK && nvs_set_u8(h, "dim_level", s->dim_level) == ESP_OK &&
	          nvs_set_u8(h, "saved", 1) == ESP_OK && nvs_commit(h) == ESP_OK;
	nvs_close(h);
	const char *rule = settings_tz_rule(s->tz_name);
	if (ok && rule) net_set_timezone(rule);
	dim_changed = true;
	char from[8], until[8];
	ESP_LOGI(TAG, "saved: chime %s, zone %s, dimming %s %s-%s at %d%%", s->chime[0] ? s->chime : "none", s->tz_name,
	         s->dim_on ? "on" : "off", dim_time(s->dim_from, from, sizeof(from)),
	         dim_time(s->dim_until, until, sizeof(until)), s->dim_level);
	return ok;
}

bool settings_set_timezone(const char *tz_name)
{
	const char *rule = settings_tz_rule(tz_name);
	if (!rule) return false;
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
		nvs_set_str(h, "tz_name", tz_name);
		nvs_commit(h);
		nvs_close(h);
	}
	return net_set_timezone(rule);
}

/* ---------------------------------------------------------------- chimes */

static void chime_file(char *path, size_t size, const char *file)
{
	snprintf(path, size, "%s/chimes/%s.wav", BOARD_CARD_DIR, file);
}

static bool on_card(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && st.st_size > 44;	/* more than a WAV header */
}

bool settings_fetch_chime(const char *file, char *why, size_t why_size)
{
	/* The settings page, the USB link and the start-up fetch can all ask at
	 * once; one download at a time, and the rest find the file on the card */
	static _lock_t lock;
	bool known = false;
	for (int i = 0; settings_chimes[i].name; i++) known |= strcmp(settings_chimes[i].file, file) == 0;
	if (!known) {
		snprintf(why, why_size, "There's no chime by that name.");
		return false;
	}
	char path[96], url[160];
	chime_file(path, sizeof(path), file);
	_lock_acquire(&lock);
	bool ok = on_card(path);
	if (!ok) {
		mkdir(BOARD_CARD_DIR "/chimes", 0755);
		snprintf(url, sizeof(url), CHIME_URL "%s.wav", file);
		ok = download_to_file(url, path, why, why_size);
	}
	_lock_release(&lock);
	return ok;
}

static void fetch_task(void *arg)
{
	/* Give the radio up to ten minutes to join */
	char *file = (char *)arg, why[120] = "";
	for (int i = 0; i < 120 && !net_connected(); i++) vTaskDelay(pdMS_TO_TICKS(5000));
	if (!net_connected()) ESP_LOGW(TAG, "%s.wav: no Wi-Fi to download it", file);
	else if (settings_fetch_chime(file, why, sizeof(why))) ESP_LOGI(TAG, "%s.wav downloaded; it plays from the next start", file);
	else ESP_LOGW(TAG, "%s.wav didn't download: %s", file, why);
	free(file);
	vTaskDelete(NULL);
}

const char *settings_chime_path(char *path, size_t size, bool wait, char *why, size_t why_size)
{
	char none[1];
	if (!why) why = none, why_size = sizeof(none);
	why[0] = 0;
	settings_t s;
	settings_load(&s);
	if (!s.saved) {
		/* Cards set up by hand before there were settings: play their chime.wav */
		snprintf(path, size, "%s/chime.wav", BOARD_CARD_DIR);
		if (on_card(path)) return path;
	}
	if (!s.chime[0]) {
		snprintf(why, why_size, "No startup chime is chosen.");
		return NULL;
	}
	chime_file(path, size, s.chime);
	if (on_card(path)) return path;
	if (wait) {
		char got[120] = "";
		if (!net_connected()) snprintf(why, why_size, "%s isn't on the card and there's no Wi-Fi to download it.", path);
		else if (settings_fetch_chime(s.chime, got, sizeof(got))) return path;
		else snprintf(why, why_size, "%s didn't download: %s", path, got);
		return NULL;
	}
	if (!net_has_saved_network()) {
		ESP_LOGW(TAG, "startup chime %s isn't on the card, and there's no Wi-Fi to download it", path);
		return NULL;
	}
	ESP_LOGW(TAG, "startup chime %s isn't on the card; downloading it for the next start", path);
	char *file = strdup(s.chime);
	if (!file || xTaskCreatePinnedToCore(fetch_task, "chime", 12288, file, 2, NULL, 0) != pdPASS) free(file);
	return NULL;
}

/* ---------------------------------------------------------------- sunset and sunrise */

/* The zone's place from tz_zones.h, in degrees */
static bool tz_place(const char *tz_name, double *lat, double *lon)
{
	int i = settings_tz_index(tz_name);
	if (i < 0 || tz_places[i][0] == TZ_NO_PLACE) return false;
	*lat = tz_places[i][0] / 100.0;
	*lon = tz_places[i][1] / 100.0;
	return true;
}

bool settings_tz_has_place(const char *tz_name)
{
	double lat, lon;
	return tz_place(tz_name, &lat, &lon);
}

/* Days from 1970-01-01 to a date (Howard Hinnant's days_from_civil) */
static long days_from_civil(int y, int m, int d)
{
	y -= m <= 2;
	long era = (y >= 0 ? y : y - 399) / 400;
	long yoe = y - era * 400;
	long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

#define J2000 946728000L	/* 2000-01-01 12:00 UTC */

/* Sunrise and sunset on a day (days after 2000-01-01), as days after J2000.
 * The sunrise equation with NOAA's corrections, as the Pi build works it out
 * (maclock-build/brightness_control.py): good to a couple of minutes. False
 * when the sun doesn't cross the horizon that day. */
static bool sun_events(double lat, double lon, long day, double *rise, double *set)
{
	const double rad = M_PI / 180;
	double n = day - lon / 360;
	double m = fmod(357.5291 + 0.98560028 * n, 360);
	double c = 1.9148 * sin(m * rad) + 0.0200 * sin(2 * m * rad) + 0.0003 * sin(3 * m * rad);
	double l = fmod(m + c + 180 + 102.9372, 360);
	double transit = n + 0.0053 * sin(m * rad) - 0.0069 * sin(2 * l * rad);
	double decl = asin(sin(l * rad) * sin(23.4397 * rad));
	/* -0.833 degrees: the sun's upper edge at the horizon, through the air */
	double cos_h = (sin(-0.833 * rad) - sin(lat * rad) * sin(decl)) / (cos(lat * rad) * cos(decl));
	if (cos_h < -1 || cos_h > 1) return false;
	double half = acos(cos_h) / rad / 360;
	*rise = transit - half;
	*set = transit + half;
	return true;
}

/* Sunset (or sunrise) on today + offset, in local minutes after midnight, or -1 */
static int sun_minutes(const char *tz_name, bool sunset, int offset)
{
	double lat, lon, rise, set;
	if (!net_clock_set() || !tz_place(tz_name, &lat, &lon)) return -1;
	time_t now = time(NULL);
	struct tm local;
	localtime_r(&now, &local);
	long day = days_from_civil(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday) - 10957 + offset;
	if (!sun_events(lat, lon, day, &rise, &set)) return -1;
	time_t t = J2000 + (time_t)llround((sunset ? set : rise) * 86400);
	localtime_r(&t, &local);
	return local.tm_hour * 60 + local.tm_min;
}

bool settings_sun_times(const char *tz_name, int *sunset, int *sunrise)
{
	*sunset = sun_minutes(tz_name, true, 0);
	*sunrise = sun_minutes(tz_name, false, 1);
	return *sunset >= 0 && *sunrise >= 0;
}

/* ---------------------------------------------------------------- night dimming */

static bool in_window(int now, int from, int until)
{
	if (from == until) return false;
	return from < until ? (now >= from && now < until) : (now >= from || now < until);
}

/* A dimming time as today's clock time. Where sunset and sunrise aren't known
 * (no place for the zone, or the sun stays up or down all day), 19:00 and 07:00. */
static int clock_time(int t, const char *tz_name)
{
	if (t == DIM_SUNSET) return (t = sun_minutes(tz_name, true, 0)) >= 0 ? t : 19 * 60;
	if (t == DIM_SUNRISE) return (t = sun_minutes(tz_name, false, 0)) >= 0 ? t : 7 * 60;
	return t;
}

/* Night starts: down to how dim, if the screen is brighter. Morning: back to
 * the level from before. In between the dial wins, so the schedule acts only
 * when the window starts or ends, or when how dim changes at night. Switched
 * on at night with how dim at off, the screen stays on until the next night,
 * as if the dial had been turned: dark seconds after start-up looks broken. */
static void dimmer_task(void *arg)
{
	int was = -1;	/* -1 unknown, 0 day, 1 night */
	int day_level = -1;
	int applied = -1;	/* the how-dim level the schedule last went to */
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(dim_changed ? 100 : 15000));
		if (!net_clock_set()) continue;
		settings_t s;
		settings_load(&s);
		time_t t = time(NULL);
		struct tm local;
		localtime_r(&t, &local);
		int now = local.tm_hour * 60 + local.tm_min;
		int night = s.saved && s.dim_on &&
		            in_window(now, clock_time(s.dim_from, s.tz_name), clock_time(s.dim_until, s.tz_name));
		if (dim_changed && !night && was == 1 && day_level >= 0) {
			board_controls_set_level(day_level);	/* dimming was turned off or moved */
			was = 0;
		}
		dim_changed = false;
		if (night && was == 1 && s.dim_level != applied) {
			if (board_controls_level() > s.dim_level) board_controls_set_level(s.dim_level);
			applied = s.dim_level;
			ESP_LOGI(TAG, "night: how dim is now %d%%", s.dim_level);
		}
		if (night == was) continue;
		if (night) {
			day_level = board_controls_level();
			if (day_level > s.dim_level && !(was == -1 && s.dim_level == 0)) board_controls_set_level(s.dim_level);
			applied = s.dim_level;
			ESP_LOGI(TAG, "night: dimming to %d%%%s", s.dim_level, was == -1 && s.dim_level == 0 ? " (not at start-up)" : "");
		} else if (was == 1 && day_level >= 0) {
			board_controls_set_level(day_level);
			ESP_LOGI(TAG, "morning: back to %d%%", day_level);
		}
		was = night;
	}
}

void settings_start_dimmer(void)
{
	xTaskCreatePinnedToCore(dimmer_task, "dimmer", 4096, NULL, 3, NULL, 0);	/* room for the sun's trigonometry */
}
