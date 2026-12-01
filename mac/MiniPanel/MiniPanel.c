/*
 * MiniPanel.c - Maclock Setup, the Mini's control panel
 *
 * The Mini's settings in Mac OS: its name, startup chime, time zone, brightness
 * and night dimming, laid out as the settings page lays them out: rows with the
 * label on the left, then a box headed by its Dim at night checkbox, then the
 * web page's password, which it can turn off (not set). It's an application
 * control panel (file type APPC, like Mac OS 8's Appearance and Monitors &
 * Sound) for the Control Panels folder; Maclock Status's menu opens it.
 *
 * It talks to the Mini's firmware the way the extension does (../MiniLink.h)
 * and asks again every second, so turning the dial or changing a setting on
 * the phone shows here too. Changes go to the Mini as they're made, with no
 * Save button, as in Apple's control panels.
 *
 * Its sliders and group boxes need the Appearance Manager (Mac OS 8).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Menus.h>
#include <Dialogs.h>
#include <Events.h>
#include <TextEdit.h>
#include <Fonts.h>
#include <Memory.h>
#include <Resources.h>
#include <Gestalt.h>
#include <AppleEvents.h>
#include <ToolUtils.h>
#include <TextUtils.h>

#include "../MiniLink.h"

enum {
	kMenuBar = 128,
	kAppleMenu = 128,
	kFileMenu = 129,
	kEditMenu = 130,
	kChimeMenu = 131,
	kFromMenu = 132,
	kUntilMenu = 133,
	kZoneMenu = 134,
	kRegionMenu = 140,	/* then a submenu for each region; submenu IDs must be below 236 */

	kCloseItem = 1,
	kQuitItem = 3,

	/* Appearance Manager controls */
	kPushButtonProc = 368,
	kCheckBoxProc = 369,
	kPopupProc = 401,	/* kControlPopupButtonProc, fixed width */
	kSliderProc = 48,	/* kControlSliderProc */
	kThumbLeft = 12,	/* the thumb's middle at each end of the slider, measured */
	kThumbRight = 13,
	kFromStart = 12 * 60,	/* the From menu starts at noon */
	kGroupBoxProc = 160,	/* kControlGroupBoxTextTitleProc */
	kGroupBoxCheckProc = 161,	/* kControlGroupBoxCheckBoxProc: titled by its checkbox */
	kInactive = 255,

	kWidth = 400,
	kHeight = 364,
	kLabel = 22,	/* the rows' labels */
	kRight = 376,	/* the rows' controls end here */
	kNameMax = 32,	/* the longest name the Mini takes */
	kNameAlert = 200,	/* the name it can't take */
	kPassAlert = 201,	/* turn the web page's password off? */
	kPassBase = 289,	/* the password row's baseline */
	kIBeam = 1,	/* iBeamCursor */
	kGeneva = 3,
	kPollTicks = 60,
	kRetryTicks = 600,	/* when the Mini isn't answering: each try waits a second */
	kZoneBytes = 12000,
	kMaxZones = 600,
	kMaxCities = 160,
	kNameSize = 40,

	/* Not in Multiversal Interfaces */
	suspendResumeMessage = 1,
	resumeFlag = 1
};

typedef struct {
	const char *prefix;
	const unsigned char *name;
} ZoneRegion;

static const ZoneRegion kRegions[] = {
	{"Africa/", "\pAfrica"},
	{"America/", "\pAmericas"},
	{"Antarctica/", "\pAntarctica"},
	{"Arctic/", "\pArctic"},
	{"Asia/", "\pAsia"},
	{"Atlantic/", "\pAtlantic Ocean"},
	{"Australia/", "\pAustralia"},
	{"Europe/", "\pEurope"},
	{"Indian/", "\pIndian Ocean"},
	{"Pacific/", "\pPacific Ocean"},
};
#define kRegionCount ((short)(sizeof(kRegions) / sizeof(kRegions[0])))

static RGBColor kBackground = {0xDDDD, 0xDDDD, 0xDDDD};	/* Platinum's window grey */
static RGBColor kBlack = {0, 0, 0};
static RGBColor kGrey = {0x7777, 0x7777, 0x7777};

static WindowPtr gWin;
static Boolean gQuit, gActive = true, gHaveState, gLinkUp;
static MiniState gState;
static MiniSettings gSet;
static unsigned long gLastPoll;

static ControlHandle gChime, gPlay, gZone, gBright, gDim, gFrom, gUntil, gLevel;
static ControlHandle gGroups[3];

/* The web page's password: gPassKnown when the Mini answers 'MW' (one from
 * before doesn't, nor the Pi build); gPassOn when the page asks for one */
static ControlHandle gPassOff;
static Boolean gPassKnown, gPassOn;
static Rect gPassState;	/* "On" or "Off", left of the button */

/* The name: a TextEdit field in a Platinum box. gNameKnown when the Mini answers
 * 'MN' (one from before doesn't); gNameNow is its name as last read. */
static TEHandle gName;
static Rect gNameBox;
static Boolean gNameKnown, gNameFocus;
static Str63 gNameNow, gNameAtFocus;	/* the Mini's, and the field's when it took the focus */
static MenuHandle gChimeMenu, gFromMenu, gUntilMenu, gZoneMenu, gRegions, gCities[kRegionCount];
static short gChimeCount;
static short gFromTimes[52], gFromCount, gUntilTimes[52], gUntilCount;	/* sun, line, 48 half hours, one more */
static Boolean gDimLabelsOn;	/* how the dimming labels were last drawn */
static Str255 gHintShown;	/* the line under How dim, as last drawn */

static Ptr gZoneData;	/* from the Mini: count, then the names */
static unsigned char *gZoneNames[kMaxZones];	/* "America/New_York" */
static Ptr gCityNames;	/* kNameSize each: "New York" */
static short gZoneCount;
static short gCityZone[kRegionCount][kMaxCities], gCityCount[kRegionCount];
static short gTopZone[8], gTopCount;	/* zones in no region (UTC), at the end of the top menu */
static short gCheckedMenu, gCheckedItem;

