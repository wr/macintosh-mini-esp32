/*
 * images.h - made-up files for the tests: Mac disk images with nothing on
 * them but what the firmware looks at, and zips built a field at a time so
 * each kind a browser or an archive site makes can be tried
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "miniz.h"

typedef struct {
	uint8_t *d;
	size_t n, cap;
} buf_t;

static void put(buf_t *b, const void *d, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = (b->n + n) * 2;
		b->d = realloc(b->d, b->cap);
	}
	if (n) memcpy(b->d + b->n, d, n);
	b->n += n;
}

static void put16(buf_t *b, unsigned v) { put(b, (uint8_t[]){v & 255, v >> 8 & 255}, 2); }
static void put32(buf_t *b, uint32_t v) { put16(b, v & 0xffff), put16(b, v >> 16); }
static void set_be16(uint8_t *p, unsigned v) { p[0] = v >> 8 & 255, p[1] = v & 255; }
static void set_be32(uint8_t *p, uint32_t v) { set_be16(p, v >> 16), set_be16(p + 2, v & 0xffff); }

/* ---- disks */

/* Bytes that don't pack well, the same every run, so a packed disk is long
 * enough to cross the unpacker's 32 KB window many times */
static void noise(uint8_t *d, size_t n)
{
	uint32_t x = 0x1984;
	for (size_t i = 0; i < n; i++) x = x * 1664525 + 1013904223, d[i] = x >> 24;
}

/* An HFS volume's first blocks at d: its name (Mac OS Roman) and whether it
 * has a System Folder */
static void hfs_at(uint8_t *d, const char *name, bool boots)
{
	set_be16(d + 1024, 0x4244);	/* "BD" */
	d[1024 + 36] = (uint8_t)strlen(name);
	memcpy(d + 1024 + 37, name, strlen(name));
	set_be32(d + 1024 + 92, boots ? 1234 : 0);	/* the System Folder's number */
}

/* A bare HFS volume, as a floppy image or a Basilisk II .dsk is */
static uint8_t *hfs_disk(size_t size, const char *name, bool boots)
{
	uint8_t *d = malloc(size);
	noise(d, size);
	memset(d, 0, 4096);
	hfs_at(d, name, boots);
	return d;
}

/* An HFS+ volume: its name isn't where the firmware looks */
static uint8_t *hfsplus_disk(size_t size, bool boots)
{
	uint8_t *d = calloc(1, size);
	set_be16(d + 1024, 0x482b);	/* "H+" */
	set_be32(d + 1024 + 80, boots ? 1234 : 0);
	return d;
}

/* A disk with an Apple partition map, as a hard disk image is: the map's own
 * entry, then the HFS volume */
static uint8_t *partitioned_disk(size_t size, const char *name, bool boots)
{
	uint8_t *d = malloc(size);
	noise(d, size);
	memset(d, 0, 64 * 512 + 4096);
	set_be16(d, 0x4552);	/* "ER" */
	for (int i = 1; i <= 2; i++) {
		uint8_t *pm = d + i * 512;
		set_be16(pm, 0x504d);	/* "PM" */
		set_be32(pm + 4, 2);	/* entries in the map */
		set_be32(pm + 8, i == 1 ? 1 : 64);	/* where it starts, in blocks */
		strcpy((char *)pm + 48, i == 1 ? "Apple_partition_map" : "Apple_HFS");
	}
	hfs_at(d + 64 * 512, name, boots);
	return d;
}

/* A DiskCopy 4.2 image of a disk: an 84-byte header, the disk, then its tags */
static buf_t dc42(const uint8_t *disk, size_t size, size_t tags)
{
	buf_t b = {0};
	uint8_t h[84] = {0};
	h[0] = 6;
	memcpy(h + 1, "Floppy", 6);
	set_be32(h + 0x40, (uint32_t)size);
	set_be32(h + 0x44, (uint32_t)tags);
	set_be16(h + 0x52, 0x0100);
	put(&b, h, sizeof(h));
	put(&b, disk, size);
	uint8_t *t = malloc(tags + 1);
	memset(t, 0xee, tags);
	put(&b, t, tags);
	free(t);
	return b;
}

/* ---- zips */

enum {
	ZIP_STORED = 0,		/* not packed */
	ZIP_DEFLATED = 1,	/* packed */
	ZIP_STREAMED = 2,	/* packed, with its sizes after it, as a zip made on the fly has */
	ZIP_OTHER = 4,		/* a kind of packing the firmware doesn't know (bzip2's number) */
};

typedef struct {
	buf_t file, dir;
	int entries;
} zip_t;

/* Raw deflate, as a zip entry and the browser's CompressionStream("deflate-raw") make */
static buf_t pack(const uint8_t *d, size_t n)
{
	buf_t b = {0};
	b.d = tdefl_compress_mem_to_heap(d, n, &b.n, TDEFL_DEFAULT_MAX_PROBES);
	return b;
}

static void zip_add(zip_t *z, const char *name, const uint8_t *d, size_t n, int how)
{
	buf_t packed = {0};
	const uint8_t *body = d;
	size_t body_len = n;
	unsigned method = how & ZIP_OTHER ? 12 : 0, flags = how & ZIP_STREAMED ? 8 : 0;
	if (how & (ZIP_DEFLATED | ZIP_STREAMED)) {
		packed = pack(d, n);
		body = packed.d, body_len = packed.n, method = 8;
	}
	uint32_t crc = (uint32_t)mz_crc32(0, d, n), at = (uint32_t)z->file.n;
	for (int part = 0; part < 2; part++) {	/* the entry's header, then its line in the directory */
		buf_t *b = part ? &z->dir : &z->file;
		bool blank = !part && flags;	/* streamed: the header doesn't know yet */
		put32(b, part ? 0x02014b50 : 0x04034b50);
		if (part) put16(b, 20);
		put16(b, 20), put16(b, flags), put16(b, method), put16(b, 0), put16(b, 0);
		put32(b, blank ? 0 : crc), put32(b, blank ? 0 : (uint32_t)body_len), put32(b, blank ? 0 : (uint32_t)n);
		put16(b, (unsigned)strlen(name)), put16(b, 0);
		if (part) put16(b, 0), put16(b, 0), put16(b, 0), put32(b, 0), put32(b, at);
		put(b, name, strlen(name));
	}
	put(&z->file, body, body_len);
	if (flags) put32(&z->file, 0x08074b50), put32(&z->file, crc), put32(&z->file, (uint32_t)body_len), put32(&z->file, (uint32_t)n);
	free(packed.d);
	z->entries++;
}

/* The directory and the end: the zip is whole, in z->file */
static void zip_end(zip_t *z)
{
	uint32_t at = (uint32_t)z->file.n;
	put(&z->file, z->dir.d, z->dir.n);
	put32(&z->file, 0x06054b50), put16(&z->file, 0), put16(&z->file, 0);
	put16(&z->file, (unsigned)z->entries), put16(&z->file, (unsigned)z->entries);
	put32(&z->file, (uint32_t)z->dir.n), put32(&z->file, at), put16(&z->file, 0);
}

static void zip_free(zip_t *z)
{
	free(z->file.d), free(z->dir.d);
	memset(z, 0, sizeof(*z));
}
