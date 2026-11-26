/*
 * setup_screen.c - the "Macintosh Mini Setup" window on the Mini's own screen
 *
 * The same layout as the Pi build's setup screen (macintosh-mini,
 * maclock-build/mac_setup_screen.py): a classic-Mac window on a dotted
 * desktop, a QR code or icon on the left, a headline and a few lines on the
 * right, and a note and the step along the bottom. Drawn in one bit per
 * pixel, then copied to the panel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "setup_screen.h"
#include "board.h"
#include "setup_font.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "qrcode.h"

#define W BOARD_SCREEN_W
#define H BOARD_SCREEN_H

/* Layout of the 640x480 screen, as on the Pi */
static const int WX0 = 28, WY0 = 22, WX1 = 612, WY1 = 458;
#define TITLE_BAR 26
#define BAR_TITLE "Macintosh Mini Setup"
#define LEFT_COL 250
#define PAD 18
#define QR_MAX 220
#define ICON_SCALE 6

static const char *const ICON_NAMES[] = {"wifi", "check", "card"};
static const char *const ICONS[][16] = {
	{"................", "................", ".....######.....", "...##......##...",
	 ".##..........##.", "#..............#", "......####......", "....##....##....",
	 "..##........##..", "................", "......####......", ".....#....#.....",
	 "................", ".......##.......", ".......##.......", "................"},
	{".....######.....", "...##......##...", "..#..........#..", ".#...........##.",
	 ".#..........#.#.", "#..........#...#", "#.........#....#", "#..#.....#.....#",
	 "#...#...#......#", "#....#.#.......#", ".#....#.......#.", ".#............#.",
	 "..#..........#..", "...##......##...", ".....######.....", "................"},
	{"................", "...#########....", "...#.#.#.#.##...", "...#.#.#.#.#.#..",
	 "...#.#.#.#.#..#.", "...#..........#.", "...#..........#.", "....#.........#.",
	 "....#.........#.", "...#..........#.", "...#..........#.", "...#..........#.",
	 "...#..........#.", "...#..........#.", "...############.", "................"},
};

static uint8_t *canvas;	/* 1 = black */

static void fill(int x, int y, int w, int h, int ink)
{
	int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
	int x1 = x + w > W ? W : x + w, y1 = y + h > H ? H : y + h;
	for (int yy = y0; yy < y1; yy++)
		if (x1 > x0) memset(canvas + yy * W + x0, ink, x1 - x0);
}

/* ---- text: UTF-8 in, glyph indices out */

static int glyph_index(const char **s)
{
	unsigned char c = (unsigned char)**s;
	if (c < 0x80) {
		(*s)++;
		return (c >= 32 && c < 127) ? c - 32 : '?' - 32;
	}
	int n = (c >= 0xf0) ? 4 : (c >= 0xe0) ? 3 : 2;
	for (size_t i = 0; i < sizeof(setup_font_extra) / sizeof(setup_font_extra[0]); i++) {
		if (strncmp(*s, setup_font_extra[i], n) == 0 && (int)strlen(setup_font_extra[i]) == n) {
			*s += n;
			return 95 + (int)i;
		}
	}
	*s += n;
	return '?' - 32;
}

static int text_len(const char *s)
{
	int n = 0;
	while (*s) {
		glyph_index(&s);
		n++;
	}
	return n;
}

static void draw_text(const setup_font_t *f, int x, int y, const char *s, int ink)
{
	while (*s) {
		const uint16_t *rows = f->rows + glyph_index(&s) * f->height;
		for (int r = 0; r < f->height; r++)
			for (int b = 0; b < f->width; b++)
				if (rows[r] & (1 << (f->width - 1 - b))) canvas[(y + r) * W + x + b] = ink;
		x += f->width;
	}
}

static void draw_icon(int which, int x, int y, int scale)
{
	for (int r = 0; r < 16; r++)
		for (int c = 0; c < 16; c++)
			if (ICONS[which][r][c] == '#') fill(x + c * scale, y + r * scale, scale, scale, 1);
}

static int icon_index(const char *name)
{
	for (int i = 0; name && i < 3; i++)
		if (strcmp(name, ICON_NAMES[i]) == 0) return i;
	return -1;
}

/* Byte offset of the n-th character of s (UTF-8) */
static const char *skip_chars(const char *s, int n)
{
	while (*s && n-- > 0) glyph_index(&s);
	return s;
}

/* Word-wrap into at most `max` pieces of `chars` characters, like the Pi's wrap(). */
#define MAX_PIECES 24
typedef struct {
	char text[96];
	const setup_font_t *font;
	char kind;	/* 0, '*' (inverse), '+' (tick), 'i' (indented after a tick) */
} block_t;

