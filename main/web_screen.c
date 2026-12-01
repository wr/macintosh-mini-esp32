/*
 * web_screen.c - the Mac's screen on the settings page, and the mouse and
 * keys that come back from it
 *
 * The page opens a WebSocket at /screen. Down it go the rows of the Mac's
 * screen that changed, in the Mac's own pixel format, compressed with the
 * deflate compressor in the P4's ROM; the page unpacks them with the
 * browser's own DecompressionStream. Up come short text commands.
 *
 * Any number of pages can watch (up to MAX_PAGES); one at a time uses the
 * Mac. A page that's only watching gets a few frames a second, the one using
 * it up to 15. A slow page gets fewer, bigger updates, never a backlog.
 *
 * To the page:
 *   binary  0x01, then zlib data: u8 bits per pixel, u8 flags (1 = palette
 *           follows, 2 = 16 bits are RGB565 little-endian, not the Mac's own), u16 width, u16 height, u16 bytes per row, u16 runs,
 *           [256 RGB triples], runs x (u16 first row, u16 rows), then the
 *           rows' pixels, run after run. Little-endian.
 *   text    "using" (this page has the Mac), "watching", "taken" (another
 *           page took it), "." (nothing new for 2 s: a board that restarts
 *           never closes the connection, so the page goes by this); what
 *           Restart does, whenever that changes: "restart now" (restarts the
 *           Mini at once), "restart asks" (asks Mac OS first: applications
 *           quit and can ask to save), "restart busy" (Mac OS is restarting;
 *           Restart again restarts at once); "d" (the Mac read or wrote its disk:
 *           the case's activity light, at most every DISK_US)
 * From the page (text):
 *   use                take the Mac
 *   m X Y              pointer to (X, Y)
 *   b 1 | b 0          button down, up
 *   k USAGE 1 | 0      key down, up: USB key code, modifiers 0xe0-0xe7
 *   c N                type the character with ASCII code N (phones)
 *   p TEXT             UTF-8 text for the Mac's clipboard (clip_esp32.cpp); the
 *                      page presses Command-V next
 *   r                  let go of every key and the button
 *   restart            restart, as the Mini's left button does (mac_link.h)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "web_screen.h"
#include "board_controls.h"
#include "clip_esp32.h"
#include "control.h"
#include "mac_link.h"
#include "usb_input.h"
#include "web_auth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "miniz.h"

#if !CONFIG_HTTPD_WS_SUPPORT || !CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT
#error "sdkconfig is older than sdkconfig.defaults: delete sdkconfig and build again"
#endif

static const char *TAG = "web-screen";

/* The Mac side, in main_esp32.cpp; they do nothing until the Mac has started */
extern void mac_mouse_moved(int x, int y);
extern void mac_mouse_button(bool down);
extern void mac_key(int code, bool down);

#define MAX_PAGES 4
#define USING_US 66000		/* 15 frames a second to the page using the Mac */
#define WATCHING_US 250000	/* 4 to pages only watching */
/* The Finder (at about 3 MIPS) looks at the button a little after it changed.
 * Measured on the Mini: a 100 ms press opens no menu, 150 ms does; a double
 * click with a 60 ms gap is one long click, with 150 ms it opens the disk.
 * So each press lasts at least PRESS_US and each gap GAP_US. */
#define PRESS_US 180000
#define GAP_US 150000
/* The Mac moves its pointer at its next tick: a press in the same instant as a
 * move lands where the pointer was. Let a move settle before the button changes. */
#define SETTLE_US 40000
#define QUIET_US 2000000	/* send "." after this long with nothing else */
#define DISK_US 80000	/* "d" at most this often, while the disk is busy */
#define MAX_W 640
#define MAX_H 480
#define RAW_MAX (10 + 768 + 4 * MAX_H + MAX_W * MAX_H * 2)
#define OUT_MAX (1 + RAW_MAX + RAW_MAX / 1024 + 1024)

