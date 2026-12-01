/*
 * MiniLink.h - talking to the Mini from Mac OS
 *
 * The Mini answers on the Mac's modem port, the same way on both builds: the
 * ESP32's firmware answers itself (main/serial_esp32.cpp), and on the Pi
 * Basilisk II or SheepShaver runs a small program on the port (the Pi
 * build's mini-link, set as "seriala |/usr/local/bin/mini-link"). Shared by
 * Maclock Status and Maclock Setup; each includes it once.
 *
 * Everything is big-endian. The Mac sends one request and reads its reply
 * before sending the next:
 *
 *   request  'M' 'i', code (word), three words p0 p1 p2: 10 bytes
 *   reply    'M' 'i', the same code (word), length (word), length bytes
 *
 * Bytes before 'M' 'i' are skipped. A code the Mini doesn't know gets a reply
 * of length 0. A set code replies with one word: 0 when done, -50 (paramErr)
 * for a value out of range. The codes:
 *
 *   'MS' status: version (word, 1), flags (word: 1 battery reading, 2
 *        charging, 4 battery made up, 8 Wi-Fi connected, 16 night dimming on,
 *        64 restart asked for), battery % (word), Wi-Fi signal in dBm (word),
 *        chime (word), chime count (word), network name (Str32, then a pad
 *        byte), IP address (Str15). 62 bytes. p0 1: the asker restarts Mac OS
 *        when flag 64 asks it to, and says so with 'Mr' (Maclock Status does).
 *        p1, p2: Mac OS's memory in 64 KB units, all of it and what's free for
 *        applications (TempFreeMem), for the Mini's System Stats; 0 and 0 when
 *        not known (Maclock Status before it said, or before the Process
 *        Manager has started).
 *   'MC' chimes: count (byte), then each name (Pascal strings), numbered from 1
 *   'MP' settings: version (word, 1), brightness (word, 2-100), flags (word:
 *        16 night dimming on, 32 the time zone has a place, so sunset and
 *        sunrise are known), dim from (word), dim until (word), how dim (word,
 *        0-100, 0 is the screen off), time zone (word, -1 for none), time zone
 *        count (word), chime (word), chime count (word), software version
 *        (Str15), update news (Str95, or empty), tonight's sunset and
 *        tomorrow's sunrise (words, minutes after midnight, -1 when not known).
 *        136 bytes. Times are minutes after midnight, or kSunset (from) and
 *        kSunrise (until).
 *   'MZ' time zones: count (word), then each name ("America/New_York",
 *        Pascal strings), numbered from 0
 *   'Mc' set the chime: p0 1 to the count, 0 for none
 *   'Md' set night dimming: p0 0 or 1
 *   'Mt' set the dimming times: p0 from (0-1439 or kSunset), p1 until
 *        (0-1439 or kSunrise)
 *   'Ml' set how dim: p0 0-100, 0 for the screen off
 *   'Mz' set the time zone: p0 from the 'MZ' list
 *   'Mb' set the brightness: p0 2-100, as if the dial turned (not saved)
 *   'Mp' play a chime now: p0 1 to the count
 *   'Mr' restarting, the answer to flag 64: p0 1 when Mac OS is restarting
 *        the normal way (each application quits and can ask to save; with a
 *        dialog open, once it's closed), 0 when it can't, so the Mini restarts
 *        at once instead; p1 and p2 the Mac OS error then and where it
 *        happened, for the Mini's log. Once Mac OS has shut down, the Mini
 *        restarts itself.
 *   'MN' the Mini's name on the network (its pages are at name.local): Str32,
 *        then a pad byte. 34 bytes. A Mini from before replies with length 0.
 *   'Mn' set the name, 4 characters a request: p0 where they go (0, 4, 8 ...,
 *        in order), p1 and p2 two characters each, the first in the high byte.
 *        A 0 character ends the name; the request with it sets the name.
 *        Replies 0, or -50 (paramErr) for a name the Mini can't take (empty,
 *        over 32, characters other than letters, numbers, hyphens, spaces and
 *        underscores, or a hyphen at either end): then nothing changes. The
 *        Mini cleans it as its settings page does ("Kitchen Mac" is
 *        kitchen-mac); ask 'MN' for the name it took.
 *   'MW' the Mini's web page: flags (word: 1 it asks for a password). 2 bytes.
 *        A Mini from before, and the Pi build, reply with length 0.
 *   'Mw' turn the web page's password off: p0 0. Replies 0, or -50 (paramErr)
 *        for anything else. A password is only ever set on the page itself;
 *        this is the way back in when it's forgotten.
 *
 * Mini software already out there keeps sending these, so a new Mini answers
 * all of them the same way; new things are only ever added. On a Mac that
 * isn't a Mini nothing answers, and the caller stops asking.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <Devices.h>
#include <Files.h>
#include <Memory.h>
#include <Events.h>

enum {
	kStatusCall = 0x4D53,	/* 'MS' */
	kChimesCall = 0x4D43,	/* 'MC' */
	kSettingsCall = 0x4D50,	/* 'MP' */
	kZonesCall = 0x4D5A,	/* 'MZ' */
	kSetChimeCall = 0x4D63,	/* 'Mc' */
	kSetDimCall = 0x4D64,	/* 'Md' */
	kSetTimesCall = 0x4D74,	/* 'Mt' */
	kSetLevelCall = 0x4D6C,	/* 'Ml' */
	kSetZoneCall = 0x4D7A,	/* 'Mz' */
	kSetBrightnessCall = 0x4D62,	/* 'Mb' */
	kPlayChimeCall = 0x4D70,	/* 'Mp' */
	kRestartingCall = 0x4D72,	/* 'Mr' */
	kNameCall = 0x4D4E,	/* 'MN' */
	kSetNameCall = 0x4D6E,	/* 'Mn' */
	kWebCall = 0x4D57,	/* 'MW' */
	kSetWebCall = 0x4D77,	/* 'Mw' */
	kLinkVersion = 1,

	kHasBattery = 1,
	kCharging = 2,
	kWiFi = 8,
	kDimOn = 16,
	kSunKnown = 32,
	kRestartAsked = 64,	/* in 'MS' flags */
	kCanRestart = 1,	/* 'MS' p0 */
	kWebPassword = 1,	/* in 'MW' flags */
	kMemoryUnit = 16,	/* 'MS' p1 and p2 count 1 << 16 bytes */

	kSunset = 24 * 60,
	kSunrise = 24 * 60 + 1,

	kLinkTicks = 60,	/* how long to wait for a reply */

	kPanelType = 0x41505043,	/* 'APPC', an application control panel */
	kPanelCreator = 0x4D4D6370	/* 'MMcp' */
};

