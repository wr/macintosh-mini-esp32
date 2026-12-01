/*
 * disks.c - the Mac's disks: every disk image on the card, which one starts
 * up the Mac, and bringing new ones in
 *
 * Every disk image in the card's root (.hda, .dsk, .img, .hfv) is one of the
 * Mac's disks and shows up on its desktop, unless the owner has unmounted it
 * in the Disks window: then it stays on the card and the Mac isn't given it.
 * The startup disk goes first in Basilisk II's list, which is the one the
 * Mac starts from: Basilisk II clears the Mac's own startup-disk setting at
 * every start. Basilisk II takes its disks when it starts, so mounting and
 * unmounting wait for the Mac's next restart.
 *
 * A disk coming in is checked from its first 2 KB before anything is
 * written: an Apple partition map (most disk images, BlueSCSI's too) or a
 * bare HFS or HFS+ volume, or a DiskCopy 4.2 image (floppies), whose header
 * is dropped. A .zip is opened as it streams and its first disk is taken.
 * It's written to NAME.part and gets its name once it's complete.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "disks.h"
#include "board.h"
#include "downloads.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "miniz.h"
#include "nvs.h"

static const char *TAG = "disks";

#define SAY(...) snprintf(why, why_size, __VA_ARGS__)
#define MIN_DISK (400 * 1024)	/* a 400K floppy */
#define DMA_RESERVE (40 * 1024)	/* on-chip DMA memory a disk coming in leaves for the card's reads and Wi-Fi */
#define SPARE_MB 16	/* left free on the card */

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static const char *suffix(const char *name)
{
	const char *dot = strrchr(name, '.');
	return dot ? dot : name + strlen(name);
}

static bool is_disk_name(const char *name)
{
	const char *s = suffix(name);
	return !strcasecmp(s, ".hda") || !strcasecmp(s, ".dsk") || !strcasecmp(s, ".img") || !strcasecmp(s, ".hfv");
}

/* ---------------------------------------------------------------- names */

/* Mac OS Roman 0x80-0xff as Unicode */
static const uint16_t MAC_ROMAN[128] = {
	0x00c4, 0x00c5, 0x00c7, 0x00c9, 0x00d1, 0x00d6, 0x00dc, 0x00e1, 0x00e0, 0x00e2, 0x00e4, 0x00e3, 0x00e5, 0x00e7, 0x00e9, 0x00e8,
	0x00ea, 0x00eb, 0x00ed, 0x00ec, 0x00ee, 0x00ef, 0x00f1, 0x00f3, 0x00f2, 0x00f4, 0x00f6, 0x00f5, 0x00fa, 0x00f9, 0x00fb, 0x00fc,
	0x2020, 0x00b0, 0x00a2, 0x00a3, 0x00a7, 0x2022, 0x00b6, 0x00df, 0x00ae, 0x00a9, 0x2122, 0x00b4, 0x00a8, 0x2260, 0x00c6, 0x00d8,
	0x221e, 0x00b1, 0x2264, 0x2265, 0x00a5, 0x00b5, 0x2202, 0x2211, 0x220f, 0x03c0, 0x222b, 0x00aa, 0x00ba, 0x03a9, 0x00e6, 0x00f8,
	0x00bf, 0x00a1, 0x00ac, 0x221a, 0x0192, 0x2248, 0x2206, 0x00ab, 0x00bb, 0x2026, 0x00a0, 0x00c0, 0x00c3, 0x00d5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0x00f7, 0x25ca, 0x00ff, 0x0178, 0x2044, 0x20ac, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb, 0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4,
	0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af, 0x02d8, 0x02d9, 0x02da, 0x00b8, 0x02dd, 0x02db, 0x02c7,
};

/* A volume's name (a Pascal string in Mac OS Roman) as UTF-8 */
static void mac_name(const uint8_t *p, char *out, size_t size)
{
	size_t n = 0;
	int len = p[0] > 27 ? 27 : p[0];
	for (int i = 1; i <= len && n + 4 < size; i++) {
		unsigned c = p[i] < 0x80 ? p[i] : MAC_ROMAN[p[i] - 0x80];
		if (c < 0x20 || c == 0x7f) continue;
		if (c < 0x80) out[n++] = (char)c;
		else if (c < 0x800) out[n++] = (char)(0xc0 | c >> 6), out[n++] = (char)(0x80 | (c & 63));
		else out[n++] = (char)(0xe0 | c >> 12), out[n++] = (char)(0x80 | (c >> 6 & 63)), out[n++] = (char)(0x80 | (c & 63));
	}
	out[n] = 0;
}