/* Where things go: the label rectangles, so they can be redrawn alone */
static Rect gFromLabel, gUntilLabel, gLevelLabel, gOffLabel, gDimHint, gFooter;
static short gRowBase[4];	/* the first box's labels: their baselines */

/* ---------------------------------------------------------------- text */

static void PCat(unsigned char *dst, const unsigned char *src)
{
	short n = src[0];
	if (dst[0] + n > 255) n = 255 - dst[0];
	BlockMoveData(src + 1, dst + dst[0] + 1, n);
	dst[0] += n;
}

static void CCat(unsigned char *dst, const char *src)
{
	while (*src && dst[0] < 255) dst[++dst[0]] = *src++;
}

static void NumCat(unsigned char *dst, short n, Boolean twoDigits)
{
	Str15 s;
	if (twoDigits && n < 10) CCat(dst, "0");
	NumToString(n, s);
	PCat(dst, s);
}

/* "10:00 PM" */
static void TimeText(short minutes, unsigned char *s)
{
	short h = minutes / 60;
	s[0] = 0;
	NumCat(s, h % 12 ? h % 12 : 12, false);
	CCat(s, ":");
	NumCat(s, minutes % 60, true);
	CCat(s, h < 12 ? " AM" : " PM");
}

static Boolean SameBytes(const void *a, const void *b, short n)
{
	const unsigned char *p = a, *q = b;
	while (n--)
		if (*p++ != *q++) return false;
	return true;
}

static Boolean HasPrefix(const unsigned char *s, const char *prefix)
{
	short i;
	for (i = 0; prefix[i]; i++)
		if (i >= s[0] || s[i + 1] != (unsigned char)prefix[i]) return false;
	return true;
}

/* Part of a zone name, underscores as spaces */
static void PartCat(unsigned char *dst, const unsigned char *zone, short from, short to)
{
	for (; from <= to && dst[0] < kNameSize - 1; from++) dst[++dst[0]] = zone[from] == '_' ? ' ' : zone[from];
}

/* "America/Argentina/Buenos_Aires" -> "Buenos Aires, Argentina"; "UTC" stays */
static void CityName(const unsigned char *zone, unsigned char *out)
{
	short i, first = 0, last = 0;
	for (i = 1; i <= zone[0]; i++)
		if (zone[i] == '/') {
			if (!first) first = i;
			last = i;
		}
	out[0] = 0;
	PartCat(out, zone, last + 1, zone[0]);
	if (last > first) {
		PartCat(out, (const unsigned char *)"\p, ", 1, 2);
		PartCat(out, zone, first + 1, last - 1);
	}
}

static unsigned char *City(short zone)
{
	return (unsigned char *)gCityNames + zone * kNameSize;
}

static short Compare(const unsigned char *a, const unsigned char *b)
{
	short i, n = a[0] < b[0] ? a[0] : b[0];
	for (i = 1; i <= n; i++)
		if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
	return a[0] - b[0];
}

/* ---------------------------------------------------------------- the Mini */

static Boolean Poll(void);

static Boolean LoadZones(void)
{
	unsigned char *p;
	short i;
	gZoneData = NewPtr(kZoneBytes);
	if (!gZoneData || LinkStatus(kZonesCall, gZoneData, kZoneBytes, NULL) != noErr) return false;
	gZoneCount = *(short *)gZoneData;
	if (gZoneCount > kMaxZones) gZoneCount = kMaxZones;
	gCityNames = NewPtr((long)gZoneCount * kNameSize);
	if (!gCityNames) {
		gZoneCount = 0;
		return false;
	}
	p = (unsigned char *)gZoneData + 2;
	for (i = 0; i < gZoneCount; i++) {
		gZoneNames[i] = p;
		CityName(p, City(i));
		p += p[0] + 1;
	}
	return true;
}

/* ---------------------------------------------------------------- menus */

/* Items are added as "x" and then named, so a "(" or "-" in a name stays text */
static void AddItem(MenuHandle m, const unsigned char *name)
{
	AppendMenu(m, "\px");
	SetMenuItemText(m, CountMItems(m), name);
}

static void ClearMenu(MenuHandle m)
{
	while (CountMItems(m)) DeleteMenuItem(m, 1);
}

/* The time zones: a menu of regions, each with a submenu of its places */
static void BuildZoneMenus(void)
{
	short r, z, i, n;
	gRegions = NewMenu(kRegionMenu, "\p");
	for (r = 0; r < kRegionCount; r++) {
		gCities[r] = NewMenu(kRegionMenu + 1 + r, "\p");
		n = 0;
		for (z = 0; z < gZoneCount && n < kMaxCities; z++) {
			if (!HasPrefix(gZoneNames[z], kRegions[r].prefix)) continue;
			for (i = n; i > 0 && Compare(City(gCityZone[r][i - 1]), City(z)) > 0; i--) gCityZone[r][i] = gCityZone[r][i - 1];
			gCityZone[r][i] = z;
			n++;
		}
		gCityCount[r] = n;
		for (i = 0; i < n; i++) AddItem(gCities[r], City(gCityZone[r][i]));
		InsertMenu(gCities[r], -1);	/* hierMenu */
		AddItem(gRegions, kRegions[r].name);
		SetItemCmd(gRegions, r + 1, 0x1B);	/* hMenuCmd: a submenu */
		SetItemMark(gRegions, r + 1, kRegionMenu + 1 + r);
		if (!n) DisableItem(gRegions, r + 1);
	}
	for (z = 0; z < gZoneCount && gTopCount < 8; z++) {
		for (r = 0; r < kRegionCount && !HasPrefix(gZoneNames[z], kRegions[r].prefix); r++) {}
		if (r < kRegionCount) continue;
		if (!gTopCount) AppendMenu(gRegions, "\p(-");
		AddItem(gRegions, City(z));
		gTopZone[gTopCount++] = z;
	}
	InsertMenu(gRegions, -1);
}

