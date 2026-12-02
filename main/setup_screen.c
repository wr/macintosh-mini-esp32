/*
 * setup_screen.c - the "Macintosh Mini Setup" window on the Mini's own screen
 *
 * Drawn as a Mac OS 8.1 program at twice the Mac's size, so it reads on the
 * small panel: menu bar, desktop, and one Platinum window with the step's icon
 * and name in a header, the QR code, and what to do beside it. SETUP_SCALE_HALVES
 * picks the size; at the Mac's own size the layout is the Mac OS 8 installer's,
 * with the SD card and Trash on the desktop and dimmed buttons. The window,
 * menu bar and buttons are drawn here; icons drawn for this project are in
 * setup_icons.h; Charcoal, Geneva, the Trash and the Apple logo come from
 * Mac OS 8.1 at build time (setup_os8.h, made by tools/gen_setup_os8.py).
 * Drawn in RGB565 the way the panel shows colour, then copied to the panel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "setup_screen.h"
#include "board.h"
#include "setup_icons.h"
#include "setup_os8.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "qrcode.h"

/* How large the screen is drawn, in halves: 2 is the Mac's own size, laid out as on a 640x480
 * Mac; 3 (1.5x, drawn 427x320) and 4 (2x, drawn 320x240) have a layout of their own
 * (render_big) and are stretched to the panel, 1.5x by blending neighbouring pixels. */
#define SETUP_SCALE_HALVES 4
/* The menu bar's logo: 0 this project's own, 1 the Apple menu's from Mac OS 8.1 (setup_os8.h) */
#define SETUP_APPLE_LOGO 1
#define W ((BOARD_SCREEN_W * 2 + SETUP_SCALE_HALVES - 1) / SETUP_SCALE_HALVES)
#define H (BOARD_SCREEN_H * 2 / SETUP_SCALE_HALVES)

/* grey levels as the panel shows them: 3 bits a channel, see video_esp32.cpp */
#define LV(k) ((uint16_t)(((k) << 13) | ((k) << 8) | ((k) << 2)))
#define RGB3(r, g, b) ((uint16_t)(((r) << 13) | ((g) << 8) | ((b) << 2)))
#define BLACK LV(0)
#define WHITE LV(7)
#define GREY LV(6)
#define TROUGH RGB3(6, 6, 7)
#define FILL LV(2)

/* the window, measured from Mac OS 8.1 on the Mini */
#define WIN_X 65
#define WIN_Y 56
#define WIN_W 470
#define WIN_H 342

static uint16_t *canvas;	/* BOARD_SCREEN_W wide; drawn in its top left W x H, then doubled to fill it */
static bool hidden;	/* draw nothing: for measuring text */

static inline void put(int x, int y, uint16_t c)
{
	if ((unsigned)x < W && (unsigned)y < H && !hidden) canvas[y * BOARD_SCREEN_W + x] = c;
}

static void fill(int x, int y, int w, int h, uint16_t c)
{
	for (int yy = y; yy < y + h; yy++)
		for (int xx = x; xx < x + w; xx++) put(xx, yy, c);
}

/* ---- images: palette indices, 0 is transparent */

static void blit(const setup_img_t *im, int x, int y)
{
	for (int r = 0; r < im->h; r++)
		for (int k = 0; k < im->w; k++) {
			uint8_t i = im->px[r * im->w + k];
			if (i) put(x + k, y + r, im->pal[i]);
		}
}

/* ---- text: UTF-8 in, Mac Roman glyphs out */

static int mac_code(const char **s)
{
	unsigned char c = (unsigned char)**s;
	if (c < 0x80) {
		(*s)++;
		return c;
	}
	for (size_t i = 0; i < sizeof(setup_specials) / sizeof(setup_specials[0]); i++) {
		size_t n = strlen(setup_specials[i].utf8);
		if (strncmp(*s, setup_specials[i].utf8, n) == 0) {
			*s += n;
			return setup_specials[i].mac;
		}
	}
	int n = (c >= 0xf0) ? 4 : (c >= 0xe0) ? 3 : 2;
	while (n-- && **s) (*s)++;
	return '?';
}

static const setup_glyph_t *glyph(const setup_mfont_t *f, int code)
{
	const setup_glyph_t *g = &f->g[code & 0xff];
	return (g->adv || g->w) ? g : &f->g['?'];
}

