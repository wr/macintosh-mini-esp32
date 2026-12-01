/*
 * disks_web.c - the Disks window's side on the Mini: the list, disks
 * coming in (uploads and links), switching the startup disk, mounting and
 * unmounting, deleting one, and sending a copy back
 *
 *   GET  /disks.json          the disks, free space and the transfer going on
 *   POST /disks/upload        a piece of an upload (headers below), in order
 *   POST /disks/link          url=…: download a disk from a link
 *   POST /disks/ours          download our Mac OS 8.1 disk again
 *   POST /disks/restart       [file=…]: start up from that disk; restarts
 *   POST /disks/mount         file=…&on=1 or 0: one of the Mac's disks, or not,
 *                             from the Mac's next restart
 *   POST /disks/delete        file=…: delete it when the Mac next restarts, or
 *                             at once if the Mac doesn't have it open; with
 *                             undo=1, not after all
 *   GET  /disks/copy?file=…   the disk, gzip-encoded; the Mac pauses meanwhile
 *                             if it has the disk open
 *
 * An upload comes in pieces of about 1 MB, so the page never holds more than
 * that and the web server is never held up for long: X-Disk-Name (URI-encoded),
 * X-Disk-Size (the file's bytes), X-Disk-Offset (bytes sent before this
 * piece), X-Disk-Done (bytes of the file read so far, for progress),
 * X-Disk-Deflate: 1 when the page compressed it (raw deflate, all pieces one
 * stream), and X-Disk-Last: 1 on the last. Uploads and copies run in their
 * own tasks, so the screen keeps streaming meanwhile.
 *
 * Restarting asks Mac OS first (mac_link.h), so applications can ask to save.
 * Basilisk II takes its disks when it starts, so a disk added, mounted or
 * unmounted shows on the Mac after a restart ("pending" in the list), and a
 * disk the Mac has open is only marked for deleting until then; the owner
 * restarts once for any number of changes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "disks_web.h"
#include "board.h"
#include "board_controls.h"
#include "web_auth.h"
#include "disks.h"
#include "downloads.h"
#include "mac_pause.h"
#include "setup.h"
#include "setup_screen.h"
#include "web_screen.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

static const char *TAG = "disks-web";

#define PIECE_MAX (4 * 1024 * 1024)
#define STALE_US (30 * 1000000LL)	/* an upload with nothing for this long has been left */

/* ---------------------------------------------------------------- replies */

typedef struct {
	char *p;
	size_t len, cap;
} buf_t;

static void put(buf_t *b, const char *fmt, ...)
{
	va_list ap;
	for (;;) {
		va_start(ap, fmt);
		int n = vsnprintf(b->p ? b->p + b->len : NULL, b->p ? b->cap - b->len : 0, fmt, ap);
		va_end(ap);
		if (n < 0) return;
		if (b->p && b->len + n < b->cap) {
			b->len += n;
			return;
		}
		size_t cap = (b->cap + n + 256) * 2;
		char *p = heap_caps_realloc(b->p, cap, MALLOC_CAP_SPIRAM);
		if (!p) return;
		b->p = p, b->cap = cap;
	}
}

static void put_str(buf_t *b, const char *s)
{
	put(b, "\"");
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c == '"' || c == '\\') put(b, "\\%c", c);
		else if (c < 0x20) put(b, "\\u%04x", c);
		else put(b, "%c", c);
	}
	put(b, "\"");
}

static esp_err_t send_json(httpd_req_t *req, buf_t *b)
{
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	esp_err_t err = httpd_resp_send(req, b->p ? b->p : "{}", b->p ? b->len : 2);
	free(b->p);
	return err;
}

static esp_err_t reply(httpd_req_t *req, const char *error, const char *file)
{
	buf_t b = {0};
	if (error && error[0]) {
		put(&b, "{\"error\":");
		put_str(&b, error);
		put(&b, "}");
	} else {
		put(&b, "{\"ok\":true");
		if (file) {
			put(&b, ",\"file\":");
			put_str(&b, file);
		}
		put(&b, "}");
	}
	return send_json(req, &b);
}

