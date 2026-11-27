/*
 * serial_esp32.cpp - the Mac's serial ports
 *
 * Nothing is wired to them. The modem port is the Mini's own instead: software
 * in Mac OS (the Mini Status extension, mac/) opens .AOut and uses private
 * Status and Control calls to read the Mini's status and change its settings.
 * Upstream's serial.cpp passes every call it doesn't handle itself to the port.
 *
 *   Status 'MS'  csParam: buffer (long), size (word) -> the status block below
 *   Status 'MC'  csParam: buffer, size -> chime count (byte), then each name
 *                (Pascal strings), in the order the Control call numbers them
 *   Control 'Mc' csParam: chime (word), 1 to the count, 0 for none
 *   Control 'Md' csParam: night dimming (word), 0 or 1
 *
 * The status block, big-endian: version (word, 1), flags (word: 1 battery
 * reading, 2 charging, 4 battery made up, 8 Wi-Fi connected, 16 night dimming),
 * battery % (word), Wi-Fi signal in dBm (word), chime (word), chime count
 * (word), network name (Str32, then a pad byte), IP address (Str15). 62 bytes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "serial.h"
#include "serial_defs.h"

#include <string.h>

#include "mac_link.h"
#include "serial_esp32.h"

enum {
	kStatus = 0x4D53,	/* 'MS' */
	kChimes = 0x4D43,	/* 'MC' */
	kSetChime = 0x4D63,	/* 'Mc' */
	kSetDim = 0x4D64,	/* 'Md' */
	kVersion = 1,
	kStatusSize = 62
};

/* The printer port: nothing there */
class NoPort : public SERDPort {
public:
	int16 open(uint16 config) { return openErr; }
	int16 prime_in(uint32 pb, uint32 dce) { return readErr; }
	int16 prime_out(uint32 pb, uint32 dce) { return writErr; }
	int16 control(uint32 pb, uint32 dce, uint16 code) { return controlErr; }
	int16 status(uint32 pb, uint32 dce, uint16 code) { return statusErr; }
	int16 close(void) { return noErr; }
};

/* The modem port: the Mini */
class MiniPort : public SERDPort {
public:
	int16 open(uint16 config) { return noErr; }
	int16 prime_in(uint32 pb, uint32 dce) { return readErr; }
	int16 prime_out(uint32 pb, uint32 dce) { return writErr; }
	int16 control(uint32 pb, uint32 dce, uint16 code);
	int16 status(uint32 pb, uint32 dce, uint16 code);
	int16 close(void) { return noErr; }
};

static void put16(uint8 *p, int v)
{
	p[0] = (uint8)(v >> 8);
	p[1] = (uint8)v;
}

/* A Pascal string of at most max characters */
static int put_pstr(uint8 *p, const char *s, int max)
{
	int n = strnlen(s, max);
	p[0] = (uint8)n;
	memcpy(p + 1, s, n);
	return n + 1;
}

/* The buffer named in csParam, if it's in the Mac's RAM */
static bool buffer(uint32 pb, uint32 *addr, uint32 *size)
{
	*addr = ReadMacInt32(pb + csParam);
	*size = ReadMacInt16(pb + csParam + 4);
	return *addr >= RAMBaseMac && *size <= RAMSize && *addr - RAMBaseMac <= RAMSize - *size;
}

int16 MiniPort::status(uint32 pb, uint32 dce, uint16 code)
{
	uint32 addr, size;
	if (code == kStatus) {
		if (!buffer(pb, &addr, &size)) return paramErr;
		mac_link_state_t s;
		mac_link_get(&s);
		uint8 b[kStatusSize] = {0};
		put16(b, kVersion);
		put16(b + 2, (s.battery >= 0 ? 1 : 0) | (s.charging ? 2 : 0) | (s.battery_made_up ? 4 : 0) |
		                 (s.wifi ? 8 : 0) | (s.dim_on ? 16 : 0));
		put16(b + 4, s.battery);
		put16(b + 6, s.rssi);
		put16(b + 8, s.chime);
		put16(b + 10, mac_link_chime_count());
		put_pstr(b + 12, s.ssid, 32);
		put_pstr(b + 46, s.ip, 15);
		Host2Mac_memcpy(addr, b, size < kStatusSize ? size : kStatusSize);
		return noErr;
	}
	if (code == kChimes) {
		if (!buffer(pb, &addr, &size)) return paramErr;
		uint8 b[512];
		int count = mac_link_chime_count(), at = 1;
		b[0] = 0;
		for (int i = 1; i <= count && at + 64 <= (int)sizeof(b); i++, b[0]++) {
			char name[64];
			mac_link_chime_name(i, name, sizeof(name));
			at += put_pstr(b + at, name, 63);
		}
		if ((uint32)at > size) return paramErr;
		Host2Mac_memcpy(addr, b, at);
		return noErr;
	}
	return statusErr;
}

int16 MiniPort::control(uint32 pb, uint32 dce, uint16 code)
{
	int16 value = (int16)ReadMacInt16(pb + csParam);
	if (code == kSetChime) {
		if (value < 0 || value > mac_link_chime_count()) return paramErr;
		mac_link_set_chime(value);
		return noErr;
	}
	if (code == kSetDim) {
		mac_link_set_dim(value != 0);
		return noErr;
	}
	return controlErr;
}

void SerialInit(void)
{
	the_serd_port[0] = new MiniPort;
	the_serd_port[1] = new NoPort;
}

/* Upstream keeps a port's open state across a Mac restart, so the restarted
 * Mac would find the modem port open, and closing it would free memory from
 * before the restart (the deferred tasks SerialOpen made), which by then
 * belongs to something else. Nothing from before the restart survives it. */
void SerialReset(void)
{
	for (int i = 0; i < 2; i++) {
		SERDPort *p = the_serd_port[i];
		if (!p) continue;
		p->is_open = p->read_pending = p->write_pending = p->read_done = p->write_done = false;
		p->input_dt = p->output_dt = 0;
	}
}

void SerialExit(void)
{
	delete the_serd_port[0];
	delete the_serd_port[1];
}
