/*
 * net.c - Wi-Fi through the ESP32-C5 radio, the setup hotspot, and the clock
 *
 * The C5 runs Espressif's ESP-Hosted firmware and talks to the P4 over SDIO
 * (GPIO 14-19, reset on 54). The network name and password are stored in
 * the board's flash (NVS), saved by the setup pages or over the USB link
 * (tools/mac.py wifi). Once connected, SNTP sets the clock; the Mac reads it
 * every second. During setup the radio also runs an open hotspot, so a phone
 * can reach the setup pages while the Mini tries a network.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "net.h"
#include "settings.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_hosted_ota.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "net";
#define NVS_NS "net"

#define READY_BIT BIT0
#define STARTED_BIT BIT1	/* the station is up, and what ESP-IDF asks the radio then is answered */
static EventGroupHandle_t events;
static bool radio_ok;
static bool hotspot_on;
static volatile bool updating_radio;	/* don't rejoin while the C5 is being updated */
static volatile bool scanning;	/* the radio answers nothing else until a scan is over */
static volatile bool connected;
static volatile bool have_network;	/* a network is configured, so keep rejoining */
static volatile int last_reason;	/* why the last join failed, or 0 */
static char ip_text[20];
static esp_timer_handle_t retry_timer;

static void retry(void *arg)
{
	if (have_network && !connected) esp_wifi_connect();
}

static void load_tz(void)
{
	char tz[64] = "UTC0";
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
		size_t n = sizeof(tz);
		nvs_get_str(h, "tz", tz, &n);
		nvs_close(h);
	}
	setenv("TZ", tz, 1);
	tzset();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
		if (have_network) esp_wifi_connect();
		xEventGroupSetBits(events, STARTED_BIT);
	} else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
		wifi_event_sta_disconnected_t *e = (wifi_event_sta_disconnected_t *)data;
		connected = false;
		/* "Left" is our own disconnect when switching networks, not a failure */
		if (e->reason != WIFI_REASON_ASSOC_LEAVE) last_reason = e->reason;
		if (updating_radio || !have_network) return;
		ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d); retrying", e->reason);
		/* While the hotspot is up, every retry knocks phones off it; pause between tries. */
		if (hotspot_on) esp_timer_start_once(retry_timer, 3000 * 1000);
		else esp_wifi_connect();
	} else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
		snprintf(ip_text, sizeof(ip_text), IPSTR, IP2STR(&e->ip_info.ip));
		connected = true;
		last_reason = 0;
		ESP_LOGI(TAG, "on Wi-Fi as %s", ip_text);
	}
}

static void on_time(struct timeval *tv)
{
	time_t now = tv->tv_sec;
	struct tm local;
	localtime_r(&now, &local);
	char text[40];
	strftime(text, sizeof(text), "%Y-%m-%d %H:%M %Z", &local);
	ESP_LOGI(TAG, "clock set: %s", text);
}

static bool load_credentials(wifi_config_t *cfg)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
	/* A 32-character name or 64-character password fills the config fields
	 * with no room for the end marker NVS writes, so read into larger buffers */
	char ssid[33] = "", pass[65] = "";
	size_t ssid_len = sizeof(ssid), pass_len = sizeof(pass);
	bool ok = nvs_get_str(h, "ssid", ssid, &ssid_len) == ESP_OK;
	if (ok && nvs_get_str(h, "pass", pass, &pass_len) != ESP_OK) pass[0] = 0;
	nvs_close(h);
	memcpy(cfg->sta.ssid, ssid, strnlen(ssid, sizeof(cfg->sta.ssid)));
	memcpy(cfg->sta.password, pass, strnlen(pass, sizeof(cfg->sta.password)));
	return ok && ssid[0];
}

static void join(const char *ssid, const char *pass)
{
	wifi_config_t cfg = {0};
	memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid)));	/* 32 characters fill it: no end marker */
	memcpy(cfg.sta.password, pass, strnlen(pass, sizeof(cfg.sta.password)));
	cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
	cfg.sta.pmf_cfg.capable = true;
	have_network = false;	/* the disconnect below mustn't rejoin the old network */
	esp_wifi_disconnect();
	connected = false;
	last_reason = 0;
	esp_wifi_set_config(WIFI_IF_STA, &cfg);
	have_network = true;
	esp_wifi_connect();
	ESP_LOGI(TAG, "joining \"%s\"", ssid);
}

void net_set_hostname(const char *name)
{
	esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	if (sta) esp_netif_set_hostname(sta, name);
}

