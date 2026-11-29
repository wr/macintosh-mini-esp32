/*
 * downloads.c - fetching Mac OS 8.1, ROMs and chimes, and checking ROMs
 *
 * The disk zip (52 MB, one 1 GB image inside) is unpacked while it
 * downloads, so the card never holds the zip, and the zip's SHA-256 is
 * checked against the one pinned here before the image gets its real name.
 * Unpacking uses the inflater built into the P4's ROM.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "downloads.h"
#include "board.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "miniz.h"

static const char *TAG = "download";

volatile int disk_progress = -1;

#define SAY(...) snprintf(why, why_size, __VA_ARGS__)

/* ---------------------------------------------------------------- HTTP */

/* Open a GET, following redirects. Returns the client, or NULL with why[] set. */
esp_http_client_handle_t download_open(const char *url, int64_t *length, char *why, size_t why_size)
{
	esp_http_client_config_t cfg = {
		.url = url,
		.crt_bundle_attach = esp_crt_bundle_attach,
		.timeout_ms = 20000,
		.buffer_size = 4096,
		.buffer_size_tx = 2048,
		.disable_auto_redirect = true,
	};
	esp_http_client_handle_t c = esp_http_client_init(&cfg);
	if (!c) {
		SAY("The Mini ran out of memory.");
		return NULL;
	}
	for (int hops = 0; hops < 6; hops++) {
		esp_err_t err = esp_http_client_open(c, 0);
		if (err != ESP_OK) {
			ESP_LOGW(TAG, "open %s: %s", url, esp_err_to_name(err));
			SAY("The Mini couldn't reach the server. Check its Wi-Fi.");
			break;
		}
		int64_t len = esp_http_client_fetch_headers(c);
		int status = esp_http_client_get_status_code(c);
		if (status >= 300 && status < 400) {
			esp_http_client_set_redirection(c);
			esp_http_client_close(c);
			continue;
		}
		if (status != 200) {
			ESP_LOGW(TAG, "%s: HTTP %d", url, status);
			SAY(status == 404 ? "Nothing is at that address." : "The server said no (error %d).", status);
			break;
		}
		if (length) *length = len;
		return c;
	}
	esp_http_client_cleanup(c);
	return NULL;
}

bool download_to_memory(const char *url, size_t max, uint8_t **out, size_t *len, char *why, size_t why_size)
{
	int64_t length = 0;
	esp_http_client_handle_t c = download_open(url, &length, why, why_size);
	if (!c) return false;
	size_t cap = length > 0 ? (size_t)length : (max < 1024 * 1024 ? max : 1024 * 1024);
	if (cap > max) {
		SAY("That file is too big.");
		esp_http_client_cleanup(c);
		return false;
	}
	uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
	size_t got = 0;
	bool ok = buf != NULL;
	while (ok) {
		if (got == cap) {
			if (length > 0 || cap >= max) break;
			size_t bigger = cap * 2 > max ? max : cap * 2;
			uint8_t *b = heap_caps_realloc(buf, bigger, MALLOC_CAP_SPIRAM);
			if (!b) { ok = false; break; }
			buf = b, cap = bigger;
		}
		int n = esp_http_client_read(c, (char *)buf + got, cap - got);
		if (n < 0) { ok = false; SAY("The download stopped part way. Try again."); }
		if (n <= 0) break;
		got += n;
	}
	if (ok && length > 0 && got != (size_t)length) { ok = false; SAY("The download stopped part way. Try again."); }
	if (ok && length <= 0 && got == cap && cap >= max) { ok = false; SAY("That file is too big."); }
	esp_http_client_cleanup(c);
	if (!ok) {
		free(buf);
		if (!why[0]) SAY("The Mini ran out of memory.");
		return false;
	}
	*out = buf;
	*len = got;
	return true;
}