/* %XX and + in a query value or header */
static void url_decode(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s == '%' && s[1] && s[2]) {
			char hex[3] = {s[1], s[2], 0};
			*o++ = (char)strtol(hex, NULL, 16);
			s += 2;
		} else {
			*o++ = *s == '+' ? ' ' : *s;
		}
	}
	*o = 0;
}

static uint64_t header_u64(httpd_req_t *req, const char *name)
{
	char v[24] = "";
	httpd_req_get_hdr_value_str(req, name, v, sizeof(v));
	return strtoull(v, NULL, 10);
}

static bool header_on(httpd_req_t *req, const char *name)
{
	char v[4] = "";
	httpd_req_get_hdr_value_str(req, name, v, sizeof(v));
	return v[0] == '1';
}

/* ---------------------------------------------------------------- the list */

static volatile int64_t upload_seen_at;	/* the last time anything of an upload came in */
static volatile bool piece_busy;	/* the upload task is taking in a piece */

/* An upload whose page went away (closed, phone locked) never sends its
 * last piece: after a while, let something else start */
static void forget_stale_upload(void)
{
	if (disk_job.state == JOB_RUNNING && disk_job.kind == JOB_UPLOAD && !piece_busy &&
	    esp_timer_get_time() - upload_seen_at > STALE_US) {
		disks_in_abort();
		disks_job_finish(false, "The upload stopped. Try again, and keep the page open until it's done.");
	}
}

/* Read what's left of a request's body, so the reply reaches the page
 * rather than the connection being reset under it */
static void drain(httpd_req_t *req, size_t left, uint8_t *buf, size_t size)
{
	int timeouts = 0;
	while (left) {
		int n = httpd_req_recv(req, (char *)buf, left < size ? left : size);
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
		if (n <= 0) return;
		left -= (size_t)n;
	}
}

static esp_err_t on_list(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	forget_stale_upload();
	disk_info_t *d = heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
	int n = d ? disks_list(d, DISKS_MAX) : 0;
	buf_t b = {0};
	bool ours = false;
	put(&b, "{\"free\":%llu,\"mac\":%s,\"disks\":[", (unsigned long long)board_card_free_mb() * 1024 * 1024,
	    mac_running() ? "true" : "false");
	for (int i = 0; i < n; i++) {
		ours |= d[i].ours;
		put(&b, "%s{\"file\":", i ? "," : "");
		put_str(&b, d[i].file);
		put(&b, ",\"name\":");
		put_str(&b, d[i].name);
		put(&b, ",\"size\":%llu,\"boots\":%s,\"ours\":%s,\"startup\":%s,\"marked\":%s,\"mounted\":%s,\"pending\":%s}",
		    (unsigned long long)d[i].size, d[i].boots ? "true" : "false", d[i].ours ? "true" : "false",
		    d[i].startup ? "true" : "false", d[i].marked ? "true" : "false", d[i].mounted ? "true" : "false",
		    d[i].pending ? "true" : "false");
	}
	free(d);
	static const char *const states[] = {"idle", "running", "done", "failed"};
	uint64_t done = disk_job.done, total = disk_job.total;
	if (disk_job.kind == JOB_OURS) {	/* downloads.c keeps a percentage */
		done = disk_progress > 0 ? (uint64_t)disk_progress : 0;
		total = 100;
	}
	put(&b, "],\"ours\":%s,\"job\":{\"id\":%lu,\"state\":\"%s\",\"kind\":\"%c\",\"done\":%llu,\"total\":%llu,\"name\":",
	    ours ? "true" : "false", (unsigned long)disk_job.id, states[disk_job.state], disk_job.kind ? disk_job.kind : '-',
	    (unsigned long long)done, (unsigned long long)total);
	put_str(&b, disk_job.name);
	put(&b, ",\"file\":");
	put_str(&b, disk_job.file);
	put(&b, ",\"why\":");
	put_str(&b, disk_job.why);
	put(&b, "}}");
	return send_json(req, &b);
}

