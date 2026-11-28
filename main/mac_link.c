/*
 * mac_link.c - the Mini's status and settings for software in Mac OS
 *
 * The Mini Status extension and the Macintosh Mini control panel ask for these
 * through the Mac's modem port (see serial_esp32.cpp) every couple of seconds.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "mac_link.h"
#include "audio_esp32.h"
#include "board.h"
#include "net.h"
#include "settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mac_link";

/* Changes from Mac OS not saved yet */
enum { CHANGED_CHIME = 1, CHANGED_DIM = 2, CHANGED_TIMES = 4, CHANGED_LEVEL = 8, CHANGED_TZ = 16 };

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static mac_link_state_t state = {.battery = -1, .tz = -1};	/* under lock */
static unsigned changed, changes;	/* under lock; changes counts calls, to see one that came in while saving */
static volatile bool playing;
static TaskHandle_t worker;

int mac_link_chime_count(void)
{
	int n = 0;
	while (settings_chimes[n].name) n++;
	return n;
}

void mac_link_chime_name(int chime, char *out, size_t size)
{
	if (chime < 1 || chime > mac_link_chime_count()) {
		snprintf(out, size, "None");
		return;
	}
	const chime_t *c = &settings_chimes[chime - 1];
	if (c->year[0]) snprintf(out, size, "%s (%s)", c->name, c->year);
	else snprintf(out, size, "%s", c->name);
}

static int chime_number(const char *file)
{
	for (int i = 0; file[0] && settings_chimes[i].name; i++)
		if (strcmp(settings_chimes[i].file, file) == 0) return i + 1;
	return 0;
}

static void refresh(void)
{
	mac_link_state_t s = {0};
	s.wifi = net_signal(s.ssid, sizeof(s.ssid), &s.rssi);
	const char *ip = net_ip();
	if (s.wifi && ip) strlcpy(s.ip, ip, sizeof(s.ip));
	s.battery = 82;
	s.battery_made_up = true;
	settings_t set;
	settings_load(&set);
	s.chime = chime_number(set.chime);
	s.dim_on = set.saved && set.dim_on;	/* the dimmer ignores settings never saved */
	s.dim_from = set.dim_from;
	s.dim_until = set.dim_until;
	s.dim_level = set.dim_level;
	s.tz = settings_tz_index(set.tz_name);
	s.tz_has_place = settings_tz_has_place(set.tz_name);
	settings_sun_times(set.tz_name, &s.sunset, &s.sunrise);
	taskENTER_CRITICAL(&lock);
	/* A change that arrived meanwhile shows until it's saved */
	if (changed & CHANGED_CHIME) s.chime = state.chime;
	if (changed & CHANGED_DIM) s.dim_on = state.dim_on;
	if (changed & CHANGED_TIMES) s.dim_from = state.dim_from, s.dim_until = state.dim_until;
	if (changed & CHANGED_LEVEL) s.dim_level = state.dim_level;
	if (changed & CHANGED_TZ) s.tz = state.tz, s.tz_has_place = state.tz_has_place;
	state = s;
	taskEXIT_CRITICAL(&lock);
}

static void save_changes(void)
{
	taskENTER_CRITICAL(&lock);
	unsigned what = changed, seen = changes;
	mac_link_state_t want = state;
	taskEXIT_CRITICAL(&lock);
	if (!what) return;
	settings_t s;
	settings_load(&s);
	/* Never-saved settings showed dimming off (the dimmer ignores them): saving
	 * them shouldn't turn on the default */
	if (!s.saved && !(what & CHANGED_DIM)) s.dim_on = false;
	if (what & CHANGED_CHIME) strlcpy(s.chime, want.chime ? settings_chimes[want.chime - 1].file : "", sizeof(s.chime));
	if (what & CHANGED_DIM) s.dim_on = want.dim_on;
	if (what & CHANGED_TIMES) s.dim_from = want.dim_from, s.dim_until = want.dim_until;
	if (what & CHANGED_LEVEL) s.dim_level = want.dim_level;
	if ((what & CHANGED_TZ) && settings_tz_name(want.tz)) strlcpy(s.tz_name, settings_tz_name(want.tz), sizeof(s.tz_name));
	ESP_LOGI(TAG, "settings from Mac OS");
	if (!settings_save(&s)) ESP_LOGW(TAG, "settings didn't save");
	taskENTER_CRITICAL(&lock);
	if (changes == seen) changed = 0;	/* otherwise save again, with the newer ones */
	taskEXIT_CRITICAL(&lock);
	/* Starts a download if the chime isn't on the card yet */
	char path[96];
	if ((what & CHANGED_CHIME) && want.chime > 0) settings_chime_path(path, sizeof(path), false, NULL, 0);
}

/* Downloading a chime over HTTPS needs a bigger stack than the worker's, as
 * for the control link's chime command */
static void play_task(void *arg)
{
	int chime = (int)(intptr_t)arg;
	const char *file = settings_chimes[chime - 1].file;
	char why[120] = "", path[96];
	if (settings_fetch_chime(file, why, sizeof(why))) {
		snprintf(path, sizeof(path), "%s/chimes/%s.wav", BOARD_CARD_DIR, file);
		audio_play_chime(path);
	} else {
		ESP_LOGW(TAG, "can't play %s: %s", file, why);
	}
	playing = false;
	vTaskDelete(NULL);
}

static void worker_task(void *arg)
{
	for (;;) {
		save_changes();
		refresh();
		ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5000));
	}
}

void mac_link_start(void)
{
	xTaskCreatePinnedToCore(worker_task, "mac_link", 4096, NULL, 2, &worker, 0);
}

void mac_link_get(mac_link_state_t *out)
{
	taskENTER_CRITICAL(&lock);
	*out = state;
	taskEXIT_CRITICAL(&lock);
}

/* Called from the 68k task: only notes the change, for the worker to save */
#define CHANGE(what, assign)                     \
	do {                                     \
		taskENTER_CRITICAL(&lock);       \
		assign;                          \
		changed |= (what);               \
		changes++;                       \
		taskEXIT_CRITICAL(&lock);        \
		if (worker) xTaskNotifyGive(worker); \
	} while (0)

void mac_link_set_chime(int chime)
{
	if (chime < 0 || chime > mac_link_chime_count()) return;
	CHANGE(CHANGED_CHIME, state.chime = chime);
}

void mac_link_set_dim(bool on)
{
	CHANGE(CHANGED_DIM, state.dim_on = on);
}

void mac_link_set_dim_times(int from, int until)
{
	if (from < 0 || (from >= 24 * 60 && from != DIM_SUNSET) || until < 0 || (until >= 24 * 60 && until != DIM_SUNRISE)) return;
	CHANGE(CHANGED_TIMES, (state.dim_from = from, state.dim_until = until));
}

void mac_link_set_dim_level(int level)
{
	if (level < 0 || level > 100) return;
	CHANGE(CHANGED_LEVEL, state.dim_level = level);
}

void mac_link_set_tz(int tz)
{
	if (!settings_tz_name(tz)) return;
	bool place = settings_tz_has_place(settings_tz_name(tz));
	CHANGE(CHANGED_TZ, (state.tz = tz, state.tz_has_place = place));
}

void mac_link_play_chime(int chime)
{
	if (chime < 1 || chime > mac_link_chime_count() || playing) return;
	playing = true;
	if (xTaskCreatePinnedToCore(play_task, "mac_chime", 12288, (void *)(intptr_t)chime, 2, NULL, 0) != pdPASS) playing = false;
}
