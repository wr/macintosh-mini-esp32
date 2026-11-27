/*
 * MiniLink.h - talking to the Mini's firmware from Mac OS
 *
 * The firmware answers private Status and Control calls on the Mac's modem
 * port (main/serial_esp32.cpp, which describes each call). On a Mac that isn't
 * a Mini the port doesn't answer them. Shared by the Mini Status extension and
 * the Macintosh Mini control panel; each includes it once.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <Devices.h>
#include <Files.h>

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
	kLinkVersion = 1,

	kHasBattery = 1,
	kCharging = 2,
	kWiFi = 8,
	kDimOn = 16,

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
} MiniSettings;

static short gRef;	/* the modem port's driver */

static __attribute__((unused)) OSErr OpenLink(void)
{
	ParamBlockRec pb = {0};
	OSErr err;
	pb.ioParam.ioNamePtr = (StringPtr)"\p.AOut";
	err = PBOpenSync(&pb);
	gRef = pb.ioParam.ioRefNum;
	return err;
}

/* Another program may have used the modem port and closed it: open it again */
static __attribute__((unused)) OSErr LinkCall(Boolean status, short code, short p0, short p1, short p2)
{
	CntrlParam pb;
	OSErr err;
	short tries;
	for (tries = 0; tries < 2; tries++) {
		pb = (CntrlParam){0};
		pb.ioCRefNum = gRef;
		pb.csCode = code;
		pb.csParam[0] = p0;
		pb.csParam[1] = p1;
		pb.csParam[2] = p2;
		err = status ? PBStatusSync((ParmBlkPtr)&pb) : PBControlSync((ParmBlkPtr)&pb);
		if (err != notOpenErr || OpenLink() != noErr) break;
	}
	return err;
}

static __attribute__((unused)) OSErr LinkStatus(short code, void *buffer, unsigned short size)
{
	/* the buffer's address, then its size */
	return LinkCall(true, code, (unsigned long)buffer >> 16, (unsigned long)buffer, size);
}

static __attribute__((unused)) OSErr LinkControl(short code, short value)
{
	return LinkCall(false, code, value, 0, 0);
}

static __attribute__((unused)) OSErr LinkControl2(short code, short value, short value2)
{
	return LinkCall(false, code, value, value2, 0);
}
