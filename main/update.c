/*
 * update.c - new versions of this firmware, from the project's GitHub releases
 *
 * A minute after the Mac starts, the Mini asks GitHub for the latest
 * release. If it's newer, the firmware downloads into the app slot that
 * isn't running and becomes the one to start next time, so an update never
 * interrupts the Mac: it takes effect at the next start. A new version has
 * to keep the Mac running for three minutes, or be shut down or restarted
 * by its owner after the Mac has started, to be kept; if it crashes before
 * that, the Mini goes back to the version before.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "update.h"
#include "downloads.h"
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "update";

#define RELEASES "https://api.github.com/repos/wr/macintosh-mini-esp32/releases/latest"
#define ASSET "macintosh-mini-esp32.bin"

char update_status[96];

#define KEEP_AFTER_MS (180 * 1000)

static void parse_version(const char *v, int out[3])
{
	out[0] = out[1] = out[2] = 0;
	if (*v == 'v') v++;
	sscanf(v, "%d.%d.%d", &out[0], &out[1], &out[2]);
}

static bool newer(const char *candidate, const char *current)
{
	int a[3], b[3];
	parse_version(candidate, a);
	parse_version(current, b);
	for (int i = 0; i < 3; i++)
		if (a[i] != b[i]) return a[i] > b[i];
	return false;
}

static void check(void)
{
	const char *current = esp_app_get_description()->version;
	uint8_t *json;
	size_t len;
	char why[120];
	if (!download_to_memory(RELEASES, 256 * 1024, &json, &len, why, sizeof(why))) {
		ESP_LOGW(TAG, "couldn't check for updates: %s", why);
		return;
	}
	cJSON *root = cJSON_ParseWithLength((const char *)json, len);
	free(json);
	if (!root) return;
	const cJSON *tag = cJSON_GetObjectItem(root, "tag_name");
	const char *url = NULL;
	const cJSON *asset;
	cJSON_ArrayForEach(asset, cJSON_GetObjectItem(root, "assets"))
	{
		const cJSON *name = cJSON_GetObjectItem(asset, "name");
		if (cJSON_IsString(name) && strcmp(name->valuestring, ASSET) == 0)
			url = cJSON_GetStringValue(cJSON_GetObjectItem(asset, "browser_download_url"));
	}
	if (!cJSON_IsString(tag) || !url || !newer(tag->valuestring, current)) {
		ESP_LOGI(TAG, "up to date (%s)", current);
		cJSON_Delete(root);
		return;
	}
	ESP_LOGI(TAG, "installing %s over %s", tag->valuestring, current);
	esp_http_client_config_t http = {
		.url = url,
		.crt_bundle_attach = esp_crt_bundle_attach,
		.timeout_ms = 30000,
		.buffer_size = 4096,
		.buffer_size_tx = 2048,
		.keep_alive_enable = true,
	};
	esp_https_ota_config_t ota = {.http_config = &http};
	esp_err_t err = esp_https_ota(&ota);
	if (err == ESP_OK) {
		snprintf(update_status, sizeof(update_status), "Version %s installs the next time the Mini starts.", tag->valuestring + (tag->valuestring[0] == 'v'));
		ESP_LOGI(TAG, "%s", update_status);
	} else {
		ESP_LOGW(TAG, "update failed: %s", esp_err_to_name(err));
	}
	cJSON_Delete(root);
}

static void update_task(void *arg)
{
	/* Keep a new version once it has run the Mac well past start-up (about
	 * a minute and a half to the desktop) */
	vTaskDelay(pdMS_TO_TICKS(KEEP_AFTER_MS));
	update_keep_running_version();
	for (int tries = 0; tries < 10 && !net_connected(); tries++) vTaskDelay(pdMS_TO_TICKS(30000));
	if (net_connected()) check();
	vTaskDelete(NULL);
}

void update_keep_running_version(void)
{
	esp_ota_img_states_t state;
	if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
	    state == ESP_OTA_IMG_PENDING_VERIFY) {
		esp_ota_mark_app_valid_cancel_rollback();
		ESP_LOGI(TAG, "version %s kept", esp_app_get_description()->version);
	}
}

void update_start(void)
{
	xTaskCreatePinnedToCore(update_task, "update", 8192, NULL, 2, NULL, 0);
}

const char *update_version(void) { return esp_app_get_description()->version; }
