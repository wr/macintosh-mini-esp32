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
 *   Status 'MP'  csParam: buffer, size -> the settings block below
 *   Status 'MZ'  csParam: buffer, size -> time zone count (word), then each
 *                name ("America/New_York", Pascal strings) in the order the
 *                Control call numbers them, from 0
 *   Control 'Mc' csParam: chime (word), 1 to the count, 0 for none
 *   Control 'Md' csParam: night dimming (word), 0 or 1
 *   Control 'Mt' csParam: dimming from, until (words, minutes after midnight)
 *   Control 'Ml' csParam: how dim (word), 2 to 100
 *   Control 'Mz' csParam: time zone (word), from the 'MZ' list
 *   Control 'Mb' csParam: brightness (word), 2 to 100, as if the dial turned
 *   Control 'Mp' csParam: chime to play now (word), 1 to the count
 *
 * The status block, big-endian: version (word, 1), flags (word: 1 battery
 * reading, 2 charging, 4 battery made up, 8 Wi-Fi connected, 16 night dimming),
 * battery % (word), Wi-Fi signal in dBm (word), chime (word), chime count
 * (word), network name (Str32, then a pad byte), IP address (Str15). 62 bytes.
 *
 * The settings block, big-endian: version (word, 1), brightness (word), flags
 * (word: 16 night dimming), dimming from, until (words, minutes after
 * midnight), how dim (word), time zone (word, -1 for none), time zone count
 * (word), chime (word), chime count (word), software version (Str15), update
 * news (Str95: "Version 0.2.0 installs the next time the Mini starts." or
 * empty). 132 bytes.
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

#include "board_controls.h"
#include "mac_link.h"
#include "serial_esp32.h"
#include "settings.h"
#include "update.h"

enum {
	kStatus = 0x4D53,	/* 'MS' */
	kChimes = 0x4D43,	/* 'MC' */
	kSetChime = 0x4D63,	/* 'Mc' */
	kSetDim = 0x4D64,	/* 'Md' */
	kSettings = 0x4D50,	/* 'MP' */
	kZones = 0x4D5A,	/* 'MZ' */
	kSetTimes = 0x4D74,	/* 'Mt' */
	kSetLevel = 0x4D6C,	/* 'Ml' */
	kSetZone = 0x4D7A,	/* 'Mz' */
	kSetBrightness = 0x4D62,	/* 'Mb' */
	kPlayChime = 0x4D70,	/* 'Mp' */
	kVersion = 1,
	kStatusSize = 62,
	kSettingsSize = 132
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
	if (code == kSettings) {
		if (!buffer(pb, &addr, &size)) return paramErr;
		mac_link_state_t s;
		mac_link_get(&s);
		uint8 b[kSettingsSize] = {0};
		put16(b, kVersion);
		put16(b + 2, board_controls_level());
		put16(b + 4, s.dim_on ? 16 : 0);
		put16(b + 6, s.dim_from);
		put16(b + 8, s.dim_until);
		put16(b + 10, s.dim_level);
		put16(b + 12, s.tz);
		put16(b + 14, settings_tz_count());
		put16(b + 16, s.chime);
		put16(b + 18, mac_link_chime_count());
		put_pstr(b + 20, update_version(), 15);
		put_pstr(b + 36, update_status, 95);
		Host2Mac_memcpy(addr, b, size < kSettingsSize ? size : kSettingsSize);
		return noErr;
	}
	if (code == kZones) {
		if (!buffer(pb, &addr, &size)) return paramErr;
		int count = settings_tz_count();
		uint32 need = 2;
		for (int i = 0; i < count; i++) need += 1 + strnlen(settings_tz_name(i), 255);
		if (need > size) return paramErr;
		uint8 b[258];
		put16(b, count);
		Host2Mac_memcpy(addr, b, 2);
		addr += 2;
		for (int i = 0; i < count; i++) {
			int n = put_pstr(b, settings_tz_name(i), 255);
			Host2Mac_memcpy(addr, b, n);
			addr += n;
		}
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
	if (code == kSetTimes) {
		int16 until = (int16)ReadMacInt16(pb + csParam + 2);
		if (value < 0 || value >= 24 * 60 || until < 0 || until >= 24 * 60) return paramErr;
		mac_link_set_dim_times(value, until);
		return noErr;
	}
	if (code == kSetLevel) {
		if (value < 2 || value > 100) return paramErr;
		mac_link_set_dim_level(value);
		return noErr;
	}
	if (code == kSetZone) {
		if (!settings_tz_name(value)) return paramErr;
		mac_link_set_tz(value);
		return noErr;
	}
	if (code == kSetBrightness) {
		if (value < 2 || value > 100) return paramErr;
		board_controls_set_level(value);
		return noErr;
	}
	if (code == kPlayChime) {
		if (value < 1 || value > mac_link_chime_count()) return paramErr;
		mac_link_play_chime(value);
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