static int text_w(const setup_mfont_t *f, const char *s)
{
	int w = 0;
	while (*s) w += glyph(f, mac_code(&s))->adv;
	return w;
}

static int text_wn(const setup_mfont_t *f, const char *s, size_t len)
{
	const char *end = s + len;
	int w = 0;
	while (*s && s < end) w += glyph(f, mac_code(&s))->adv;
	return w;
}

static int draw_textn(const setup_mfont_t *f, int x, int base, const char *s, size_t len, uint16_t c)
{
	const char *end = s + len;
	while (*s && s < end) {
		const setup_glyph_t *g = glyph(f, mac_code(&s));
		int bpr = (g->w + 7) / 8;
		const uint8_t *bits = f->bits + g->bits;
		for (int r = 0; r < g->h; r++)
			for (int k = 0; k < g->w; k++)
				if (bits[r * bpr + k / 8] & (0x80 >> (k % 8))) put(x + g->xoff + k, base + g->yoff + r, c);
		x += g->adv;
	}
	return x;
}

static int draw_text(const setup_mfont_t *f, int x, int base, const char *s, uint16_t c)
{
	return draw_textn(f, x, base, s, strlen(s), c);
}

/* Word-wrap s into width; returns the baseline after the last line. */
static int para(const setup_mfont_t *f, int x, int base, const char *s, int width, int lh, uint16_t c)
{
	while (*s) {
		const char *line = s, *fit = NULL, *p = s;
		for (;;) {
			const char *sp = strchr(p, ' ');
			const char *word_end = sp ? sp : p + strlen(p);
			if (text_wn(f, line, word_end - line) > width && fit) break;
			fit = word_end;
			if (!sp) break;
			p = sp + 1;
		}
		draw_textn(f, x, base, line, fit - line, c);
		base += lh;
		s = fit;
		while (*s == ' ') s++;
	}
	return base;
}

/* ---- controls */

static void well(int x, int y, int w, int h)
{
	fill(x, y, w, 1, LV(4)), fill(x, y, 1, h, LV(4));
	fill(x, y + h - 1, w, 1, WHITE), fill(x + w - 1, y, 1, h, WHITE);
	fill(x + 1, y + 1, w - 2, 1, BLACK), fill(x + 1, y + 1, 1, h - 2, BLACK);
	fill(x + 1, y + h - 2, w - 2, 1, GREY), fill(x + w - 2, y + 1, 1, h - 2, GREY);
	fill(x + 2, y + 2, w - 4, h - 4, WHITE);
}

static void field(int x, int y, int w, const char *value)
{
	well(x, y, w, 22);
	draw_text(&setup_geneva12, x + 5, y + 15, value, BLACK);
}

static void group(int x, int y, int w, int h, const char *title)
{
	fill(x, y, w, 1, LV(4)), fill(x, y + 1, w, 1, WHITE);
	fill(x, y + h - 2, w, 1, LV(4)), fill(x, y + h - 1, w, 1, WHITE);
	fill(x, y, 1, h, LV(4)), fill(x + 1, y + 1, 1, h - 2, WHITE);
	fill(x + w - 2, y, 1, h, LV(4)), fill(x + w - 1, y, 1, h, WHITE);
	int tw = text_w(&setup_charcoal, title);
	fill(x + 8, y - 6, tw + 6, 14, GREY);
	draw_text(&setup_charcoal, x + 11, y + 6, title, BLACK);
}

static void progress(int x, int y, int w, int h, int pct)
{
	fill(x, y, w, h, BLACK);
	fill(x + 1, y + 1, w - 2, h - 2, TROUGH);
	if (pct > 0) fill(x + 1, y + 1, (w - 2) * (pct > 100 ? 100 : pct) / 100, h - 2, FILL);
}

static void help_button(int x, int y)
{
	fill(x, y, 22, 22, LV(4));
	fill(x + 1, y + 1, 21, 21, BLACK);
	fill(x + 1, y + 1, 20, 20, WHITE);
	fill(x + 2, y + 2, 19, 19, LV(5));
	fill(x + 2, y + 2, 18, 18, GREY);
	draw_text(&setup_charcoal, x + 7, y + 17, "?", BLACK);
}