static bool read_at(FILE *f, long off, uint8_t *buf, size_t n)
{
	return fseek(f, off, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

/* The volume's name and whether it has a System Folder. Like Basilisk II,
 * a partitioned disk's volume is its first Apple_HFS partition. */
static bool volume_info(const char *path, char *name, size_t name_size, bool *boots)
{
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	uint8_t b[512];
	long vol = 0;
	bool ok = read_at(f, 0, b, sizeof(b));
	if (ok && be16(b) == 0x4552) {	/* "ER": a partition map */
		ok = false;
		for (int i = 1; i <= 64 && read_at(f, i * 512L, b, sizeof(b)) && be16(b) == 0x504d; i++) {	/* "PM" */
			if (strncmp((const char *)b + 48, "Apple_HFS", 32) == 0) {
				vol = (long)be32(b + 8) * 512;
				ok = true;
				break;
			}
			if (i >= (int)be32(b + 4)) break;
		}
	}
	ok = ok && read_at(f, vol + 1024, b, sizeof(b));
	fclose(f);
	if (!ok) return false;
	uint16_t sig = be16(b);
	if (sig == 0x4244) {	/* "BD": HFS, maybe wrapping an HFS+ volume of the same name */
		mac_name(b + 36, name, name_size);
		*boots = be32(b + 92) != 0;	/* drFndrInfo[0]: the System Folder */
		return true;
	}
	if (sig == 0x482b || sig == 0x4858) {	/* "H+", "HX": its name is deep in the catalog */
		name[0] = 0;
		*boots = be32(b + 80) != 0;	/* finderInfo[0] */
		return true;
	}
	return false;
}

/* ---------------------------------------------------------------- deleted at restart */

/* A disk to delete at the Mini's next start has a file of the same name in
 * this folder, holding the disk's size: a disk of that name put on the card
 * since, at another size, is a different disk and stays. The mark is written
 * whole as it closes; one cut off part way doesn't match, so the disk stays
 * rather than the wrong one going. A Mac reading the card hides the folder. */
#define MARKS BOARD_CARD_DIR "/.delete"

static volatile bool any_marked;

static void mark_path(const char *file, char *path, size_t size)
{
	snprintf(path, size, "%s/%s", MARKS, file);
}

static bool is_marked(const char *file, uint64_t size)
{
	char path[300];
	mark_path(file, path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return false;
	unsigned long long was = 0;
	bool same = fscanf(f, "%llu", &was) == 1 && was == size;
	fclose(f);
	return same;
}

/* A mark that still holds: its disk is there, at the size the mark says */
static bool mark_holds(const char *file)
{
	char path[300];
	struct stat st;
	snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, file);
	return disks_valid_file(file) && stat(path, &st) == 0 && is_marked(file, (uint64_t)st.st_size);
}

/* The marked files, as many as fit (read whole before any is deleted) */
static int read_marks(char (*out)[80], int max)
{
	DIR *dir = board_card_state() == CARD_OK ? opendir(MARKS) : NULL;
	if (!dir) return 0;
	int n = 0;
	struct dirent *e;
	while (n < max && (e = readdir(dir)))
		if (e->d_name[0] != '.' && strlen(e->d_name) < sizeof(out[0])) strlcpy(out[n++], e->d_name, sizeof(out[0]));
	closedir(dir);
	return n;
}

bool disks_mark(const char *file, bool on)
{
	if (!disks_valid_file(file)) return false;
	char path[300];
	mark_path(file, path, sizeof(path));
	bool ok;
	if (on) {
		char disk[300];
		struct stat st;
		snprintf(disk, sizeof(disk), "%s/%s", BOARD_CARD_DIR, file);
		mkdir(MARKS, 0755);
		FILE *f = stat(disk, &st) == 0 ? fopen(path, "w") : NULL;
		ok = f && fprintf(f, "%llu\n", (unsigned long long)st.st_size) > 0;
		if (f && fclose(f) != 0) ok = false;
		if (!ok) unlink(path);
	} else {
		ok = unlink(path) == 0 || errno == ENOENT;
	}
	char (*marks)[80] = heap_caps_malloc(DISKS_MAX * sizeof(*marks), MALLOC_CAP_SPIRAM);
	int n = marks ? read_marks(marks, DISKS_MAX) : 0, live = 0;
	for (int i = 0; i < n; i++) live += mark_holds(marks[i]);
	free(marks);
	any_marked = live > 0;
	ESP_LOGI(TAG, "%s %s%s", on ? "marked" : "unmarked", file, ok ? "" : ": couldn't write to the card");
	return ok;
}

bool disks_marked_any(void)
{
	return any_marked;
}

/* Once a start, as soon as the card is there: a disk marked after that waits
 * for the next restart, as the page says. The disk goes before its mark: cut
 * off between the two, the next start finds a mark with no disk and drops it.
 * A disk that won't go loses its mark too, so it shows as it is, and can be
 * deleted again. */
void disks_delete_marked(void)
{
	static bool swept;
	if (swept || board_card_state() != CARD_OK) return;
	swept = true;
	char (*marks)[80] = heap_caps_malloc(DISKS_MAX * sizeof(*marks), MALLOC_CAP_SPIRAM);
	int n = marks ? read_marks(marks, DISKS_MAX) : 0;
	char path[300];
	for (int i = 0; i < n; i++) {
		if (mark_holds(marks[i])) disks_remove(marks[i]);	/* forgets it as the startup disk, if it was */
		else if (disks_valid_file(marks[i])) ESP_LOGW(TAG, "kept %s: it isn't the disk that was deleted", marks[i]);
		mark_path(marks[i], path, sizeof(path));
		unlink(path);
	}
	free(marks);
	rmdir(MARKS);	/* the folder is there only while a disk is marked */
}

/* ---------------------------------------------------------------- the list */

#define NVS_NS "disks"

static void chosen(char *file, size_t size)
{
	file[0] = 0;
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
	size_t len = size;
	if (nvs_get_str(h, "startup", file, &len) != ESP_OK) file[0] = 0;
	nvs_close(h);
}

bool disks_set_startup(const char *file)
{
	nvs_handle_t h;
	if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
	esp_err_t err = file ? nvs_set_str(h, "startup", file) : nvs_erase_key(h, "startup");
	if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
	if (err == ESP_OK) err = nvs_commit(h);
	nvs_close(h);
	return err == ESP_OK;
}

/* The disks that aren't mounted: their file names in one NVS string, a
 * newline after each. A disk is mounted unless it's named here, so one put
 * on the card by hand is the Mac's, as it always was. */
#define OFF_SIZE (DISKS_MAX * 80 + 1)

static char *off_read(void)
{
	char *list = heap_caps_calloc(1, OFF_SIZE, MALLOC_CAP_SPIRAM);
	nvs_handle_t h;
	if (!list || nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return list;
	size_t len = OFF_SIZE;
	if (nvs_get_str(h, "off", list, &len) != ESP_OK) list[0] = 0;
	nvs_close(h);
	return list;
}

static bool off_has(const char *list, const char *file)
{
	size_t len = strlen(file);
	for (const char *p = list; p && *p; p = strchr(p, '\n') + 1) {
		if (strncmp(p, file, len) == 0 && p[len] == '\n') return true;
		if (!strchr(p, '\n')) break;
	}
	return false;
}

bool disks_set_mounted(const char *file, bool on)
{
	char *list = off_read(), *out = heap_caps_calloc(1, OFF_SIZE, MALLOC_CAP_SPIRAM);
	bool ok = list && out;
	if (ok && off_has(list, file) == !on) {	/* as it is already */
		free(list);
		free(out);
		return true;
	}
	size_t len = strlen(file), used = 0;
	for (const char *p = list; ok && *p;) {	/* the others, as they were */
		const char *end = strchr(p, '\n');
		if (!end) break;
		size_t n = (size_t)(end - p) + 1;
		if (!(n == len + 1 && strncmp(p, file, len) == 0)) memcpy(out + used, p, n), used += n;
		p = end + 1;
	}
	if (ok && !on) {
		if (used + len + 2 > OFF_SIZE) ok = false;
		else used += (size_t)sprintf(out + used, "%s\n", file);
	}
	nvs_handle_t h;
	if (ok && nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
		esp_err_t err = used ? nvs_set_str(h, "off", out) : nvs_erase_key(h, "off");
		if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
		if (err == ESP_OK) err = nvs_commit(h);
		nvs_close(h);
		ok = err == ESP_OK;
	} else {
		ok = false;
	}
	free(list);
	free(out);
	ESP_LOGI(TAG, "%s %s%s", on ? "mounted" : "unmounted", file, ok ? "" : ": couldn't save that");
	return ok;
}

/* What the Mac was given at this start, to tell what a restart would change */
static char (*given)[80];
static int n_given;
static bool given_known;

void disks_given(const char *file)
{
	if (!given) given = heap_caps_calloc(DISKS_MAX, sizeof(*given), MALLOC_CAP_SPIRAM);
	given_known = given != NULL;
	if (file && given && n_given < DISKS_MAX) strlcpy(given[n_given++], file, sizeof(given[0]));
}

static bool was_given(const char *file)
{
	for (int i = 0; i < n_given; i++)
		if (strcmp(given[i], file) == 0) return true;
	return false;
}

bool disks_is_open(const char *file)
{
	return !given_known || was_given(file);
}

static int order(const void *a, const void *b)
{
	const disk_info_t *x = a, *y = b;
	if (x->startup != y->startup) return x->startup ? -1 : 1;
	if (x->mounted != y->mounted) return x->mounted ? -1 : 1;
	if (x->ours != y->ours) return x->ours ? -1 : 1;
	return strcasecmp(x->name, y->name);
}

int disks_list(disk_info_t *out, int max)
{
	DIR *dir = board_card_state() == CARD_OK ? opendir(BOARD_CARD_DIR) : NULL;
	if (!dir) return 0;
	int n = 0;
	struct dirent *e;
	char path[300];
	while (n < max && (e = readdir(dir))) {
		if (e->d_name[0] == '.' || !is_disk_name(e->d_name) || strlen(e->d_name) >= sizeof(out->file)) continue;
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, e->d_name);
		struct stat st;
		if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < MIN_DISK) continue;
		/* Only Mac volumes: a PC's .img on the card isn't the Mac's to offer to initialise */
		disk_info_t *d = &out[n];
		memset(d, 0, sizeof(*d));
		if (!volume_info(path, d->name, sizeof(d->name), &d->boots)) continue;
		n++;
		strlcpy(d->file, e->d_name, sizeof(d->file));
		d->size = (uint64_t)st.st_size;
		d->marked = is_marked(d->file, d->size);
		d->ours = strcmp(d->file, DISK_NAME ".hda") == 0;
		if (!d->name[0]) {
			strlcpy(d->name, d->file, sizeof(d->name));
			char *dot = strrchr(d->name, '.');
			if (dot && dot != d->name) *dot = 0;
		}
	}
	closedir(dir);

	char *off = off_read();
	for (int i = 0; i < n; i++) out[i].mounted = !off || !off_has(off, out[i].file);
	free(off);

	char want[80];
	chosen(want, sizeof(want));
	int pick = -1;
	for (int i = 0; i < n && pick < 0; i++)
		if (out[i].mounted && out[i].boots && strcmp(out[i].file, want) == 0) pick = i;
	for (int i = 0; i < n && pick < 0; i++)
		if (out[i].mounted && out[i].boots && out[i].ours) pick = i;
	for (int i = 0; i < n && pick < 0; i++)
		if (out[i].mounted && out[i].boots) pick = i;
	/* None of the Mac's disks can start it up (the one that could was taken
	 * off the card): one that isn't mounted does, rather than no Mac at all */
	for (int i = 0; i < n && pick < 0; i++)
		if (out[i].boots && out[i].ours) pick = i;
	for (int i = 0; i < n && pick < 0; i++)
		if (out[i].boots) pick = i;
	if (pick >= 0) out[pick].startup = out[pick].mounted = true;
	for (int i = 0; i < n; i++) out[i].pending = given_known && out[i].mounted != was_given(out[i].file);
	qsort(out, n, sizeof(*out), order);
	return n;
}

static disk_info_t *list_buf(int *n)
{
	disk_info_t *d = heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
	*n = d ? disks_list(d, DISKS_MAX) : 0;
	return d;
}

bool disks_any_bootable(void)
{
	int n;
	disk_info_t *d = list_buf(&n);
	bool any = n > 0 && d[0].boots;	/* a disk that boots comes first */
	free(d);
	return any;
}

void disks_startup(char *file, size_t size)
{
	int n;
	disk_info_t *d = list_buf(&n);
	file[0] = 0;
	if (n && d[0].startup) strlcpy(file, d[0].file, size);
	free(d);
}

bool disks_valid_file(const char *file)
{
	if (!file[0] || file[0] == '.' || strchr(file, '/') || !is_disk_name(file)) return false;
	char path[300];
	snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, file);
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool disks_remove(const char *file)
{
	if (!disks_valid_file(file)) return false;
	char path[300], want[80];
	snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, file);
	chosen(want, sizeof(want));
	if (strcmp(want, file) == 0) disks_set_startup(NULL);
	bool ok = unlink(path) == 0;
	if (ok) disks_set_mounted(file, true);	/* another disk of that name starts out mounted */
	ESP_LOGI(TAG, "%s %s", ok ? "removed" : "couldn't remove", file);
	return ok;
}