bool download_to_file(const char *url, const char *path, char *why, size_t why_size)
{
	int64_t length = 0;
	esp_http_client_handle_t c = download_open(url, &length, why, why_size);
	if (!c) return false;
	char part[160];
	snprintf(part, sizeof(part), "%s.part", path);
	FILE *f = fopen(part, "wb");
	char *buf = malloc(8192);
	bool ok = f && buf;
	if (!ok) SAY("The Mini couldn't write to its card.");
	int64_t got = 0;
	while (ok) {
		int n = esp_http_client_read(c, buf, 8192);
		if (n < 0) { ok = false; SAY("The download stopped part way. Try again."); }
		if (n <= 0) break;
		if (fwrite(buf, 1, n, f) != (size_t)n) { ok = false; SAY("The Mini couldn't write to its card."); }
		got += n;
	}
	if (ok && length > 0 && got != length) { ok = false; SAY("The download stopped part way. Try again."); }
	free(buf);
	if (f) fclose(f);
	esp_http_client_cleanup(c);
	if (ok) {
		unlink(path);
		ok = rename(part, path) == 0;
	}
	if (!ok) unlink(part);
	return ok;
}

/* ---------------------------------------------------------------- the disk */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

/* Write one block at `*written`. Now and then a card takes longer than the
 * driver waits and the write fails; the open file is then unusable, so reopen
 * it and write the block again, up to three times. */
bool download_write_block(FILE **f, const char *path, const uint8_t *buf, size_t n, uint64_t *written)
{
	for (int tries = 0; tries < 4; tries++) {
		if (*f && fwrite(buf, 1, n, *f) == n) {
			*written += n;
			return true;
		}
		ESP_LOGW(TAG, "card write failed at %llu KB (errno %d); retrying", (unsigned long long)(*written / 1024), errno);
		if (*f) fclose(*f);
		vTaskDelay(pdMS_TO_TICKS(200));
		*f = fopen(path, "r+b");
		if (*f) {
			setvbuf(*f, NULL, _IONBF, 0);
			if (fseek(*f, (long)*written, SEEK_SET) != 0) {
				fclose(*f);
				*f = NULL;
			}
		}
	}
	return false;
}

bool download_disk(char *why, size_t why_size)
{
	return download_disk_to(BOARD_CARD_DIR "/" DISK_NAME ".hda", why, why_size);
}