/* Mac OS 8 push button, 20 high, lit from the top left; disabled ones are drawn dimmed. */
static int button_w(const char *label)
{
	int w = text_w(&setup_charcoal, label) + 24;
	return w < 58 ? 58 : w;
}

/* A rounded outline: corners cut, with a softer pixel either side of each */
static void round_rect(int x, int y, int w, int h, uint16_t c, uint16_t soft)
{
	fill(x + 2, y, w - 4, 1, c), fill(x + 2, y + h - 1, w - 4, 1, c);
	fill(x, y + 2, 1, h - 4, c), fill(x + w - 1, y + 2, 1, h - 4, c);
	put(x + 1, y + 1, c), put(x + w - 2, y + 1, c), put(x + 1, y + h - 2, c), put(x + w - 2, y + h - 2, c);
	put(x + 1, y, soft), put(x, y + 1, soft), put(x + w - 2, y, soft), put(x + w - 1, y + 1, soft);
	put(x + 1, y + h - 1, soft), put(x, y + h - 2, soft), put(x + w - 2, y + h - 1, soft), put(x + w - 1, y + h - 2, soft);
}

static void button(int x, int y, const char *label, bool def, bool enabled)
{
	int w = button_w(label), h = 20;
	uint16_t ink = enabled ? BLACK : LV(4), soft = enabled ? LV(2) : LV(5);
	if (def) {	/* the default button's ring: a two-pixel groove inside a black outline, 3 pixels out */
		fill(x - 2, y - 2, w + 4, h + 4, GREY);
		fill(x - 2, y + h + 1, w + 4, 1, LV(4)), fill(x + w + 1, y - 2, 1, h + 4, LV(4));
		fill(x - 1, y - 1, w + 2, h + 2, LV(5));
		round_rect(x - 3, y - 3, w + 6, h + 6, ink, soft);
	}
	fill(x + 1, y + 1, w - 2, h - 2, GREY);
	fill(x + 1, y + 2, w - 4, 1, WHITE), fill(x + 1, y + 2, 1, h - 5, WHITE), put(x + 2, y + 3, WHITE);
	fill(x + 2, y + h - 3, w - 4, 1, LV(5)), fill(x + w - 3, y + 3, 1, h - 6, LV(5));
	fill(x + 2, y + h - 2, w - 4, 1, LV(4)), fill(x + w - 2, y + 2, 1, h - 4, LV(4));
	round_rect(x, y, w, h, ink, soft);
	draw_text(&setup_charcoal, x + (w - text_w(&setup_charcoal, label)) / 2, y + 14, label, ink);
}

/* ---- QR code: esp_qrcode hands the finished code to a callback */

static int qr_box[3];	/* x, y, size */

static void draw_qr(esp_qrcode_handle_t q)
{
	int n = esp_qrcode_get_size(q);
	int mod = (qr_box[2] - 12) / n;
	if (mod < 1) mod = 1;
	int ox = qr_box[0] + (qr_box[2] - n * mod) / 2, oy = qr_box[1] + (qr_box[2] - n * mod) / 2;
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++)
			if (esp_qrcode_get_module(q, x, y)) fill(ox + x * mod, oy + y * mod, mod, mod, BLACK);
}

static void qr_well(const char *text, int x, int y, int size)
{
	well(x, y, size, size);
	qr_box[0] = x, qr_box[1] = y, qr_box[2] = size;
	esp_qrcode_config_t cfg = {
		.display_func = draw_qr,
		.max_qrcode_version = 10,
		.qrcode_ecc_level = ESP_QRCODE_ECC_MED,
	};
	esp_qrcode_generate(&cfg, text);
}

/* ---- the desktop */

/* The screen's rounded top corners: black outside, then one ring in `edge` */
static void corner(int x0, int dir, uint16_t edge)
{
	for (int r = 0; r < 8; r++)
		for (int c = 0; c < 8; c++) {
			float dx = 6.0f - c - 0.5f, dy = 6.0f - r - 0.5f, d2 = dx * dx + dy * dy;
			int x = dir > 0 ? x0 + c : x0 - c;
			if (c > 6 || r > 6) continue;
			if (d2 > 6.0f * 6.0f) put(x, r, BLACK);
			else if (d2 > 5.0f * 5.0f) put(x, r, edge);
		}
}