/* ---------------------------------------------------------------- the job */

disk_job_t disk_job;
static SemaphoreHandle_t job_lock;

void disks_clean_up(void)
{
	if (!job_lock) job_lock = xSemaphoreCreateMutex();
	DIR *dir = board_card_state() == CARD_OK ? opendir(BOARD_CARD_DIR) : NULL;
	if (!dir) return;
	struct dirent *e;
	char path[300];
	while ((e = readdir(dir))) {
		if (strcasecmp(suffix(e->d_name), ".part") != 0) continue;
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, e->d_name);
		if (unlink(path) == 0) ESP_LOGI(TAG, "removed %s, left by a transfer that didn't finish", e->d_name);
	}
	closedir(dir);
}

bool disks_job_claim(disk_job_kind_t kind, const char *name, uint64_t total)
{
	if (!job_lock) job_lock = xSemaphoreCreateMutex();
	xSemaphoreTake(job_lock, portMAX_DELAY);
	bool free_ = disk_job.state != JOB_RUNNING;
	if (free_) {
		disk_job.kind = (char)kind;
		disk_job.id++;
		strlcpy(disk_job.name, name, sizeof(disk_job.name));
		disk_job.file[0] = 0;
		disk_job.why[0] = 0;
		disk_job.done = 0;
		disk_job.total = total;
		disk_job.state = JOB_RUNNING;
	}
	xSemaphoreGive(job_lock);
	return free_;
}