static void net_task(void *arg)
{
	esp_netif_t *sta = esp_netif_create_default_wifi_sta();
	settings_t s;
	settings_load(&s);
	esp_netif_set_hostname(sta, s.hostname);	/* what the router lists the Mini as */
	esp_netif_t *ap = esp_netif_create_default_wifi_ap();
	/* Hand phones on the hotspot the Mini itself as their name server, so
	 * every lookup lands on the setup page */
	uint8_t offer = 1;
	esp_netif_dhcps_stop(ap);
	esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
	esp_netif_dns_info_t dns = {.ip.type = ESP_IPADDR_TYPE_V4, .ip.u_addr.ip4.addr = ESP_IP4TOADDR(192, 168, 4, 1)};
	esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns);
	esp_netif_dhcps_start(ap);
	wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
	if (esp_wifi_init(&init) != ESP_OK) {
		ESP_LOGE(TAG, "the C5 radio didn't answer");
		xEventGroupSetBits(events, READY_BIT);
		vTaskDelete(NULL);
	}
	esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
	esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
	esp_wifi_set_mode(WIFI_MODE_STA);
	esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
	sntp.sync_cb = on_time;
	esp_netif_sntp_init(&sntp);

	wifi_config_t cfg = {0};
	have_network = load_credentials(&cfg);
	if (have_network) {
		cfg.sta.threshold.authmode = cfg.sta.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
		cfg.sta.pmf_cfg.capable = true;
		esp_wifi_set_config(WIFI_IF_STA, &cfg);
		ESP_LOGI(TAG, "joining \"%s\"", (char *)cfg.sta.ssid);
	} else {
		ESP_LOGI(TAG, "no Wi-Fi network saved");
	}
	esp_wifi_start();
	/* Not ready until the station has started: ESP-IDF asks the radio for its address then, and
	 * a scan begun first keeps that waiting past ESP-Hosted's 5 seconds. The late answer then
	 * goes to the next request, and every answer after it is one behind: the scan lists nothing. */
	xEventGroupWaitBits(events, STARTED_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));
	radio_ok = true;
	xEventGroupSetBits(events, READY_BIT);
	vTaskDelete(NULL);
}

void net_init(void)
{
	esp_err_t err = nvs_flash_init();
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		nvs_flash_erase();
		nvs_flash_init();
	}
	load_tz();
	esp_netif_init();
	esp_event_loop_create_default();
	events = xEventGroupCreate();
	const esp_timer_create_args_t t = {.callback = retry, .name = "wifi retry"};
	esp_timer_create(&t, &retry_timer);
	/* Waiting for the C5 to boot takes about three seconds; don't hold up the Mac. */
	xTaskCreatePinnedToCore(net_task, "net", 4096, NULL, 5, NULL, 0);
}

bool net_wait_ready(int timeout_ms)
{
	xEventGroupWaitBits(events, READY_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms));
	return radio_ok;
}

bool net_has_saved_network(void)
{
	wifi_config_t cfg = {0};
	return load_credentials(&cfg);
}

bool net_saved_network(char *ssid, size_t size)
{
	wifi_config_t cfg = {0};
	if (!load_credentials(&cfg)) return false;
	strlcpy(ssid, (char *)cfg.sta.ssid, size);
	return true;
}

bool net_connected(void) { return connected; }

bool net_connected_to(const char *ssid)
{
	wifi_ap_record_t ap;
	return connected && !scanning && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
	       strncmp((const char *)ap.ssid, ssid, sizeof(ap.ssid)) == 0;
}

void net_stop_joining(void)
{
	have_network = false;
	esp_timer_stop(retry_timer);
	esp_wifi_disconnect();
}
const char *net_ip(void) { return connected ? ip_text : NULL; }
int net_join_failure(void) { return last_reason; }

void net_try_network(const char *ssid, const char *pass)
{
	if (radio_ok) join(ssid, pass);
}

void net_rejoin_saved(void)
{
	wifi_config_t cfg = {0};
	if (radio_ok && load_credentials(&cfg)) join((char *)cfg.sta.ssid, (char *)cfg.sta.password);
}

bool net_save_network(const char *ssid, const char *pass)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok = nvs_set_str(h, "ssid", ssid) == ESP_OK && nvs_set_str(h, "pass", pass) == ESP_OK &&
	          nvs_commit(h) == ESP_OK;
	nvs_close(h);
	return ok;
}

bool net_set_network(const char *ssid, const char *pass)
{
	bool ok = net_save_network(ssid, pass);
	if (ok) net_try_network(ssid, pass);
	return ok;
}

bool net_set_timezone(const char *tz)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok = nvs_set_str(h, "tz", tz) == ESP_OK && nvs_commit(h) == ESP_OK;
	nvs_close(h);
	if (ok) load_tz();
	return ok;
}

bool net_clock_set(void) { return time(NULL) > 1767225600; /* 2026 */ }

/* ------------------------------------------------------------ setup hotspot */

void net_hotspot_name(char *out, size_t size)
{
	uint8_t mac[6] = {0};
	esp_read_mac(mac, ESP_MAC_BASE);
	snprintf(out, size, "Macintosh Mini %02X%02X", mac[4], mac[5]);
}

