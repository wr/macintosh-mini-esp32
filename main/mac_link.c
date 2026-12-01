/*
 * mac_link.c - the Mini's status and settings for software in Mac OS
 *
 * The Mini Status extension and the Macintosh Mini control panel ask for these
 * through the Mac's modem port (see serial_esp32.cpp) every couple of seconds.
 * Restart goes through here too, to ask Mac OS first (see mac_link.h).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "mac_link.h"
#include "audio_esp32.h"
#include "board.h"
#include "disks.h"
#include "net.h"
#include "settings.h"
#include "setup.h"
#include "web_auth.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mac_link";

/* Changes from Mac OS not saved yet */
enum { CHANGED_CHIME = 1, CHANGED_DIM = 2, CHANGED_TIMES = 4, CHANGED_LEVEL = 8, CHANGED_TZ = 16, CHANGED_NAME = 32, CHANGED_PASSWORD = 64 };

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
	strlcpy(s.hostname, set.hostname, sizeof(s.hostname));
	s.web_password = web_auth_on();
	taskENTER_CRITICAL(&lock);
	/* A change that arrived meanwhile shows until it's saved */
	if (changed & CHANGED_CHIME) s.chime = state.chime;
	if (changed & CHANGED_DIM) s.dim_on = state.dim_on;
	if (changed & CHANGED_TIMES) s.dim_from = state.dim_from, s.dim_until = state.dim_until;
	if (changed & CHANGED_LEVEL) s.dim_level = state.dim_level;
	if (changed & CHANGED_TZ) s.tz = state.tz, s.tz_has_place = state.tz_has_place;
	if (changed & CHANGED_NAME) strlcpy(s.hostname, state.hostname, sizeof(s.hostname));
	if (changed & CHANGED_PASSWORD) s.web_password = state.web_password;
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
	if (what & CHANGED_PASSWORD) {
		ESP_LOGI(TAG, "the web pages' password turned off from Mac OS");
		web_auth_set(NULL);
	}
	if (what == CHANGED_PASSWORD) {	/* it isn't one of the settings: nothing else to save */
		taskENTER_CRITICAL(&lock);
		if (changes == seen) changed = 0;
		taskEXIT_CRITICAL(&lock);
		return;
	}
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
	bool renamed = (what & CHANGED_NAME) && strcmp(s.hostname, want.hostname) != 0;
	if (what & CHANGED_NAME) strlcpy(s.hostname, want.hostname, sizeof(s.hostname));
	ESP_LOGI(TAG, "settings from Mac OS");
	if (!settings_save(&s)) ESP_LOGW(TAG, "settings didn't save");
	else if (renamed) setup_web_name(s.hostname);	/* answer to the new name, as a rename from the settings page does */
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

void mac_link_web_password_off(void)
{
	CHANGE(CHANGED_PASSWORD, state.web_password = false);
}

bool mac_link_set_name(const char *typed)
{
	char name[sizeof(state.hostname)];
	strlcpy(name, typed, sizeof(name));
	if (!settings_hostname_clean(name)) return false;
	CHANGE(CHANGED_NAME, strlcpy(state.hostname, name, sizeof(state.hostname)));
	return true;
}

void mac_link_play_chime(int chime)
{
	if (chime < 1 || chime > mac_link_chime_count() || playing) return;
	playing = true;
	if (xTaskCreatePinnedToCore(play_task, "mac_chime", 12288, (void *)(intptr_t)chime, 2, NULL, 0) != pdPASS) playing = false;
}

/* ---------------------------------------------------------------- restarting */

#define HEARD_MS 10000	/* Maclock Status asks every 2 s while an application is idle */
#define ANSWER_US (10 * 1000000LL)	/* how long Mac OS has to take a restart */
#define AGAIN_US (20 * 1000000LL)	/* pressed again this soon after Mac OS took it: restart at once */

enum { PRESSED = 1, TAKEN = 2, REFUSED = 4, MAC_RESET = 8 };
enum { IDLE, ASKED, RESTARTING };

static void (*restart_now)(void);
static TaskHandle_t restarter;
static volatile int restart_state = IDLE;
/* The last 'MS' from Maclock Status, in ms (32 bits, so the 68k task and core
 * 0 never see half of one); heard is false since the Mac started */
static volatile uint32_t heard_ms;
static volatile bool heard;
static volatile bool asked;
static volatile bool taken;	/* Mac OS took a restart since the Mac started */

static bool can_restart(void)
{
	return heard && (uint32_t)(esp_timer_get_time() / 1000) - heard_ms < HEARD_MS;
}

static void go_now(const char *why)
{
	ESP_LOGI(TAG, "restarting: %s", why);
	restart_now();	/* doesn't return */
}

