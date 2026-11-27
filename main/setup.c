/*
 * setup.c - getting a Mini ready: card, Wi-Fi, ROM, Mac OS 8.1, settings
 *
 * The same steps as the Pi build's setup (macintosh-mini, maclock-build/
 * mac_setup.py): with no Wi-Fi saved, or after the left button is held for
 * 10 seconds, the Mini opens an open hotspot, "Macintosh Mini XXXX", and
 * shows its name and a QR code. A phone joining it lands on the setup page
 * and picks a network. Once the Mini is on that network, its screen shows a
 * new code for the ROM page, which a phone or computer opens on home Wi-Fi.
 * Mac OS 8.1 downloads from the Internet Archive meanwhile. When the ROM and
 * disk are in and settings are chosen, the Mac starts.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "setup.h"
#include "board.h"
#include "downloads.h"
#include "net.h"
#include "settings.h"
#include "setup_screen.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "setup";

setup_state_t setup_state;

/* ---------------------------------------------------------------- what's on the card */

static bool has_suffix(const char *name, const char *suffix)
{
	size_t n = strlen(name), s = strlen(suffix);
	return n >= s && strcasecmp(name + n - s, suffix) == 0;
}

static bool card_has(bool (*match)(const char *name, off_t size))
{
	DIR *dir = opendir(BOARD_CARD_DIR);
	if (!dir) return false;
	bool found = false;
	struct dirent *e;
	char path[300];
	while (!found && (e = readdir(dir))) {
		if (e->d_name[0] == '.') continue;
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, e->d_name);
		struct stat st;
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) found = match(e->d_name, st.st_size);
	}
	closedir(dir);
	return found;
}

static bool is_rom(const char *name, off_t size)
{
	return (strcasecmp(name, "ROM") == 0 || has_suffix(name, ".rom")) && (size == 512 * 1024 || size == 1024 * 1024);
}

static bool is_disk(const char *name, off_t size)
{
	return (has_suffix(name, ".hda") || has_suffix(name, ".dsk") || has_suffix(name, ".img")) && size >= 20 * 1024 * 1024;
}

bool setup_rom_present(void) { return board_card_state() == CARD_OK && card_has(is_rom); }
static bool disk_present(void) { return board_card_state() == CARD_OK && card_has(is_disk); }

/* ---------------------------------------------------------------- asking for setup next time */

void setup_request_next_start(void)
{
	nvs_handle_t h;
	if (nvs_open("setup", NVS_READWRITE, &h) != ESP_OK) return;
	nvs_set_u8(h, "requested", 1);
	nvs_commit(h);
	nvs_close(h);
}

bool setup_requested(void)
{
	nvs_handle_t h;
	uint8_t v = 0;
	if (nvs_open("setup", NVS_READWRITE, &h) != ESP_OK) return false;
	if (nvs_get_u8(h, "requested", &v) == ESP_OK && v) {
		nvs_erase_key(h, "requested");
		nvs_commit(h);
	}
	nvs_close(h);
	return v;
}

/* ---------------------------------------------------------------- the card */

void setup_wait_for_card(void)
{
	if (board_card_init() != CARD_MISSING) return;
	setup_screen_t s = {
		.icon = "card",
		.title = "Insert an SD Card",
		.text = "Put a microSD card in the slot on the back. Any card of 2 GB or more works.",
		.download = SETUP_NONE,
		.install = SETUP_NONE,
	};
	setup_screen_show(&s);
	board_backlight(100);
	ESP_LOGW(TAG, "no card; waiting for one");
	while (board_card_init() == CARD_MISSING) vTaskDelay(pdMS_TO_TICKS(1000));
}

/* ---------------------------------------------------------------- Mac OS 8.1 */

static void disk_task(void *arg)
{
	for (;;) {
		if (board_card_state() == CARD_OK && net_connected()) {
			setup_state.disk_busy = true;
			setup_state.disk_error[0] = 0;
			ESP_LOGI(TAG, "downloading Mac OS 8.1");
			int64_t t0 = esp_timer_get_time();
			bool ok = download_disk(setup_state.disk_error, sizeof(setup_state.disk_error));
			setup_state.disk_busy = false;
			if (ok) {
				ESP_LOGI(TAG, "Mac OS 8.1 took %lld s", (esp_timer_get_time() - t0) / 1000000);
				setup_state.disk_ok = true;
				break;
			}
			ESP_LOGW(TAG, "disk download failed: %s", setup_state.disk_error);
			vTaskDelay(pdMS_TO_TICKS(30000));
		} else {
			vTaskDelay(pdMS_TO_TICKS(1000));
		}
	}
	vTaskDelete(NULL);
}

/* ---------------------------------------------------------------- the screen */

static char wifi_qr_text[80], url_text[40], addr_text[40], text_buf[256], clock_text[12];

static void wifi_qr(const char *ssid)
{
	/* The Wi-Fi QR format phones' cameras understand */
	snprintf(wifi_qr_text, sizeof(wifi_qr_text), "WIFI:T:nopass;S:%s;;", ssid);
}