static void menubar(const char *clock)
{
	fill(0, 0, W, 18, GREY);
	fill(0, 0, W, 1, WHITE), fill(0, 0, 1, 18, WHITE);	/* lit top and left */
	fill(W - 1, 1, 1, 17, LV(5));
	put(0, 18, GREY), fill(1, 18, W - 1, 1, LV(5));
	fill(0, 19, W, 1, BLACK);
	corner(0, 1, WHITE);
	corner(W - 1, -1, LV(5));
	if (SETUP_APPLE_LOGO) blit(&logo_apple, 13, 1);
	else blit(&logo, 14, 4);
	int x = draw_text(&setup_charcoal, 43, 14, "File", BLACK) + 14;
	draw_text(&setup_charcoal, x, 14, "Edit", BLACK);
	blit(&small_mac, W - 32, 2);
	if (clock) draw_text(&setup_charcoal, W - 46 - text_w(&setup_charcoal, clock), 14, clock, BLACK);
}

static void desktop(void)
{
	for (int y = 20; y < H; y++)
		for (int x = 0; x < W; x++) put(x, y, ((x + y) & 1) ? LV(4) : LV(5));
}

static void desktop_icon(const setup_img_t *im, int x, int y, const char *label)
{
	blit(im, x, y);
	int tw = text_w(&setup_geneva9, label), lx = x + 16 - tw / 2;
	fill(lx - 1, y + 34, tw + 2, 12, WHITE);
	draw_text(&setup_geneva9, lx, y + 43, label, BLACK);
}

/* The title bar's boxes: a 13-pixel bevel, sunk at the top left and raised at the bottom right.
 * style: 0 close, 1 zoom (a small square inside), 2 collapse (two bars). */
static void title_box(int x, int y, int style)
{
	fill(x, y, 12, 1, LV(5)), fill(x, y, 1, 12, LV(5));
	fill(x + 1, y + 1, 11, 11, LV(2));
	fill(x + 1, y + 12, 12, 1, WHITE), fill(x + 12, y + 1, 1, 12, WHITE);
	for (int v = 0; v < 9; v++)
		for (int u = 0; u < 9; u++) {
			int d = u + v, k;
			if ((v == 8 && u >= 1) || (u == 8 && v >= 1)) k = 5;
			else if (u == 0 || v == 0) k = (u == 0 && v == 0) ? 7 : 6;
			else k = d <= 5 ? 5 : (d >= 12 ? 7 : 6);
			put(x + 2 + u, y + 2 + v, LV(k));
		}
	if (style == 1) {
		fill(x + 7, y + 2, 1, 6, LV(2));
		fill(x + 2, y + 7, 6, 1, LV(2));
	} else if (style == 2) {
		fill(x + 1, y + 5, 11, 1, LV(2));
		fill(x + 1, y + 7, 11, 1, LV(2));
	}
}

/* A Platinum document window. Every strip of its frame is lit on its top and
 * left and shaded on its bottom and right; it casts a one-pixel shadow. */
static void window(int x, int y, int w, int h, const char *title, int box[4])
{
	fill(x, y, w, h, GREY);
	fill(x, y, w, 1, BLACK), fill(x, y + h - 1, w, 1, BLACK);
	fill(x, y, 1, h, BLACK), fill(x + w - 1, y, 1, h, BLACK);
	fill(x + w, y + 2, 1, h - 1, BLACK), fill(x + 2, y + h, w - 1, 1, BLACK);	/* shadow */
	fill(x + 1, y + 1, w - 3, 1, WHITE), fill(x + 1, y + 1, 1, h - 3, WHITE);
	fill(x + w - 2, y + 2, 1, h - 3, LV(5));
	fill(x + 4, y + 20, w - 9, 1, LV(5));	/* under the title bar */
	fill(x + 4, y + 20, 1, h - 25, LV(5));	/* left strip's inner edge */
	fill(x + w - 5, y + 21, 1, h - 27, WHITE);	/* right strip */
	fill(x + 4, y + h - 5, w - 10, 1, WHITE);	/* bottom strip */
	fill(x + 2, y + h - 2, w - 3, 1, LV(5));
	/* content's black edge */
	fill(x + 5, y + 21, w - 10, 1, BLACK), fill(x + 5, y + h - 6, w - 10, 1, BLACK);
	fill(x + 5, y + 21, 1, h - 26, BLACK), fill(x + w - 6, y + 21, 1, h - 26, BLACK);
	/* title bar stripes, then its boxes */
	for (int r = 4; r < 16; r++) {
		if (r % 2 == 0) fill(x + 21, y + r, w - 59, 1, WHITE);
		else fill(x + 22, y + r, w - 59, 1, LV(4));
	}
	title_box(x + 4, y + 4, 0);
	title_box(x + w - 33, y + 4, 1);
	title_box(x + w - 17, y + 4, 2);
	/* the title sits on a plate where the stripes stop, as Mac OS draws it */
	int tw = text_w(&setup_charcoal, title), tx = x + (w - tw) / 2;
	for (int r = 4; r < 16; r++) {
		int x0 = (r % 2 == 0) ? tx - 5 : tx - 4, x1 = (r % 2 == 0) ? tx + tw + 5 : tx + tw + 6;
		fill(x0, y + r, x1 - x0, 1, GREY);
	}
	draw_text(&setup_charcoal, tx, y + 15, title, BLACK);
	int cx0 = x + 6, cy0 = y + 22, cx1 = x + w - 6, cy1 = y + h - 6;
	fill(cx0, cy0, cx1 - cx0, 1, WHITE);
	fill(cx0, cy0, 1, cy1 - cy0, WHITE);
	box[0] = cx0, box[1] = cy0, box[2] = cx1, box[3] = cy1;
}

