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

void settings_load(settings_t *s)
{
	memset(s, 0, sizeof(*s));
	strcpy(s->chime, "StartupMacII");
	s->dim_on = true;
	s->dim_from = 22 * 60;
	s->dim_until = 7 * 60;
	s->dim_level = 20;
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
	size_t n = sizeof(s->chime);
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

bool settings_save(const settings_t *s)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok = nvs_set_str(h, "chime", s->chime) == ESP_OK && nvs_set_str(h, "tz_name", s->tz_name) == ESP_OK &&
	          nvs_set_u8(h, "dim_on", s->dim_on) == ESP_OK && nvs_set_u16(h, "dim_from", s->dim_from) == ESP_OK &&
	          nvs_set_u16(h, "dim_until", s->dim_until) == ESP_OK && nvs_set_u8(h, "dim_level", s->dim_level) == ESP_OK &&
	          nvs_set_u8(h, "saved", 1) == ESP_OK && nvs_commit(h) == ESP_OK;
	nvs_close(h);
	const char *rule = settings_tz_rule(s->tz_name);
	if (ok && rule) net_set_timezone(rule);
	dim_changed = true;
	ESP_LOGI(TAG, "saved: chime %s, zone %s, dimming %s %02d:%02d-%02d:%02d at %d%%", s->chime[0] ? s->chime : "none",
	         s->tz_name, s->dim_on ? "on" : "off", s->dim_from / 60, s->dim_from % 60, s->dim_until / 60,
	         s->dim_until % 60, s->dim_level);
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

/* ---------------------------------------------------------------- night dimming */

static bool in_window(int now, int from, int until)
{
	if (from == until) return false;
	return from < until ? (now >= from && now < until) : (now >= from || now < until);
}

static void dimmer_task(void *arg)
{
	int was = -1;	/* -1 unknown, 0 day, 1 night */
	int day_level = -1;
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(dim_changed ? 100 : 15000));
		if (!net_clock_set()) continue;
		settings_t s;
		settings_load(&s);
		time_t t = time(NULL);
		struct tm local;
		localtime_r(&t, &local);
		int now = local.tm_hour * 60 + local.tm_min;
		int night = s.saved && s.dim_on && in_window(now, s.dim_from, s.dim_until);
		if (dim_changed && !night && was == 1 && day_level >= 0) {
			board_controls_set_level(day_level);	/* dimming was turned off or moved */
			was = 0;
		}
		dim_changed = false;
		/* Act only when night starts or ends, so the dial wins in between */
		if (night == was) continue;
		if (night) {
			day_level = board_controls_level();
			if (day_level > s.dim_level) board_controls_set_level(s.dim_level);
			ESP_LOGI(TAG, "night: dimming to %d%%", s.dim_level);
		} else if (was == 1 && day_level >= 0) {
			board_controls_set_level(day_level);
			ESP_LOGI(TAG, "morning: back to %d%%", day_level);
		}
		was = night;
	}
}

void settings_start_dimmer(void)
{
	xTaskCreatePinnedToCore(dimmer_task, "dimmer", 3072, NULL, 3, NULL, 0);
}
