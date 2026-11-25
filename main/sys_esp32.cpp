/*
 * sys_esp32.cpp - disk images on the memory card
 *
 * Every Mac volume is a plain image file on the FAT32 card. No floppy,
 * CD-ROM or serial hardware.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "sys.h"

#include "esp_log.h"

static const char *TAG = "sys";

struct file_handle {
	FILE *f;
	loff_t size;
	bool read_only;
	bool is_cdrom;
};

void SysInit(void) {}
void SysExit(void) {}
void SysAddFloppyPrefs(void) {}
void SysAddDiskPrefs(void) {}
void SysAddCDROMPrefs(void) {}
void SysAddSerialPrefs(void) {}

void *Sys_open(const char *name, bool read_only, bool is_cdrom)
{
	if (!name || !*name) return NULL;
	FILE *f = read_only ? NULL : fopen(name, "r+b");
	if (!f) {
		f = fopen(name, "rb");
		read_only = true;
	}
	if (!f) {
		ESP_LOGW(TAG, "can't open %s", name);
		return NULL;
	}
	setvbuf(f, NULL, _IONBF, 0);	/* the core reads whole blocks; skip stdio's copy */
	fseek(f, 0, SEEK_END);
	file_handle *fh = new file_handle;
	fh->f = f;
	fh->size = ftell(f);
	fh->read_only = read_only;
	fh->is_cdrom = is_cdrom;
	ESP_LOGI(TAG, "opened %s (%lld KB%s)", name, (long long)(fh->size / 1024), read_only ? ", read only" : "");
	return fh;
}

void Sys_close(void *arg)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh) return;
	fclose(fh->f);
	delete fh;
}

size_t Sys_read(void *arg, void *buffer, loff_t offset, size_t length)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh || fseek(fh->f, (long)offset, SEEK_SET) != 0) return 0;
	return fread(buffer, 1, length, fh->f);
}

size_t Sys_write(void *arg, void *buffer, loff_t offset, size_t length)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh || fh->read_only || fseek(fh->f, (long)offset, SEEK_SET) != 0) return 0;
	size_t n = fwrite(buffer, 1, length, fh->f);
	return n;
}

loff_t SysGetFileSize(void *arg)
{
	file_handle *fh = (file_handle *)arg;
	return fh ? fh->size : 0;
}

void SysEject(void *arg) { (void)arg; }
bool SysFormat(void *arg) { (void)arg; return false; }
bool SysIsReadOnly(void *arg) { file_handle *fh = (file_handle *)arg; return fh ? fh->read_only : true; }
bool SysIsFixedDisk(void *arg) { (void)arg; return true; }
bool SysIsDiskInserted(void *arg) { return arg != NULL; }
void SysPreventRemoval(void *arg) { (void)arg; }
void SysAllowRemoval(void *arg) { (void)arg; }

bool SysCDReadTOC(void *, uint8 *) { return false; }
bool SysCDGetPosition(void *, uint8 *) { return false; }
bool SysCDPlay(void *, uint8, uint8, uint8, uint8, uint8, uint8) { return false; }
bool SysCDPause(void *) { return false; }
bool SysCDResume(void *) { return false; }
bool SysCDStop(void *, uint8, uint8, uint8) { return false; }
bool SysCDScan(void *, uint8, uint8, uint8, bool) { return false; }
void SysCDSetVolume(void *, uint8, uint8) {}
void SysCDGetVolume(void *, uint8 &left, uint8 &right) { left = right = 0; }