void disks_job_finish(bool ok, const char *why)
{
	if (!ok && why) strlcpy(disk_job.why, why, sizeof(disk_job.why));
	disk_job.state = ok ? JOB_DONE : JOB_FAILED;
	if (ok) ESP_LOGI(TAG, "%c job done: %s", disk_job.kind, disk_job.file);
	else ESP_LOGW(TAG, "%c job failed: %s", disk_job.kind, disk_job.why);
}

/* ---------------------------------------------------------------- what came in */

#define HEAD 2304	/* the first 2 KB, and a DiskCopy header before it */

enum { KIND_NONE, KIND_DISK, KIND_DC42 };

/* What the start of a file is. A disk: *skip bytes at the front to drop and
 * *limit, if not 0, the disk's own length (a DiskCopy image's tags follow it). */
static int check_head(const uint8_t *h, size_t n, const char *name, size_t *skip, uint64_t *limit, bool *partitioned,
                      char *why, size_t why_size)
{
	*skip = 0, *limit = 0, *partitioned = false;
	if (n >= 1026 && be16(h) == 0x4552 && be16(h + 512) == 0x504d) {	/* "ER", "PM": a partition map */
		*partitioned = true;
		return KIND_DISK;
	}
	if (n >= 1026 && (be16(h + 1024) == 0x4244 || be16(h + 1024) == 0x482b || be16(h + 1024) == 0x4858))
		return KIND_DISK;	/* a bare HFS or HFS+ volume */
	if (n >= 84 + 1026 && h[0] >= 1 && h[0] <= 63 && be16(h + 0x52) == 0x0100) {	/* DiskCopy 4.2 */
		if (be16(h + 84 + 1024) == 0xd2d7) {
			SAY("That's a 400K floppy from the first Macs, which Mac OS 8.1 can't read.");
			return KIND_NONE;
		}
		if (be16(h + 84 + 1024) == 0x4244) {
			*skip = 84;
			*limit = be32(h + 0x40);
			return KIND_DC42;
		}
	}
	const char *s = suffix(name);
	if (n >= 4 && (memcmp(h, "SIT!", 4) == 0 || memcmp(h, "StuffIt", 7 < n ? 7 : n) == 0 || !strcasecmp(s, ".sit") ||
	               !strcasecmp(s, ".sea")))
		SAY("That's a StuffIt archive, not a disk image. Open it with StuffIt Expander or The Unarchiver to get the disk "
		    "image out, then add that.");
	else if (n >= 4 && (memcmp(h, "7z\xbc\xaf", 4) == 0 || memcmp(h, "Rar!", 4) == 0 || (h[0] == 0x1f && h[1] == 0x8b)))
		SAY("That's a compressed archive. Unpack it first, then add the disk image inside.");
	else if (!strcasecmp(s, ".dmg"))
		SAY("That's a disk image for Mac OS X, which this Mac can't use. It needs an older kind: .hda, .dsk, .img or .hfv.");
	else if (!strcasecmp(s, ".iso") || !strcasecmp(s, ".toast") || !strcasecmp(s, ".cdr"))
		SAY("That's a CD image. The Mini has no CD drive, so it can't use it.");
	else
		SAY("That file isn't a Mac disk image.");
	return KIND_NONE;
}

/* A safe file name for the card: the name without its suffix, then ext */
static void card_name(const char *from, const char *ext, char *out, size_t size)
{
	char base[64];
	size_t n = 0;
	const char *slash = strrchr(from, '/');
	if (slash) from = slash + 1;
	const char *end = suffix(from);
	if (!strcasecmp(end, ".hda") || !strcasecmp(end, ".dsk") || !strcasecmp(end, ".img") || !strcasecmp(end, ".hfv"))
		ext = end;
	else if (strcasecmp(end, ".image") && strcasecmp(end, ".dc42") && strcasecmp(end, ".dmg") && strcasecmp(end, ".toast") &&
	         strcasecmp(end, ".iso") && strcasecmp(end, ".cdr") && strcasecmp(end, ".zip") && strcasecmp(end, ".bin"))
		end = from + strlen(from);	/* not a suffix: part of the name */
	for (const char *p = from; p < end && n + 1 < sizeof(base) - 4; p++) {
		char c = *p;
		bool fine = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr(" -_.()+&,'", c);
		if (n == 0 && (c == '.' || c == ' ')) fine = false;
		base[n] = fine ? c : '-';
		n++;
	}
	while (n && (base[n - 1] == ' ' || base[n - 1] == '.')) n--;
	base[n] = 0;
	if (!n) strlcpy(base, "Disk", sizeof(base));
	char path[300];
	struct stat st;
	snprintf(out, size, "%s%s", base, ext);
	for (int i = 2; i < 100; i++) {
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, out);
		char part[310];
		snprintf(part, sizeof(part), "%s.part", path);
		if (stat(path, &st) != 0 && stat(part, &st) != 0) return;
		snprintf(out, size, "%s %d%s", base, i, ext);
	}
}

