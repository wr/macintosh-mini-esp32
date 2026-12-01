/*
 * serial_esp32.cpp - the Mac's serial ports
 *
 * Nothing is wired to them. The modem port is the Mini's own instead: software
 * in Mac OS (Maclock Status and Maclock Setup, github.com/wr/maclock-software)
 * writes requests to it and
 * reads the replies, to show the Mini's status and change its settings. The
 * requests, the replies and every block are described in that repo's mac/MiniLink.h; the
 * Pi build answers the same ones from a program on its emulator's modem port.
 * Each request is answered as soon as it's written, so a reply is always
 * waiting by the time the Mac asks how many bytes there are.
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

#include "esp_attr.h"

#include "board_controls.h"
#include "mac_link.h"
#include "serial_esp32.h"
#include "settings.h"
#include "update.h"

enum {
	kStatus = 0x4D53,	/* 'MS' */
	kChimes = 0x4D43,	/* 'MC' */
	kSettings = 0x4D50,	/* 'MP' */
	kZones = 0x4D5A,	/* 'MZ' */
	kSetChime = 0x4D63,	/* 'Mc' */
	kSetDim = 0x4D64,	/* 'Md' */
	kSetTimes = 0x4D74,	/* 'Mt' */
	kSetLevel = 0x4D6C,	/* 'Ml' */
	kSetZone = 0x4D7A,	/* 'Mz' */
	kSetBrightness = 0x4D62,	/* 'Mb' */
	kPlayChime = 0x4D70,	/* 'Mp' */
	kRestarting = 0x4D72,	/* 'Mr' */
	kName = 0x4D4E,	/* 'MN' */
	kSetName = 0x4D6E,	/* 'Mn' */
	kWeb = 0x4D57,	/* 'MW' */
	kSetWeb = 0x4D77,	/* 'Mw' */
	kNameSize = 34,
	kVersion = 1,
	kRequestSize = 10,
	kStatusSize = 62,
	kSettingsSize = 136,
	kReplyMax = 12 * 1024	/* the time zone names are the longest, about 7 KB */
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

/* The reply being read, in PSRAM: the Mac reads it in pieces */
EXT_RAM_BSS_ATTR static uint8 reply[kReplyMax];
static uint32 reply_len, reply_pos;
static uint8 request[kRequestSize];
static int request_len;

/* The modem port: the Mini */
class MiniPort : public SERDPort {
public:
	int16 open(uint16 config);
	int16 prime_in(uint32 pb, uint32 dce);
	int16 prime_out(uint32 pb, uint32 dce);
	int16 control(uint32 pb, uint32 dce, uint16 code);
	int16 status(uint32 pb, uint32 dce, uint16 code);
	int16 close(void);
};

static void clear(void)
{
	reply_len = reply_pos = 0;
	request_len = 0;
}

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

/* The data of a status request, into p (room for kReplyMax - 6); its length, or -1
 * for a code that isn't a status request */