/* Which menu and item stand for a zone */
static void FindZone(short zone, short *menu, short *item)
{
	short r, i;
	*menu = *item = 0;
	for (r = 0; r < kRegionCount; r++)
		for (i = 0; i < gCityCount[r]; i++)
			if (gCityZone[r][i] == zone) {
				*menu = kRegionMenu + 1 + r;
				*item = i + 1;
				return;
			}
	for (i = 0; i < gTopCount; i++)
		if (gTopZone[i] == zone) {
			*menu = kRegionMenu;
			*item = kRegionCount + 2 + i;
		}
}

/* Sunset (or sunrise), a line, then every half hour from start, and extra if
 * it's a time the phone set that isn't on the half hour. A disabled pop-up greys
 * its text only for the menu's first 31 items, so the From menu starts at noon
 * and the evening comes first. */
static void FillTimeMenu(MenuHandle m, short *times, short *count, short extra, short start, short sun)
{
	short i, t;
	Str15 s;
	*count = 0;
	ClearMenu(m);
	times[(*count)++] = sun;
	times[(*count)++] = -1;	/* the line */
	for (i = 0; i < 48; i++) {
		t = (start + i * 30) % (24 * 60);
		times[(*count)++] = t;
		if (extra < 24 * 60 && extra % 30 && extra / 30 * 30 == t) times[(*count)++] = extra;
	}
	AddItem(m, sun == kSunset ? "\pSunset" : "\pSunrise");
	AppendMenu(m, "\p(-");
	for (i = 2; i < *count; i++) {
		TimeText(times[i], s);
		AddItem(m, s);
	}
}

static void SetupMenus(void)
{
	Handle bar = GetNewMBar(kMenuBar);
	SetMenuBar(bar);
	AppendResMenu(GetMenuHandle(kAppleMenu), 'DRVR');
	DrawMenuBar();
}

/* ---------------------------------------------------------------- drawing */

static void UseFont(short font, short size, Boolean on)
{
	TextFont(font);
	TextSize(size);
	TextFace(0);
	RGBForeColor(on ? &kBlack : &kGrey);
}

static void DrawWords(const unsigned char *s, short h, short v, Boolean on)
{
	MoveTo(h, v);
	RGBForeColor(on ? &kBlack : &kGrey);
	DrawString(s);
}

static void Label(const unsigned char *s, const Rect *r, Boolean on, Boolean erase)
{
	FontInfo fi;
	if (erase) EraseRect(r);
	UseFont(0, 12, on);
	GetFontInfo(&fi);
	DrawWords(s, r->left, r->top + fi.ascent, on);
}

static void Hint(const unsigned char *s, short v, Boolean on)
{
	UseFont(kGeneva, 9, on);
	DrawWords(s, kLabel, v, on);
}

/* The suns at the ends of the brightness slider */
static void DrawSun(short h, short v, short radius, short rays, Boolean filled)
{
	Rect r;
	SetRect(&r, h - radius, v - radius, h + radius + 1, v + radius + 1);
	if (filled) PaintOval(&r);
	else {
		EraseOval(&r);
		FrameOval(&r);
	}
	if (!rays) return;
	MoveTo(h, v - radius - 2 - rays); LineTo(h, v - radius - 2);
	MoveTo(h, v + radius + 2); LineTo(h, v + radius + 2 + rays);
	MoveTo(h - radius - 2 - rays, v); LineTo(h - radius - 2, v);
	MoveTo(h + radius + 2, v); LineTo(h + radius + 2 + rays, v);
	rays = rays > 1 ? rays - 1 : 1;
	MoveTo(h - radius - rays, v - radius - rays); LineTo(h - radius, v - radius);
	MoveTo(h + radius, v + radius); LineTo(h + radius + rays, v + radius + rays);
	MoveTo(h - radius - rays, v + radius + rays); LineTo(h - radius, v + radius);
	MoveTo(h + radius, v - radius); LineTo(h + radius + rays, v - radius - rays);
}

/* "Tonight 4:31 PM to 6:57 AM. " when the schedule follows the sun */
static void HintText(unsigned char *s)
{
	Str15 t;
	short from = gSet.dimFrom == kSunset ? gSet.sunset : gSet.dimFrom;
	short until = gSet.dimUntil == kSunrise ? gSet.sunrise : gSet.dimUntil;
	s[0] = 0;
	if (gHaveState && (gSet.dimFrom == kSunset || gSet.dimUntil == kSunrise) && from >= 0 && from < 24 * 60 &&
	    until >= 0 && until < 24 * 60) {
		CCat(s, "Tonight ");
		TimeText(from, t);
		PCat(s, t);
		CCat(s, " to ");
		TimeText(until, t);
		PCat(s, t);
		CCat(s, ". ");
	}
	CCat(s, "Turn the dial to override the schedule.");
}

static void DrawDimHint(Boolean on, Boolean erase)
{
	HintText(gHintShown);
	if (erase) EraseRect(&gDimHint);
	Hint(gHintShown, gDimHint.bottom - 3, on);
}

static void DrawDimLabels(Boolean erase)
{
	Boolean on = gActive && gHaveState && (gSet.flags & kDimOn);
	Label("\pFrom", &gFromLabel, on, erase);
	Label("\pto", &gUntilLabel, on, erase);
	Label("\pHow dim", &gLevelLabel, on, erase);
	if (erase) EraseRect(&gOffLabel);
	UseFont(kGeneva, 9, on);
	DrawWords("\pOff", gOffLabel.left, gOffLabel.bottom - 2, on);
	DrawDimHint(on, erase);
	gDimLabelsOn = on;
}

static void DrawFooter(void)
{
	Str255 wifi, software;
	Rect r = gFooter;
	Boolean on = gActive;
	wifi[0] = software[0] = 0;
	if (!gHaveState) {
		CCat(wifi, "The Mini isn't answering. This control panel works only on a Macintosh Mini.");
	} else if (gState.flags & kWiFi) {
		CCat(wifi, "Wi-Fi: ");
		PCat(wifi, gState.ssid[0] ? gState.ssid : (unsigned char *)"\pconnected");
		if (gState.ip[0]) {
			CCat(wifi, ", address ");
			PCat(wifi, gState.ip);
		}
		CCat(wifi, ". To change networks, hold the Mini's left button for 10 seconds.");
	} else {
		CCat(wifi, "Wi-Fi: not connected. To join a network, hold the Mini's left button for 10 seconds.");
	}
	if (gHaveState) {
		CCat(software, "Software: version ");
		PCat(software, gSet.software);
		CCat(software, ". ");
		if (gSet.update[0]) PCat(software, gSet.update);
		else CCat(software, "New versions install when the Mini starts.");
	}
	UseFont(kGeneva, 9, on);
	r.bottom = r.top + 24;
	TETextBox(wifi + 1, wifi[0], &r, teFlushDefault);
	OffsetRect(&r, 0, 26);
	TETextBox(software + 1, software[0], &r, teFlushDefault);
}