/* What every screen shares: no bars yet, the SD card on the desktop, the clock once it's known */
static void screen_start(setup_screen_t *s)
{
	memset(s, 0, sizeof(*s));
	s->download = SETUP_NONE;
	s->install = SETUP_NONE;
	s->card = board_card_state() == CARD_OK;
	if (net_clock_set()) {
		time_t now = time(NULL);
		struct tm tm;
		localtime_r(&now, &tm);
		int h = tm.tm_hour % 12;
		snprintf(clock_text, sizeof(clock_text), "%d:%02d %s", h ? h : 12, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
		s->clock = clock_text;
	}
}

/* Mac OS 8.1 downloading in the background, shown at the window's bottom left */
static int download_bar(void)
{
	if (setup_state.disk_ok || !setup_state.disk_busy) return SETUP_NONE;
	return disk_progress;	/* -1 until the size is known */
}

static void page_box(setup_screen_t *s, const char *title)
{
	s->group = title;
	s->qr = url_text;
	s->rows[0].label = "Address:", s->rows[0].value = addr_text, s->rows[0].field = true;
	s->download = download_bar();
}

/* Fill s for the current state. Returns false when setup is finished. */
static bool screen_for(setup_screen_t *s, const char *hotspot_name, bool just_joined)
{
	(void)just_joined;
	screen_start(s);
	const char *ip = net_ip();
	if (ip) {
		snprintf(url_text, sizeof(url_text), "http://%s/", ip);
		snprintf(addr_text, sizeof(addr_text), "http://%s", ip);
	}

	if (setup_state.hotspot && !setup_state.joined) {
		wifi_qr(hotspot_name);
		s->icon = "wifi";
		s->title = "Connect to Wi-Fi";
		if (setup_state.joining) {
			snprintf(text_buf, sizeof(text_buf), "Joining “%s”…", setup_state.join_ssid);
			s->text = text_buf;
			return true;
		}
		if (setup_state.join_error[0]) {
			snprintf(text_buf, sizeof(text_buf), "Couldn't join “%s”. %s Join this network on your phone and try again.",
			         setup_state.join_ssid, setup_state.join_error);
			s->text = text_buf;
		} else {
			s->text = "On your phone, join this Wi-Fi network, or scan the code.";
		}
		s->group = "Setup Network";
		s->qr = wifi_qr_text;
		s->rows[0].label = "Name:", s->rows[0].value = hotspot_name, s->rows[0].field = true;
		s->rows[1].label = "Password:", s->rows[1].value = "None";
		s->note = "The setup page opens on its own.";
		return true;
	}
	if (!ip) {
		s->icon = "wifi";
		s->title = "Connect to Wi-Fi";
		s->text = "Looking for your Wi-Fi network… To use a different one, hold the left button for 10 seconds.";
		return true;
	}
	if (board_card_state() == CARD_UNUSABLE && !setup_state.erase_declined) {
		s->icon = "card";
		s->title = "Set Up the SD Card";
		s->text = "This card can't be used as it is. On a phone or computer, scan the code or open this address.";
		page_box(s, "Setup Page");
		return true;
	}
	if (!setup_state.rom_ok) {
		s->icon = "rom";
		s->title = "Add a ROM";
		s->text = "On a phone or computer, scan the code or open this address.";
		page_box(s, "ROM Page");
		s->note = "Upload a ROM file, or paste a link to one.";
		return true;
	}
	if (setup_state.settings_needed && !setup_state.settings_done) {
		s->icon = "sound";
		s->title = "Choose Settings";
		s->text = "Pick a startup chime and time zone on your phone, or open this address on a computer.";
		page_box(s, "Settings Page");
		return true;
	}
	s->icon = "cd";
	s->title = "Install Mac OS 8.1";
	if (!setup_state.disk_ok) {
		s->text = "Copying Mac OS 8.1 to the SD card. The Mac starts up when it's done.";
		if (setup_state.disk_error[0] && !setup_state.disk_busy) {
			s->status = setup_state.disk_error;
			s->install = 0;
		} else if (disk_progress >= 0) {
			s->status = "Writing Mac OS 8.1…";
			s->install = disk_progress;
		} else {
			s->status = "Starting the download…";
			s->install = -1;
		}
		return true;
	}
	s->text = "All set. The Mac is starting up.";
	s->status = "Done.";
	s->install = 100;
	return false;
}

static bool same_screen(const setup_screen_t *a, const setup_screen_t *b)
{
#define SAME(x, y) ((x) == (y) || ((x) && (y) && strcmp((x), (y)) == 0))
	if (!SAME(a->icon, b->icon) || !SAME(a->title, b->title) || !SAME(a->text, b->text) || !SAME(a->group, b->group) ||
	    !SAME(a->qr, b->qr) || !SAME(a->note, b->note) || !SAME(a->status, b->status) || !SAME(a->clock, b->clock) ||
	    a->download != b->download || a->install != b->install || a->card != b->card)
		return false;
	for (int i = 0; i < SETUP_SCREEN_ROWS; i++)
		if (!SAME(a->rows[i].label, b->rows[i].label) || !SAME(a->rows[i].value, b->rows[i].value) ||
		    a->rows[i].field != b->rows[i].field)
			return false;
	return true;
}

/* Strings the screen points at change in place, so compare copies */
typedef struct {
	char icon[8], title[48], text[256], group[32], qr[80], note[96], status[120], clock[12];
	char label[SETUP_SCREEN_ROWS][24], value[SETUP_SCREEN_ROWS][64];
	setup_screen_t s;
} screen_copy_t;

static void copy_screen(screen_copy_t *c, const setup_screen_t *s)
{
	memset(c, 0, sizeof(*c));
	c->s = *s;
#define COPY(field, buf) c->s.field = NULL; if (s->field) { strlcpy(buf, s->field, sizeof(buf)); c->s.field = buf; }
	COPY(icon, c->icon);
	COPY(title, c->title);
	COPY(text, c->text);
	COPY(group, c->group);
	COPY(qr, c->qr);
	COPY(note, c->note);
	COPY(status, c->status);
	COPY(clock, c->clock);
	for (int i = 0; i < SETUP_SCREEN_ROWS; i++) {
		COPY(rows[i].label, c->label[i]);
		COPY(rows[i].value, c->value[i]);
	}
}

/* ---------------------------------------------------------------- the whole thing */

void setup_run(bool forced)
{
	memset(&setup_state, 0, sizeof(setup_state));
	card_state_t card = board_card_state();
	setup_state.rom_ok = setup_rom_present();
	setup_state.disk_ok = disk_present();
	bool need_wifi = forced || !net_has_saved_network();
	setup_web_start();	/* the settings page stays up while the Mac runs */
	if (!need_wifi && card == CARD_OK && setup_state.rom_ok && setup_state.disk_ok) {
		setup_screen_done();	/* drawn only if the card was missing */
		return;
	}

	ESP_LOGI(TAG, "setup: %s%s%s%s", need_wifi ? "Wi-Fi, " : "", card != CARD_OK ? "card, " : "",
	         setup_state.rom_ok ? "" : "ROM, ", setup_state.disk_ok ? "" : "Mac OS 8.1");
	setup_state.active = true;
	board_backlight(100);
	char hotspot_name[33];
	net_hotspot_name(hotspot_name, sizeof(hotspot_name));
	setup_screen_t s;
	screen_start(&s);
	s.icon = "wifi", s.title = "Connect to Wi-Fi", s.text = "One moment…";
	setup_screen_show(&s);
	if (!net_wait_ready(15000)) ESP_LOGE(TAG, "no radio: setup can't go on");

	if (need_wifi) {
		setup_state.settings_needed = true;
		setup_web_scan();	/* before any phone joins */
		if (net_hotspot_start()) {
			setup_state.hotspot = true;
			setup_dns_start();
		}
	}
	if (!setup_state.disk_ok) xTaskCreatePinnedToCore(disk_task, "disk", 8192, NULL, 4, NULL, 0);

	static screen_copy_t shown;
	bool first = true, just_joined = false;
	int64_t join_started = 0, joined_at = 0;
	for (;;) {
		/* Wi-Fi from the phone: try it; save it once it works */
		if (setup_state.joining) {
			if (!join_started) join_started = esp_timer_get_time();
			int reason = net_join_failure();
			if (net_connected_to(setup_state.join_ssid)) {
				net_save_network(setup_state.join_ssid, setup_state.join_pass);
				setup_state.joining = false;
				setup_state.joined = true;
				just_joined = true;
				joined_at = esp_timer_get_time();
				ESP_LOGI(TAG, "joined %s", setup_state.join_ssid);
			} else if ((reason && esp_timer_get_time() - join_started > 4000000) ||
			           esp_timer_get_time() - join_started > 25000000) {
				ESP_LOGW(TAG, "couldn't join %s (reason %d)", setup_state.join_ssid, reason);
				snprintf(setup_state.join_error, sizeof(setup_state.join_error),
				         reason == 15 || reason == 202 || reason == 204
				         ? "The password didn't work."
				         : "The Mini couldn't reach that network.");
				setup_state.joining = false;
				join_started = 0;
				/* Back to the old network, if there was one; else stop trying, or
				 * every retry knocks the phone off the hotspot */
				if (net_has_saved_network()) net_rejoin_saved();
				else net_stop_joining();
			}
		}
		/* Let the phone show "Connecting…" before the hotspot goes */
		if (setup_state.hotspot && setup_state.joined && esp_timer_get_time() - joined_at > 5000000) {
			setup_dns_stop();
			net_hotspot_stop();
			setup_state.hotspot = false;
		}
		setup_state.rom_ok = setup_rom_present();

		bool more = screen_for(&s, hotspot_name, just_joined);
		if (first || !same_screen(&s, &shown.s)) {
			copy_screen(&shown, &s);
			setup_screen_show(&shown.s);
			first = false;
		}
		if (!more) break;
		vTaskDelay(pdMS_TO_TICKS(250));
	}
	vTaskDelay(pdMS_TO_TICKS(2000));
	setup_screen_done();
	setup_state.active = false;
	ESP_LOGI(TAG, "setup done; starting the Mac");
}