bool download_disk_to(const char *final, char *why, size_t why_size)
{
	why[0] = 0;
	disk_progress = -1;
	char part[160];
	snprintf(part, sizeof(part), "%s.part", final);
	unlink(part);	/* a download cut short before (power, restart) mustn't fill the card */
	uint64_t free_mb = board_card_free_mb();
	if (free_mb < DISK_MB + 64) {
		SAY("The card is full: Mac OS 8.1 needs %d MB and there's %llu MB free.", DISK_MB + 64, (unsigned long long)free_mb);
		return false;
	}
	int64_t length = 0;
	esp_http_client_handle_t c = download_open(DISK_URL, &length, why, why_size);
	if (!c) return false;

	FILE *f = fopen(part, "wb");
	uint8_t *in = malloc(16384);
	uint8_t *dict = heap_caps_malloc(TINFL_LZ_DICT_SIZE, MALLOC_CAP_INTERNAL);
	tinfl_decompressor *inf = malloc(sizeof(tinfl_decompressor));
	mbedtls_sha256_context sha;
	mbedtls_sha256_init(&sha);
	mbedtls_sha256_starts(&sha, 0);
	bool ok = f && in && dict && inf;
	if (!ok) SAY("The Mini couldn't write to its card.");
	/* Card writes go fastest unbuffered, in big pieces, from on-chip memory the
	 * card's DMA can read directly: 8.6 MB/s against 2.6 MB/s through a stdio
	 * buffer in PSRAM. The unpacked data collects in wbuf until it's full. */
	size_t wbuf_size = 32 * 1024;	/* more starves HTTPS and the radio of DMA memory */
	uint8_t *wbuf = NULL;
	while (!wbuf && wbuf_size >= 8192) {	/* as big as on-chip memory allows */
		/* Cache-line aligned, or the card driver makes its own DMA copy of every write */
		wbuf = heap_caps_aligned_alloc(64, wbuf_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
		if (!wbuf) wbuf_size /= 2;
	}
	size_t wfill = 0;
	uint64_t written = 0;	/* bytes safely on the card */
	const char *final_part_for_retry = part;
	if (ok && !wbuf) SAY("The Mini ran out of memory.");
	ok = ok && wbuf;
	if (f) setvbuf(f, NULL, _IONBF, 0);
	tinfl_init(inf);

	/* Local file header first: 30 bytes, the name, the extra field, then deflate data */
	uint8_t header[30 + 256];
	size_t header_need = 30, header_got = 0;
	uint32_t comp_left = 0, out_total = 0, expect_out = 0;
	size_t dict_ofs = 0;
	bool in_data = false, done = false;
	int64_t got = 0;
	while (ok) {
		int n = esp_http_client_read(c, (char *)in, 16384);
		if (n < 0) { ok = false; SAY("The download stopped part way. It will try again."); }
		if (n <= 0) break;
		mbedtls_sha256_update(&sha, in, n);
		got += n;
		/* Progress by what's unpacked, not what's downloaded: the end of the
		 * disk is empty space that compresses to almost nothing, so the last
		 * percent of the download is hundreds of megabytes of card writes */
		if (expect_out) disk_progress = (int)((uint64_t)out_total * 100 / expect_out);
		size_t pos = 0;
		while (ok && !in_data && pos < (size_t)n) {
			size_t take = header_need - header_got;
			if (take > n - pos) take = n - pos;
			memcpy(header + header_got, in + pos, take);
			header_got += take, pos += take;
			if (header_got == 30 && header_need == 30) {
				if (le32(header) != 0x04034b50 || le16(header + 8) != 8 || (le16(header + 6) & 8)) {
					ok = false;
					SAY("The download wasn't the Mac OS 8.1 disk.");
					break;
				}
				comp_left = le32(header + 18);
				expect_out = le32(header + 22);
				header_need = 30 + le16(header + 26) + le16(header + 28);
				if (header_need > sizeof(header)) {	/* skip a long name or extra field */
					ok = false;
					SAY("The download wasn't the Mac OS 8.1 disk.");
				}
			}
			if (header_got == header_need && header_need > 30) in_data = true;
		}
		tinfl_status st = TINFL_STATUS_NEEDS_MORE_INPUT;
		/* Keep going while there's input, or output the inflater still owes */
		while (ok && in_data && !done && (pos < (size_t)n || st == TINFL_STATUS_HAS_MORE_OUTPUT)) {
			size_t avail = n - pos;
			if (avail > comp_left) avail = comp_left;
			size_t in_bytes = avail, out_bytes = TINFL_LZ_DICT_SIZE - dict_ofs;
			st = tinfl_decompress(inf, in + pos, &in_bytes, dict, dict + dict_ofs, &out_bytes,
			                                   comp_left > in_bytes ? TINFL_FLAG_HAS_MORE_INPUT : 0);
			pos += in_bytes, comp_left -= in_bytes;
			for (size_t copied = 0; ok && copied < out_bytes;) {
				size_t take = out_bytes - copied;
				if (take > wbuf_size - wfill) take = wbuf_size - wfill;
				memcpy(wbuf + wfill, dict + dict_ofs + copied, take);
				wfill += take, copied += take;
				if (wfill == wbuf_size) {
					if (!download_write_block(&f, final_part_for_retry, wbuf, wfill, &written)) {
						ok = false;
						SAY("The Mini couldn't write to its card. Is it full?");
					}
					wfill = 0;
				}
			}
			out_total += out_bytes;
			dict_ofs = (dict_ofs + out_bytes) & (TINFL_LZ_DICT_SIZE - 1);
			if (st == TINFL_STATUS_DONE) done = true;
			else if (st < 0) { ok = false; SAY("The download was damaged. It will try again."); }
			else if (in_bytes == 0 && out_bytes == 0 && st == TINFL_STATUS_NEEDS_MORE_INPUT) break;
		}
	}
	esp_http_client_cleanup(c);
	if (ok && wfill && !download_write_block(&f, final_part_for_retry, wbuf, wfill, &written)) { ok = false; SAY("The Mini couldn't write to its card. Is it full?"); }
	heap_caps_free(wbuf);
	if (f && fclose(f) != 0 && ok) { ok = false; SAY("The Mini couldn't write to its card."); }
	uint8_t digest[32];
	mbedtls_sha256_finish(&sha, digest);
	mbedtls_sha256_free(&sha);
	free(in);
	free(dict);
	free(inf);
	if (ok && (!done || out_total != expect_out)) { ok = false; SAY("The download stopped part way. It will try again."); }
	if (ok) {
		char hex[65];
		for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", digest[i]);
		if (strcmp(hex, DISK_SHA256) != 0) {
			ESP_LOGE(TAG, "disk zip SHA-256 %s, expected %s", hex, DISK_SHA256);
			ok = false;
			SAY("The download didn't match the real Mac OS 8.1 disk. It will try again.");
		}
	}
	if (ok) ok = rename(part, final) == 0;
	if (!ok) unlink(part);
	else ESP_LOGI(TAG, "Mac OS 8.1 is on the card");
	disk_progress = ok ? 100 : -1;
	return ok;
}

/* ---------------------------------------------------------------- ROMs */

/* A 68k Mac ROM starts with a checksum: the sum of every big-endian 16-bit
 * word after it, kept to 32 bits. A blank file sums to zero, so a zero
 * checksum counts as a failure too. (As in the Pi build's mac_setup_rom.py.) */
static bool rom_checksum_ok(const uint8_t *d, size_t len)
{
	uint32_t stored = (uint32_t)d[0] << 24 | d[1] << 16 | d[2] << 8 | d[3];
	uint32_t sum = 0;
	for (size_t i = 4; i + 1 < len; i += 2) sum += d[i] << 8 | d[i + 1];
	return stored != 0 && stored == sum;
}

static bool check_rom(const uint8_t *d, size_t len, char *why, size_t why_size)
{
	if (len == 4 * 1024 * 1024) {
		SAY("That's a PowerPC ROM; this Mac needs a 68k one like the Performa ROM.");
		return false;
	}
	if (len != 512 * 1024 && len != 1024 * 1024) {
		SAY("That file isn't a Mac ROM.");
		return false;
	}
	if (!rom_checksum_ok(d, len)) {
		SAY("That ROM looks damaged: its checksum doesn't match. Try downloading it again.");
		return false;
	}
	return true;
}

bool rom_extract(const uint8_t *data, size_t len, const uint8_t **rom, size_t *rom_len, char *why, size_t why_size)
{
	why[0] = 0;
	if (len < 4 || memcmp(data, "PK", 2) != 0) {
		if (!check_rom(data, len, why, why_size)) return false;
		*rom = data, *rom_len = len;
		return true;
	}
	/* A zip: find the end of the central directory, then try each file of a ROM's size, largest first */
	const uint8_t *eocd = NULL;
	for (size_t i = len >= 22 ? len - 22 : 0; i + 22 <= len && len - i < 70000; i--) {
		if (le32(data + i) == 0x06054b50) { eocd = data + i; break; }
		if (i == 0) break;
	}
	if (!eocd) {
		SAY("That zip file is damaged. Try downloading it again.");
		return false;
	}
	uint32_t entries = le16(eocd + 10), cd = le32(eocd + 16);
	char last[120] = "";
	for (int want = 2; want >= 0; want--) {
		const size_t size_for[3] = {512 * 1024, 1024 * 1024, 4 * 1024 * 1024};
		size_t p = cd;
		for (uint32_t e = 0; e < entries && (uint64_t)p + 46 <= len && le32(data + p) == 0x02014b50; e++) {
			uint16_t method = le16(data + p + 10);
			uint32_t csize = le32(data + p + 20), usize = le32(data + p + 24), lho = le32(data + p + 42);
			size_t next = p + 46 + le16(data + p + 28) + le16(data + p + 30) + le16(data + p + 32);
			p = next;
			if (usize != size_for[want] || (uint64_t)lho + 30 > len) continue;
			uint64_t start = (uint64_t)lho + 30 + le16(data + lho + 26) + le16(data + lho + 28);
			if (start + csize > len) continue;	/* 64-bit: a crafted zip can't wrap past the end */
			uint8_t *out = heap_caps_malloc(usize, MALLOC_CAP_SPIRAM);
			if (!out) { SAY("The Mini ran out of memory."); return false; }
			size_t n = 0;
			if (method == 0 && csize == usize) {
				memcpy(out, data + start, usize);
				n = usize;
			} else if (method == 8) {
				n = tinfl_decompress_mem_to_mem(out, usize, data + start, csize, 0);
			}
			char msg[120];
			if (n == usize && check_rom(out, usize, msg, sizeof(msg))) {
				*rom = out, *rom_len = usize;
				return true;
			}
			if (n == usize) snprintf(last, sizeof(last), "%s", msg);
			free(out);
		}
	}
	if (last[0] && !strstr(last, "damaged")) SAY("%s", last);
	else SAY("That zip doesn't have a Mac ROM in it.");
	return false;
}