/* ---------------------------------------------------------------- the name */

static RGBColor kWhite = {0xFFFF, 0xFFFF, 0xFFFF};
static RGBColor kEdge = {0xA4A4, 0xA1A1, 0xA4A4};	/* the group boxes' dark line */

static Boolean NameLive(void)
{
	return gActive && gHaveState && gNameKnown;
}

/* TextEdit erases with the port's back colour: white inside the box */
static void NameBack(Boolean in)
{
	RGBBackColor(in ? &kWhite : &kBackground);
}

/* A sunken Platinum box: grey above and left, white below and right, a black
 * edge (grey when it can't be used), white inside */
static void DrawNameBox(void)
{
	Rect r = gNameBox;
	Boolean on = NameLive();
	PenNormal();
	RGBForeColor(&kEdge);
	MoveTo(r.left, r.bottom - 1); LineTo(r.left, r.top); LineTo(r.right - 1, r.top);
	RGBForeColor(&kWhite);
	MoveTo(r.right - 1, r.top + 1); LineTo(r.right - 1, r.bottom - 1); LineTo(r.left + 1, r.bottom - 1);
	InsetRect(&r, 1, 1);
	RGBForeColor(on ? &kBlack : &kGrey);
	FrameRect(&r);
	InsetRect(&r, 1, 1);
	NameBack(true);
	EraseRect(&r);
	UseFont(kGeneva, 12, on);
	TEUpdate(&r, gName);
	NameBack(false);
}

static void ShowName(const unsigned char *name)
{
	NameBack(true);
	TESetText((Ptr)name + 1, name[0], gName);
	TESetSelect(0, 0, gName);
	TESelView(gName);	/* back to the start, if a long name had scrolled it */
	TESetSelect(name[0], name[0], gName);
	NameBack(false);
	DrawNameBox();
}

/* The name as typed, as a Pascal string */
static void TypedName(unsigned char *out)
{
	short n = (**gName).teLength;
	if (n > 63) n = 63;
	BlockMoveData(*(**gName).hText, out + 1, n);
	out[0] = n;
}

static void Focus(Boolean on)
{
	MenuHandle edit = GetMenuHandle(kEditMenu);
	short i;
	if (on == gNameFocus) return;
	gNameFocus = on;
	NameBack(true);
	if (on) {
		TEActivate(gName);
		TypedName(gNameAtFocus);
	} else {
		TEDeactivate(gName);
	}
	NameBack(false);
	for (i = 3; i <= 7; i++) {	/* Cut, Copy, Paste, Clear, Select All */
		if (on) EnableItem(edit, i);
		else DisableItem(edit, i);
	}
}

/* 4 characters a request, the last piece ending in a 0 (MiniLink.h, 'Mn') */
static OSErr SendName(const unsigned char *name)
{
	short at, n = name[0], c[4], k;
	OSErr err;
	for (at = 0;; at += 4) {
		for (k = 0; k < 4; k++) c[k] = at + k < n ? name[1 + at + k] : 0;
		err = LinkControl3(kSetNameCall, at, (c[0] << 8) | c[1], (c[2] << 8) | c[3]);
		if (err) return err;
		if (at + 4 > n) return noErr;
	}
}

static Boolean ReadName(void)
{
	unsigned char name[34];
	unsigned short n = 0;
	gNameKnown = LinkStatus(kNameCall, name, sizeof(name), &n) == noErr && n >= 1 && name[0] <= 32;
	if (!gNameKnown) return false;
	if (!SameBytes(name, gNameNow, name[0] + 1)) {
		BlockMoveData(name, gNameNow, name[0] + 1);
		if (!gNameFocus) ShowName(gNameNow);
	}
	return true;
}

/* Return, Enter, Tab or a click elsewhere: the Mini takes the name, cleaned as
 * the settings page cleans it, or the alert says it can't and the old name
 * comes back. tell false (the window going behind, quitting): no alert. */
static Boolean TakeName(Boolean tell)
{
	Str63 typed;
	OSErr err;
	Boolean alerted = false;
	if (!gNameFocus) return false;
	TypedName(typed);
	/* Not typed in (a rename from the phone meanwhile stays), or the Mini's already */
	if (SameBytes(typed, gNameAtFocus, typed[0] + 1) || SameBytes(typed, gNameNow, typed[0] + 1)) {
		Focus(false);
		if (!SameBytes(typed, gNameNow, typed[0] + 1)) ShowName(gNameNow);
		return false;
	}
	err = SendName(typed);
	Focus(false);
	if (err == paramErr && tell) {
		StopAlert(kNameAlert, NULL);
		alerted = true;
	} else if (err && tell) SysBeep(10);
	gNameNow[0] = 0;	/* shows what the Mini took, or the old name back */
	if (!ReadName()) ShowName(gNameNow);
	return alerted;
}

static void NameKey(char c)
{
	Boolean adds = c >= ' ' && c < 0x7F;
	short sel = (**gName).selEnd - (**gName).selStart;
	if (c == '\r' || c == 3 || c == '\t') {
		TakeName(true);
		return;
	}
	if (c == 0x1B) {	/* Escape: back to the Mini's name */
		ShowName(gNameNow);
		Focus(false);
		return;
	}
	if (!adds && c != 8 && (c < 28 || c > 31)) return;	/* letters, Delete, the arrows */
	if (adds && (**gName).teLength - sel >= kNameMax) {
		SysBeep(5);
		return;
	}
	NameBack(true);
	UseFont(kGeneva, 12, true);
	TEKey(c, gName);
	NameBack(false);
}