enum { SAY_NOTHING, SAY_USING, SAY_WATCHING, SAY_TAKEN, SAY_STILL_HERE };
static const char *const say_text[] = {"", "using", "watching", "taken", "."};
static const char *const restart_text[] = {"restart now", "restart asks", "restart busy"};	/* MAC_RESTART_... */

/* A page is known by its connection's session context (a token the server
 * frees when the connection closes), not by its socket number, which the
 * next connection can reuse. */
typedef struct {
	int fd;
	void *token;			/* NULL: free */
	volatile bool fresh;		/* new: send everything */
	volatile uint8_t say;		/* a text message waiting */
	volatile int8_t restart_said;	/* the MAC_RESTART_... it was last told, or -1 */
	bool closing;			/* a send failed; the server is closing it */
	uint32_t auth;			/* web_auth_changes() when it opened: signed in under that password */
	uint32_t pending[WEB_SCREEN_ROW_WORDS];
	uint32_t palette_version;
	int bits, row_bytes;
	bool rgb565;
	int64_t next_at, sent_at, disk_at;
} page_t;

static page_t pages[MAX_PAGES];
static void *user_token;		/* the page using the Mac */
static SemaphoreHandle_t lock;
static httpd_handle_t server;
static TaskHandle_t task;

static tdefl_compressor *comp;
static uint8_t *raw, *out;

/* ---------------------------------------------------------------- input */

static uint8_t held[16];		/* Mac key codes the page has down, one bit each */

/* The button as the Mac sees it, and the presses and releases still to give it */
static bool button_down;
static int64_t changed_at, moved_at;
static bool queued[8];
static int queue_len;
static esp_timer_handle_t button_timer;

/* With the lock held: give the Mac what it can have now, and come back for the rest */
static void pump(void)
{
	while (queue_len) {
		int64_t now = esp_timer_get_time();
		int64_t wait = changed_at + (button_down ? PRESS_US : GAP_US) - now;
		if (moved_at + SETTLE_US - now > wait) wait = moved_at + SETTLE_US - now;
		if (wait > 0) {
			esp_timer_stop(button_timer);
			esp_timer_start_once(button_timer, wait);
			return;
		}
		button_down = queued[0];
		mac_mouse_button(button_down);
		changed_at = esp_timer_get_time();
		memmove(queued, queued + 1, --queue_len * sizeof(queued[0]));
	}
}

static void pump_later(void *arg)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	pump();
	xSemaphoreGive(lock);
}

/* With the lock held */
static void button(bool down)
{
	bool last = queue_len ? queued[queue_len - 1] : button_down;
	if (down == last) return;
	if (queue_len == (int)(sizeof(queued) / sizeof(queued[0]))) {
		/* Full of quick clicks: drop the last press rather than this release,
		 * so the button never stays down */
		if (!down) queue_len--;
		return;
	}
	queued[queue_len++] = down;
	pump();
}

/* With the lock held */
static void let_go(void)
{
	for (int code = 0; code < 128; code++) {
		if (held[code >> 3] & (1 << (code & 7))) mac_key(code, false);
	}
	memset(held, 0, sizeof(held));
	esp_timer_stop(button_timer);
	queue_len = 0;
	if (button_down) {
		mac_mouse_button(false);
		button_down = false;
		changed_at = esp_timer_get_time();
	}
}

/* With the lock held */
static void key(int usage, bool down)
{
	int code = usb_usage_to_mac(usage);
	if (code < 0 || code >= 128) return;
	bool is_down = held[code >> 3] & (1 << (code & 7));
	if (down == is_down) return;
	mac_key(code, down);
	if (down) held[code >> 3] |= 1 << (code & 7);
	else held[code >> 3] &= ~(1 << (code & 7));
}