static int wrap_into(block_t *out, int n, const char *text, int chars, const setup_font_t *f, char kind)
{
	char cur[96] = "";
	int cur_len = 0, first = n;
	const char *p = text;
	while (n < MAX_PIECES) {
		while (*p == ' ') p++;
		const char *end = strchr(p, ' ');
		if (!end) end = p + strlen(p);
		char word[96];
		int wl = (int)(end - p) < 95 ? (int)(end - p) : 95;
		memcpy(word, p, wl);
		word[wl] = 0;
		int wchars = text_len(word);
		if (!wl && !*end) break;
		char *w = word;
		while (wchars > chars && n < MAX_PIECES) {	/* a word longer than the line */
			if (cur_len) {
				snprintf(out[n].text, sizeof(out[n].text), "%s", cur);
				out[n].font = f, out[n].kind = kind, n++;
				cur[0] = 0, cur_len = 0;
			}
			const char *cut = skip_chars(w, chars);
			snprintf(out[n].text, sizeof(out[n].text), "%.*s", (int)(cut - w), w);
			out[n].font = f, out[n].kind = kind, n++;
			w = (char *)cut;
			wchars -= chars;
		}
		if (!cur_len) {
			snprintf(cur, sizeof(cur), "%s", w);
			cur_len = wchars;
		} else if (cur_len + 1 + wchars <= chars) {
			strncat(cur, " ", sizeof(cur) - strlen(cur) - 1);
			strncat(cur, w, sizeof(cur) - strlen(cur) - 1);
			cur_len += 1 + wchars;
		} else {
			snprintf(out[n].text, sizeof(out[n].text), "%s", cur);
			out[n].font = f, out[n].kind = kind, n++;
			snprintf(cur, sizeof(cur), "%s", w);
			cur_len = wchars;
		}
		if (!*end) break;
		p = end + 1;
	}
	if (n < MAX_PIECES) {
		snprintf(out[n].text, sizeof(out[n].text), "%s", cur);
		out[n].font = f, out[n].kind = kind, n++;
	}
	if (kind == '+')
		for (int i = first + 1; i < n; i++) out[i].kind = 'i';
	return n;
}

/* ---- QR code: esp_qrcode hands the finished code to a callback */

static int qr_area[4];	/* x, y, w, h to centre the code in */

static void draw_qr(esp_qrcode_handle_t q)
{
	int n = esp_qrcode_get_size(q);
	int total = n + 4;	/* 2-module quiet zone each side */
	int room = qr_area[2] < qr_area[3] ? qr_area[2] : qr_area[3];
	if (room > QR_MAX) room = QR_MAX;
	int module = room / total;
	if (module < 1) module = 1;
	int size = module * total;
	int qx = qr_area[0] + (qr_area[2] - size) / 2, qy = qr_area[1] + (qr_area[3] - size) / 2;
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++)
			if (esp_qrcode_get_module(q, x, y)) fill(qx + (x + 2) * module, qy + (y + 2) * module, module, module, 1);
}

static void fit_note(char *out, size_t size, const char *text, int chars)
{
	if (text_len(text) <= chars) {
		snprintf(out, size, "%s", text);
		return;
	}
	const char *cut = skip_chars(text, chars + 1);
	int len = (int)(cut - text);
	while (len > 0 && text[len] != ' ') len--;
	if (len <= 0) len = (int)(skip_chars(text, chars) - text);
	snprintf(out, size, "%.*s", len, text);
}