bool net_hotspot_start(void)
{
	if (!radio_ok) return false;
	wifi_config_t ap = {0};
	char name[33];
	net_hotspot_name(name, sizeof(name));
	strlcpy((char *)ap.ap.ssid, name, sizeof(ap.ap.ssid));
	ap.ap.ssid_len = strlen(name);
	ap.ap.authmode = WIFI_AUTH_OPEN;
	ap.ap.max_connection = 4;
	ap.ap.channel = 6;
	esp_wifi_set_mode(WIFI_MODE_APSTA);
	esp_err_t err = esp_wifi_set_config(WIFI_IF_AP, &ap);
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "hotspot failed: %s", esp_err_to_name(err));
		return false;
	}
	hotspot_on = true;
	ESP_LOGI(TAG, "hotspot \"%s\" up", name);
	return true;
}

void net_hotspot_stop(void)
{
	if (!hotspot_on) return;
	hotspot_on = false;
	esp_wifi_set_mode(WIFI_MODE_STA);
	ESP_LOGI(TAG, "hotspot down");
}

int net_scan(char names[][33], int max)
{
	if (!radio_ok) return 0;
	/* A scan can't run while the station is trying to join */
	bool was = have_network;
	if (!connected && was) {
		have_network = false;
		esp_wifi_disconnect();
	}
	wifi_scan_config_t sc = {0};
	int n = 0;
	scanning = true;
	esp_err_t err = esp_wifi_scan_start(&sc, true);
	scanning = false;
	if (err != ESP_OK) ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
	else {
		uint16_t count = 30;
		wifi_ap_record_t *recs = calloc(count, sizeof(*recs));
		if (!recs) esp_wifi_clear_ap_list();
		if (recs && esp_wifi_scan_get_ap_records(&count, recs) == ESP_OK) {
			/* strongest first, no duplicates, no hidden networks, not our own hotspot */
			char own[33];
			net_hotspot_name(own, sizeof(own));
			for (int i = 0; i < count && n < max; i++) {
				const char *s = (const char *)recs[i].ssid;
				if (!s[0] || strcmp(s, own) == 0) continue;
				bool dup = false;
				for (int j = 0; j < n && !dup; j++) dup = strcmp(names[j], s) == 0;
				if (!dup) strlcpy(names[n++], s, 33);
			}
		}
		free(recs);
		ESP_LOGI(TAG, "scan: %d networks", n);
	}
	if (!connected && was) {
		have_network = true;
		esp_wifi_connect();
	}
	return n;
}

bool net_signal(char *ssid, size_t size, int *rssi)
{
	wifi_ap_record_t ap;
	if (!connected || updating_radio || scanning || esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return false;
	strlcpy(ssid, (char *)ap.ssid, size);
	*rssi = ap.rssi;
	return true;
}

int net_status(char *out, int size)
{
	time_t now = time(NULL);
	struct tm local;
	localtime_r(&now, &local);
	char clock[40];
	strftime(clock, sizeof(clock), "%Y-%m-%d %H:%M:%S %Z", &local);
	wifi_ap_record_t ap;
	if (connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
		return snprintf(out, size, "@NET on \"%s\" %s signal %d dBm channel %d ap %02x%02x, clock %s\n", (char *)ap.ssid, ip_text, ap.rssi, ap.primary, ap.bssid[4], ap.bssid[5], clock);
	return snprintf(out, size, "@NET %s (last failure reason %d%s), clock %s\n",
	                have_network ? "not connected" : "no network saved", last_reason,
	                hotspot_on ? ", hotspot up" : "", clock);
}

/* ------------------------------------------------------------ radio update */

int net_radio_version(char *out, int size)
{
	esp_hosted_coprocessor_fwver_t v = {0};
	if (esp_hosted_get_coprocessor_fwversion(&v) != 0) return snprintf(out, size, "unknown");
	return snprintf(out, size, "%lu.%lu.%lu", (unsigned long)v.major1, (unsigned long)v.minor1, (unsigned long)v.patch1);
}

bool net_radio_update_begin(void)
{
	updating_radio = true;
	esp_wifi_disconnect();
	esp_err_t err = esp_hosted_slave_ota_begin();
	if (err != ESP_OK) ESP_LOGE(TAG, "radio update: begin failed: %s", esp_err_to_name(err));
	return err == ESP_OK;
}

bool net_radio_update_write(uint8_t *data, uint32_t len)
{
	esp_err_t err = esp_hosted_slave_ota_write(data, len);
	if (err != ESP_OK) ESP_LOGE(TAG, "radio update: write of %lu bytes failed: %s", (unsigned long)len, esp_err_to_name(err));
	return err == ESP_OK;
}

bool net_radio_update_finish(void)
{
	if (esp_hosted_slave_ota_end() != ESP_OK) return false;
	return esp_hosted_slave_ota_activate() == ESP_OK;
}