/* Cut, Copy, Paste, Clear and Select All on the name, through the clipboard
 * other programs use (TextEdit's own scrap stays inside the panel) */
static void EditName(short item)
{
	short start = (**gName).selStart, end = (**gName).selEnd;
	NameBack(true);
	UseFont(kGeneva, 12, true);
	if ((item == 3 || item == 4) && end > start) {
		ZeroScrap();
		HLock((**gName).hText);
		PutScrap(end - start, 'TEXT', *(**gName).hText + start);
		HUnlock((**gName).hText);
	}
	if (item == 3 || item == 6) TEDelete(gName);
	if (item == 5) {
		Handle h = NewHandle(0);
		long off, n = h ? GetScrap(h, 'TEXT', &off) : 0;
		if (n > 0) {
			short room = kNameMax - ((**gName).teLength - (end - start)), k;
			for (k = 0; k < n; k++)	/* one line of plain characters: stop at a Return */
				if ((unsigned char)(*h)[k] < ' ' || (unsigned char)(*h)[k] > '~') break;
			n = k;
			if (n > room) {
				n = room < 0 ? 0 : room;
				SysBeep(5);
			}
			TEDelete(gName);
			HLock(h);
			TEInsert(*h, n, gName);
			HUnlock(h);
		}
		if (h) DisposeHandle(h);
	}
	if (item == 7) TESetSelect(0, 32767, gName);
	NameBack(false);
}

/* ---------------------------------------------------------------- the web page's password */

static Boolean PassLive(void)
{
	return gActive && gHaveState && gPassKnown;
}

static void DrawPass(Boolean erase)
{
	const unsigned char *s = gPassOn ? "\pOn" : "\pOff";
	Boolean on = PassLive();
	if (erase) EraseRect(&gPassState);
	UseFont(0, 12, on);
	DrawWords("\pWeb page password", kLabel, kPassBase, on);
	if (gPassKnown) DrawWords(s, gPassState.right - StringWidth(s), kPassBase, on);
	UseFont(0, 12, true);
}

static Boolean ReadPass(void)
{
	short flags = 0;
	unsigned short n = 0;
	Boolean known = LinkStatus(kWebCall, &flags, sizeof(flags), &n) == noErr && n >= 2;
	Boolean is = known && (flags & kWebPassword);
	Boolean changed = known != gPassKnown || is != gPassOn;
	gPassKnown = known;
	gPassOn = is;
	return changed;
}

/* The button: asks first, since a password can't be set again from here */
static void TurnPassOff(void)
{
	if (CautionAlert(kPassAlert, NULL) != 1) return;
	if (LinkControl(kSetWebCall, 0) != noErr) {
		SysBeep(10);
		return;
	}
	gPassOn = false;
	DrawPass(true);
}

static void DrawWindow(void)
{
	Boolean on = gActive && gHaveState;
	EraseRect(&gWin->portRect);
	UseFont(0, 12, true);
	DrawControls(gWin);
	UseFont(0, 12, on);
	DrawWords("\pName", kLabel, gRowBase[0], on && gNameKnown);
	DrawWords("\pStartup chime", kLabel, gRowBase[1], on);
	DrawWords("\pTime zone", kLabel, gRowBase[2], on);
	DrawWords("\pBrightness", kLabel, gRowBase[3], on);
	UseFont(kGeneva, 12, on && gNameKnown);
	DrawWords("\p.local", gNameBox.right + 4, gRowBase[0], on && gNameKnown);
	RGBForeColor(on ? &kBlack : &kGrey);
	{
		Rect b = (**gBright).contrlRect;
		short v = (b.top + b.bottom) / 2;
		DrawSun(b.left - 8, v, 3, 0, false);
		DrawSun(b.right + 12, v, 3, 2, true);
	}
	DrawNameBox();
	DrawDimLabels(false);
	DrawPass(false);
	DrawFooter();
	UseFont(0, 12, true);
}

/* ---------------------------------------------------------------- controls */

static void Enable(ControlHandle c, Boolean on, Boolean draw)
{
	short want = on ? 0 : kInactive;
	if ((**c).contrlHilite == want) return;
	if (draw) HiliteControl(c, want);
	else (**c).contrlHilite = want;
}

/* draw false when the whole window is about to be drawn anyway */
static void UpdateEnables(Boolean draw)
{
	Boolean live = gActive && gHaveState, dim = live && (gSet.flags & kDimOn);
	Enable(gChime, live, draw);
	Enable(gPlay, live && gSet.chime > 0, draw);
	Enable(gZone, live && gZoneCount > 0, draw);
	Enable(gBright, live, draw);
	Enable(gDim, live, draw);
	Enable(gFrom, dim, draw);
	Enable(gUntil, dim, draw);
	Enable(gLevel, dim, draw);
	Enable(gPassOff, PassLive() && gPassOn, draw);
	Enable(gGroups[0], gActive, false);	/* drawing it would cover what's inside; gGroups[1] is gDim */
	Enable(gGroups[2], gActive, false);
	if (!NameLive() && gNameFocus) {	/* can't be edited now: the Mini's name back */
		Focus(false);
		ShowName(gNameNow);
	}
	if (draw && dim != gDimLabelsOn) DrawDimLabels(true);
	else if (draw) {
		Str255 s;
		HintText(s);
		if (!SameBytes(s, gHintShown, s[0] + 1)) DrawDimHint(dim, true);
	}
}

static void SetValue(ControlHandle c, short v)
{
	if (GetControlValue(c) != v) SetControlValue(c, v);
}

static void SetTimePopup(ControlHandle c, MenuHandle m, short *times, short *count, short value, short start, short sun)
{
	short i;
	for (i = 0; i < *count && times[i] != value; i++) {}
	if (i == *count) {
		FillTimeMenu(m, times, count, value, start, sun);
		SetControlMaximum(c, *count);
		for (i = 0; i < *count && times[i] != value; i++) {}
		if (i == *count) i = 2;	/* not a time the panel knows: show the first one */
	}
	/* Sunset and sunrise need the time zone's place */
	if (gSet.flags & kSunKnown) EnableItem(m, 1);
	else DisableItem(m, 1);
	SetValue(c, i + 1);
}

