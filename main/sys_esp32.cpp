/*
 * sys_esp32.cpp - disk images on the memory card
 *
 * Every Mac volume is a plain image file on the FAT32 card. No floppy,
 * CD-ROM or serial hardware.
 *
 * Images are read through FatFs directly, with its fast-seek map: through
 * stdio every read walked the file's cluster chain from the start, about
 * 10 ms per read deep in a 1 GB disk, which made start-up three minutes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "sys.h"
#include "web_screen.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ff.h"

static const char *TAG = "sys";

/* Disk statistics for the speed log */
volatile uint32 disk_reads, disk_read_kb, disk_read_us, disk_writes;

extern "C" uint32_t web_screen_disk_count(void) { return disk_reads + disk_writes; }

struct file_handle {
	file_handle *next;	/* open images, for SysFlushAll */
	FIL fil;
	DWORD *clmt;	/* fast-seek cluster map */
	loff_t size;
	bool read_only;
	bool is_cdrom;
};

static file_handle *open_files;

/* Write every open image's pending data to the card (before power-off) */
void SysFlushAll(void)
{
	for (file_handle *fh = open_files; fh; fh = fh->next)
		if (!fh->read_only) f_sync(&fh->fil);
}

/* "/sd/name" -> FatFs "0:/name" (the card is the only FAT volume) */
static void fatfs_path(const char *name, char *out, size_t size)
{
	const char *rest = strncmp(name, "/sd/", 4) == 0 ? name + 3 : name;
	snprintf(out, size, "0:%s", rest);
}

void SysInit(void) {}
void SysExit(void) {}
void SysAddFloppyPrefs(void) {}
void SysAddDiskPrefs(void) {}
void SysAddCDROMPrefs(void) {}
void SysAddSerialPrefs(void) {}

void *Sys_open(const char *name, bool read_only, bool is_cdrom)
{
	if (!name || !*name) return NULL;
	char path[300];
	fatfs_path(name, path, sizeof(path));
	file_handle *fh = new file_handle();
	FRESULT r = read_only ? FR_DENIED : f_open(&fh->fil, path, FA_READ | FA_WRITE);
	if (r != FR_OK) {
		r = f_open(&fh->fil, path, FA_READ);
		read_only = true;
	}
	if (r != FR_OK) {
		ESP_LOGW(TAG, "can't open %s (FatFs error %d)", name, (int)r);
		delete fh;
		return NULL;
	}
	fh->size = f_size(&fh->fil);
	fh->read_only = read_only;
	fh->is_cdrom = is_cdrom;

	/* Build the fast-seek map; a freshly copied image is a handful of fragments */
	UINT entries = 64;
	for (int tries = 0; tries < 6; tries++, entries *= 4) {
		fh->clmt = (DWORD *)heap_caps_malloc(entries * sizeof(DWORD), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
		if (!fh->clmt) break;
		fh->clmt[0] = entries;
		fh->fil.cltbl = fh->clmt;
		r = f_lseek(&fh->fil, CREATE_LINKMAP);
		if (r == FR_OK) break;
		fh->fil.cltbl = NULL;
		heap_caps_free(fh->clmt);
		fh->clmt = NULL;
		if (r != FR_NOT_ENOUGH_CORE) break;
	}
	fh->next = open_files;
	open_files = fh;
	ESP_LOGI(TAG, "opened %s (%lld KB%s, %s)", name, (long long)(fh->size / 1024),
	         read_only ? ", read only" : "",
	         fh->clmt ? "fast seek" : "slow seek: no cluster map");
	return fh;
}

void Sys_close(void *arg)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh) return;
	for (file_handle **p = &open_files; *p; p = &(*p)->next)
		if (*p == fh) { *p = fh->next; break; }
	f_close(&fh->fil);
	if (fh->clmt) heap_caps_free(fh->clmt);
	delete fh;
}

size_t Sys_read(void *arg, void *buffer, loff_t offset, size_t length)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh) return 0;
	uint64 t0 = GetTicks_usec();
	UINT n = 0;
	if (f_lseek(&fh->fil, (FSIZE_t)offset) != FR_OK || f_read(&fh->fil, buffer, length, &n) != FR_OK) n = 0;
	disk_reads++;
	disk_read_kb += n / 1024;
	disk_read_us += (uint32)(GetTicks_usec() - t0);
	return n;
}

size_t Sys_write(void *arg, void *buffer, loff_t offset, size_t length)
{
	file_handle *fh = (file_handle *)arg;
	if (!fh || fh->read_only) return 0;
	UINT n = 0;
	/* With a cluster map FatFs can't grow the file, which a disk image never needs */
	if (offset + (loff_t)length > fh->size) length = offset < fh->size ? (size_t)(fh->size - offset) : 0;
	if (f_lseek(&fh->fil, (FSIZE_t)offset) != FR_OK || f_write(&fh->fil, buffer, length, &n) != FR_OK) n = 0;
	disk_writes = disk_writes + 1;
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
