/*
 * video_esp32.cpp - the Mac's screen
 *
 * The Mac draws into its own frame buffer in PSRAM, in Mac format (1 to 8
 * bits indexed, or 16-bit "thousands"). Every 68k write to it goes through
 * our memory bank, which marks the row dirty; a task on core 0 converts dirty
 * rows to RGB565 and writes them into the panel, which is portrait, so each
 * Mac row becomes a panel column. Once a second it also compares the whole
 * screen with what it drew, in case something wrote it another way.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "video.h"
#include "video_esp32.h"
#include "web_screen.h"
#include "board.h"
#include "m68k.h"
#include "memory.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "video";

#define SCREEN_W BOARD_SCREEN_W
#define SCREEN_H BOARD_SCREEN_H
#define FRAME_BYTES (SCREEN_W * SCREEN_H * 2)	/* room for 16-bit */
#define REFRESH_MS 33

static uint8 *frame;			/* the Mac's frame buffer */
static uint8 *shadow;			/* what was last drawn, same layout */
static uint16 lut[256];			/* palette as RGB565 */
static volatile bool full_redraw = true;
volatile bool video_hold;	/* leave the panel alone (USB "bars" test) */
static volatile uint32 dirty_rows[(BOARD_SCREEN_H + 31) / 32];	/* one bit per Mac row */
static video_depth depth = VDEPTH_8BIT;
static uint32 bytes_per_row = SCREEN_W;

/* For the web page (web_screen.c): rows drawn since it last asked, and the
 * palette in full colour, which the panel can't show */
static volatile uint32 web_rows[WEB_SCREEN_ROW_WORDS];
static uint8 palette_rgb[256 * 3];
static volatile uint32 palette_version;
static const uint16_t *instead;	/* RGB565 picture on the panel instead of the Mac's, while it's paused */
static uint32 instead_rows[SCREEN_H];	/* a checksum of each of its rows, to send the page only what changed */

class esp32_monitor_desc : public monitor_desc {
public:
	esp32_monitor_desc(const vector<video_mode> &modes, video_depth d, uint32 id)
		: monitor_desc(modes, d, id) {}
	void switch_to_current_mode(void) override;
	void set_palette(uint8 *pal, int num) override;
	void set_gamma(uint8 *gamma, int num) override;
};

static esp32_monitor_desc *monitor;

/* Only the top 3 bits of red and blue and the top 4 of green reach the panel
 * (see board_lcd.c). Round every channel to the same 8 steps, green included,
 * so greys and white stay neutral instead of turning faintly green. */
static inline uint16 rgb565(uint8 r, uint8 g, uint8 b)
{
	uint16 r3 = (r * 7 + 127) / 255, g3 = (g * 7 + 127) / 255, b3 = (b * 7 + 127) / 255;
	return (uint16)((r3 << 13) | (g3 << 8) | (b3 << 2));
}

static uint16 r5_565[32], g5_565[32], b5_565[32];	/* Mac 16-bit channels -> panel */

static void init_channel_tables(void)
{
	for (int v = 0; v < 32; v++) {
		uint8 e = (uint8)((v << 3) | (v >> 2));
		r5_565[v] = rgb565(e, 0, 0);
		g5_565[v] = rgb565(0, e, 0);
		b5_565[v] = rgb565(0, 0, e);
	}
}

void esp32_monitor_desc::set_palette(uint8 *pal, int num)
{
	for (int i = 0; i < num && i < 256; i++)
		lut[i] = rgb565(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2]);
	memcpy(palette_rgb, pal, (num < 256 ? num : 256) * 3);
	palette_version++;
	full_redraw = true;
}

/* Upstream builds the gamma ramp in the same array that holds the Mac's
 * colours, and hands us that array. We don't use the ramp (the colours we get
 * already have gamma applied), so put the colours back. Otherwise the next
 * time the Mac sets only some colours, the rest come out as ramp greys: a
 * screen saver sets all but black, and its black turned white. */
void esp32_monitor_desc::set_gamma(uint8 *gamma, int num)
{
	(void)num;
	memcpy(gamma, palette_rgb, sizeof(palette_rgb));
}

static void apply_mode(const video_mode &mode)
{
	depth = mode.depth;
	bytes_per_row = mode.bytes_per_row;
	MacFrameBaseHost = frame;
	MacFrameSize = bytes_per_row * SCREEN_H;
	MacFrameLayout = FLAYOUT_DIRECT;
	full_redraw = true;
}

void esp32_monitor_desc::switch_to_current_mode(void)
{
	apply_mode(get_current_mode());
	set_mac_frame_base(MacFrameBaseMac);
	InitFrameBufferMapping();
	video_hook_frame_banks();
}

/* ------------------------------------------------ frame buffer memory bank */

static inline void mark_dirty(uint32 offset, uint32 len)
{
	uint32 first = offset / bytes_per_row, last = (offset + len - 1) / bytes_per_row;
	for (uint32 row = first; row <= last && row < SCREEN_H; row++)
		__atomic_fetch_or(&dirty_rows[row >> 5], 1u << (row & 31), __ATOMIC_RELAXED);
}