/* ---------------------------------------------------------------- uploads */

static QueueHandle_t upload_q;
static uint64_t upload_expect;
static uint32_t upload_id;
static char piece_error[160], piece_file[80];	/* the reply to the piece being taken in */

static void say(const char *why) { strlcpy(piece_error, why, sizeof(piece_error)); }

static void upload_reply(httpd_req_t *req)
{
	reply(req, piece_error[0] ? piece_error : NULL, piece_file[0] ? piece_file : NULL);
	piece_error[0] = piece_file[0] = 0;
}

static void upload_piece_in(httpd_req_t *req, uint8_t *buf, size_t *got_out);

/* One piece of an upload, in the upload task */
static void upload_piece(httpd_req_t *req)
{
	static uint8_t *buf;
	if (!buf) buf = heap_caps_malloc(16384, MALLOC_CAP_SPIRAM);
	if (!buf) {
		reply(req, "The Mini ran out of memory.", NULL);
		return;
	}
	size_t got = 0;
	piece_busy = true;
	upload_piece_in(req, buf, &got);
	piece_busy = false;
	drain(req, req->content_len - got, buf, 16384);
	upload_reply(req);
}

static void upload_piece_in(httpd_req_t *req, uint8_t *buf, size_t *got_out)
{
	char why[160] = "";
	uint64_t offset = header_u64(req, "X-Disk-Offset");
	bool last = header_on(req, "X-Disk-Last");
	upload_seen_at = esp_timer_get_time();
	if (offset == 0) {
		char name[96] = "";
		httpd_req_get_hdr_value_str(req, "X-Disk-Name", name, sizeof(name));
		url_decode(name);
		uint64_t size = header_u64(req, "X-Disk-Size");
		/* An upload starting over (the page tried again after a drop), or
		 * another page's: uploads come one piece at a time through here, so
		 * the old one isn't mid-piece. It gives way. */
		if (disk_job.state == JOB_RUNNING && disk_job.kind == JOB_UPLOAD) {
			disks_in_abort();
			disks_job_finish(false, "Another upload took over.");
		}
		if (!disks_job_claim(JOB_UPLOAD, name[0] ? name : "Disk", size)) {
			say("Another disk is still coming in. Try again when it's done.");
			return;
		}
		upload_id = disk_job.id;
		upload_expect = 0;
		if (!disks_in_begin(name, size, header_on(req, "X-Disk-Deflate"), why, sizeof(why))) {
			disks_job_finish(false, why);
			say(why);
			return;
		}
		ESP_LOGI(TAG, "upload of %s (%llu KB) starting", name, (unsigned long long)(size / 1024));
	} else if (disk_job.state != JOB_RUNNING || disk_job.id != upload_id || offset != upload_expect) {
		say(disk_job.state == JOB_FAILED && disk_job.id == upload_id ? disk_job.why : "The upload stopped part way. Try again.");
		return;
	}
	if (req->content_len > PIECE_MAX) {
		disks_in_abort();
		disks_job_finish(false, "The upload went wrong. Try again.");
		say(disk_job.why);
		return;
	}
	bool ok = true;
	size_t got = 0;
	int timeouts = 0;
	while (ok && got < req->content_len) {
		size_t want = req->content_len - got < 16384 ? req->content_len - got : 16384;
		int n = httpd_req_recv(req, (char *)buf, want);
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
		if (n <= 0) {
			snprintf(why, sizeof(why), "The upload stopped part way. Try again.");
			ok = false;
			break;
		}
		got += (size_t)n;
		*got_out = got;
		upload_seen_at = esp_timer_get_time();
		ok = disks_in_feed(buf, (size_t)n, why, sizeof(why));
	}
	upload_expect += got;
	upload_seen_at = esp_timer_get_time();
	disk_job.done = header_u64(req, "X-Disk-Done");
	if (ok && last) ok = disks_in_end(why, sizeof(why));
	if (!ok) {
		disks_in_abort();
		disks_job_finish(false, why);
		say(why);
		return;
	}
	if (last) {
		disk_job.done = disk_job.total;
		disks_job_finish(true, NULL);
		if (setup_state.active && disks_any_bootable()) setup_state.disk_ok = true;
		strlcpy(piece_file, disk_job.file, sizeof(piece_file));
	}
}