static void ShowZone(void)
{
	if (gSet.zone >= 0 && gSet.zone < gZoneCount) SetMenuItemText(gZoneMenu, 1, City(gSet.zone));
	else SetMenuItemText(gZoneMenu, 1, "\pNot set");
	Draw1Control(gZone);
}

static void ShowSettings(void)
{
	SetValue(gChime, gSet.chime > 0 && gSet.chime <= gChimeCount ? gSet.chime : gChimeCount + 2);
	SetValue(gBright, gSet.brightness < 2 ? 2 : gSet.brightness);
	SetValue(gDim, (gSet.flags & kDimOn) != 0);
	SetTimePopup(gFrom, gFromMenu, gFromTimes, &gFromCount, gSet.dimFrom, kFromStart, kSunset);
	SetTimePopup(gUntil, gUntilMenu, gUntilTimes, &gUntilCount, gSet.dimUntil, 0, kSunrise);
	SetValue(gLevel, gSet.dimLevel);
}

static ControlHandle NewPopup(short top, short left, short width, short menu)
{
	Rect r;
	SetRect(&r, left, top, left + width, top + 20);
	return NewControl(gWin, &r, "\p", true, 0, menu, 0, kPopupProc, 0);
}

static ControlHandle NewSlider(short top, short left, short right)
{
	Rect r;
	SetRect(&r, left, top, right, top + 18);
	return NewControl(gWin, &r, "\p", true, 50, 2, 100, kSliderProc, 0);
}

static MenuHandle LoadMenu(short id)
{
	MenuHandle m = GetMenu(id);
	if (m) InsertMenu(m, -1);	/* the pop-up control finds it in the menu list */
	return m;
}

static void MakeWindow(void)
{
	Rect r, b = qd.screenBits.bounds;
	unsigned char *name;
	short i, h;
	FontInfo fi;

	SetRect(&r, 0, 0, kWidth, kHeight);
	OffsetRect(&r, (b.right - kWidth) / 2, 44);
	gWin = NewCWindow(NULL, &r, "\pMaclock Setup", false, noGrowDocProc, (WindowPtr)-1, true, 0);
	SetPort(gWin);
	RGBBackColor(&kBackground);
	UseFont(0, 12, true);
	GetFontInfo(&fi);

	/* The pop-up menus get their items before their controls are made */
	gChimeMenu = LoadMenu(kChimeMenu);
	gFromMenu = LoadMenu(kFromMenu);
	gUntilMenu = LoadMenu(kUntilMenu);
	gZoneMenu = LoadMenu(kZoneMenu);
	{
		unsigned char names[512];
		if (!gLinkUp || LinkStatus(kChimesCall, names, sizeof(names), NULL) != noErr) names[0] = 0;
		name = names + 1;
		for (i = 0; i < names[0]; i++) {
			AddItem(gChimeMenu, name);
			name += name[0] + 1;
		}
		gChimeCount = names[0];
	}
	AppendMenu(gChimeMenu, "\p(-");
	AppendMenu(gChimeMenu, "\pNone");
	FillTimeMenu(gFromMenu, gFromTimes, &gFromCount, 0, kFromStart, kSunset);
	FillTimeMenu(gUntilMenu, gUntilTimes, &gUntilCount, 0, 0, kSunrise);
	AppendMenu(gZoneMenu, "\px");

	/* Controls draw in the reverse order they're made: the group boxes last, so
	 * they're drawn first, behind what's in them. The first box's rows, 32
	 * pixels each: Name, Startup chime, Time zone, Brightness, labels on the
	 * left, controls ending at kRight, as on the settings page. */
	for (i = 0; i < 4; i++) gRowBase[i] = 10 + 32 * i + 21;
	SetRect(&gNameBox, 198, 16, 331, 37);
	UseFont(kGeneva, 12, true);
	{
		/* One line that scrolls sideways to keep the insertion point in view,
		 * as in a dialog's text box: no wrapping, a wide page behind the box */
		Rect view = gNameBox, page;
		InsetRect(&view, 5, 3);
		view.top += 1;
		page = view;
		page.right = page.left + 1000;
		NameBack(true);
		gName = TENew(&page, &view);
		(**gName).crOnly = -1;
		TEAutoView(true, gName);
		NameBack(false);
	}
	UseFont(0, 12, true);
	gChime = NewPopup(46, kRight - 70 - 8 - 172, 172, kChimeMenu);
	SetRect(&r, kRight - 70, 46, kRight, 66);
	gPlay = NewControl(gWin, &r, "\pPlay", true, 0, 0, 1, kPushButtonProc, 0);
	gZone = NewPopup(78, kRight - 210, 210, kZoneMenu);
	gBright = NewSlider(112, kRight - 20 - 236, kRight - 20);

	/* The second box, headed by its checkbox: From ... to ..., How dim, the hint */
	h = kRight - 100 - 24 - 100;
	SetRect(&gFromLabel, kLabel, 189 - fi.ascent, kLabel + StringWidth("\pFrom"), 189 + fi.descent);
	gFrom = NewPopup(173, h, 100, kFromMenu);
	SetRect(&gUntilLabel, h + 100 + 6, 189 - fi.ascent, h + 100 + 6 + StringWidth("\pto"), 189 + fi.descent);
	gUntil = NewPopup(173, kRight - 100, 100, kUntilMenu);
	SetRect(&gLevelLabel, kLabel, 221 - fi.ascent, kLabel + StringWidth("\pHow dim"), 221 + fi.descent);
	/* "Off" at the slider's left end, in the hints' font, level with its track */
	UseFont(kGeneva, 9, true);
	SetRect(&gOffLabel, kRight - 164 - 4 - StringWidth("\pOff"), 206, kRight - 164 - 4, 217);
	UseFont(0, 12, true);
	gLevel = NewSlider(205, kRight - 164, kRight);
	SetControlMinimum(gLevel, 0);
	SetRect(&gDimHint, kLabel, 232, 380, 244);

	/* The third box, one row: Web page password, On or Off, Turn Off */
	SetRect(&r, kRight - 80, kPassBase - 17, kRight, kPassBase + 3);
	gPassOff = NewControl(gWin, &r, "\pTurn Off", true, 0, 0, 1, kPushButtonProc, 0);
	SetRect(&gPassState, kRight - 80 - 10 - 40, kPassBase - fi.ascent, kRight - 80 - 10, kPassBase + fi.descent);

	SetRect(&r, 10, 8, kWidth - 10, 141);
	gGroups[0] = NewControl(gWin, &r, "\p", true, 0, 0, 1, kGroupBoxProc, 0);
	SetRect(&r, 10, 154, kWidth - 10, 253);
	gDim = gGroups[1] = NewControl(gWin, &r, "\pDim at night", true, 0, 0, 1, kGroupBoxCheckProc, 0);
	SetRect(&r, 10, 266, kWidth - 10, 303);
	gGroups[2] = NewControl(gWin, &r, "\p", true, 0, 0, 1, kGroupBoxProc, 0);
	SetRect(&gFooter, 12, 312, kWidth - 12, kHeight - 4);

	UpdateEnables(false);
	ShowWindow(gWin);
}

