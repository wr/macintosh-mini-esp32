/*
 * board_card.c - the microSD slot (SDMMC slot 0, 4-bit, GPIO 39-44)
 *
 * The card's I/O rail comes from the P4's on-chip LDO channel 4.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"

#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

static const char *TAG = "card";

bool board_card_init(void)
{
	sdmmc_host_t host = SDMMC_HOST_DEFAULT();
	host.slot = SDMMC_HOST_SLOT_0;
	host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

	sd_pwr_ctrl_ldo_config_t ldo_config = {.ldo_chan_id = 4};
	sd_pwr_ctrl_handle_t pwr = NULL;
	if (sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &pwr) != ESP_OK) {
		ESP_LOGE(TAG, "card power (LDO 4) failed");
		return false;
	}
	host.pwr_ctrl_handle = pwr;

	sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
	slot.width = 4;

	esp_vfs_fat_sdmmc_mount_config_t mount = {
		.format_if_mount_failed = false,
		.max_files = 8,
		.allocation_unit_size = 0,
	};
	sdmmc_card_t *card = NULL;
	esp_err_t err = esp_vfs_fat_sdmmc_mount(BOARD_CARD_DIR, &host, &slot, &mount, &card);
	if (err != ESP_OK && host.max_freq_khz != SDMMC_FREQ_DEFAULT) {
		ESP_LOGW(TAG, "high speed mount failed (%s), retrying at 20 MHz", esp_err_to_name(err));
		host.max_freq_khz = SDMMC_FREQ_DEFAULT;
		err = esp_vfs_fat_sdmmc_mount(BOARD_CARD_DIR, &host, &slot, &mount, &card);
	}
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "mount failed: %s", esp_err_to_name(err));
		return false;
	}
	ESP_LOGI(TAG, "card mounted: %s, %llu MB", card->cid.name,
	         (unsigned long long)card->csd.capacity * card->csd.sector_size / (1024 * 1024));
	return true;
}