static int status_block(int code, uint8 *p)
{
	mac_link_state_t s;
	if (code == kStatus) {
		mac_link_get(&s);
		memset(p, 0, kStatusSize);
		put16(p, kVersion);
		put16(p + 2, (s.battery >= 0 ? 1 : 0) | (s.charging ? 2 : 0) | (s.battery_made_up ? 4 : 0) |
		                 (s.wifi ? 8 : 0) | (s.dim_on ? 16 : 0) | (mac_link_restart_asked() ? 64 : 0));
		put16(p + 4, s.battery);
		put16(p + 6, s.rssi);
		put16(p + 8, s.chime);
		put16(p + 10, mac_link_chime_count());
		put_pstr(p + 12, s.ssid, 32);
		put_pstr(p + 46, s.ip, 15);
		return kStatusSize;
	}
	if (code == kChimes) {
		int count = mac_link_chime_count(), at = 1;
		p[0] = 0;
		for (int i = 1; i <= count && at + 64 <= kReplyMax - 6; i++, p[0]++) {
			char name[64];
			mac_link_chime_name(i, name, sizeof(name));
			at += put_pstr(p + at, name, 63);
		}
		return at;
	}
	if (code == kSettings) {
		mac_link_get(&s);
		memset(p, 0, kSettingsSize);
		put16(p, kVersion);
		put16(p + 2, board_controls_level());
		put16(p + 4, (s.dim_on ? 16 : 0) | (s.tz_has_place ? 32 : 0));
		put16(p + 6, s.dim_from);
		put16(p + 8, s.dim_until);
		put16(p + 10, s.dim_level);
		put16(p + 12, s.tz);
		put16(p + 14, settings_tz_count());
		put16(p + 16, s.chime);
		put16(p + 18, mac_link_chime_count());
		put_pstr(p + 20, update_version(), 15);
		put_pstr(p + 36, update_status, 95);
		put16(p + 132, s.sunset);
		put16(p + 134, s.sunrise);
		return kSettingsSize;
	}
	if (code == kName) {
		mac_link_get(&s);
		memset(p, 0, kNameSize);
		put_pstr(p, s.hostname, 32);
		return kNameSize;
	}
	if (code == kWeb) {
		mac_link_get(&s);
		put16(p, s.web_password ? 1 : 0);
		return 2;
	}
	if (code == kZones) {
		int count = settings_tz_count(), at = 2;
		for (int i = 0; i < count && at + 256 <= kReplyMax - 6; i++) at += put_pstr(p + at, settings_tz_name(i), 255);
		put16(p, count);
		return at;
	}
	return -1;
}

/* A new name coming in, 4 characters a request ('Mn'): what's come so far */
static char name_in[64];
static int name_len = -1;	/* -1 between names */

static int set_name(int at, int v2, int v3)
{
	if (at == 0) name_len = 0;
	if (at < 0 || at != name_len) {	/* not the next piece: start again */
		name_len = -1;
		return paramErr;
	}
	const char c[4] = {(char)((v2 >> 8) & 0xFF), (char)(v2 & 0xFF), (char)((v3 >> 8) & 0xFF), (char)(v3 & 0xFF)};
	for (int i = 0; i < 4; i++) {
		if (!c[i]) {
			name_in[name_len] = 0;
			name_len = -1;
			return mac_link_set_name(name_in) ? 0 : paramErr;
		}
		if (name_len >= (int)sizeof(name_in) - 1) {
			name_len = -1;
			return paramErr;
		}
		name_in[name_len++] = c[i];
	}
	return 0;
}

/* A set request's result: 0 done, paramErr for a value out of range, or 1 for
 * a code that isn't a set request */
static int set(int code, int v, int v2, int v3)
{
	switch (code) {
	case kSetName:
		return set_name(v, v2, v3);
	case kSetWeb:
		if (v != 0) return paramErr;	/* only off: a password is set on the page itself */
		mac_link_web_password_off();
		return 0;
	case kSetChime:
		if (v < 0 || v > mac_link_chime_count()) return paramErr;
		mac_link_set_chime(v);
		return 0;
	case kSetDim:
		mac_link_set_dim(v != 0);
		return 0;
	case kSetTimes:
		if (v < 0 || (v >= 24 * 60 && v != DIM_SUNSET) || v2 < 0 || (v2 >= 24 * 60 && v2 != DIM_SUNRISE)) return paramErr;
		mac_link_set_dim_times(v, v2);
		return 0;
	case kSetLevel:
		if (v < 0 || v > 100) return paramErr;
		mac_link_set_dim_level(v);
		return 0;
	case kSetZone:
		if (!settings_tz_name(v)) return paramErr;
		mac_link_set_tz(v);
		return 0;
	case kSetBrightness:
		if (v < 2 || v > 100) return paramErr;
		board_controls_set_level(v);
		return 0;
	case kPlayChime:
		if (v < 1 || v > mac_link_chime_count()) return paramErr;
		mac_link_play_chime(v);
		return 0;
	case kRestarting:
		mac_link_restarting(v == 1, v2, v3);
		return 0;
	}
	return 1;
}