void disks_size_text(uint64_t bytes, char *out, size_t size)
{
	uint64_t mb = bytes / (1024 * 1024);
	if (mb >= 1024) snprintf(out, size, "%.1f GB", (double)mb / 1024);
	else if (mb) snprintf(out, size, "%llu MB", (unsigned long long)mb);
	else snprintf(out, size, "%llu KB", (unsigned long long)(bytes / 1024));
}

/* ---------------------------------------------------------------- bringing it in */

enum { W_HEAD, W_WRITE, W_SKIP, W_DONE };	/* the disk writer */
enum { C_SNIFF, C_DISK, C_ZIP };		/* what the content is */
enum { Z_HDR, Z_NAME, Z_EXTRA, Z_DATA, Z_SEEK, Z_END };	/* reading a zip */

typedef struct {
	char name[80];	/* the owner's file */
	uint64_t size;	/* its size, 0 if not known */
	uint64_t content_bytes;	/* after unpacking the browser's compression */

	bool deflated;
	tinfl_decompressor *outer;
	uint8_t *outer_dict;
	size_t outer_ofs;
	bool outer_done;

	int content;
	uint8_t sniff[4];
	size_t sniff_len;

	/* a zip */
	int z;
	uint8_t zh[30];
	size_t zgot, zskip;
	uint16_t zflags, zmethod;
	uint32_t zleft, zusize;
	char zname[128];
	size_t zname_len, zname_need;
	bool zuse;	/* this entry could be the disk */
	tinfl_decompressor *inner;
	uint8_t *inner_dict;
	size_t inner_ofs;
	uint32_t seek;	/* last 4 bytes seen, looking for the next header */

	/* the disk writer */
	int w;
	char entry[128];	/* the name of what's being written */
	uint8_t head[HEAD];
	size_t head_len, skip;
	uint64_t limit, taken;	/* bytes of the entry taken in, after any skip */
	uint64_t size_hint;
	FILE *f;
	char file[80], part[320];
	uint64_t written;
	uint8_t *wbuf;
	size_t wbuf_size, wfill;
	bool got_disk;
	char first_why[160];
} in_t;

static in_t *in;
/* The intake is used from the task bringing a disk in, and given up on from
 * others (an upload whose page went away): one at a time */
static SemaphoreHandle_t in_lock;

static void lock_in(void)
{
	if (!in_lock) in_lock = xSemaphoreCreateMutex();
	xSemaphoreTake(in_lock, portMAX_DELAY);
}

static void unlock_in(void) { xSemaphoreGive(in_lock); }

static void in_free(void)
{
	if (!in) return;
	if (in->f) fclose(in->f);
	if (in->part[0] && !in->got_disk) unlink(in->part);
	free(in->outer);
	free(in->outer_dict);
	free(in->inner);
	free(in->inner_dict);
	heap_caps_free(in->wbuf);
	free(in);
	in = NULL;
}

static void abort_in(void)
{
	if (in && in->f) {
		fclose(in->f);
		in->f = NULL;
	}
	if (in && in->part[0]) unlink(in->part);
	if (in) in->part[0] = 0;
	in_free();
}

void disks_in_abort(void)
{
	lock_in();
	abort_in();
	unlock_in();
}

static bool begin_in(const char *name, uint64_t size, bool deflated, char *why, size_t why_size)
{
	abort_in();
	if (size >= 4ULL * 1024 * 1024 * 1024) {
		SAY("That disk is bigger than 4 GB, more than the SD card can keep in one file.");
		return false;
	}
	in = heap_caps_calloc(1, sizeof(in_t), MALLOC_CAP_SPIRAM);
	if (!in) {
		SAY("The Mini ran out of memory.");
		return false;
	}
	strlcpy(in->name, name, sizeof(in->name));
	in->size = size;
	in->deflated = deflated;
	if (deflated) {
		in->outer = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM);
		in->outer_dict = heap_caps_malloc(TINFL_LZ_DICT_SIZE, MALLOC_CAP_SPIRAM);
		if (!in->outer || !in->outer_dict) {
			SAY("The Mini ran out of memory.");
			in_free();
			return false;
		}
		tinfl_init(in->outer);
	}
	/* Card writes go fastest unbuffered, in big pieces, from on-chip memory (downloads.c),
	 * but only while enough of it stays free for everything else that needs it: the
	 * Mac's own disk reads go through on-chip memory, and so does Wi-Fi. Otherwise
	 * the buffer is in PSRAM, aligned so the card's DMA still reads it directly
	 * (as fast for a download, measured: about 1 MB/s either way over Wi-Fi). */
	size_t spare = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
	for (in->wbuf_size = 32 * 1024; !in->wbuf && in->wbuf_size >= 8192; in->wbuf_size /= 2)
		if (spare >= in->wbuf_size + DMA_RESERVE)
			in->wbuf = heap_caps_aligned_alloc(64, in->wbuf_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
	if (in->wbuf) in->wbuf_size *= 2;	/* undo the last halving */
	else in->wbuf = heap_caps_aligned_alloc(64, in->wbuf_size = 32 * 1024, MALLOC_CAP_SPIRAM);
	if (!in->wbuf) {
		SAY("The Mini ran out of memory.");
		in_free();
		return false;
	}
	return true;
}

bool disks_in_begin(const char *name, uint64_t size, bool deflated, char *why, size_t why_size)
{
	lock_in();
	bool ok = begin_in(name, size, deflated, why, why_size);
	unlock_in();
	return ok;
}