/* 'MS': what the menu bar shows */
typedef struct {
	short version, flags, battery, rssi, chime, chimeCount;
	unsigned char ssid[34];	/* Str32 and a pad byte */
	unsigned char ip[16];	/* Str15 */
} MiniState;

/* 'MP': the control panel's settings */
typedef struct {
	short version, brightness, flags, dimFrom, dimUntil, dimLevel, zone, zoneCount, chime, chimeCount;
	unsigned char software[16];	/* Str15 */
	unsigned char update[96];	/* Str95 */
	short sunset, sunrise;
} MiniSettings;

static short gIn, gOut;	/* the modem port's input and output drivers */

/* Output first, then input, as Apple's serial drivers want */
static __attribute__((unused)) OSErr OpenLink(void)
{
	ParamBlockRec pb = {0};
	OSErr err;
	pb.ioParam.ioNamePtr = (StringPtr)"\p.AOut";
	if ((err = PBOpenSync(&pb)) != noErr) return err;
	gOut = pb.ioParam.ioRefNum;
	pb = (ParamBlockRec){0};
	pb.ioParam.ioNamePtr = (StringPtr)"\p.AIn";
	err = PBOpenSync(&pb);
	gIn = pb.ioParam.ioRefNum;
	return err;
}

static __attribute__((unused)) void CloseLink(void)
{
	ParamBlockRec pb = {0};
	pb.ioParam.ioRefNum = gIn;
	PBCloseSync(&pb);
	pb = (ParamBlockRec){0};
	pb.ioParam.ioRefNum = gOut;
	PBCloseSync(&pb);
}

/* Bytes waiting (SerGetBuf), or -1 if the port isn't open */
static long LinkAvail(void)
{
	CntrlParam pb = {0};
	pb.ioCRefNum = gIn;
	pb.csCode = 2;
	if (PBStatusSync((ParmBlkPtr)&pb) != noErr) return -1;
	return ((long)(unsigned short)pb.csParam[0] << 16) | (unsigned short)pb.csParam[1];
}

/* Reads at most n of the bytes waiting */
static long LinkRead(void *buf, long n)
{
	ParamBlockRec pb = {0};
	pb.ioParam.ioRefNum = gIn;
	pb.ioParam.ioBuffer = buf;
	pb.ioParam.ioReqCount = n;
	if (PBReadSync(&pb) != noErr) return -1;
	return pb.ioParam.ioActCount;
}

static OSErr LinkWrite(const void *buf, long n)
{
	ParamBlockRec pb = {0};
	pb.ioParam.ioRefNum = gOut;
	pb.ioParam.ioBuffer = (Ptr)buf;
	pb.ioParam.ioReqCount = n;
	return PBWriteSync(&pb);
}