static const setup_img_t *step_icon(const char *name)
{
	if (!name) return &icon_wifi;
	if (strcmp(name, "rom") == 0) return &icon_rom;
	if (strcmp(name, "cd") == 0) return &icon_cd;
	if (strcmp(name, "card") == 0) return &icon_card;
	if (strcmp(name, "sound") == 0) return &icon_sound;
	if (strcmp(name, "disk") == 0) return &icon_disk;
	return &icon_wifi;
}

/* The same steps drawn larger: the window fills the screen, the code sits on the left with the
 * words beside it, and there are no desktop icons. At 1.5x there is room for the dimmed buttons
 * and a larger code; at 2x there isn't, and the window leaves a strip of desktop round it. */
static void render_big(const setup_screen_t *s)
{
	desktop();
	menubar(s->clock);
	int b[4];
	/* at 2x a strip of desktop shows all round the window */
	bool roomy = H >= 320;
	if (roomy) window(2, 22, W - 5, H - 25, s->window ? s->window : "Macintosh Mini Setup", b);
	else window(10, 28, W - 21, H - 38, s->window ? s->window : "Macintosh Mini Setup", b);
	int cx0 = b[0], cy0 = b[1], cx1 = b[2], cy1 = b[3];

	blit(step_icon(s->icon), cx0 + 12, cy0 + 6);
	if (s->title) draw_text(&setup_charcoal, cx0 + 60, cy0 + 27, s->title, BLACK);
	help_button(cx1 - 34, cy0 + 11);
	fill(cx0 + 1, cy0 + 44, cx1 - cx0 - 1, 1, LV(2));

	/* the words: beside the code when there is one, else across the window */
	int qr = s->group && s->qr ? (roomy ? 168 : 112) : 0;
	int fx = qr ? cx0 + 10 + qr + 10 : cx0 + 14, fw = cx1 - (qr ? 10 : 14) - fx;
	if (qr) qr_well(s->qr, cx0 + 10, cy0 + (roomy ? 54 : 52), qr);
	int bottom = cy1 - 4;
	if (s->download != SETUP_NONE && roomy) {
		draw_text(&setup_geneva9, cx0 + 14, cy1 - 26, s->download_label ? s->download_label : "Downloading Mac OS 8.1…", BLACK);
		progress(cx0 + 14, cy1 - 20, 180, 12, s->download);
	} else if (s->download != SETUP_NONE) {
		draw_text(&setup_geneva9, fx, cy1 - 20, s->download_label ? s->download_label : "Downloading Mac OS 8.1…", BLACK);
		progress(fx, cy1 - 15, fw, 10, s->download);
		bottom = cy1 - 32;
	}
	if (roomy) bottom = cy1 - 44;	/* above the buttons */
	int y = cy0 + 64;
	if (s->text) y = para(&setup_charcoal, fx, y, s->text, fw, 15, BLACK);
	y -= 8;
	if (s->group) {
		for (int i = 0; i < SETUP_SCREEN_ROWS; i++) {
			const char *v = s->rows[i].value;
			if (!s->rows[i].label || !s->rows[i].field || !v || y + 22 > bottom) continue;
			const setup_mfont_t *f = text_w(&setup_geneva12, v) > fw - 10 ? &setup_geneva9 : &setup_geneva12;
			well(fx, y, fw, 22);
			draw_text(f, fx + 5, y + 15, v, BLACK);
			y += 28;
		}
		if (s->note) {	/* only if all of it fits */
			hidden = true;
			int end = para(&setup_geneva9, fx, y + 8, s->note, fw, 12, BLACK);
			hidden = false;
			if (end - 12 <= bottom) para(&setup_geneva9, fx, y + 8, s->note, fw, 12, BLACK);
		}
	}

	if (s->install != SETUP_NONE) {
		int x0 = cx0 + 14, x1 = cx1 - 14;
		int x = draw_text(&setup_charcoal, x0, cy0 + 104, "Reading from: ", BLACK);
		draw_text(&setup_geneva12, x, cy0 + 104, s->from ? s->from : "Internet Archive", BLACK);
		fill(x0, cy0 + 114, x1 - x0, 1, LV(4)), fill(x0, cy0 + 115, x1 - x0, 1, WHITE);
		if (s->status) draw_text(&setup_geneva12, x0, cy0 + 136, s->status, BLACK);
		progress(x0, cy0 + 144, x1 - x0, 14, s->install);
	}

	if (!roomy || s->no_buttons) return;
	int right = cx1 - 14, by = cy1 - 34;
	int wc = button_w("Continue"), wg = button_w("Go Back");
	button(right - wc - 7, by, "Continue", true, false);
	button(right - wc - 7 - 12 - wg, by, "Go Back", false, false);
}