/* With the lock held: a character from a phone's keyboard */
static void type_char(char c)
{
	int k = control_adb_for_char(c);
	if (k < 0) return;
	if (k & 0x100) mac_key(0x38, true);
	mac_key(k & 0xff, true);
	mac_key(k & 0xff, false);
	if (k & 0x100) mac_key(0x38, false);
}

/* ---------------------------------------------------------------- pages */

static page_t *find_page(void *token)
{
	for (int i = 0; i < MAX_PAGES; i++) {
		if (pages[i].token == token) return &pages[i];
	}
	return NULL;
}

/* The server frees a page's token when its connection closes (httpd task) */
static void on_closed(void *token)
{
	xSemaphoreTake(lock, portMAX_DELAY);
	page_t *p = find_page(token);
	if (p) p->token = NULL;
	if (user_token == token) {
		let_go();
		user_token = NULL;
	}
	xSemaphoreGive(lock);
	free(token);
}

/* A new page: the server calls this once the connection is a WebSocket
 * (it doesn't call the handler below for the handshake) */
static esp_err_t on_open(httpd_req_t *req)
{
	uint32_t auth = web_auth_changes();	/* before the check: a change during it closes this one */
	if (!web_auth_ok(req)) return ESP_FAIL;	/* closes it; the page then finds it must sign in */
	void *token = malloc(1);
	if (!token) return ESP_ERR_NO_MEM;
	xSemaphoreTake(lock, portMAX_DELAY);
	page_t *p = find_page(NULL);
	if (p) {
		p->fd = httpd_req_to_sockfd(req);
		p->auth = auth;
		p->token = token;
		p->fresh = true;
		p->closing = false;
		p->say = SAY_WATCHING;
		p->restart_said = -1;
		p->next_at = 0;
	}
	xSemaphoreGive(lock);
	if (!p) {
		ESP_LOGW(TAG, "too many pages open");
		free(token);
		return ESP_FAIL;
	}
	req->sess_ctx = token;	/* the server keeps it with the connection */
	req->free_ctx = on_closed;
	xTaskNotifyGive(task);
	return ESP_OK;
}

static void command(void *token, const char *s)
{
	int a, b;
	xSemaphoreTake(lock, portMAX_DELAY);
	page_t *p = token ? find_page(token) : NULL;
	if (!p) {
		xSemaphoreGive(lock);
		return;
	}
	if (strcmp(s, "use") == 0) {
		if (user_token != token) {
			page_t *was = user_token ? find_page(user_token) : NULL;
			if (was) was->say = SAY_TAKEN;
			let_go();
			user_token = token;
		}
		p->say = SAY_USING;
		p->next_at = 0;
		xSemaphoreGive(lock);
		xTaskNotifyGive(task);
		return;
	}
	if (token != user_token) {	/* watching pages can't drive */
		xSemaphoreGive(lock);
		return;
	}
	if (sscanf(s, "m %d %d", &a, &b) == 2) {
		mac_mouse_moved(a < 0 ? 0 : a >= MAX_W ? MAX_W - 1 : a, b < 0 ? 0 : b >= MAX_H ? MAX_H - 1 : b);
		moved_at = esp_timer_get_time();
	} else if (sscanf(s, "b %d", &a) == 1) {
		button(a != 0);
	} else if (sscanf(s, "k %d %d", &a, &b) == 2) {
		key(a, b != 0);
	} else if (sscanf(s, "c %d", &a) == 1 && a > 0 && a < 128) {
		type_char((char)a);
	} else if (strcmp(s, "r") == 0) {
		let_go();
	} else if (strcmp(s, "restart") == 0) {
		let_go();
		xSemaphoreGive(lock);
		board_controls_press(2);	/* asks Mac OS first, or saves, flushes and restarts */
		return;
	}
	xSemaphoreGive(lock);
}