static uae_u32 REGPARAM2 fb_lget(uaecptr addr) { return do_get_mem_long((uae_u32 *)(frame + (addr - MacFrameBaseMac))); }
static uae_u32 REGPARAM2 fb_wget(uaecptr addr) { return do_get_mem_word((uae_u16 *)(frame + (addr - MacFrameBaseMac))); }
static uae_u32 REGPARAM2 fb_bget(uaecptr addr) { return frame[addr - MacFrameBaseMac]; }
static void REGPARAM2 fb_lput(uaecptr addr, uae_u32 l)
{
	uint32 o = addr - MacFrameBaseMac;
	do_put_mem_long((uae_u32 *)(frame + o), l);
	mark_dirty(o, 4);
}
static void REGPARAM2 fb_wput(uaecptr addr, uae_u32 w)
{
	uint32 o = addr - MacFrameBaseMac;
	do_put_mem_word((uae_u16 *)(frame + o), w);
	mark_dirty(o, 2);
}
static void REGPARAM2 fb_bput(uaecptr addr, uae_u32 b)
{
	uint32 o = addr - MacFrameBaseMac;
	frame[o] = (uint8)b;
	mark_dirty(o, 1);
}
static uae_u8 *REGPARAM2 fb_xlate(uaecptr addr) { return frame + (addr - MacFrameBaseMac); }

static addrbank esp32_frame_bank = {fb_lget, fb_wget, fb_bget, fb_lput, fb_wput, fb_bput, fb_xlate};

/* Point the frame buffer's 64 KB banks at our bank; call after anything that
 * rebuilds the memory map (start-up, depth changes). */
void video_hook_frame_banks(void)
{
	for (uint32 b = MacFrameBaseMac >> 16; b <= (MacFrameBaseMac + FRAME_BYTES - 1) >> 16; b++)
		mem_banks[b] = &esp32_frame_bank;
	full_redraw = true;
}

/* Convert one Mac row to RGB565 */
static void convert_row(const uint8 *src, uint16 *dst)
{
	switch (depth) {
	case VDEPTH_1BIT:
		for (int x = 0; x < SCREEN_W; x += 8) {
			uint8 b = *src++;
			for (int i = 0; i < 8; i++) dst[x + i] = lut[(b >> (7 - i)) & 1];
		}
		break;
	case VDEPTH_2BIT:
		for (int x = 0; x < SCREEN_W; x += 4) {
			uint8 b = *src++;
			for (int i = 0; i < 4; i++) dst[x + i] = lut[(b >> (6 - 2 * i)) & 3];
		}
		break;
	case VDEPTH_4BIT:
		for (int x = 0; x < SCREEN_W; x += 2) {
			uint8 b = *src++;
			dst[x] = lut[b >> 4];
			dst[x + 1] = lut[b & 15];
		}
		break;
	case VDEPTH_8BIT:
		for (int x = 0; x < SCREEN_W; x++) dst[x] = lut[src[x]];
		break;
	case VDEPTH_16BIT:
		for (int x = 0; x < SCREEN_W; x++) {
			uint16 p = (uint16)((src[2 * x] << 8) | src[2 * x + 1]);	/* big-endian 0RRRRRGGGGGBBBBB */
			dst[x] = r5_565[(p >> 10) & 31] | g5_565[(p >> 5) & 31] | b5_565[p & 31];
		}
		break;
	default:
		break;
	}
}

/* Mac (x, y) -> panel: Mac row y is panel column (W-1-y), Mac column x is panel row x. */
static void draw_row(int y, const uint16 *row, uint16 *panel)
{
	uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
	for (int x = 0; x < SCREEN_W; x++, p += BOARD_PANEL_W) *p = row[x];
}

static void video_task(void *arg)
{
	static uint16 row[SCREEN_W];
	uint16 *panel = board_lcd_framebuffer();
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(REFRESH_MS));
		if (!panel) { panel = board_lcd_framebuffer(); continue; }
		if (video_hold) { full_redraw = true; continue; }
		static int frames;
		bool all = full_redraw;
		full_redraw = false;
		bool check = all || ++frames % 30 == 0;	/* once a second, compare everything */
		uint32 rows[(SCREEN_H + 31) / 32];
		for (int i = 0; i < (SCREEN_H + 31) / 32; i++) rows[i] = __atomic_exchange_n(&dirty_rows[i], 0, __ATOMIC_RELAXED);
		bool any = false;
		for (int y = 0; y < SCREEN_H; y++) {
			bool marked = rows[y >> 5] & (1u << (y & 31));
			if (!marked && !check) continue;
			const uint8 *src = frame + y * bytes_per_row;
			uint8 *old = shadow + y * bytes_per_row;
			if (!all && memcmp(src, old, bytes_per_row) == 0) continue;
			memcpy(old, src, bytes_per_row);
			convert_row(old, row);
			draw_row(y, row, panel);
			__atomic_fetch_or(&web_rows[y >> 5], 1u << (y & 31), __ATOMIC_RELAXED);
			any = true;
		}
		if (any) board_lcd_flush(0, BOARD_PANEL_H);
	}
}