/* The average of two or four pixels, in the 3 bits a channel everything here is drawn in. The
 * panel shows a fourth bit of green: averaging the RGB565 values sets it where red and blue
 * have no bit to match, and every blended edge comes out tinted. */
static inline uint16_t mix(uint16_t a, uint16_t b, uint16_t c, uint16_t d)
{
	unsigned r = (a >> 13) + (b >> 13) + (c >> 13) + (d >> 13);
	unsigned g = ((a >> 8) & 7) + ((b >> 8) & 7) + ((c >> 8) & 7) + ((d >> 8) & 7);
	unsigned bl = ((a >> 2) & 7) + ((b >> 2) & 7) + ((c >> 2) & 7) + ((d >> 2) & 7);
	return RGB3((r + 2) / 4, (g + 2) / 4, (bl + 2) / 4);
}

/* Stretch what was drawn in the canvas's top left to all of it. Each panel pixel is the drawn
 * pixel under it; at 1.5x every third one lies between two and is their average. From the end
 * back, so no drawn pixel is overwritten before it's read. */
static void stretch(void)
{
	const int n = SETUP_SCALE_HALVES;
	for (int y = BOARD_SCREEN_H - 1; y >= 0; y--) {
		int sy = y * 2 / n, sy1 = (n == 3 && y % 3 == 1) ? sy + 1 : sy;
		for (int x = BOARD_SCREEN_W - 1; x >= 0; x--) {
			int sx = x * 2 / n, sx1 = (n == 3 && x % 3 == 1) ? sx + 1 : sx;
			const uint16_t *a = canvas + sy * BOARD_SCREEN_W, *b = canvas + sy1 * BOARD_SCREEN_W;
			canvas[y * BOARD_SCREEN_W + x] = mix(a[sx], a[sx1], b[sx], b[sx1]);
		}
	}
}