static esp_err_t on_ws(httpd_req_t *req)
{
	if (req->method == HTTP_GET) return ESP_OK;
	httpd_ws_frame_t f = {0};
	esp_err_t err = httpd_ws_recv_frame(req, &f, 0);	/* just the length */
	if (err != ESP_OK) return err;
	char text[64];
	if (f.len >= sizeof(text)) {
		/* Only pasted text is long: up to 32 KB for the Mac, in UTF-8 */
		if (f.type != HTTPD_WS_TYPE_TEXT || f.len > 96 * 1024) return ESP_FAIL;
		char *big = heap_caps_malloc(f.len + 1, MALLOC_CAP_SPIRAM);
		if (!big) return ESP_ERR_NO_MEM;
		f.payload = (uint8_t *)big;
		err = httpd_ws_recv_frame(req, &f, f.len);
		if (err == ESP_OK && f.len > 2 && big[0] == 'p' && big[1] == ' ') {
			xSemaphoreTake(lock, portMAX_DELAY);
			bool user = req->sess_ctx && req->sess_ctx == user_token;
			xSemaphoreGive(lock);
			if (user) clip_from_web(big + 2, f.len - 2);
		}
		free(big);
		return err;
	}
	f.payload = (uint8_t *)text;
	err = f.len ? httpd_ws_recv_frame(req, &f, f.len) : ESP_OK;
	if (err == ESP_OK && f.type == HTTPD_WS_TYPE_TEXT) {
		text[f.len] = 0;
		if (text[0] == 'p' && text[1] == ' ') {
			xSemaphoreTake(lock, portMAX_DELAY);
			bool user = req->sess_ctx && req->sess_ctx == user_token;
			xSemaphoreGive(lock);
			if (user) clip_from_web(text + 2, f.len - 2);
		} else {
			command(req->sess_ctx, text);
		}
	}
	return err;
}

/* ---------------------------------------------------------------- sending */

/* Sends run in the server's task, as its WebSocket functions want. There the
 * connection is checked to still be this page's, and to have room: a page
 * that stopped reading (a phone gone to sleep) is skipped, not waited for. */
enum { SENT, BUSY, GONE };

static struct {
	int fd;
	void *token;
	httpd_ws_frame_t frame;
	int result;
	SemaphoreHandle_t done;
} job;

static void send_in_server(void *arg)
{
	if (httpd_sess_get_ctx(server, job.fd) != job.token || httpd_ws_get_fd_info(server, job.fd) != HTTPD_WS_CLIENT_WEBSOCKET) {
		job.result = GONE;
	} else {
		fd_set w;
		FD_ZERO(&w);
		FD_SET(job.fd, &w);
		struct timeval now = {0, 0};
		if (select(job.fd + 1, NULL, &w, NULL, &now) <= 0) job.result = BUSY;
		else if (httpd_ws_send_frame_async(server, job.fd, &job.frame) == ESP_OK) {
			job.result = SENT;
			/* When browsers want more connections than the server keeps, it
			 * closes the one used longest ago (setup_web.c): a page's live
			 * screen counts as used, so an idle connection goes first */
			httpd_sess_update_lru_counter(server, job.fd);
		} else {
			job.result = GONE;
			httpd_sess_trigger_close(server, job.fd);
		}
	}
	xSemaphoreGive(job.done);
}

static int send_frame(page_t *p, void *token, httpd_ws_type_t type, uint8_t *data, size_t len)
{
	job.fd = p->fd;
	job.token = token;
	job.frame = (httpd_ws_frame_t){.final = true, .type = type, .payload = data, .len = len};
	if (httpd_queue_work(server, send_in_server, NULL) != ESP_OK) return BUSY;
	xSemaphoreTake(job.done, portMAX_DELAY);
	if (job.result == SENT) p->sent_at = esp_timer_get_time();
	return job.result;
}

static uint32_t sent_frames, sent_bytes, slowest_us;

