/*
 * board_card.c - the microSD slot (SDMMC slot 0, 4-bit, GPIO 39-44)
 *
 * The card's I/O rail comes from the P4's on-chip LDO channel 4. The SD
 * controller is shared with the C5 radio's link (slot 1), so once it is
 * started it is never shut down: a missing or unusable card is handled here
 * without IDF's mount helper, which stops the controller when a mount fails.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diskio_impl.h"
#include "diskio_sdmmc.h"
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

static const char *TAG = "card";

static sdmmc_host_t host = SDMMC_HOST_DEFAULT();
static sdmmc_card_t card;
static bool host_up, card_up, registered;
static FATFS *fs;
static BYTE pdrv = 0xff;
static card_state_t state = CARD_MISSING;

static bool start_host(void)
{
	if (host_up) return true;
	host.slot = SDMMC_HOST_SLOT_0;
	host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
	sd_pwr_ctrl_ldo_config_t ldo_config = {.ldo_chan_id = 4};
	sd_pwr_ctrl_handle_t pwr = NULL;
	if (sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &pwr) != ESP_OK) {
		ESP_LOGE(TAG, "card power (LDO 4) failed");
		return false;
	}
	host.pwr_ctrl_handle = pwr;
	esp_err_t err = sdmmc_host_init();
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
		ESP_LOGE(TAG, "SD controller failed: %s", esp_err_to_name(err));
		return false;
	}
	sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
	slot.width = 4;
	if (sdmmc_host_init_slot(SDMMC_HOST_SLOT_0, &slot) != ESP_OK) {
		ESP_LOGE(TAG, "card slot failed");
		return false;
	}
	host_up = true;
	return true;
}

static bool probe(void)
{
	if (sdmmc_card_init(&host, &card) == ESP_OK) return true;
	if (host.max_freq_khz != SDMMC_FREQ_DEFAULT) {
		host.max_freq_khz = SDMMC_FREQ_DEFAULT;	/* some cards only manage 20 MHz */
		if (sdmmc_card_init(&host, &card) == ESP_OK) return true;
		host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
	}
	return false;
}

static card_state_t mount(void)
{
	char drv[3] = {(char)('0' + pdrv), ':', 0};
	FRESULT res = FR_NOT_READY;
	for (int tries = 0; tries < 3; tries++) {
		res = f_mount(fs, drv, 1);
		if (res == FR_OK) {
			ESP_LOGI(TAG, "card mounted: %s, %llu MB", card.cid.name, (unsigned long long)board_card_size_mb());
			return CARD_OK;
		}
		if (res == FR_NO_FILESYSTEM) {
			ESP_LOGW(TAG, "card has no FAT file system");
			return CARD_UNUSABLE;	/* only this is worth offering to erase */
		}
		vTaskDelay(pdMS_TO_TICKS(200));
	}
	/* A read error on a good card: never offer to erase it; treat it as missing */
	ESP_LOGE(TAG, "card won't read (%d)", res);
	card_up = false;
	return CARD_MISSING;
}

card_state_t board_card_init(void)
{
	if (!start_host()) return state = CARD_MISSING;
	if (!card_up) {
		if (!probe()) return state = CARD_MISSING;
		card_up = true;
	}
	if (!registered) {
		if (ff_diskio_get_drive(&pdrv) != ESP_OK) return state = CARD_UNUSABLE;
		ff_diskio_register_sdmmc(pdrv, &card);
		char drv[3] = {(char)('0' + pdrv), ':', 0};
		esp_vfs_fat_conf_t conf = {.base_path = BOARD_CARD_DIR, .fat_drive = drv, .max_files = 8};
		esp_err_t err = esp_vfs_fat_register_cfg(&conf, &fs);
		if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return state = CARD_UNUSABLE;
		registered = true;
	}
	return state = mount();
}

card_state_t board_card_state(void) { return state; }

uint64_t board_card_size_mb(void)
{
	return card_up ? (uint64_t)card.csd.capacity * card.csd.sector_size / (1024 * 1024) : 0;
}

uint64_t board_card_free_mb(void)
{
	if (state != CARD_OK) return 0;
	DWORD clusters;
	FATFS *f;
	char drv[3] = {(char)('0' + pdrv), ':', 0};
	if (f_getfree(drv, &clusters, &f) != FR_OK) return 0;
	return (uint64_t)clusters * f->csize * f->ssize / (1024 * 1024);
}

/* What an unusable card holds, from its first sectors: "exFAT", "NTFS" or "unknown" */
static const char *foreign_format(void)
{
	uint8_t *sec = heap_caps_malloc(card.csd.sector_size, MALLOC_CAP_DMA);
	const char *name = "unknown";
	if (!sec) return name;
	if (sdmmc_read_sectors(&card, sec, 0, 1) == ESP_OK) {
		uint32_t start = 0;
		if (memcmp(sec + 3, "EXFAT", 5) && memcmp(sec + 3, "NTFS", 4) && sec[510] == 0x55 && sec[511] == 0xaa) {
			start = sec[0x1c6] | sec[0x1c7] << 8 | sec[0x1c8] << 16 | (uint32_t)sec[0x1c9] << 24;
			if (start && sdmmc_read_sectors(&card, sec, start, 1) != ESP_OK) start = 0, sec[3] = 0;
		}
		if (!memcmp(sec + 3, "EXFAT", 5)) name = "exFAT";
		else if (!memcmp(sec + 3, "NTFS", 4)) name = "NTFS";
	}
	free(sec);
	return name;
}

const char *board_card_format_name(void)
{
	if (state == CARD_UNUSABLE && card_up) return foreign_format();
	if (state != CARD_OK) return "unknown";
	switch (fs->fs_type) {
	case FS_FAT12: return "FAT12";
	case FS_FAT16: return "FAT16";
	case FS_FAT32: return "FAT32";
	default: return "exFAT";
	}
}

bool board_card_erase(void)
{
	if (!card_up || !registered) return false;
	char drv[3] = {(char)('0' + pdrv), ':', 0};
	f_mount(NULL, drv, 0);
	const size_t work_size = 64 * 1024;
	void *work = malloc(work_size);
	if (!work) return false;
	/* FAT32 with 32 KB clusters: big files (the 1 GB disk) read fastest that way */
	const MKFS_PARM opt = {FM_FAT32, 2, 0, 0, 32 * 1024};
	ESP_LOGW(TAG, "erasing the card");
	FRESULT res = f_mkfs(drv, &opt, work, work_size);
	free(work);
	if (res != FR_OK) {
		ESP_LOGE(TAG, "erase failed (%d)", res);
		state = CARD_UNUSABLE;
		return false;
	}
	state = mount();
	return state == CARD_OK;
}