bool VideoInit(bool classic)
{
	(void)classic;
	frame = (uint8 *)heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
	shadow = (uint8 *)heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM);
	if (!frame || !shadow) {
		ESP_LOGE(TAG, "no memory for the frame buffer");
		return false;
	}

	vector<video_mode> modes;
	const video_depth depths[] = {VDEPTH_1BIT, VDEPTH_2BIT, VDEPTH_4BIT, VDEPTH_8BIT, VDEPTH_16BIT};
	for (video_depth d : depths) {
		video_mode m;
		m.x = SCREEN_W;
		m.y = SCREEN_H;
		m.resolution_id = 0x80;
		m.depth = d;
		m.bytes_per_row = TrivialBytesPerRow(SCREEN_W, d);
		m.user_data = 0;
		modes.push_back(m);
	}
	/* default to 256 colours, the depth Mac OS 8.1 looks right in */
	monitor = new esp32_monitor_desc(modes, VDEPTH_8BIT, 0x80);
	apply_mode(monitor->get_current_mode());
	monitor->set_mac_frame_base(MacFrameBaseMac);
	VideoMonitors.push_back(monitor);

	init_channel_tables();
	for (int i = 0; i < 256; i++) {
		lut[i] = rgb565(255 - i, 255 - i, 255 - i);
		palette_rgb[i * 3] = palette_rgb[i * 3 + 1] = palette_rgb[i * 3 + 2] = (uint8)(255 - i);
	}
	xTaskCreatePinnedToCore(video_task, "video", 4096, NULL, 4, NULL, 0);
	return true;
}

void VideoExit(void) {}
void VideoQuitFullScreen(void) {}
void VideoInterrupt(void) {}
void VideoRefresh(void) {}

/* For the USB screenshot command */
bool video_snapshot_info(int *w, int *h, int *bits, uint32 *row_bytes, const uint8 **pixels, const uint16 **palette)
{
	if (!frame) return false;
	static const int bits_for[] = {1, 2, 4, 8, 16, 32};
	*w = SCREEN_W;
	*h = SCREEN_H;
	*bits = bits_for[depth];
	*row_bytes = bytes_per_row;
	*pixels = frame;
	*palette = lut;
	return true;
}

/* For the web page. The pixels are the shadow copy, which only the video task
 * writes: a row it changes while the web reads it is marked again, so the
 * page gets it next time. */
/* While the Mac is paused: leave the panel to whoever drew this picture
 * (the setup screen's code), and send it to the web page too. Again with
 * the same picture once it changed; NULL to go back to the Mac's screen. */
void video_show_instead(const uint16_t *rgb565)
{
	bool fresh = rgb565 != instead;
	if (rgb565) video_hold = true;
	instead = rgb565;
	if (!rgb565) {
		full_redraw = true;
		video_hold = false;
	}
	for (int y = 0; y < SCREEN_H; y++) {
		uint32 sum = 0;
		if (rgb565) {
			const uint16_t *p = rgb565 + y * SCREEN_W;
			for (int x = 0; x < SCREEN_W; x++) sum = sum * 31 + p[x];
		}
		if (fresh || sum != instead_rows[y]) __atomic_fetch_or(&web_rows[y >> 5], 1u << (y & 31), __ATOMIC_RELAXED);
		instead_rows[y] = sum;
	}
}

bool video_web_frame(web_screen_frame_t *f)
{
	if (!shadow) return false;
	const uint16_t *pic = instead;
	if (pic) {
		f->w = SCREEN_W;
		f->h = SCREEN_H;
		f->bits = 16;
		f->rgb565 = true;
		f->row_bytes = SCREEN_W * 2;
		f->pixels = (const uint8_t *)pic;
		f->palette = palette_rgb;
		f->palette_version = palette_version;
		return true;
	}
	f->rgb565 = false;
	static const int bits_for[] = {1, 2, 4, 8, 16, 32};
	f->w = SCREEN_W;
	f->h = SCREEN_H;
	f->bits = bits_for[depth];
	f->row_bytes = (int)bytes_per_row;
	f->pixels = shadow;
	f->palette = palette_rgb;
	f->palette_version = palette_version;
	return true;
}

void video_web_take_rows(uint32_t rows[WEB_SCREEN_ROW_WORDS])
{
	for (int i = 0; i < WEB_SCREEN_ROW_WORDS; i++) rows[i] = __atomic_exchange_n(&web_rows[i], 0, __ATOMIC_RELAXED);
}

/* For the USB "panel" check: how many pixels on the panel differ from what
 * the Mac's frame buffer says they should be. */
int video_panel_mismatches(void)
{
	static uint16 row[SCREEN_W];
	uint16 *panel = board_lcd_framebuffer();
	if (!panel) return -1;
	int bad = 0;
	for (int y = 0; y < SCREEN_H; y++) {
		convert_row(frame + y * bytes_per_row, row);
		const uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
		for (int x = 0; x < SCREEN_W; x++, p += BOARD_PANEL_W)
			if (*p != row[x]) bad++;
	}
	return bad;
}