static void upload_task(void *arg)
{
	httpd_req_t *req;
	for (;;) {
		xQueueReceive(upload_q, &req, portMAX_DELAY);
		upload_piece(req);
		httpd_req_async_handler_complete(req);
	}
}

static esp_err_t on_upload(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	httpd_req_t *copy;
	if (httpd_req_async_handler_begin(req, &copy) != ESP_OK) return reply(req, "The Mini is busy. Try again.", NULL);
	if (xQueueSend(upload_q, &copy, 0) != pdTRUE) {
		reply(copy, "The Mini is busy. Try again.", NULL);
		httpd_req_async_handler_complete(copy);
	}
	return ESP_OK;
}

/* ---------------------------------------------------------------- links, and our disk */

static esp_err_t on_link(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = web_read_body(req, 4096, NULL);
	char url[600] = "", why[160] = "";
	if (body) web_form_get(body, "url", url, sizeof(url));
	free(body);
	if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return reply(req, "That isn't a web address.", NULL);
	forget_stale_upload();
	if (!disks_fetch_url(url, why, sizeof(why))) return reply(req, why, NULL);
	return reply(req, NULL, NULL);
}

static esp_err_t on_ours(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = web_read_body(req, 512, NULL);
	free(body);
	char why[160] = "";
	forget_stale_upload();
	if (!disks_fetch_ours(why, sizeof(why))) return reply(req, why, NULL);
	return reply(req, NULL, NULL);
}

/* ---------------------------------------------------------------- restart, delete */

static void restart_task(void *arg)
{
	vTaskDelay(pdMS_TO_TICKS(300));	/* the reply goes out first */
	board_controls_press(2);	/* asks Mac OS first, or saves, flushes and restarts */
	vTaskDelete(NULL);
}

static esp_err_t on_restart(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = web_read_body(req, 1024, NULL);
	char file[96] = "";
	if (body) web_form_get(body, "file", file, sizeof(file));
	free(body);
	if (disk_job.state == JOB_RUNNING) return reply(req, "Wait until the disk that's coming in is done.", NULL);
	if (file[0]) {
		disk_info_t *d = heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
		int n = d ? disks_list(d, DISKS_MAX) : 0;
		bool boots = false, marked = false, mounted = false;
		for (int i = 0; i < n; i++)
			if (strcmp(d[i].file, file) == 0) boots = d[i].boots, marked = d[i].marked, mounted = d[i].mounted;
		free(d);
		if (!boots) return reply(req, "That disk can't start up the Mac.", NULL);
		if (marked) return reply(req, "That disk is deleted when your Mac restarts.", NULL);
		if (!mounted) return reply(req, "That disk isn't mounted. Mount it first.", NULL);
		if (!disks_set_startup(file)) return reply(req, "The Mini couldn't save that.", NULL);
	}
	reply(req, NULL, NULL);
	xTaskCreatePinnedToCore(restart_task, "restart", 4096, NULL, 5, NULL, 0);
	return ESP_OK;
}

/* A disk in the list, and whether the Mac could still start up without it:
 * it isn't one the Mac starts from, or another mounted disk that stays can */