static void put16(uint8_t *p, int v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* Send the page what changed since it last got something */
static int send_screen(page_t *p, void *token, const web_screen_frame_t *fr)
{
	bool everything = p->fresh || p->bits != fr->bits || p->row_bytes != fr->row_bytes || p->rgb565 != fr->rgb565;
	if (everything) memset(p->pending, 0xff, sizeof(p->pending));
	bool palette = fr->bits <= 8 && (everything || p->palette_version != fr->palette_version);

	/* Runs of changed rows */
	static uint16_t runs[MAX_H][2];
	int nruns = 0;
	for (int y = 0; y < fr->h; y++) {
		if (!(p->pending[y >> 5] & (1u << (y & 31)))) continue;
		if (nruns && runs[nruns - 1][0] + runs[nruns - 1][1] == y) runs[nruns - 1][1]++;
		else {
			runs[nruns][0] = (uint16_t)y;
			runs[nruns][1] = 1;
			nruns++;
		}
	}
	if (!nruns && !palette) return SENT;

	int64_t start = esp_timer_get_time();
	uint8_t *o = raw;
	o[0] = (uint8_t)fr->bits;
	o[1] = (palette ? 1 : 0) | (fr->rgb565 ? 2 : 0);
	put16(o + 2, fr->w);
	put16(o + 4, fr->h);
	put16(o + 6, fr->row_bytes);
	put16(o + 8, nruns);
	o += 10;
	if (palette) {
		memcpy(o, fr->palette, 768);
		o += 768;
	}
	for (int i = 0; i < nruns; i++, o += 4) {
		put16(o, runs[i][0]);
		put16(o + 2, runs[i][1]);
	}
	for (int i = 0; i < nruns; i++) {
		size_t n = (size_t)runs[i][1] * fr->row_bytes;
		memcpy(o, fr->pixels + (size_t)runs[i][0] * fr->row_bytes, n);
		o += n;
	}

	size_t in_len = (size_t)(o - raw), out_len = OUT_MAX - 1;
	tdefl_init(comp, NULL, NULL, TDEFL_WRITE_ZLIB_HEADER | TDEFL_GREEDY_PARSING_FLAG | 1);
	tdefl_status st = tdefl_compress(comp, raw, &in_len, out + 1, &out_len, TDEFL_FINISH);
	if (st != TDEFL_STATUS_DONE) {
		ESP_LOGE(TAG, "compressing failed (%d)", st);
		return BUSY;	/* the rows stay pending: try again next time */
	}
	out[0] = 1;
	uint32_t took = (uint32_t)(esp_timer_get_time() - start);
	if (took > slowest_us) slowest_us = took;

	int r = send_frame(p, token, HTTPD_WS_TYPE_BINARY, out, out_len + 1);
	if (r == SENT) {	/* only now is it the page's: a busy page gets it all next time */
		memset(p->pending, 0, sizeof(p->pending));
		p->fresh = false;
		p->bits = fr->bits;
		p->row_bytes = fr->row_bytes;
		p->rgb565 = fr->rgb565;
		p->palette_version = fr->palette_version;
		sent_frames++;
		sent_bytes += out_len + 1;
	}
	return r;
}

static void screen_task(void *arg)
{
	int64_t report_at = esp_timer_get_time() + 10000000;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(33));
		uint32_t rows[WEB_SCREEN_ROW_WORDS];
		video_web_take_rows(rows);
		web_screen_frame_t fr;
		bool have = video_web_frame(&fr);
		int64_t now = esp_timer_get_time();
		int restart = mac_link_restart_mode();
		static uint32_t disk_was;
		uint32_t disk = web_screen_disk_count();
		bool disk_busy = disk != disk_was;
		disk_was = disk;
		bool any = false;
		for (int i = 0; i < MAX_PAGES; i++) {
			page_t *p = &pages[i];
			xSemaphoreTake(lock, portMAX_DELAY);
			void *token = p->closing ? NULL : p->token;
			uint8_t say = p->say;
			p->say = SAY_NOTHING;
			bool using = token && token == user_token;
			xSemaphoreGive(lock);
			if (!token) continue;
			if (p->auth != web_auth_changes()) {	/* the password changed: this page signs in again */
				httpd_sess_trigger_close(server, p->fd);
				xSemaphoreTake(lock, portMAX_DELAY);
				if (p->token == token) p->closing = true;
				xSemaphoreGive(lock);
				continue;
			}
			any = true;
			for (int w = 0; w < WEB_SCREEN_ROW_WORDS; w++) p->pending[w] |= rows[w];
			if (!say && now - p->sent_at > QUIET_US) say = SAY_STILL_HERE;
			int r = say ? send_frame(p, token, HTTPD_WS_TYPE_TEXT, (uint8_t *)say_text[say], strlen(say_text[say])) : SENT;
			if (r == SENT && p->restart_said != restart) {	/* a busy page hears it next time */
				int sent = send_frame(p, token, HTTPD_WS_TYPE_TEXT, (uint8_t *)restart_text[restart], strlen(restart_text[restart]));
				if (sent == SENT) p->restart_said = (int8_t)restart;
				if (sent == GONE) r = GONE;
			}
			if (r == SENT && disk_busy && now - p->disk_at >= DISK_US) {
				int sent = send_frame(p, token, HTTPD_WS_TYPE_TEXT, (uint8_t *)"d", 1);
				if (sent == SENT) p->disk_at = now;
				if (sent == GONE) r = GONE;
			}
			if (r == SENT && have && now >= p->next_at) {
				p->next_at = now + (using ? USING_US : WATCHING_US);
				r = send_screen(p, token, &fr);
			}
			xSemaphoreTake(lock, portMAX_DELAY);
			if (p->token == token) {
				/* A page that isn't reading hears it next time; one that's gone is
				 * left alone until the server has closed it and called on_closed */
				if (r == BUSY && say != SAY_STILL_HERE && p->say == SAY_NOTHING) p->say = say;
				if (r == GONE) p->closing = true;
			}
			xSemaphoreGive(lock);
		}
		if (now >= report_at) {
			if (any && sent_frames)
				ESP_LOGI(TAG, "10 s: %lu frames, %lu KB, slowest %lu ms to pack", (unsigned long)sent_frames,
				         (unsigned long)(sent_bytes / 1024), (unsigned long)(slowest_us / 1000));
			sent_frames = sent_bytes = slowest_us = 0;
			report_at = now + 10000000;
		}
	}
}