static bool w_write(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	if (in->limit && in->taken + n > in->limit) n = in->taken < in->limit ? (size_t)(in->limit - in->taken) : 0;
	in->taken += n;
	while (n) {
		size_t take = in->wbuf_size - in->wfill < n ? in->wbuf_size - in->wfill : n;
		memcpy(in->wbuf + in->wfill, d, take);
		in->wfill += take, d += take, n -= take;
		if (in->wfill == in->wbuf_size) {
			if (!download_write_block(&in->f, in->part, in->wbuf, in->wfill, &in->written)) {
				SAY("The Mini couldn't write to its SD card. Is it full?");
				return false;
			}
			in->wfill = 0;
		}
	}
	return true;
}

/* The head is in: is it a disk? Outside a zip, not being one is an error;
 * inside, the next entry gets its turn. */
static bool w_decide(char *why, size_t why_size)
{
	char what[160];
	bool partitioned;
	int kind = check_head(in->head, in->head_len, in->entry, &in->skip, &in->limit, &partitioned, what, sizeof(what));
	if (kind == KIND_NONE) {
		if (!in->first_why[0]) strlcpy(in->first_why, what, sizeof(in->first_why));
		if (in->content != C_ZIP) {
			SAY("%s", what);
			return false;
		}
		in->w = W_SKIP;
		return true;
	}
	uint64_t need = in->limit ? in->limit : in->size_hint;
	uint64_t free_mb = board_card_free_mb();
	if (need >= 4ULL * 1024 * 1024 * 1024) {
		SAY("That disk is bigger than 4 GB, more than the SD card can keep in one file.");
		return false;
	}
	if (need && need / (1024 * 1024) + SPARE_MB > free_mb) {
		char a[24], b[24];
		disks_size_text(free_mb * 1024 * 1024, a, sizeof(a));
		disks_size_text(need, b, sizeof(b));
		SAY("The SD card has %s free, and that disk needs %s. Delete a disk to make room.", a, b);
		return false;
	}
	card_name(in->entry, kind == KIND_DISK && partitioned ? ".hda" : ".dsk", in->file, sizeof(in->file));
	snprintf(in->part, sizeof(in->part), "%s/%s.part", BOARD_CARD_DIR, in->file);
	in->f = fopen(in->part, "wb");
	if (!in->f) {
		in->part[0] = 0;
		SAY("The Mini couldn't write to its SD card.");
		return false;
	}
	setvbuf(in->f, NULL, _IONBF, 0);
	ESP_LOGI(TAG, "taking %s as %s", in->entry, in->file);
	in->w = W_WRITE;
	in->taken = 0;
	return in->head_len <= in->skip || w_write(in->head + in->skip, in->head_len - in->skip, why, why_size);
}

static void w_start(const char *entry, uint64_t size_hint)
{
	strlcpy(in->entry, entry, sizeof(in->entry));
	in->w = W_HEAD;
	in->head_len = 0;
	in->size_hint = size_hint;
}

static bool w_put(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	while (n) {
		if (in->w == W_SKIP || in->w == W_DONE) return true;
		if (in->w == W_HEAD) {
			size_t take = HEAD - in->head_len < n ? HEAD - in->head_len : n;
			memcpy(in->head + in->head_len, d, take);
			in->head_len += take, d += take, n -= take;
			if (in->head_len == HEAD && !w_decide(why, why_size)) return false;
			continue;
		}
		return w_write(d, n, why, why_size);
	}
	return true;
}

/* The end of what's being written: finish the disk, or go on to the next entry */
static bool w_end(char *why, size_t why_size)
{
	if (in->w == W_HEAD && !w_decide(why, why_size)) return false;
	if (in->w == W_SKIP) {
		in->w = W_HEAD;
		return true;
	}
	if (in->w != W_WRITE) return true;
	if (in->wfill && !download_write_block(&in->f, in->part, in->wbuf, in->wfill, &in->written)) {
		SAY("The Mini couldn't write to its SD card. Is it full?");
		return false;
	}
	in->wfill = 0;
	bool ok = fclose(in->f) == 0;
	in->f = NULL;
	if (!ok) {
		SAY("The Mini couldn't write to its SD card.");
		return false;
	}
	if ((in->limit && in->taken != in->limit) || in->written < MIN_DISK) {
		SAY("That disk image is damaged or cut short.");
		return false;
	}
	in->got_disk = true;
	in->w = W_DONE;
	return true;
}

/* ---- a zip, as it streams */

static bool zip_put(const uint8_t *d, size_t n, char *why, size_t why_size);

static bool entry_data(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	return !in->zuse || w_put(d, n, why, why_size);
}

/* The entry's data is all in */
static bool entry_end(char *why, size_t why_size)
{
	if (in->zuse && !w_end(why, why_size)) return false;
	in->z = in->got_disk ? Z_END : (in->zflags & 8) ? Z_SEEK : Z_HDR;
	in->zgot = 0;
	in->seek = 0;
	return true;
}

