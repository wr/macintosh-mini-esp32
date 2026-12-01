/*
 * disks.h - the Mac's disks: every disk image on the card, which one starts
 * up the Mac, and bringing new ones in
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISKS_MAX 16

typedef struct {
	char file[80];	/* in the card's root */
	char name[64];	/* the volume's name as the Mac shows it (UTF-8), else the file's */
	uint64_t size;
	bool boots;	/* it has a System Folder: it can start up the Mac */
	bool ours;	/* our Mac OS 8.1 disk */
	bool startup;	/* the one that starts up the Mac */
	bool marked;	/* deleted at the Mini's next start */
	bool mounted;	/* one of the Mac's disks, from its next start on */
	bool pending;	/* mounted or unmounted since the Mac started: a restart applies it */
} disk_info_t;

/* Every disk on the card: the startup disk first, then the Mac's other disks,
 * then the ones that aren't mounted. */
int disks_list(disk_info_t *out, int max);
bool disks_any_bootable(void);
/* The disk that starts up the Mac: the one chosen, if it's still there and
 * can; else our disk; else the first that can. "" if none can. */
void disks_startup(char *file, size_t size);
bool disks_set_startup(const char *file);	/* NULL forgets the choice */
/* Make a disk on the card one of the Mac's, or not one any more. The Mac
 * sees it at its next start; the file stays where it is. */
bool disks_set_mounted(const char *file, bool on);
/* Give Basilisk II every mounted disk, the startup disk first, unless the
 * prefs file on the card names its own. */
void disks_add_prefs(void);
/* What disks_add_prefs gave the Mac at this start: NULL first, then each
 * disk. disks_is_open() is whether the Mac may have a disk open: it was
 * given it, or nothing says what it was given. */
void disks_given(const char *file);
bool disks_is_open(const char *file);
/* Remove what an interrupted transfer left (before anything starts one). */
void disks_clean_up(void);
bool disks_remove(const char *file);
/* Delete a disk at the Mini's next start, or not after all. The mark is on
 * the card, so a power cut keeps it. */
bool disks_mark(const char *file, bool on);
bool disks_marked_any(void);	/* marked since the Mini started; doesn't touch the card */
void disks_delete_marked(void);	/* once a start, before the web pages and the Mac */
bool disks_valid_file(const char *file);	/* a disk on the card, by its plain name */
void disks_size_text(uint64_t bytes, char *out, size_t size);	/* "1.8 GB", "500 MB" */

/* ---- bringing a disk in, or sending one out: one at a time */

typedef enum { JOB_IDLE, JOB_RUNNING, JOB_DONE, JOB_FAILED } disk_job_state_t;
typedef enum { JOB_UPLOAD = 'u', JOB_LINK = 'l', JOB_OURS = 'o', JOB_COPY = 'c' } disk_job_kind_t;

typedef struct {
	volatile disk_job_state_t state;
	volatile char kind;
	volatile uint32_t id;	/* new for every job */
	char name[80];	/* coming in: the file the owner picked; going out: the disk's name */
	char file[80];	/* the file on the card once it's in, or being sent */
	volatile uint64_t done, total;	/* bytes; total 0 if not known */
	char why[160];	/* why it failed, in words for the owner */
} disk_job_t;
extern disk_job_t disk_job;

/* Claim the job for a new transfer; false if one is running. */
bool disks_job_claim(disk_job_kind_t kind, const char *name, uint64_t total);
void disks_job_finish(bool ok, const char *why);

/* A disk coming in, pushed a piece at a time (from an upload's pieces or a
 * download): raw, or raw deflate (the browser's CompressionStream), holding a
 * disk image, a DiskCopy 4.2 image, or a .zip with one inside. size is what
 * the owner's file is, if known (0 if not). */
bool disks_in_begin(const char *name, uint64_t size, bool deflated, char *why, size_t why_size);
bool disks_in_feed(const uint8_t *data, size_t len, char *why, size_t why_size);
bool disks_in_end(char *why, size_t why_size);	/* the file's name goes in disk_job.file */
void disks_in_abort(void);

/* Download a disk from a link, or our Mac OS 8.1 disk, in the background. */
bool disks_fetch_url(const char *url, char *why, size_t why_size);
bool disks_fetch_ours(char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