static void render(const setup_screen_t *s)
{
	const setup_font_t *font = &setup_font_text, *head = &setup_font_head;
	for (int y = 0; y < H; y++)	/* dotted desktop */
		for (int x = 0; x < W; x++) canvas[y * W + x] = ((x + y) & 1) == 0;

	fill(WX0 + 4, WY0 + 4, WX1 - WX0, WY1 - WY0, 1);	/* drop shadow */
	fill(WX0, WY0, WX1 - WX0, WY1 - WY0, 0);
	fill(WX0, WY0, WX1 - WX0, 2, 1);
	fill(WX0, WY1 - 2, WX1 - WX0, 2, 1);
	fill(WX0, WY0, 2, WY1 - WY0, 1);
	fill(WX1 - 2, WY0, 2, WY1 - WY0, 1);

	for (int y = WY0 + 6; y < WY0 + TITLE_BAR - 4; y += 2) fill(WX0 + 6, y, WX1 - WX0 - 12, 1, 1);
	fill(WX0 + 18, WY0 + 6, 15, 15, 0);	/* close box */
	fill(WX0 + 20, WY0 + 7, 11, 1, 1);
	fill(WX0 + 20, WY0 + 19, 11, 1, 1);
	fill(WX0 + 20, WY0 + 7, 1, 13, 1);
	fill(WX0 + 30, WY0 + 7, 1, 13, 1);
	int tw = (int)strlen(BAR_TITLE) * font->width;
	int tx = (WX0 + WX1 - tw) / 2;
	fill(tx - 10, WY0 + 2, tw + 20, TITLE_BAR - 2, 0);
	draw_text(font, tx, WY0 + 2 + (TITLE_BAR - 2 - font->height) / 2, BAR_TITLE, 1);
	fill(WX0, WY0 + TITLE_BAR, WX1 - WX0, 2, 1);

	int body_top = WY0 + TITLE_BAR + 2 + PAD, body_bottom = WY1 - PAD - font->height - 8;
	int col_x = WX0 + PAD, col_w = LEFT_COL - PAD;

	if (s->qr) {
		qr_area[0] = col_x, qr_area[1] = body_top, qr_area[2] = col_w, qr_area[3] = body_bottom - body_top;
		esp_qrcode_config_t cfg = {
			.display_func = draw_qr,
			.max_qrcode_version = 10,
			.qrcode_ecc_level = ESP_QRCODE_ECC_MED,
		};
		esp_qrcode_generate(&cfg, s->qr);
	} else if (icon_index(s->icon) >= 0) {
		int size = 16 * ICON_SCALE;
		draw_icon(icon_index(s->icon), col_x + (col_w - size) / 2, body_top + (body_bottom - body_top - size) / 2, ICON_SCALE);
	}

	/* Right column: the headline, a blank line, then the lines */
	int tx0 = WX0 + LEFT_COL + 10;
	int avail = WX1 - PAD - 6 - tx0;
	const int tick = 32 + 8;
	static block_t blocks[MAX_PIECES];
	int n = 0;
	if (s->title) n = wrap_into(blocks, n, s->title, avail / head->width, head, 0);
	if (n < MAX_PIECES) blocks[n].text[0] = 0, blocks[n].font = font, blocks[n].kind = 0, n++;
	for (int i = 0; i < SETUP_SCREEN_LINES && s->lines[i] && n < MAX_PIECES; i++) {
		const char *line = s->lines[i];
		char kind = 0;
		if (strncmp(line, "**", 2) == 0) kind = '*', line += 2;
		else if (strncmp(line, "++", 2) == 0) kind = '+', line += 2;
		int width = avail - (kind == '*' ? 12 : kind == '+' ? tick : 0);
		n = wrap_into(blocks, n, line, width / font->width, font, kind);
	}
	int gap = font->height / 4;
	int total = 0;
	for (int i = 0; i < n; i++) {
		int extra = blocks[i].kind == '*' ? 6 : blocks[i].kind == '+' ? 32 - font->height : 0;
		total += blocks[i].font->height + gap + (extra > 0 ? extra : 0);
	}
	int y = body_top + (body_bottom - body_top - total) / 2;
	if (y < body_top) y = body_top;
	for (int i = 0; i < n; i++) {
		block_t *b = &blocks[i];
		if (b->kind == '*') {
			fill(tx0, y, text_len(b->text) * b->font->width + 12, b->font->height + 6, 1);
			draw_text(b->font, tx0 + 6, y + 3, b->text, 0);
			y += 6;
		} else if (b->kind == '+') {
			draw_icon(1, tx0, y, 2);
			draw_text(b->font, tx0 + tick, y + (32 - b->font->height) / 2, b->text, 1);
			y += 32 - b->font->height;
		} else if (b->kind == 'i') {
			draw_text(b->font, tx0 + tick, y, b->text, 1);
		} else {
			draw_text(b->font, tx0, y, b->text, 1);
		}
		y += b->font->height + gap;
	}

	/* Bottom row: a note on the left, the step on the right */
	int by = WY1 - PAD - font->height;
	char label[16] = "";
	if (s->step) snprintf(label, sizeof(label), "Step %d of 2", s->step);
	int dots_x = WX1 - PAD - 6 - 2 * 14;
	if (s->note) {
		int right = s->step ? dots_x - 10 - (int)strlen(label) * font->width - 16 : WX1 - PAD - 6;
		char note[96];
		fit_note(note, sizeof(note), s->note, (right - WX0 - PAD) / font->width);
		draw_text(font, WX0 + PAD, by, note, 1);
	}
	if (s->step) {
		for (int i = 0; i < 2; i++) {
			int dx = dots_x + i * 16, dy = by + font->height / 2 - 5;
			fill(dx, dy, 10, 10, 1);
			if (i + 1 != s->step) fill(dx + 2, dy + 2, 6, 6, 0);
		}
		draw_text(font, dots_x - 10 - (int)strlen(label) * font->width, by, label, 1);
	}
}

void setup_screen_show(const setup_screen_t *s)
{
	if (!canvas) canvas = heap_caps_malloc(W * H, MALLOC_CAP_SPIRAM);
	uint16_t *panel = board_lcd_framebuffer();
	if (!canvas || !panel) return;
	render(s);
	/* The panel is portrait: Mac row y is panel column (PANEL_W - 1 - y). */
	for (int y = 0; y < H; y++) {
		uint16_t *p = panel + (BOARD_PANEL_W - 1 - y);
		const uint8_t *row = canvas + y * W;
		for (int x = 0; x < W; x++, p += BOARD_PANEL_W) *p = row[x] ? 0x0000 : 0xe71c;	/* white as the panel shows it, see video_esp32.cpp */
	}
	board_lcd_flush(0, BOARD_PANEL_H - 1);
}