static bool look_up(const char *file, disk_info_t *out, bool *spare)
{
	disk_info_t *d = heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
	int n = d ? disks_list(d, DISKS_MAX) : 0, others = 0;
	bool found = false;
	for (int i = 0; i < n; i++) {
		if (strcmp(d[i].file, file) == 0) found = true, *out = d[i];
		else others += d[i].boots && d[i].mounted && !d[i].marked;
	}
	free(d);
	if (found) *spare = !out->mounted || !out->boots || others > 0;
	return found;
}

static esp_err_t on_mount(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = web_read_body(req, 1024, NULL);
	char file[96] = "", on[4] = "";
	if (body) web_form_get(body, "file", file, sizeof(file)), web_form_get(body, "on", on, sizeof(on));
	free(body);
	disk_info_t d;
	bool spare, mount = on[0] == '1';
	if (!look_up(file, &d, &spare)) return reply(req, "That disk isn't on the SD card.", NULL);
	if (mount == d.mounted) return reply(req, NULL, NULL);
	if (mount && d.marked) return reply(req, "That disk is being deleted. Undo Delete first.", NULL);
	if (!mount && !spare) return reply(req, "That's the only disk that can start up your Mac.", NULL);
	if (!disks_set_mounted(file, mount)) return reply(req, "The Mini couldn't save that.", NULL);
	return reply(req, NULL, NULL);
}

static esp_err_t on_delete(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char *body = web_read_body(req, 1024, NULL);
	char file[96] = "", undo[4] = "";
	if (body) web_form_get(body, "file", file, sizeof(file)), web_form_get(body, "undo", undo, sizeof(undo));
	free(body);
	disk_info_t d;
	bool spare;
	if (!look_up(file, &d, &spare)) return reply(req, "That disk isn't on the SD card.", NULL);
	if (undo[0] == '1') {
		if (!disks_mark(file, false)) return reply(req, "The Mini couldn't write to its SD card.", NULL);
		return reply(req, NULL, NULL);
	}
	if (!spare) return reply(req, "That's the only disk that can start up your Mac.", NULL);
	if (!disks_is_open(file)) {	/* the Mac was never given it: nothing to wait for */
		if (disk_job.state == JOB_RUNNING && strcmp(disk_job.file, file) == 0)
			return reply(req, "Wait until that disk has finished downloading.", NULL);
		if (!disks_remove(file)) return reply(req, "The Mini couldn't write to its SD card.", NULL);
		return reply(req, NULL, NULL);
	}
	if (!disks_mark(file, true)) return reply(req, "The Mini couldn't write to its SD card.", NULL);
	return reply(req, NULL, NULL);
}

/* ---------------------------------------------------------------- copies */

/* A copy goes out as gzip, packed the quick way: data as it is (stored
 * blocks), and runs of zeros, a disk's empty space, as copies of a zero
 * (a fixed-Huffman block, about 6.5 KB for each MB). Compressing the data
 * itself ran at about 1 MB/s here, slower than Wi-Fi; this keeps up with the card. */
typedef struct {
	uint8_t *out;
	size_t len, cap;
	uint32_t bits;
	int nbits;
	uint64_t zeros;	/* a run of zero bytes not yet written */
} zpack_t;

static void zp_bits(zpack_t *z, uint32_t v, int n)	/* n bits of v, first bit first (deflate's order) */
{
	z->bits |= v << z->nbits;
	z->nbits += n;
	while (z->nbits >= 8) {
		z->out[z->len++] = (uint8_t)z->bits;
		z->bits >>= 8;
		z->nbits -= 8;
	}
}

static void zp_code(zpack_t *z, uint32_t code, int n)	/* a Huffman code: its first bit is its top bit */
{
	uint32_t r = 0;
	for (int i = 0; i < n; i++) r |= ((code >> i) & 1) << (n - 1 - i);
	zp_bits(z, r, n);
}

static void zp_align(zpack_t *z)
{
	if (z->nbits) zp_bits(z, 0, 8 - z->nbits);
}