/* Throw away whatever is waiting: a reply that came too late, say */
static OSErr LinkFlush(void)
{
	unsigned char junk[64];
	long n;
	while ((n = LinkAvail()) > 0)
		if (LinkRead(junk, n > (long)sizeof(junk) ? (long)sizeof(junk) : n) <= 0) return readErr;
	return n < 0 ? notOpenErr : noErr;
}

/* One request and its reply. The reply's data goes into buf (what doesn't fit
 * is read and dropped); len gets its full length. Waits up to ticks for each
 * part of the reply. The whole exchange happens in this one call, so the menu
 * bar item and the control panel can never read each other's replies. */
static __attribute__((unused)) OSErr LinkAsk(short code, short p0, short p1, short p2, void *buf, unsigned short size,
                                             unsigned short *len, unsigned long ticks)
{
	unsigned char req[10], hdr[6], junk[64];
	unsigned short have = 0, want;
	short n;
	long avail, take, got;
	unsigned long deadline;
	OSErr err;

	req[0] = 'M', req[1] = 'i';
	req[2] = code >> 8, req[3] = code;
	req[4] = p0 >> 8, req[5] = p0;
	req[6] = p1 >> 8, req[7] = p1;
	req[8] = p2 >> 8, req[9] = p2;
	/* Another program may have used the modem port and closed it: open it again */
	if (LinkFlush() != noErr && (OpenLink() != noErr || LinkFlush() != noErr)) return notOpenErr;
	if ((err = LinkWrite(req, sizeof(req))) != noErr) return err;

	deadline = TickCount() + ticks;
next:
	n = 0;
	while (n < 6) {
		if ((avail = LinkAvail()) < 0) return readErr;
		if (!avail) {
			if (TickCount() > deadline) return readErr;
			continue;
		}
		take = 6 - n < avail ? 6 - n : avail;
		if ((got = LinkRead(hdr + n, take)) < 0) return readErr;
		n += got;
		while (n && (hdr[0] != 'M' || (n > 1 && hdr[1] != 'i'))) {
			BlockMoveData(hdr + 1, hdr, n - 1);
			n--;
		}
	}
	want = (hdr[4] << 8) | hdr[5];
	/* A reply to an earlier request that came too late: skip it */
	if (((hdr[2] << 8) | hdr[3]) != (unsigned short)code) {
		while (have < want) {
			if ((avail = LinkAvail()) < 0) return readErr;
			if (!avail) {
				if (TickCount() > deadline) return readErr;
				continue;
			}
			take = want - have < avail ? want - have : avail;
			if ((got = LinkRead(junk, take > (long)sizeof(junk) ? (long)sizeof(junk) : take)) < 0) return readErr;
			have += got;
		}
		have = 0;
		goto next;
	}
	while (have < want) {
		if ((avail = LinkAvail()) < 0) return readErr;
		if (!avail) {
			if (TickCount() > deadline) return readErr;
			continue;
		}
		take = want - have < avail ? want - have : avail;
		if (have < size) {
			if (take > size - have) take = size - have;
			got = LinkRead((char *)buf + have, take);
		} else {
			got = LinkRead(junk, take > (long)sizeof(junk) ? (long)sizeof(junk) : take);
		}
		if (got < 0) return readErr;
		have += got;
		deadline = TickCount() + ticks;	/* still coming */
	}
	*len = want;
	return noErr;
}

/* A status block; a Mini that doesn't know the code answers with nothing */
static __attribute__((unused)) OSErr LinkStatus(short code, void *buffer, unsigned short size, unsigned short *len)
{
	unsigned short n = 0;
	OSErr err = LinkAsk(code, 0, 0, 0, buffer, size, &n, kLinkTicks);
	if (len) *len = n;
	return err ? err : n ? noErr : statusErr;
}

static __attribute__((unused)) OSErr LinkControl2(short code, short value, short value2)
{
	short result = 0;
	unsigned short n = 0;
	OSErr err = LinkAsk(code, value, value2, 0, &result, sizeof(result), &n, kLinkTicks);
	return err ? err : n >= 2 ? result : controlErr;
}

static __attribute__((unused)) OSErr LinkControl3(short code, short value, short value2, short value3)
{
	short result = 0;
	unsigned short n = 0;
	OSErr err = LinkAsk(code, value, value2, value3, &result, sizeof(result), &n, kLinkTicks);
	return err ? err : n >= 2 ? result : controlErr;
}

static __attribute__((unused)) OSErr LinkControl(short code, short value)
{
	return LinkControl2(code, value, 0);
}
