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
		.title = "Insert a card",
		.icon = "card",
		.lines = {"Put a microSD card in", "the slot on the back.", "", "Any card of 2 GB or", "more works."},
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

static char wifi_qr_text[80], url_text[40], line_buf[4][64];

static void wifi_qr(const char *ssid)
{
	/* The Wi-Fi QR format phones' cameras understand */
	snprintf(wifi_qr_text, sizeof(wifi_qr_text), "WIFI:T:nopass;S:%s;;", ssid);
}

static const char *disk_note(void)
{
	if (setup_state.disk_ok || !setup_state.disk_busy) return NULL;
	if (disk_progress < 0) return "Getting Mac OS 8.1…";
	snprintf(line_buf[3], sizeof(line_buf[3]), "Getting Mac OS 8.1… %d%%", disk_progress);
	return line_buf[3];
}

/* Fill s for the current state. Returns false when setup is finished. */
static bool screen_for(setup_screen_t *s, const char *hotspot_name, bool just_joined)
{
	memset(s, 0, sizeof(*s));
	const char *ip = net_ip();
	if (ip) snprintf(url_text, sizeof(url_text), "http://%s/", ip);

	if (setup_state.hotspot && !setup_state.joined) {
		wifi_qr(hotspot_name);
		snprintf(line_buf[0], sizeof(line_buf[0]), "**%s", hotspot_name);
		if (setup_state.joining) {
			s->title = "Connecting…";
			s->step = 1;
			s->icon = "wifi";
			snprintf(line_buf[1], sizeof(line_buf[1]), "**%s", setup_state.join_ssid);
			s->lines[0] = "Joining", s->lines[1] = line_buf[1], s->lines[2] = "", s->lines[3] = "One moment…";
		} else if (setup_state.join_error[0]) {
			s->title = "Couldn't join";
			s->step = 1;
			s->qr = wifi_qr_text;
			snprintf(line_buf[1], sizeof(line_buf[1]), "Couldn't join %s.", setup_state.join_ssid);
			s->lines[0] = line_buf[1], s->lines[1] = "Check the password and", s->lines[2] = "join this network again:",
			s->lines[3] = line_buf[0];
		} else {
			s->title = "Set up Wi-Fi";
			s->step = 1;
			s->qr = wifi_qr_text;
			s->lines[0] = "Join this Wi-Fi network", s->lines[1] = "on your phone:", s->lines[2] = line_buf[0],
			s->lines[3] = "", s->lines[4] = "or scan the code.";
		}
		return true;
	}
	if (!ip) {
		s->title = "Looking for Wi-Fi…";
		s->icon = "wifi";
		s->lines[0] = "To use a different", s->lines[1] = "network, hold the left", s->lines[2] = "button for 10 seconds.";
		return true;
	}
	snprintf(line_buf[0], sizeof(line_buf[0]), "**%.*s", (int)strlen(url_text) - 1, url_text);	/* without the last / */
	if (board_card_state() == CARD_UNUSABLE && !setup_state.erase_declined) {
		s->title = "Set up the card";
		s->qr = url_text;
		s->lines[0] = "This card can't be used", s->lines[1] = "as it is.", s->lines[2] = "",
		s->lines[3] = "Scan the code, or open", s->lines[4] = line_buf[0], s->lines[5] = "on a computer.";
		return true;
	}
	if (!setup_state.rom_ok) {
		s->title = "Add a ROM";
		s->step = 2;
		s->qr = url_text;
		s->note = disk_note();
		int i = 0;
		if (just_joined) s->lines[i++] = "++Wi-Fi connected.", s->lines[i++] = "";
		s->lines[i++] = "Scan the code, or open", s->lines[i++] = line_buf[0], s->lines[i++] = "on a computer.";
		return true;
	}
	if (setup_state.settings_needed && !setup_state.settings_done) {
		s->title = "Choose settings";
		s->qr = url_text;
		s->note = disk_note();
		s->lines[0] = "++Got the ROM.", s->lines[1] = "", s->lines[2] = "Pick a startup chime",
		s->lines[3] = "on your phone, or open", s->lines[4] = line_buf[0];
		return true;
	}
	if (!setup_state.disk_ok) {
		s->title = "Getting Mac OS 8.1";
		s->icon = "check";
		s->lines[0] = "Got the ROM.", s->lines[1] = "";
		if (setup_state.disk_error[0] && !setup_state.disk_busy) {
			s->lines[2] = setup_state.disk_error;
		} else if (disk_progress >= 0) {
			snprintf(line_buf[1], sizeof(line_buf[1]), "%d%% downloaded.", disk_progress);
			s->lines[2] = line_buf[1], s->lines[3] = "You can put your", s->lines[4] = "phone away.";
		} else {
			s->lines[2] = "Starting the download…";
		}
		return true;
	}
	s->title = "Starting up…";
	s->icon = "check";
	s->lines[0] = "All set.", s->lines[1] = "Listen for the chime!";
	return false;
}

static bool same_screen(const setup_screen_t *a, const setup_screen_t *b)
{
#define SAME(x, y) ((x) == (y) || ((x) && (y) && strcmp((x), (y)) == 0))
	if (!SAME(a->title, b->title) || a->step != b->step || !SAME(a->icon, b->icon) || !SAME(a->qr, b->qr) ||
	    !SAME(a->note, b->note))
		return false;
	for (int i = 0; i < SETUP_SCREEN_LINES; i++)
		if (!SAME(a->lines[i], b->lines[i])) return false;
	return true;
}

/* Strings the screen points at change in place, so compare copies */
typedef struct {
	char title[48], icon[8], qr[80], note[64], lines[SETUP_SCREEN_LINES][64];
	setup_screen_t s;
} screen_copy_t;

static void copy_screen(screen_copy_t *c, const setup_screen_t *s)
{
	memset(c, 0, sizeof(*c));
	c->s.step = s->step;
#define COPY(field, buf) if (s->field) { strlcpy(buf, s->field, sizeof(buf)); c->s.field = buf; }
	COPY(title, c->title);
	COPY(icon, c->icon);
	COPY(qr, c->qr);
	COPY(note, c->note);
	for (int i = 0; i < SETUP_SCREEN_LINES; i++) COPY(lines[i], c->lines[i]);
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
	if (!need_wifi && card == CARD_OK && setup_state.rom_ok && setup_state.disk_ok) return;

	ESP_LOGI(TAG, "setup: %s%s%s%s", need_wifi ? "Wi-Fi, " : "", card != CARD_OK ? "card, " : "",
	         setup_state.rom_ok ? "" : "ROM, ", setup_state.disk_ok ? "" : "Mac OS 8.1");
	setup_state.active = true;
	board_backlight(100);
	char hotspot_name[33];
	net_hotspot_name(hotspot_name, sizeof(hotspot_name));
	setup_screen_t s = {.title = "Wi-Fi setup", .icon = "wifi", .lines = {"One moment…"}};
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
	setup_state.active = false;
	ESP_LOGI(TAG, "setup done; starting the Mac");
}
