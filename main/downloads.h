/*
 * downloads.h - fetching Mac OS 8.1, ROMs and chimes, and checking ROMs
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Our Mac OS 8.1 disk on the Internet Archive. Keep in step with DISK_DL_* in
 * the Pi build's setup.sh (github.com/wr/macintosh-mini). */
#define DISK_VERSION "2026.10.1"
#define DISK_NAME "macos-8.1-basilisk-ii-" DISK_VERSION
#define DISK_URL "https://archive.org/download/macos-8.1-basilisk-ii/" DISK_NAME ".zip"
#define DISK_SHA256 "ce6ee4ba5294182535d20bf6639f64415376e4420b3473167803315e615c97fa"
#define DISK_ZIP_MB 52
#define DISK_MB 1024

/* Progress for the setup screen: 0-100, or -1 before it's known */
extern volatile int disk_progress;

/* Download the disk, unpacking it on the way, to the card as DISK_NAME.hda.
 * On failure, why[] says so in words for the owner. */
bool download_disk(char *why, size_t why_size);
bool download_disk_to(const char *path, char *why, size_t why_size);

/* Open a GET of url, following redirects; *length is its size, or -1. NULL
 * with why[] set on failure. The caller reads it and cleans it up. */
typedef struct esp_http_client *esp_http_client_handle_t;
esp_http_client_handle_t download_open(const char *url, int64_t *length, char *why, size_t why_size);

/* Write a block at *written to a file opened unbuffered, reopening it and
 * trying again when the card is slow (the driver gives up on a slow write and
 * the open file goes bad). path is the file's own, for reopening. */
bool download_write_block(FILE **f, const char *path, const uint8_t *buf, size_t n, uint64_t *written);

/* Fetch a URL into memory (PSRAM). Caller frees *out. */
bool download_to_memory(const char *url, size_t max, uint8_t **out, size_t *len, char *why, size_t why_size);

/* Fetch a URL to a file on the card, replacing it only once complete. */
bool download_to_file(const char *url, const char *path, char *why, size_t why_size);

/* A raw ROM, or a .zip with one in it. On success *rom points into a buffer
 * (data itself, or a new one the caller frees when *rom != data). */
bool rom_extract(const uint8_t *data, size_t len, const uint8_t **rom, size_t *rom_len, char *why, size_t why_size);

#ifdef __cplusplus
}
#endif