static bool zip_put(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	while (n) {
		switch (in->z) {
		case Z_END:
			return true;
		case Z_SEEK: {	/* after an entry with its sizes after it: find the next header */
			uint8_t c = *d++;
			n--;
			in->seek = in->seek >> 8 | (uint32_t)c << 24;
			if (in->seek == 0x04034b50) {	/* "PK\3\4" */
				memcpy(in->zh, "PK\3\4", 4);
				in->zgot = 4;
				in->z = Z_HDR;
			} else if (in->seek == 0x02014b50 || in->seek == 0x06054b50) {
				in->z = Z_END;
			}
			break;
		}
		case Z_HDR: {
			size_t take = 30 - in->zgot < n ? 30 - in->zgot : n;
			memcpy(in->zh + in->zgot, d, take);
			in->zgot += take, d += take, n -= take;
			if (in->zgot < 4 || (in->zgot < 30 && le32(in->zh) == 0x04034b50)) break;
			if (le32(in->zh) != 0x04034b50) {
				if (le32(in->zh) == 0x02014b50 || le32(in->zh) == 0x06054b50) {
					in->z = Z_END;
					break;
				}
				SAY("That zip file is damaged. Try downloading it again.");
				return false;
			}
			in->zflags = le16(in->zh + 6);
			in->zmethod = le16(in->zh + 8);
			in->zleft = le32(in->zh + 18);
			in->zusize = le32(in->zh + 22);
			in->zname_need = le16(in->zh + 26);
			in->zskip = le16(in->zh + 28);
			in->zname_len = 0;
			in->z = Z_NAME;
			break;
		}
		case Z_NAME: {
			size_t take = in->zname_need < n ? in->zname_need : n;
			for (size_t i = 0; i < take; i++)
				if (in->zname_len + 1 < sizeof(in->zname)) in->zname[in->zname_len++] = (char)d[i];
			in->zname[in->zname_len] = 0;
			in->zname_need -= take, d += take, n -= take;
			if (!in->zname_need) in->z = Z_EXTRA;
			break;
		}
		case Z_EXTRA: {
			size_t take = in->zskip < n ? in->zskip : n;
			in->zskip -= take, d += take, n -= take;
			if (in->zskip) break;
			/* The entry starts: a folder, the Mac's resource-fork copies and the
			 * like can't be the disk */
			const char *base = strrchr(in->zname, '/');
			base = base ? base + 1 : in->zname;
			bool sized = !(in->zflags & 8);
			in->zuse = base[0] && base[0] != '.' && strncmp(in->zname, "__MACOSX/", 9) != 0 &&
			           (in->zmethod == 0 || in->zmethod == 8) && (!sized || in->zusize >= MIN_DISK);
			if (in->zmethod != 0 && in->zmethod != 8 && !in->first_why[0])
				strlcpy(in->first_why, "That zip uses a kind of packing the Mini can't open. Unzip it on a computer, then add the disk image.",
				        sizeof(in->first_why));
			if (!sized && in->zmethod != 8) {
				SAY("That zip is made in a way the Mini can't open. Unzip it on a computer, then add the disk image.");
				return false;
			}
			if (in->zuse) w_start(in->zname, sized ? in->zusize : 0);
			if (in->zmethod == 8 && (in->zuse || !sized)) {
				if (!in->inner) in->inner = heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM);
				if (!in->inner_dict) in->inner_dict = heap_caps_malloc(TINFL_LZ_DICT_SIZE, MALLOC_CAP_SPIRAM);
				if (!in->inner || !in->inner_dict) {
					SAY("The Mini ran out of memory.");
					return false;
				}
				tinfl_init(in->inner);
				in->inner_ofs = 0;
			}
			in->z = Z_DATA;
			if (sized && !in->zleft && !entry_end(why, why_size)) return false;
			break;
		}
		case Z_DATA: {
			bool sized = !(in->zflags & 8);
			if (in->zmethod == 0 || (sized && !in->zuse)) {	/* stored, or skipped whole */
				size_t take = in->zleft < n ? in->zleft : n;
				if (in->zmethod == 0 && !entry_data(d, take, why, why_size)) return false;
				in->zleft -= take, d += take, n -= take;
				if (!in->zleft && !entry_end(why, why_size)) return false;
				break;
			}
			size_t avail = sized && in->zleft < n ? in->zleft : n;
			size_t in_bytes = avail, out_bytes = TINFL_LZ_DICT_SIZE - in->inner_ofs;
			tinfl_status st = tinfl_decompress(in->inner, d, &in_bytes, in->inner_dict, in->inner_dict + in->inner_ofs, &out_bytes,
			                                   !sized || in->zleft > in_bytes ? TINFL_FLAG_HAS_MORE_INPUT : 0);
			d += in_bytes, n -= in_bytes;
			if (sized) in->zleft -= in_bytes;
			if (out_bytes && !entry_data(in->inner_dict + in->inner_ofs, out_bytes, why, why_size)) return false;
			in->inner_ofs = (in->inner_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
			if (st == TINFL_STATUS_DONE) {
				if (in->zuse && !w_end(why, why_size)) return false;
				in->zuse = false;
				if (sized && in->zleft) {	/* skip what the stream didn't use, as stored bytes */
					in->zmethod = 0;
					break;
				}
				if (!entry_end(why, why_size)) return false;
			} else if (st < 0) {
				SAY("That zip file is damaged. Try downloading it again.");
				return false;
			} else if (!in_bytes && !out_bytes) {
				return true;	/* wants more input */
			}
			break;
		}
		}
	}
	return true;
}

/* What came in, after any of the browser's compression */
static bool content_put(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	in->content_bytes += n;
	while (n && in->content == C_SNIFF) {
		in->sniff[in->sniff_len++] = *d++;
		n--;
		if (in->sniff_len < 4) continue;
		if (memcmp(in->sniff, "PK\3\4", 4) == 0) {
			in->content = C_ZIP;
			in->z = Z_HDR;
			if (!zip_put(in->sniff, 4, why, why_size)) return false;
		} else {
			in->content = C_DISK;
			w_start(in->name, in->size);
			if (!w_put(in->sniff, 4, why, why_size)) return false;
		}
	}
	if (!n) return true;
	return in->content == C_ZIP ? zip_put(d, n, why, why_size) : w_put(d, n, why, why_size);
}

