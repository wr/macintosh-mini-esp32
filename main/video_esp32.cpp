/*
 * video_esp32.cpp - the Mac's screen
 *
 * The Mac draws into its own frame buffer in PSRAM, in Mac format (1 to 8
 * bits indexed, or 16-bit "thousands"). A task on core 0 compares each Mac
 * row with the last copy it drew, converts changed rows to RGB565 and writes
 * them into the panel, which is portrait, so each Mac row becomes a panel
 * column.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "video.h"
#include "video_esp32.h"
#include "board.h"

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
static video_depth depth = VDEPTH_8BIT;
static uint32 bytes_per_row = SCREEN_W;

class esp32_monitor_desc : public monitor_desc {
public:
	esp32_monitor_desc(const vector<video_mode> &modes, video_depth d, uint32 id)
		: monitor_desc(modes, d, id) {}
	void switch_to_current_mode(void) override;
	void set_palette(uint8 *pal, int num) override;
	void set_gamma(uint8 *gamma, int num) override {}
};

static esp32_monitor_desc *monitor;

static inline uint16 rgb565(uint8 r, uint8 g, uint8 b)
{
	return (uint16)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

void esp32_monitor_desc::set_palette(uint8 *pal, int num)
{
	for (int i = 0; i < num && i < 256; i++)
		lut[i] = rgb565(pal[i * 3], pal[i * 3 + 1], pal[i * 3 + 2]);
	full_redraw = true;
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
			dst[x] = (uint16)(((p & 0x7c00) << 1) | ((p & 0x03e0) << 1) | ((p & 0x0200) >> 4) | (p & 0x001f));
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
		bool all = full_redraw;
		full_redraw = false;
		bool any = false;
		for (int y = 0; y < SCREEN_H; y++) {
			const uint8 *src = frame + y * bytes_per_row;
			uint8 *old = shadow + y * bytes_per_row;
			if (!all && memcmp(src, old, bytes_per_row) == 0) continue;
			memcpy(old, src, bytes_per_row);
			convert_row(old, row);
			draw_row(y, row, panel);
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

	for (int i = 0; i < 256; i++) lut[i] = rgb565(255 - i, 255 - i, 255 - i);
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