bool web_screen_ready(void)
{
	web_screen_frame_t f;
	return task && video_web_frame(&f);
}

void web_screen_register(httpd_handle_t hd)
{
	server = hd;
	lock = xSemaphoreCreateMutex();
	job.done = xSemaphoreCreateBinary();
	comp = heap_caps_malloc(sizeof(tdefl_compressor), MALLOC_CAP_SPIRAM);
	raw = heap_caps_malloc(RAW_MAX, MALLOC_CAP_SPIRAM);
	out = heap_caps_malloc(OUT_MAX, MALLOC_CAP_SPIRAM);
	if (!lock || !job.done || !comp || !raw || !out) {
		ESP_LOGE(TAG, "no memory for the screen on the web page");
		return;
	}
	const esp_timer_create_args_t t = {.callback = pump_later, .name = "web click"};
	esp_timer_create(&t, &button_timer);
	/* The ROM's compressor wants several KB of stack: keep it in PSRAM, where
	 * there's room, rather than the on-chip RAM the 68k's memory map needs */
	if (xTaskCreatePinnedToCoreWithCaps(screen_task, "web screen", 16384, NULL, 3, &task, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
		ESP_LOGE(TAG, "no memory for the screen task");
		task = NULL;
		return;
	}
	const httpd_uri_t uri = {.uri = "/screen", .method = HTTP_GET, .handler = on_ws, .is_websocket = true,
	                         .ws_post_handshake_cb = on_open};
	httpd_register_uri_handler(server, &uri);
}