/* Fixed Huffman: literal/length symbol s */
static void zp_sym(zpack_t *z, int s)
{
	if (s < 144) zp_code(z, 0x30 + s, 8);
	else if (s < 256) zp_code(z, 0x190 + s - 144, 9);
	else if (s < 280) zp_code(z, s - 256, 7);
	else zp_code(z, 0xc0 + s - 280, 8);
}

/* A match of length len (3..258) at distance 1 */
static void zp_match(zpack_t *z, int len)
{
	static const uint16_t base[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
	static const uint8_t extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
	int i = 28;
	while (base[i] > len) i--;
	zp_sym(z, 257 + i);
	if (extra[i]) zp_bits(z, (uint32_t)(len - base[i]), extra[i]);
	zp_code(z, 0, 5);	/* distance code 0: distance 1 */
}

/* The zeros so far, as one fixed-Huffman block: a zero, then copies of it. Room: run / 258 * 2 bytes and a little. */
static void zp_flush_zeros(zpack_t *z)
{
	uint64_t n = z->zeros;
	if (!n) return;
	z->zeros = 0;
	zp_bits(z, 0, 1);	/* not the last block */
	zp_bits(z, 1, 2);	/* fixed Huffman */
	zp_sym(z, 0);
	n--;
	while (n >= 3) {
		uint64_t take = n > 258 ? 258 : n;
		if (n - take == 1 || n - take == 2) take -= 3;	/* leave the next match its 3 */
		zp_match(z, (int)take);
		n -= take;
	}
	while (n--) zp_sym(z, 0);
	zp_sym(z, 256);	/* end of block */
}

/* Data, as stored blocks */
static void zp_stored(zpack_t *z, const uint8_t *p, size_t n, bool last)
{
	do {
		size_t take = n > 65535 ? 65535 : n;
		zp_bits(z, last && take == n ? 1 : 0, 1);
		zp_bits(z, 0, 2);
		zp_align(z);
		z->out[z->len++] = (uint8_t)take, z->out[z->len++] = (uint8_t)(take >> 8);
		z->out[z->len++] = (uint8_t)~take, z->out[z->len++] = (uint8_t)(~take >> 8);
		memcpy(z->out + z->len, p, take);
		z->len += take, p += take, n -= take;
	} while (n);
}

static bool all_zero(const uint8_t *p, size_t n)
{
	const uint32_t *w = (const uint32_t *)p;
	for (size_t i = 0; i < n / 4; i++)
		if (w[i]) return false;
	for (size_t i = n & ~(size_t)3; i < n; i++)
		if (p[i]) return false;
	return true;
}

/* One block of the disk; z->out must have room for n + 64 bytes. Runs of
 * zeros are kept back until something else comes (or the end). */
static void zp_block(zpack_t *z, const uint8_t *p, size_t n, bool last)
{
	if (n && all_zero(p, n)) {
		z->zeros += n;
		n = 0;
		if (z->zeros >= (1 << 20)) zp_flush_zeros(z);	/* about 6.5 KB out for each MB */
	}
	if (n || last) zp_flush_zeros(z);
	if (n || last) zp_stored(z, p, n, last);
	if (last) zp_align(z);
}

static uint32_t crc_table[256];

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
	if (!crc_table[1]) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
			crc_table[i] = c;
		}
	}
	crc = ~crc;
	while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

/* The Mini's own screen while the copy goes out, on the panel and the web page */
static void copy_screen(const char *name, int percent)
{
	static char text[160], status[120];
	setup_screen_t s;
	setup_screen_base(&s);
	snprintf(text, sizeof(text), "Sending “%s” to your browser. The Mac carries on when it's done.", name);
	snprintf(status, sizeof(status), "Sending “%s”…", name);
	s.window = "Macintosh Mini";
	s.icon = "disk";
	s.title = "Copying a Disk";
	s.text = text;
	s.status = status;
	s.install = percent;
	s.from = name;
	s.onto = "Copying to your browser";
	s.no_buttons = true;
	setup_screen_show(&s);
	const uint16_t *pic = setup_screen_pixels();
	if (pic) video_show_instead(pic);
}