static void restart_task(void *arg)
{
	int64_t since = 0;
	for (;;) {
		TickType_t wait = portMAX_DELAY;
		if (restart_state != IDLE) {
			int64_t left = since + (restart_state == ASKED ? ANSWER_US : AGAIN_US) - esp_timer_get_time();
			wait = left > 0 ? pdMS_TO_TICKS(left / 1000) + 1 : 0;
		}
		uint32_t got = 0;
		xTaskNotifyWait(0, UINT32_MAX, &got, wait);
		int64_t now = esp_timer_get_time();
		if (got & MAC_RESET) go_now("Mac OS has shut down");
		if ((got & REFUSED) && restart_state == ASKED) go_now("Mac OS can't restart");
		if ((got & TAKEN) && restart_state == ASKED) {
			ESP_LOGI(TAG, "Mac OS is restarting");
			restart_state = RESTARTING;
			taken = true;
			since = now;
		}
		/* Pressed again before Mac OS has answered (a quick second press of the
		 * button, say): it answers, or the Mini restarts, within 10 s anyway */
		if ((got & PRESSED) && restart_state != ASKED) {
			if (restart_state == RESTARTING) go_now("Restart again");
			if (!can_restart()) go_now("nothing in Mac OS to restart it");
			ESP_LOGI(TAG, "asking Mac OS to restart");
			asked = true;
			restart_state = ASKED;
			since = now;
		}
		if (restart_state == ASKED && now - since >= ANSWER_US) go_now("Mac OS didn't answer");
		if (restart_state == RESTARTING && now - since >= AGAIN_US) {
			/* An application's "Save changes?" was cancelled, say, or is still up:
			 * a restart after it still restarts the Mini (taken) */
			ESP_LOGI(TAG, "Mac OS hasn't restarted yet; Restart asks it again");
			restart_state = IDLE;
		}
	}
}

void mac_link_start_restarts(void (*fn)(void))
{
	restart_now = fn;
	xTaskCreatePinnedToCore(restart_task, "restart", 4096, NULL, 5, &restarter, 0);
}

void mac_link_restart(void)
{
	if (restarter) xTaskNotify(restarter, PRESSED, eSetBits);
	else if (restart_now) restart_now();
}

int mac_link_restart_mode(void)
{
	if (restart_state != IDLE) return MAC_RESTART_BUSY;
	return can_restart() ? MAC_RESTART_ASKS : MAC_RESTART_NOW;
}

void mac_link_heard_restarter(void)
{
	heard_ms = (uint32_t)(esp_timer_get_time() / 1000);
	heard = true;
}

bool mac_link_restart_asked(void)
{
	return asked;
}

/* ---------------------------------------------------------------- Mac OS's memory */

/* The last amounts, packed in one word (all << 16 | free, 64 KB units) so core 0
 * never reads one from one request and one from the next. Kept until the Mac
 * starts again: Maclock Status only asks while applications wait for events,
 * and it can't be taken out without a restart. */
#define STARTING_MS 90000	/* Mac OS has loaded its extensions by then */
#define ASKING_MS 30000	/* a Maclock Status that reports memory has done so this long after it first asked */
static volatile uint32_t mac_start_ms, status_ms, memory;	/* ms, as above */
static volatile bool status_heard, memory_heard;	/* since the Mac started */

void mac_link_heard_memory(unsigned all, unsigned free)
{
	if (!status_heard) {
		status_ms = (uint32_t)(esp_timer_get_time() / 1000);
		status_heard = true;
	}
	if (!all) return;	/* Maclock Setup, an older Maclock Status, or no Process Manager yet */
	memory = (all & 0xFFFF) << 16 | (free & 0xFFFF);
	memory_heard = true;
}

int mac_link_memory(uint64_t *all, uint64_t *free)
{
	uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
	if (memory_heard) {
		uint32_t m = memory;	/* the flag first: a restart clears it before the word */
		if (m >> 16) {
			*all = (uint64_t)(m >> 16) << 16;
			*free = (uint64_t)(m & 0xFFFF) << 16;
			if (*free > *all) *free = *all;
			return MAC_MEM_OK;
		}
	}
	if (status_heard) return now - status_ms < ASKING_MS ? MAC_MEM_STARTING : MAC_MEM_OLD;
	return now - mac_start_ms < STARTING_MS ? MAC_MEM_STARTING : MAC_MEM_NONE;
}

void mac_link_restarting(bool ok, int err, int where)
{
	if (!asked) return;
	asked = false;
	if (!ok) ESP_LOGW(TAG, "Mac OS can't restart: error %d at step %d", err, where);
	if (restarter) xTaskNotify(restarter, ok ? TAKEN : REFUSED, eSetBits);
}

/* Called at every Mac start, the first included. After a restart the Mini
 * asked Mac OS for, or with a disk marked to delete at restart, the Mini
 * restarts now (chime, a waiting update, the disk deleted): hold the Mac here
 * so it doesn't start Mac OS again meanwhile. Otherwise Special > Restart
 * restarts only Mac OS, as before. */
void mac_link_mac_reset(void)
{
	mac_start_ms = (uint32_t)(esp_timer_get_time() / 1000);
	status_heard = memory_heard = false;
	memory = 0;
	heard = false;
	asked = false;
	/* A disk marked before the Mac's first start waits for the next restart too */
	static bool mac_ran;
	bool again = mac_ran;
	mac_ran = true;
	if ((restart_state == IDLE && !taken && !(again && disks_marked_any())) || !restarter) return;
	xTaskNotify(restarter, MAC_RESET, eSetBits);
	vTaskSuspend(NULL);
}