static void ChooseZone(void)
{
	Rect r = (**gZone).contrlRect;
	Point at;
	long choice;
	short menu, item, top = 1, zone = -1;

	if (gCheckedMenu) CheckItem(GetMenuHandle(gCheckedMenu), gCheckedItem, false);
	FindZone(gSet.zone, &menu, &item);
	gCheckedMenu = gCheckedItem = 0;
	if (menu) {
		CheckItem(GetMenuHandle(menu), item, true);
		gCheckedMenu = menu;
		gCheckedItem = item;
		top = menu == kRegionMenu ? item : menu - kRegionMenu;
	}
	at.v = r.top + 1;
	at.h = r.left + 1;
	LocalToGlobal(&at);
	HiliteControl(gZone, 1);
	choice = PopUpMenuSelect(gRegions, at.v, at.h, top);
	HiliteControl(gZone, 0);
	menu = HiWord(choice);
	item = LoWord(choice);
	if (menu > kRegionMenu && menu <= kRegionMenu + kRegionCount && item > 0) zone = gCityZone[menu - kRegionMenu - 1][item - 1];
	else if (menu == kRegionMenu && item > kRegionCount + 1) zone = gTopZone[item - kRegionCount - 2];
	if (zone >= 0 && zone != gSet.zone) {
		LinkControl(kSetZoneCall, zone);
		gSet.zone = zone;
		ShowZone();
	}
}

/* Mac OS 8.1's own slider tracking left the slider at its minimum when the
 * mouse came up (seen on the Mini, live or not), so the panel follows the
 * mouse itself: the thumb jumps to the click and follows the pointer.
 * Brightness changes as it moves; How dim when the mouse comes up. */
static short SliderValue(ControlHandle c, short h)
{
	Rect r = (**c).contrlRect;
	short min = GetControlMinimum(c), max = GetControlMaximum(c);
	short left = r.left + kThumbLeft, right = r.right - kThumbRight;
	if (h <= left) return min;
	if (h >= right) return max;
	return min + ((long)(h - left) * (max - min) + (right - left) / 2) / (right - left);
}

static short TrackSlider(ControlHandle c, Boolean live)
{
	Point pt;
	short v = GetControlValue(c);
	do {
		GetMouse(&pt);
		v = SliderValue(c, pt.h);
		if (v != GetControlValue(c)) {
			SetControlValue(c, v);
			if (live) {
				gSet.brightness = v;
				LinkControl(kSetBrightnessCall, v);
			}
		}
	} while (StillDown());
	return v;
}

static void Click(Point where)
{
	ControlHandle c;
	short part, v;
	GlobalToLocal(&where);
	if (PtInRect(where, &gNameBox)) {
		if (!NameLive()) return;
		Focus(true);
		NameBack(true);
		UseFont(kGeneva, 12, true);
		TEClick(where, false, gName);
		NameBack(false);
		return;
	}
	if (TakeName(true)) return;	/* the alert took that click; the mouse is somewhere else now */
	part = FindControl(where, gWin, &c);
	if (!part || !gHaveState) return;
	if (c == gZone) {
		ChooseZone();
		return;
	}
	if (c == gBright) {
		TrackSlider(c, true);
		return;
	}
	if (c == gLevel) {
		v = TrackSlider(c, false);
		if (v != gSet.dimLevel) {
			gSet.dimLevel = v;
			LinkControl(kSetLevelCall, v);
		}
		return;
	}
	if (c == gChime || c == gFrom || c == gUntil) part = TrackControl(c, where, (ControlActionUPP)-1L);
	else part = TrackControl(c, where, NULL);
	if (!part) return;
	v = GetControlValue(c);
	if (c == gChime) {
		v = v <= gChimeCount ? v : 0;
		if (v != gSet.chime) {
			gSet.chime = v;
			LinkControl(kSetChimeCall, v);
		}
	} else if (c == gPlay) {
		LinkControl(kPlayChimeCall, gSet.chime);
	} else if (c == gPassOff) {
		TurnPassOff();
	} else if (c == gDim) {
		SetControlValue(c, !v);
		gSet.flags ^= kDimOn;
		LinkControl(kSetDimCall, !v);
	} else if (c == gFrom || c == gUntil) {
		short from = gFromTimes[GetControlValue(gFrom) - 1], until = gUntilTimes[GetControlValue(gUntil) - 1];
		if (from >= 0 && until >= 0 && (from != gSet.dimFrom || until != gSet.dimUntil)) {
			gSet.dimFrom = from;
			gSet.dimUntil = until;
			LinkControl2(kSetTimesCall, from, until);
		}
	}
	UpdateEnables(true);
}

/* ---------------------------------------------------------------- events */

