/*
 * clip_esp32.cpp - text pasted on the settings page goes onto the Mac's clipboard
 *
 * The page sends the text just before it presses Command-V on the Mac. When a
 * Mac program next asks for the clipboard (Basilisk II's GetScrap() patch),
 * the text is put there, in the Mac's character set, as if copied on the Mac.
 * What the Mac copies stays on the Mac.
 *
 * Replaces upstream's clip_dummy.cpp. Running 68k code to put the scrap works
 * as in upstream's Unix port: the little routine is copied into Mac memory.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "clip.h"
#include "emul_op.h"
#include "macos_util.h"
#include "main.h"
#include "clip_esp32.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"

#define MAX_TEXT 32000	/* TextEdit holds at most 32 KB */

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static uint8 *waiting;		/* Mac text the page sent, not yet on the Mac's clipboard */
static size_t waiting_len;
static bool we_put_this_data;

/* Mac Roman 0x80-0xff as Unicode */
static const uint16 mac_roman[128] = {
	0x00c4, 0x00c5, 0x00c7, 0x00c9, 0x00d1, 0x00d6, 0x00dc, 0x00e1, 0x00e0, 0x00e2, 0x00e4, 0x00e3, 0x00e5, 0x00e7, 0x00e9, 0x00e8,
	0x00ea, 0x00eb, 0x00ed, 0x00ec, 0x00ee, 0x00ef, 0x00f1, 0x00f3, 0x00f2, 0x00f4, 0x00f6, 0x00f5, 0x00fa, 0x00f9, 0x00fb, 0x00fc,
	0x2020, 0x00b0, 0x00a2, 0x00a3, 0x00a7, 0x2022, 0x00b6, 0x00df, 0x00ae, 0x00a9, 0x2122, 0x00b4, 0x00a8, 0x2260, 0x00c6, 0x00d8,
	0x221e, 0x00b1, 0x2264, 0x2265, 0x00a5, 0x00b5, 0x2202, 0x2211, 0x220f, 0x03c0, 0x222b, 0x00aa, 0x00ba, 0x03a9, 0x00e6, 0x00f8,
	0x00bf, 0x00a1, 0x00ac, 0x221a, 0x0192, 0x2248, 0x2206, 0x00ab, 0x00bb, 0x2026, 0x00a0, 0x00c0, 0x00c3, 0x00d5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0x00f7, 0x25ca, 0x00ff, 0x0178, 0x2044, 0x00a4, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb, 0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4,
	0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af, 0x02d8, 0x02d9, 0x02da, 0x00b8, 0x02dd, 0x02db, 0x02c7,
};

static uint8 to_mac(uint32 u)
{
	if (u < 0x80) return (uint8)u;
	for (int i = 0; i < 128; i++)
		if (mac_roman[i] == u) return (uint8)(0x80 + i);
	return '?';
}

/* From the web page (httpd task): UTF-8 text for the next paste */
void clip_from_web(const char *s, size_t len)
{
	uint8 *t = (uint8 *)heap_caps_malloc(MAX_TEXT, MALLOC_CAP_SPIRAM);
	if (!t) return;
	size_t n = 0;
	for (size_t i = 0; i < len && n < MAX_TEXT;) {
		uint32 u = (uint8)s[i++];
		int more = u >= 0xf0 ? 3 : u >= 0xe0 ? 2 : u >= 0xc0 ? 1 : 0;
		if (u >= 0x80 && !more) continue;	/* a stray continuation byte */
		if (more) u &= 0x3f >> more;
		for (; more && i < len && ((uint8)s[i] & 0xc0) == 0x80; more--) u = u << 6 | ((uint8)s[i++] & 0x3f);
		if (u == '\r' && i < len && s[i] == '\n') continue;	/* CR LF -> CR */
		if (u == '\n') u = '\r';
		if (u < 0x20 && u != '\r' && u != '\t') continue;
		t[n++] = to_mac(u);
	}
	taskENTER_CRITICAL(&lock);
	uint8 *old = waiting;
	waiting = t;
	waiting_len = n;
	taskEXIT_CRITICAL(&lock);
	free(old);
}

void ClipInit(void) {}
void ClipExit(void) {}
void ZeroScrap() {}

/* A Mac program wrote the clipboard */
void PutScrap(uint32 type, void *scrap, int32 length)
{
	if (we_put_this_data) we_put_this_data = false;	/* our own, below */
}

/* A Mac program reads the clipboard: put the page's text there first */
void GetScrap(void **handle, uint32 type, int32 offset)
{
	if (type != FOURCC('T','E','X','T')) return;
	taskENTER_CRITICAL(&lock);
	uint8 *t = waiting;
	size_t n = waiting_len;
	waiting = NULL;
	taskEXIT_CRITICAL(&lock);
	if (!t) return;

	M68kRegisters r;
	r.d[0] = n ? n : 1;
	Execute68kTrap(0xa71e, &r);	/* NewPtrSysClear */
	uint32 scrap_area = r.a[0];
	if (scrap_area) {
		Host2Mac_memcpy(scrap_area, t, n);
		static const uint8 proc[] = {
			0x59, 0x8f,			/* subq.l #4,sp */
			0xa9, 0xfc,			/* ZeroScrap() */
			0x2f, 0x3c, 0, 0, 0, 0,		/* move.l #length,-(sp) */
			0x2f, 0x3c, 0, 0, 0, 0,		/* move.l #type,-(sp) */
			0x2f, 0x3c, 0, 0, 0, 0,		/* move.l #outbuf,-(sp) */
			0xa9, 0xfe,			/* PutScrap() */
			0x58, 0x8f,			/* addq.l #4,sp */
			M68K_RTS >> 8, M68K_RTS & 0xff
		};
		r.d[0] = sizeof(proc);
		Execute68kTrap(0xa71e, &r);	/* NewPtrSysClear */
		uint32 proc_area = r.a[0];
		if (proc_area) {
			Host2Mac_memcpy(proc_area, proc, sizeof(proc));
			WriteMacInt32(proc_area + 6, (uint32)n);
			WriteMacInt32(proc_area + 12, type);
			WriteMacInt32(proc_area + 18, scrap_area);
			we_put_this_data = true;
			Execute68k(proc_area, &r);
			r.a[0] = proc_area;
			Execute68kTrap(0xa01f, &r);	/* DisposePtr */
		}
		r.a[0] = scrap_area;
		Execute68kTrap(0xa01f, &r);	/* DisposePtr */
	}
	free(t);
}
