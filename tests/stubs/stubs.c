/*
 * stubs.c - what the tests give the firmware's code in place of the board:
 * a memory card that's a folder, and settings kept in memory
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "stubs.h"

card_state_t stub_card = CARD_OK;
uint64_t stub_free_mb = 8000;
size_t stub_dma_free = 1024 * 1024;

card_state_t board_card_state(void) { return stub_card; }
uint64_t board_card_free_mb(void) { return stub_free_mb; }

/* ---- settings: one namespace is enough, the handle is its name's slot */

#define SLOTS 16
static struct { char ns[16], key[16], *value; } slots[SLOTS];
static char spaces[4][16];

void stub_nvs_reset(void)
{
	for (int i = 0; i < SLOTS; i++) {
		free(slots[i].value);
		memset(&slots[i], 0, sizeof(slots[i]));
	}
	memset(spaces, 0, sizeof(spaces));
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
	int spare = -1;
	for (int i = 0; i < 4; i++) {
		if (strcmp(spaces[i], ns) == 0) {
			*out = (nvs_handle_t)i + 1;
			return ESP_OK;
		}
		if (!spaces[i][0] && spare < 0) spare = i;
	}
	/* As on the board: a namespace nothing has written to can't be opened to read */
	if (mode == NVS_READONLY || spare < 0) return ESP_ERR_NVS_NOT_FOUND;
	snprintf(spaces[spare], sizeof(spaces[spare]), "%s", ns);
	*out = (nvs_handle_t)spare + 1;
	return ESP_OK;
}

static int find(nvs_handle_t h, const char *key)
{
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].value && strcmp(slots[i].ns, spaces[h - 1]) == 0 && strcmp(slots[i].key, key) == 0) return i;
	return -1;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *len)
{
	int i = find(h, key);
	if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
	size_t need = strlen(slots[i].value) + 1;
	if (out && *len < need) return ESP_ERR_NVS_INVALID_LENGTH;
	if (out) memcpy(out, slots[i].value, need);
	*len = need;
	return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value)
{
	int i = find(h, key);
	for (int j = 0; i < 0 && j < SLOTS; j++)
		if (!slots[j].value) i = j;
	if (i < 0) return ESP_FAIL;
	free(slots[i].value);
	snprintf(slots[i].ns, sizeof(slots[i].ns), "%s", spaces[h - 1]);
	snprintf(slots[i].key, sizeof(slots[i].key), "%s", key);
	slots[i].value = strdup(value);
	return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
	int i = find(h, key);
	if (i < 0) return ESP_ERR_NVS_NOT_FOUND;
	free(slots[i].value);
	memset(&slots[i], 0, sizeof(slots[i]));
	return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