static Boolean Poll(void)
{
	MiniState s;
	MiniSettings p;
	unsigned short n = 0;
	Boolean ok, footer;
	gLastPoll = TickCount();
	ok = LinkStatus(kStatusCall, &s, sizeof(s), NULL) == noErr && s.version == kLinkVersion &&
	     LinkStatus(kSettingsCall, &p, sizeof(p), &n) == noErr && p.version == kLinkVersion;
	if (ok && n < sizeof(p)) p.sunset = p.sunrise = -1;	/* a Mini from before sunset dimming */
	if (!ok) {
		if (gHaveState) {
			gHaveState = false;
			UpdateEnables(true);
			InvalRect(&gWin->portRect);	/* the rows' labels grey too */
		}
		return false;
	}
	if (!gHaveState) InvalRect(&gWin->portRect);	/* back: the labels too */
	footer = !gHaveState || ((s.flags ^ gState.flags) & kWiFi) || !SameBytes(s.ssid, gState.ssid, sizeof(s.ssid)) ||
	         !SameBytes(s.ip, gState.ip, sizeof(s.ip)) || !SameBytes(p.software, gSet.software, sizeof(p.software)) ||
	         !SameBytes(p.update, gSet.update, sizeof(p.update));
	if (p.zone != gSet.zone || !gHaveState) {
		gSet.zone = p.zone;
		ShowZone();
	}
	gState = s;
	gSet = p;
	gHaveState = true;
	{
		Boolean knew = gNameKnown;
		ReadName();
		if (knew != gNameKnown) InvalRect(&gWin->portRect);	/* the row greys or comes back */
	}
	if (ReadPass()) DrawPass(true);	/* set, or turned off, on the page meanwhile */
	ShowSettings();
	UpdateEnables(true);
	if (footer) DrawFooter();
	return true;
}

static void Activate(Boolean on)
{
	if (!on) TakeName(false);
	gActive = on;
	UpdateEnables(false);
	InvalRect(&gWin->portRect);
}

static void DoMenu(long choice)
{
	short menu = HiWord(choice), item = LoWord(choice);
	Str255 name;
	if (menu == kAppleMenu) {
		GetMenuItemText(GetMenuHandle(kAppleMenu), item, name);
		OpenDeskAcc(name);
	} else if (menu == kFileMenu) {
		if (item == kCloseItem || item == kQuitItem) gQuit = true;
	} else if (menu == kEditMenu) {
		if (!SystemEdit(item - 1) && gNameFocus) EditName(item);
	}
	HiliteMenu(0);
}

static void DoEvent(EventRecord *e)
{
	WindowPtr w;
	short part;
	switch (e->what) {
	case mouseDown:
		part = FindWindow(e->where, &w);
		if (part == inMenuBar) DoMenu(MenuSelect(e->where));
		else if (part == inSysWindow) SystemClick(e, w);
		else if (part == inDrag) DragWindow(w, e->where, &qd.screenBits.bounds);
		else if (part == inGoAway) {
			if (TrackGoAway(w, e->where)) gQuit = true;
		} else if (part == inContent) {
			if (w != FrontWindow()) SelectWindow(w);
			else Click(e->where);
		}
		break;
	case keyDown:
	case autoKey:
		if (e->modifiers & cmdKey) DoMenu(MenuKey(e->message & charCodeMask));
		else if (gNameFocus) NameKey(e->message & charCodeMask);
		break;
	case updateEvt:
		if ((WindowPtr)e->message == gWin) {
			BeginUpdate(gWin);
			DrawWindow();
			EndUpdate(gWin);
		}
		break;
	case activateEvt:
		if ((WindowPtr)e->message == gWin) Activate((e->modifiers & activeFlag) != 0);
		break;
	case osEvt:
		if (((e->message >> 24) & 0xFF) == suspendResumeMessage) Activate((e->message & resumeFlag) != 0);
		break;
	case kHighLevelEvent:
		AEProcessAppleEvent(e);
		break;
	}
}

static pascal OSErr Quit(const AppleEvent *e, AppleEvent *reply, long refCon)
{
	gQuit = true;
	return noErr;
}

static pascal OSErr Ignore(const AppleEvent *e, AppleEvent *reply, long refCon)
{
	return noErr;
}

int main(void)
{
	long appearance;
	EventRecord e;

	MaxApplZone();
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(NULL);
	InitCursor();
	FlushEvents(everyEvent, 0);

	AEInstallEventHandler(kCoreEventClass, kAEOpenApplication, NewAEEventHandlerUPP(Ignore), 0, false);
	AEInstallEventHandler(kCoreEventClass, kAEOpenDocuments, NewAEEventHandlerUPP(Ignore), 0, false);
	AEInstallEventHandler(kCoreEventClass, kAEPrintDocuments, NewAEEventHandlerUPP(Ignore), 0, false);
	AEInstallEventHandler(kCoreEventClass, kAEQuitApplication, NewAEEventHandlerUPP(Quit), 0, false);

	/* Its controls need Mac OS 8 */
	if (Gestalt('appr', &appearance) != noErr || !(appearance & 1)) {
		SysBeep(10);
		return 0;
	}
	SetupMenus();
	/* Each request to a Mac that isn't a Mini waits a second for nothing: ask
	 * once, and leave out the lists if nothing answers */
	{
		MiniState s;
		gLinkUp = OpenLink() == noErr && LinkStatus(kStatusCall, &s, sizeof(s), NULL) == noErr;
	}
	if (gLinkUp) LoadZones();
	BuildZoneMenus();
	MakeWindow();
	Poll();

	while (!gQuit) {
		if (WaitNextEvent(everyEvent, &e, 20, NULL)) DoEvent(&e);
		if (gNameFocus) {
			NameBack(true);
			TEIdle(gName);
			NameBack(false);
		}
		if (gActive && FrontWindow() == gWin) {
			Point pt;
			GetMouse(&pt);
			if (PtInRect(pt, &gNameBox) && NameLive()) SetCursor(*GetCursor(kIBeam));
			else SetCursor(&qd.arrow);
		}
		if (TickCount() - gLastPoll >= (gHaveState ? kPollTicks : kRetryTicks)) Poll();
	}
	TakeName(false);
	/* The modem port stays open: Maclock Status uses it too */
	return 0;
}