/* A whole request has come in: its reply replaces anything not yet read */
static void answer(void)
{
	int code = (request[2] << 8) | request[3];
	int16 v = (int16)((request[4] << 8) | request[5]), v2 = (int16)((request[6] << 8) | request[7]);
	int16 v3 = (int16)((request[8] << 8) | request[9]);
	uint8 *data = reply + 6;
	if (code == kStatus && (v & 1)) mac_link_heard_restarter();	/* Maclock Status: it restarts Mac OS when asked */
	if (code == kStatus) mac_link_heard_memory((uint16)v2, (uint16)v3);	/* and how much of Mac OS's memory is in use */
	int n = status_block(code, data);
	if (n < 0) {
		int result = set(code, v, v2, v3);
		n = result == 1 ? 0 : 2;
		if (n) put16(data, result);
	}
	reply[0] = 'M';
	reply[1] = 'i';
	put16(reply + 2, code);
	put16(reply + 4, n);
	reply_len = 6 + n;
	reply_pos = 0;
}

/* Bytes from the Mac: requests, with anything before 'M' 'i' skipped */
static void take(uint8 b)
{
	if ((request_len == 0 && b != 'M') || (request_len == 1 && b != 'i')) {
		request_len = b == 'M' ? 1 : 0;
		return;
	}
	request[request_len++] = b;
	if (request_len == kRequestSize) {
		answer();
		request_len = 0;
	}
}

int16 MiniPort::open(uint16 config)
{
	clear();
	return noErr;
}

int16 MiniPort::close(void)
{
	clear();
	return noErr;
}

/* The Mac software writes each request whole, so what's left of an earlier
 * write (another program's text that happened to hold "Mi") is dropped */
int16 MiniPort::prime_out(uint32 pb, uint32 dce)
{
	uint32 buf = ReadMacInt32(pb + ioBuffer), n = ReadMacInt32(pb + ioReqCount);
	if (buf < RAMBaseMac || n > RAMSize || buf - RAMBaseMac > RAMSize - n) return paramErr;
	request_len = 0;
	for (uint32 i = 0; i < n; i++) take(ReadMacInt8(buf + i));
	WriteMacInt32(pb + ioActCount, n);
	return noErr;
}

/* Reads what's waiting, up to what was asked for. A Mac program that asks for
 * more than SerGetBuf said is there gets what there is rather than waiting. */
int16 MiniPort::prime_in(uint32 pb, uint32 dce)
{
	uint32 buf = ReadMacInt32(pb + ioBuffer), n = ReadMacInt32(pb + ioReqCount);
	if (buf < RAMBaseMac || n > RAMSize || buf - RAMBaseMac > RAMSize - n) return paramErr;
	uint32 have = reply_len - reply_pos;
	if (n > have) n = have;
	Host2Mac_memcpy(buf, reply + reply_pos, n);
	reply_pos += n;
	WriteMacInt32(pb + ioActCount, n);
	return noErr;
}

int16 MiniPort::status(uint32 pb, uint32 dce, uint16 code)
{
	if (code == kSERDInputCount) {
		WriteMacInt32(pb + csParam, reply_len - reply_pos);
		return noErr;
	}
	if (code == kSERDStatus) {
		uint32 p = pb + csParam;
		for (int i = 0; i < 6; i++) WriteMacInt8(p + i, 0);
		WriteMacInt8(p + staModemStatus, dsrEvent | dcdEvent | ctsEvent);
		return noErr;
	}
	return statusErr;
}

/* Speed, handshaking and the like mean nothing here; KillIO drops what's waiting */
int16 MiniPort::control(uint32 pb, uint32 dce, uint16 code)
{
	if (code == 1) clear();
	return noErr;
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
	clear();
}

void SerialExit(void)
{
	delete the_serd_port[0];
	delete the_serd_port[1];
}