static bool send_out(httpd_req_t *req, const uint8_t *p, size_t n)
{
	return !n || httpd_resp_send_chunk(req, (const char *)p, (ssize_t)n) == ESP_OK;
}

static void copy_task(void *arg)
{
	httpd_req_t *req = arg;
	char path[300], why[160] = "";
	snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, disk_job.file);
	/* A disk the Mac wasn't given at this start can't change under the copy */
	bool held = disks_is_open(disk_job.file), ok = !held || mac_pause();
	if (!ok) snprintf(why, sizeof(why), "Your Mac didn't pause, so the copy didn't start. Try again.");
	extern volatile bool video_hold;
	if (held && ok && mac_running()) {
		video_hold = true;	/* the panel is the setup screen's until the copy's done */
		vTaskDelay(pdMS_TO_TICKS(50));
		copy_screen(disk_job.name, 0);
	}
	/* read() straight into the buffer: an unbuffered FILE reads a byte at a time here */
	int f = ok ? open(path, O_RDONLY) : -1;
	if (ok && f < 0) {
		snprintf(why, sizeof(why), "The Mini couldn't read that disk.");
		ok = false;
	}
	size_t in_size = 32 * 1024, out_size = in_size + 8192;	/* a block, and a run of zeros before it */
	uint8_t *inb = ok ? heap_caps_aligned_alloc(64, in_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) : NULL;
	if (ok && !inb) inb = heap_caps_malloc(in_size, MALLOC_CAP_SPIRAM);
	uint8_t *outb = ok ? heap_caps_malloc(out_size, MALLOC_CAP_SPIRAM) : NULL;
	if (ok && (!inb || !outb)) {
		snprintf(why, sizeof(why), "The Mini ran out of memory.");
		ok = false;
	}
	if (!ok) {
		httpd_resp_set_status(req, "503 Service Unavailable");
		httpd_resp_set_type(req, "text/plain");
		httpd_resp_sendstr(req, why);
	} else {
		/* The browser unpacks it and saves the plain disk */
		char disp[300];
		snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", disk_job.file);
		httpd_resp_set_type(req, "application/octet-stream");
		httpd_resp_set_hdr(req, "Content-Disposition", disp);
		httpd_resp_set_hdr(req, "Cache-Control", "no-store");
		httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
		static const uint8_t gz[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
		ok = send_out(req, gz, sizeof(gz));
		zpack_t z = {.out = outb, .cap = out_size};
		uint32_t crc = 0;
		int64_t started = esp_timer_get_time(), shown_at = started;
		bool at_end = false;
		while (ok && !at_end) {
			ssize_t got = read(f, inb, in_size);
			if (got < 0) {
				ok = false;
				break;
			}
			size_t n = (size_t)got;
			at_end = n < in_size;
			disk_job.done += n;
			crc = crc32_update(crc, inb, n);
			z.len = 0;
			zp_block(&z, inb, n, at_end);
			ok = send_out(req, z.out, z.len);
			if (ok && held && esp_timer_get_time() - shown_at > 1000000 && mac_running()) {
				copy_screen(disk_job.name, (int)(disk_job.done * 100 / (disk_job.total ? disk_job.total : 1)));
				shown_at = esp_timer_get_time();
			}
		}
		if (ok) {
			uint8_t tail[8];
			uint32_t isize = (uint32_t)disk_job.done;
			for (int i = 0; i < 4; i++) tail[i] = (uint8_t)(crc >> (8 * i)), tail[4 + i] = (uint8_t)(isize >> (8 * i));
			ok = send_out(req, tail, sizeof(tail));
		}
		if (ok) ok = httpd_resp_send_chunk(req, NULL, 0) == ESP_OK;
		if (!ok) {
			snprintf(why, sizeof(why), "The copy stopped part way. Try again.");
			/* Close it unfinished, so the browser marks the download failed rather than waiting */
			httpd_sess_trigger_close(req->handle, httpd_req_to_sockfd(req));
		}
		ESP_LOGI(TAG, "copy of %s %s (%llu KB in %lld s)", disk_job.file, ok ? "sent" : "stopped",
		         (unsigned long long)(disk_job.done / 1024), (esp_timer_get_time() - started) / 1000000);
	}
	if (f >= 0) close(f);
	heap_caps_free(inb);
	free(outb);
	if (held && mac_running()) {
		video_show_instead(NULL);
		setup_screen_done();
	}
	if (held) mac_resume();
	disks_job_finish(ok, why);
	httpd_req_async_handler_complete(req);
	vTaskDeleteWithCaps(NULL);
}