static void render(const setup_screen_t *s)
{
	if (SETUP_SCALE_HALVES > 2) {
		render_big(s);
		return;
	}
	desktop();
	menubar(s->clock);
	if (s->card) desktop_icon(&icon_card, 576, 24, "SD Card");
	desktop_icon(&icon_trash, 576, 410, "Trash");

	int b[4];
	window(WIN_X, WIN_Y, WIN_W, WIN_H, s->window ? s->window : "Macintosh Mini Setup", b);
	int cx0 = b[0], cy0 = b[1], cx1 = b[2], cy1 = b[3];

	/* header: the step's icon and name, the help button, a rule */
	blit(step_icon(s->icon), cx0 + 12, cy0 + 6);
	if (s->title) draw_text(&setup_charcoal, cx0 + 60, cy0 + 27, s->title, BLACK);
	help_button(cx1 - 34, cy0 + 11);
	fill(cx0 + 1, cy0 + 44, cx1 - cx0 - 1, 1, LV(2));

	int text_end = cy0 + 66;
	if (s->text) text_end = para(&setup_charcoal, cx0 + 14, cy0 + 66, s->text, cx1 - cx0 - 28, 16, BLACK);

	if (s->group) {
		/* below the text: room for one more line of it before the box meets the buttons */
		int gy = text_end < cy0 + 98 ? cy0 + 98 : text_end > cy0 + 114 ? cy0 + 114 : text_end;
		int gx = cx0 + 14, gw = cx1 - cx0 - 28, gh = 160;
		group(gx, gy, gw, gh, s->group);
		if (s->qr) qr_well(s->qr, gx + 12, gy + 16, 132);
		int fx = gx + 160, fw = gw - 172, y = gy + 22;
		for (int i = 0; i < SETUP_SCREEN_ROWS; i++) {
			if (!s->rows[i].label) continue;
			draw_text(&setup_geneva12, fx, y + 15, s->rows[i].label, BLACK);
			if (s->rows[i].field) field(fx + 76, y, fw - 76, s->rows[i].value ? s->rows[i].value : "");
			else if (s->rows[i].value) draw_text(&setup_geneva12, fx + 76, y + 15, s->rows[i].value, BLACK);
			y += 32;
		}
		if (s->note) para(&setup_geneva12, fx, y + 18, s->note, fw, 16, BLACK);
	}

	if (s->install != SETUP_NONE) {
		/* the installer's progress, laid out inside the window */
		int x0 = cx0 + 14, x1 = cx1 - 14;
		draw_text(&setup_charcoal, x0, cy0 + 112, "Reading from:", BLACK);
		blit(s->from ? &icon_disk : &icon_ia, x0 + 20, cy0 + 124);
		draw_text(&setup_geneva12, x0 + 62, cy0 + 145, s->from ? s->from : "Internet Archive", BLACK);
		draw_text(&setup_charcoal, x0, cy0 + 186, s->onto ? s->onto : "Installing onto the disk “SD Card”", BLACK);
		fill(x0, cy0 + 198, x1 - x0, 1, LV(4)), fill(x0, cy0 + 199, x1 - x0, 1, WHITE);
		if (s->status) draw_text(&setup_geneva12, x0, cy0 + 222, s->status, BLACK);
		progress(x0, cy0 + 230, x1 - x0, 14, s->install);
	}

	if (s->download != SETUP_NONE) {
		draw_text(&setup_geneva9, cx0 + 14, cy1 - 26, s->download_label ? s->download_label : "Downloading Mac OS 8.1…", BLACK);
		progress(cx0 + 14, cy1 - 20, 200, 12, s->download);
	}

	/* Go Back and Continue, dimmed: the phone does the work */
	if (s->no_buttons) return;
	int right = cx1 - 14, y = cy1 - 34;
	int wc = button_w("Continue"), wg = button_w("Go Back");
	button(right - wc - 7, y, "Continue", true, false);
	button(right - wc - 7 - 12 - wg, y, "Go Back", false, false);
}

void setup_screen_show(const setup_screen_t *s)
{
	if (!canvas) canvas = heap_caps_malloc(BOARD_SCREEN_W * BOARD_SCREEN_H * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
	uint16_t *panel = board_lcd_framebuffer();
	if (!canvas || !panel) return;
	render(s);
	if (SETUP_SCALE_HALVES > 2) stretch();
	/* The panel is portrait: Mac row y is panel column (PANEL_W - 1 - y). */
	for (int y = 0; y < BOARD_SCREEN_H; y++) {
		uint16_t *p = panel + (BOARD_PANEL_W - 1 - y);
		const uint16_t *row = canvas + y * BOARD_SCREEN_W;
		for (int x = 0; x < BOARD_SCREEN_W; x++, p += BOARD_PANEL_W) *p = row[x];
	}
	board_lcd_flush(0, BOARD_PANEL_H);
}

const uint16_t *setup_screen_pixels(void) { return canvas; }

void setup_screen_done(void)
{
	free(canvas);
	canvas = NULL;
}