static bool feed_in(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	if (!in) {
		SAY("The disk stopped coming in. Try again.");
		return false;
	}
	bool ok = true;
	if (!in->deflated) {
		ok = content_put(d, n, why, why_size);
	} else {
		tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
		while (ok && !in->outer_done && (n || st == TINFL_STATUS_HAS_MORE_OUTPUT)) {
			size_t in_bytes = n, out_bytes = TINFL_LZ_DICT_SIZE - in->outer_ofs;
			st = tinfl_decompress(in->outer, d, &in_bytes, in->outer_dict, in->outer_dict + in->outer_ofs, &out_bytes,
			                      TINFL_FLAG_HAS_MORE_INPUT);
			d += in_bytes, n -= in_bytes;
			if (out_bytes) ok = content_put(in->outer_dict + in->outer_ofs, out_bytes, why, why_size);
			in->outer_ofs = (in->outer_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
			if (st == TINFL_STATUS_DONE) in->outer_done = true;
			else if (st < 0) {
				SAY("The upload was damaged on the way. Try again.");
				ok = false;
			} else if (!in_bytes && !out_bytes) break;
		}
	}
	if (!ok) abort_in();
	return ok;
}

bool disks_in_feed(const uint8_t *d, size_t n, char *why, size_t why_size)
{
	lock_in();
	bool ok = feed_in(d, n, why, why_size);
	unlock_in();
	return ok;
}

static const char *stopped(void)
{
	return disk_job.kind == JOB_UPLOAD ? "The upload stopped part way. Try again." : "The download stopped part way. Try again.";
}

static bool end_in(char *why, size_t why_size)
{
	if (!in) {
		SAY("The disk stopped coming in. Try again.");
		return false;
	}
	bool ok = true;
	if (in->deflated && !in->outer_done) {
		SAY("%s", stopped());
		ok = false;
	} else if (in->content == C_SNIFF) {
		SAY("That file isn't a Mac disk image.");
		ok = false;
	} else if (in->content == C_DISK) {
		if (in->size && in->content_bytes != in->size) {
			SAY("%s", stopped());
			ok = false;
		} else {
			ok = w_end(why, why_size);
		}
	} else if (!in->got_disk) {
		if (in->z != Z_END) SAY("%s", stopped());	/* it never got to the zip's end */
		else if (in->first_why[0]) SAY("%s", in->first_why);
		else SAY("That zip doesn't have a Mac disk image in it.");
		ok = false;
	}
	if (ok) {
		char path[300];
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, in->file);
		ok = rename(in->part, path) == 0;
		if (!ok) SAY("The Mini couldn't write to its SD card.");
		else {
			strlcpy(disk_job.file, in->file, sizeof(disk_job.file));
			in->part[0] = 0;
			disks_set_mounted(in->file, true);	/* a disk that comes in is the Mac's */
		}
	}
	if (ok) in_free();
	else abort_in();
	return ok;
}

bool disks_in_end(char *why, size_t why_size)
{
	lock_in();
	bool ok = end_in(why, why_size);
	unlock_in();
	return ok;
}

/* ---------------------------------------------------------------- downloads */

static void url_task(void *arg)
{
	char *url = arg;
	char why[160] = "";
	int64_t length = 0;
	esp_http_client_handle_t c = download_open(url, &length, why, sizeof(why));
	bool ok = c != NULL;
	if (ok) {
		disk_job.total = length > 0 ? (uint64_t)length : 0;
		ok = disks_in_begin(disk_job.name, length > 0 ? (uint64_t)length : 0, false, why, sizeof(why));
	}
	uint8_t *buf = ok ? heap_caps_malloc(16384, MALLOC_CAP_SPIRAM) : NULL;	/* on-chip memory is for the card and Wi-Fi */
	if (ok && !buf) {
		snprintf(why, sizeof(why), "The Mini ran out of memory.");
		ok = false;
		disks_in_abort();
	}
	while (ok) {
		int n = esp_http_client_read(c, (char *)buf, 16384);
		if (n < 0) {
			snprintf(why, sizeof(why), "The download stopped part way. Try again.");
			ok = false;
			disks_in_abort();
		}
		if (n <= 0) break;
		/* Decrypting and unzipping can keep core 0 busy for seconds: let the screen,
		 * the web pages and the idle task (the watchdog watches it) have a turn */
		vTaskDelay(1);
		disk_job.done += (uint64_t)n;
		ok = disks_in_feed(buf, (size_t)n, why, sizeof(why));
	}
	/* Without a length, only the transfer's own end says it all came */
	if (ok && ((length > 0 && disk_job.done != (uint64_t)length) || !esp_http_client_is_complete_data_received(c))) {
		snprintf(why, sizeof(why), "The download stopped part way. Try again.");
		ok = false;
		disks_in_abort();
	}
	if (ok) ok = disks_in_end(why, sizeof(why));
	free(buf);
	if (c) esp_http_client_cleanup(c);
	free(url);
	disks_job_finish(ok, why);
	vTaskDelete(NULL);
}

bool disks_fetch_url(const char *url, char *why, size_t why_size)
{
	/* The name: the link's last part, without a query, decoded */
	char name[80] = "", *o = name;
	const char *start = strrchr(url, '/');
	start = start ? start + 1 : url;
	for (const char *p = start; *p && *p != '?' && *p != '#' && o < name + sizeof(name) - 1; p++) {
		if (*p == '%' && p[1] && p[2]) {
			char hex[3] = {p[1], p[2], 0};
			*o++ = (char)strtol(hex, NULL, 16);
			p += 2;
		} else {
			*o++ = *p == '+' ? ' ' : *p;
		}
	}
	*o = 0;
	if (!name[0]) strlcpy(name, "Disk", sizeof(name));
	char *copy = strdup(url);
	if (!copy) {
		SAY("The Mini ran out of memory.");
		return false;
	}
	if (!disks_job_claim(JOB_LINK, name, 0)) {
		free(copy);
		SAY("Another disk is still coming in. Try again when it's done.");
		return false;
	}
	if (xTaskCreatePinnedToCore(url_task, "disk link", 8192, copy, 4, NULL, 0) != pdPASS) {
		free(copy);
		disks_job_finish(false, "The Mini ran out of memory.");
		SAY("The Mini ran out of memory.");
		return false;
	}
	return true;
}

static void ours_task(void *arg)
{
	char why[160] = "";
	bool ok = download_disk(why, sizeof(why));
	if (ok) strlcpy(disk_job.file, DISK_NAME ".hda", sizeof(disk_job.file));
	disks_job_finish(ok, why);
	vTaskDelete(NULL);
}

bool disks_fetch_ours(char *why, size_t why_size)
{
	if (!disks_job_claim(JOB_OURS, "Mac OS 8.1", 0)) {
		SAY("Another disk is still coming in. Try again when it's done.");
		return false;
	}
	if (xTaskCreatePinnedToCore(ours_task, "disk ours", 8192, NULL, 4, NULL, 0) != pdPASS) {
		disks_job_finish(false, "The Mini ran out of memory.");
		SAY("The Mini ran out of memory.");
		return false;
	}
	return true;
}