static esp_err_t on_copy(httpd_req_t *req)
{
	if (!web_auth_gate(req)) return ESP_FAIL;
	char q[200] = "", file[96] = "";
	if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) httpd_query_key_value(q, "file", file, sizeof(file));
	url_decode(file);
	if (!disks_valid_file(file)) {
		httpd_resp_set_status(req, "404 Not Found");
		return httpd_resp_sendstr(req, "That disk isn't on the SD card.");
	}
	disk_info_t *d = heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
	int n = d ? disks_list(d, DISKS_MAX) : 0;
	char name[64];
	uint64_t size = 0;
	strlcpy(name, file, sizeof(name));
	for (int i = 0; i < n; i++)
		if (strcmp(d[i].file, file) == 0) strlcpy(name, d[i].name, sizeof(name)), size = d[i].size;
	free(d);
	forget_stale_upload();
	if (!disks_job_claim(JOB_COPY, name, size)) {
		httpd_resp_set_status(req, "409 Conflict");
		return httpd_resp_sendstr(req, "Another disk is coming in or going out. Try again when it's done.");
	}
	strlcpy(disk_job.file, file, sizeof(disk_job.file));
	httpd_req_t *copy;
	if (httpd_req_async_handler_begin(req, &copy) != ESP_OK) {
		disks_job_finish(false, "The Mini ran out of memory.");
		httpd_resp_set_status(req, "503 Service Unavailable");
		return httpd_resp_sendstr(req, "The Mini ran out of memory.");
	}
	if (xTaskCreatePinnedToCoreWithCaps(copy_task, "disk copy", 8192, copy, 4, NULL, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
		disks_job_finish(false, "The Mini ran out of memory.");
		httpd_resp_set_status(copy, "503 Service Unavailable");
		httpd_resp_sendstr(copy, "The Mini ran out of memory.");
		httpd_req_async_handler_complete(copy);
	}
	return ESP_OK;
}

/* ---------------------------------------------------------------- */

void disks_web_register(httpd_handle_t server)
{
	upload_q = xQueueCreate(2, sizeof(httpd_req_t *));
	if (!upload_q || xTaskCreatePinnedToCore(upload_task, "disk upload", 8192, NULL, 4, NULL, 0) != pdPASS)
		ESP_LOGE(TAG, "no memory for uploads");
	const httpd_uri_t uris[] = {
		{.uri = "/disks.json", .method = HTTP_GET, .handler = on_list},
		{.uri = "/disks/copy", .method = HTTP_GET, .handler = on_copy},
		{.uri = "/disks/upload", .method = HTTP_POST, .handler = on_upload},
		{.uri = "/disks/link", .method = HTTP_POST, .handler = on_link},
		{.uri = "/disks/ours", .method = HTTP_POST, .handler = on_ours},
		{.uri = "/disks/restart", .method = HTTP_POST, .handler = on_restart},
		{.uri = "/disks/mount", .method = HTTP_POST, .handler = on_mount},
		{.uri = "/disks/delete", .method = HTTP_POST, .handler = on_delete},
	};
	for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) httpd_register_uri_handler(server, &uris[i]);
}
