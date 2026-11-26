/*
 * net.c - Wi-Fi through the ESP32-C5 radio, and the clock from the internet
 *
 * The C5 runs Espressif's ESP-Hosted firmware and talks to the P4 over SDIO
 * (GPIO 14-19, reset on 54). The network name and password are stored in
 * the board's flash (NVS), set over the USB link with tools/mac.py wifi.
 * Once connected, SNTP sets the clock; the Mac reads it every second.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "net.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_hosted.h"
#include "esp_hosted_ota.h"

static const char *TAG = "net";
#define NVS_NS "net"

static bool started;
static volatile bool updating_radio;	/* don't rejoin while the C5 is being updated */
static volatile bool connected;
static char ip_text[20];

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
		esp_wifi_connect();
	} else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
		connected = false;
		if (updating_radio) return;
		ESP_LOGW(TAG, "Wi-Fi disconnected; retrying");
		esp_wifi_connect();
	} else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
		ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
		snprintf(ip_text, sizeof(ip_text), IPSTR, IP2STR(&e->ip_info.ip));
		connected = true;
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
	size_t ssid_len = sizeof(cfg->sta.ssid), pass_len = sizeof(cfg->sta.password);
	bool ok = nvs_get_str(h, "ssid", (char *)cfg->sta.ssid, &ssid_len) == ESP_OK;
	if (ok && nvs_get_str(h, "pass", (char *)cfg->sta.password, &pass_len) != ESP_OK)
		cfg->sta.password[0] = 0;
	nvs_close(h);
	return ok && cfg->sta.ssid[0];
}

static void start(void)
{
	wifi_config_t cfg = {0};
	if (!load_credentials(&cfg)) {
		ESP_LOGI(TAG, "no Wi-Fi network saved");
		return;
	}
	if (!started) {
		esp_netif_create_default_wifi_sta();
		wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
		if (esp_wifi_init(&init) != ESP_OK) {
			ESP_LOGE(TAG, "the C5 radio didn't answer");
			return;
		}
		esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
		esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
		esp_wifi_set_mode(WIFI_MODE_STA);

		esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
		sntp.sync_cb = on_time;
		esp_netif_sntp_init(&sntp);
	}
	cfg.sta.threshold.authmode = cfg.sta.password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
	cfg.sta.pmf_cfg.capable = true;
	esp_wifi_set_config(WIFI_IF_STA, &cfg);
	if (!started) {
		esp_wifi_start();
		started = true;
	} else {
		esp_wifi_disconnect();
		esp_wifi_connect();
	}
	ESP_LOGI(TAG, "joining \"%s\"", (char *)cfg.sta.ssid);
}

static void net_task(void *arg)
{
	start();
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
	/* Waiting for the C5 to boot takes about three seconds; don't hold up the Mac. */
	xTaskCreatePinnedToCore(net_task, "net", 4096, NULL, 5, NULL, 0);
}

bool net_set_network(const char *ssid, const char *pass)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	bool ok = nvs_set_str(h, "ssid", ssid) == ESP_OK && nvs_set_str(h, "pass", pass) == ESP_OK &&
	          nvs_commit(h) == ESP_OK;
	nvs_close(h);
	if (ok) start();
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
	esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
	esp_netif_ip_info_t ip = {0};
	esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
	if (sta) {
		esp_netif_get_ip_info(sta, &ip);
		esp_netif_dhcpc_get_status(sta, &dhcp);
	}
	int rssi = 0, channel = 0;
	if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) { rssi = ap.rssi; channel = ap.primary; }
	return snprintf(out, size, "@NET %s (link %s, rssi %d, channel %d, ap %02x%02x, ip " IPSTR ", dhcp %d), clock %s\n",
	                started ? "not connected" : "no network saved", rssi ? "up" : "down", rssi, channel, ap.bssid[4], ap.bssid[5],
	                IP2STR(&ip.ip), (int)dhcp, clock);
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
	if (started) esp_wifi_disconnect();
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
