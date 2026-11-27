/*
 * mac_link.c - the Mini's status and settings for software in Mac OS
 *
 * The Mini Status extension asks for these through the Mac's modem port (see
 * serial_esp32.cpp) every couple of seconds.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "mac_link.h"
#include "net.h"
#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "mac_link";

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static mac_link_state_t state = {.battery = -1};
static int want_chime = -1, want_dim = -1;	/* changes not saved yet; under lock */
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
	taskENTER_CRITICAL(&lock);
	/* A change that arrived meanwhile shows until it's saved */
	if (want_chime >= 0) s.chime = state.chime;
	if (want_dim >= 0) s.dim_on = state.dim_on;
	state = s;
	taskEXIT_CRITICAL(&lock);
}

static void save_changes(void)
{
	taskENTER_CRITICAL(&lock);
	int chime = want_chime, dim = want_dim;
	taskEXIT_CRITICAL(&lock);
	if (chime < 0 && dim < 0) return;
	settings_t s;
	settings_load(&s);
	if (chime >= 0) strlcpy(s.chime, chime ? settings_chimes[chime - 1].file : "", sizeof(s.chime));
	if (dim >= 0) s.dim_on = dim;
	ESP_LOGI(TAG, "from Mac OS: chime %s, dimming %s", s.chime[0] ? s.chime : "none", s.dim_on ? "on" : "off");
	if (!settings_save(&s)) ESP_LOGW(TAG, "settings didn't save");
	taskENTER_CRITICAL(&lock);
	if (want_chime == chime) want_chime = -1;
	if (want_dim == dim) want_dim = -1;
	taskEXIT_CRITICAL(&lock);
	/* Starts a download if the chime isn't on the card yet */
	char path[96];
	if (chime > 0) settings_chime_path(path, sizeof(path), false, NULL, 0);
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

void mac_link_set_chime(int chime)
{
	if (chime < 0 || chime > mac_link_chime_count()) return;
	taskENTER_CRITICAL(&lock);
	want_chime = state.chime = chime;
	taskEXIT_CRITICAL(&lock);
	if (worker) xTaskNotifyGive(worker);
}

void mac_link_set_dim(bool on)
{
	taskENTER_CRITICAL(&lock);
	want_dim = state.dim_on = on;
	taskEXIT_CRITICAL(&lock);
	if (worker) xTaskNotifyGive(worker);
}
