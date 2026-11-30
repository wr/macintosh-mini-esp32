/*
 * MiniStatus.c - Maclock Status: the Mini's battery and Wi-Fi in the menu bar
 *
 * A system extension for Mac OS 8.1 on the Mini (not tried on other systems).
 * It draws a battery and a Wi-Fi fan to the left of the menu bar clock, and
 * clicking them opens a menu with the Mini's quick settings.
 *
 * The Mini answers on the Mac's modem port (../MiniLink.h): this asks for the
 * status every two seconds and sends the changes. On a Mac that isn't a Mini
 * nothing answers when it starts, and it closes the port and does nothing.
 *
 * Its Maclock Setup item opens the control panel (mac/MiniPanel).
 *
 * When the Mini asks for a restart (its left button, or Restart on its settings
 * page), this asks the Finder to restart, as Special > Restart does, so each
 * application quits and can ask to save.
 *
 * Mac OS has no way for an extension to add a menu bar item, so this does what
 * menu bar clocks did: it patches DrawMenuBar to draw itself after the menu bar,
 * patches MenuSelect to catch clicks on itself, and redraws from the event
 * filter (jGNEFilter) when what it shows changes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <Quickdraw.h>
#include <Menus.h>
#include <Windows.h>
#include <Resources.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Events.h>
#include <Devices.h>
#include <Processes.h>
#include <Traps.h>
#include <Gestalt.h>
#include <LowMem.h>
#include <Fonts.h>
#include <AppleEvents.h>
#include <Retro68Runtime.h>

#include "../MiniLink.h"

enum {
	kMenuID = 30512,	/* the pop-up menu; any ID no application uses */
	kChimeMenuID = 233,	/* its submenu; submenu IDs must be below 236 */
	kHelpMenuID = -16490,	/* kHMHelpMenuID */
	kClockRoom = 56,	/* the menu bar clock's space, left of the Application menu */
	kPad = 6,
	kCheckTicks = 30,	/* how often the event filter looks */
	kPollTicks = 120,	/* how often it asks the Mini */
	kRetryTicks = 1200,	/* how often after it stopped answering */
	kHelloTicks = 180,	/* how long the first answer may take: on the Pi a program starts */
	kFinderTries = 30,	/* events in the Finder to keep asking it to restart */
	kRestartTicks = 1200,	/* how long a restart waits for the Finder: the Mini's 20 s */

	/* Not in Multiversal Interfaces */
	kOnSystemDisk = -32768,
	kFinderSuite = 0x666E6472,	/* 'fndr' */
	kFinderRestart = 0x72657374,	/* 'rest' */
	kFinderCreator = 0x4D414353,	/* 'MACS' */
	kDontCreateFolder = 0,
	launchNoFileFlags = 0x0800
};

typedef pascal void (*DrawMenuBarProc)(void);
typedef pascal long (*MenuSelectProc)(Point);

static DrawMenuBarProc gOldDrawMenuBar;
static MenuSelectProc gOldMenuSelect;
long gOldGNE;	/* used from the assembly below */

static MiniState gState, gDrawn;
static unsigned char gChimeNames[512];	/* count, then Pascal strings */
static short gMenuID, gChimeMenuID;

static Rect gRect;	/* where it was last drawn */
static Point gProbe;	/* a pixel it drew dark, to see whether it's still there */
static Boolean gShown, gBusy, gPending;
static RgnHandle gSavedClip;	/* in the system heap, made once */
static unsigned long gLastCheck, gLastPoll;
static Boolean gAnswering = true;

/* 15 x 11, one bit a pixel: the dot, then the arcs from the inside out */
static const unsigned short kWiFiBits[4][11] = {
	{0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0380, 0x0380},
	{0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x07C0, 0x0FE0, 0x0000, 0x0000, 0x0000},
	{0x0000, 0x0000, 0x0000, 0x07C0, 0x1FF0, 0x3018, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000},
	{0x0FE0, 0x3FF8, 0x600C, 0xC006, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000},
};

/* Mac OS 8.1's Platinum menu bar, from screenshots: a white top row, grey, a
 * darker row, then the black line. A pulled-down title is blue, lighter at the
 * top and darker at the bottom. Missing signal is drawn faint. */
static const RGBColor kBarColor = {0xDDDD, 0xDDDD, 0xDDDD};
static const RGBColor kHiliteTop = {0x9999, 0x9999, 0xDDDD};
static const RGBColor kHiliteColor = {0x4949, 0x4848, 0xBBBB};
static const RGBColor kHiliteBottom = {0x0000, 0x0000, 0xBBBB};
static const RGBColor kBlack = {0, 0, 0};
static const RGBColor kWhite = {0xFFFF, 0xFFFF, 0xFFFF};
static const RGBColor kFaint = {0x9999, 0x9999, 0x9999};

/* ---------------------------------------------------------------- the Mini */

static Boolean gHasProcessMgr;

/* Each status request also tells the Mini this can restart Mac OS, and how
 * much of Mac OS's memory is in use (all of it and what's free, in 64 KB
 * units). Only with the Process Manager running: before, there are no
 * applications' memory to count. */
static Boolean ReadState(void)
{
	MiniState s;
	unsigned short n = 0;
	short all = 0, free = 0;
	long ram;
	if (gHasProcessMgr && Gestalt(gestaltPhysicalRAMSize, &ram) == noErr) {
		all = (short)(ram >> kMemoryUnit);
		free = (short)(TempFreeMem() >> kMemoryUnit);
	}
	gAnswering = LinkAsk(kStatusCall, kCanRestart, all, free, &s, sizeof(s), &n, kLinkTicks) == noErr && n &&
	             s.version == kLinkVersion;
	if (gAnswering) gState = s;
	return gAnswering;
}

/* GetFrontProcess isn't in Multiversal Interfaces */
pascal OSErr GetFrontProcess(ProcessSerialNumber *psn) M68K_INLINE(0x70FF, 0x2F00, 0x3F3C, 0x0039, 0xA88F);

static ProcPtr GetToolTrap(short trap);
static void SetToolTrap(ProcPtr p, short trap);

/* The event filter runs in background processes too, faceless ones among
 * them with no QuickDraw of their own: only the front application draws or
 * opens the menu. The Process Manager starts after the extensions have
 * loaded, so it's looked for here rather than at start-up. */
static Boolean InFront(void)
{
	ProcessSerialNumber current, front;
	Boolean same = false;
	if (!gHasProcessMgr) gHasProcessMgr = GetToolTrap(0xA88F) != GetToolTrap(0xA89F);	/* _OSDispatch, _Unimplemented */
	if (!gHasProcessMgr) return true;
	if (GetCurrentProcess(&current) != noErr || GetFrontProcess(&front) != noErr) return false;
	return SameProcess(&current, &front, &same) == noErr && same;
}

/* ---------------------------------------------------------------- restarting */

static Boolean gRestartWanted;
static short gRestartTries;
static unsigned long gRestartAt;
static ProcessSerialNumber gFinder;

/* Tell the Mini: restarting or not, and if not, the error and which step had
 * it, for its log */
static void RestartAnswer(Boolean ok, OSErr err, short step)
{
	short result = 0;
	unsigned short n = 0;
	LinkAsk(kRestartingCall, ok, err, step, &result, sizeof(result), &n, kLinkTicks);
}

static Boolean FindFinder(ProcessSerialNumber *psn)
{
	ProcessInfoRec info;
	Str31 name;
	FSSpec spec;
	psn->highLongOfPSN = 0;
	psn->lowLongOfPSN = kNoProcess;
	while (GetNextProcess(psn) == noErr) {
		info = (ProcessInfoRec){0};
		info.processInfoLength = sizeof(info);
		info.processName = name;
		info.processAppSpec = &spec;
		if (GetProcessInformation(psn, &info) == noErr && info.processSignature == kFinderCreator) return true;
	}
	return false;
}

/* The Finder's Restart, which asks each application to quit, as Special >
 * Restart does */
static OSErr SendRestart(void)
{
	OSType finder = kFinderCreator;
	AEAddressDesc target;
	AppleEvent event, reply = {typeNull, NULL};
	THz zone = GetZone();
	OSErr err;

	/* In the system heap, as for the menu: this runs inside the Finder's
	 * event call */
	SetZone(LMGetSysZone());
	err = AECreateDesc(typeApplSignature, &finder, sizeof(finder), &target);
	if (!err) {
		err = AECreateAppleEvent(kFinderSuite, kFinderRestart, &target, kAutoGenerateReturnID, kAnyTransactionID, &event);
		AEDisposeDesc(&target);
	}
	if (!err) {
		err = AESend(&event, &reply, kAENoReply | kAECanInteract, kAENormalPriority, kAEDefaultTimeout, NULL, NULL);
		AEDisposeDesc(&event);
	}
	SetZone(zone);
	return err;
}

/* The Mini asked for a restart (its left button, or Restart on its settings
 * page). Special > Restart is chosen in the Finder, and that matters: asked
 * from another application, the Finder's Restart stops after the first
 * application's "Save changes?" whatever the answer, and the next one only
 * gets "you have already chosen Shut Down or Restart". So bring the Finder
 * forward and ask it from there (StepRestart). It comes forward at once, or,
 * with a dialog open, once that's closed; after 20 s the restart is dropped, as
 * the Mini drops it. The Mini hears now that Mac OS will restart, or that it
 * can't, and then restarts at once. */
static void StartRestart(void)
{
	OSErr err = procNotFound;
	if (gHasProcessMgr && FindFinder(&gFinder)) err = SetFrontProcess(&gFinder);	/* nothing happens if it's in front */
	gRestartWanted = err == noErr;
	gRestartTries = 0;
	gRestartAt = TickCount();
	RestartAnswer(gRestartWanted, err, 1);
}

/* From the event filter in any application: once the Finder is in front and
 * it's the Finder's turn */
static void StepRestart(void)
{
	ProcessSerialNumber current, front;
	Boolean finder = false, inFront = false;
	if (TickCount() - gRestartAt > kRestartTicks) {
		gRestartWanted = false;
		return;
	}
	if (GetCurrentProcess(&current) != noErr || SameProcess(&current, &gFinder, &finder) != noErr || !finder) return;
	if (GetFrontProcess(&front) != noErr || SameProcess(&front, &gFinder, &inFront) != noErr || !inFront) return;
	if (SendRestart() == noErr || ++gRestartTries >= kFinderTries) gRestartWanted = false;
}

/* 0 to 3 arcs, by signal strength */
static short Bars(void)
{
	if (!(gState.flags & kWiFi)) return 0;
	return gState.rssi >= -60 ? 3 : gState.rssi >= -70 ? 2 : gState.rssi >= -80 ? 1 : 0;
}

/* ---------------------------------------------------------------- strings */

static void PCat(unsigned char *dst, const unsigned char *src)
{
	short n = src[0];
	if (dst[0] + n > 255) n = 255 - dst[0];
	BlockMoveData(src + 1, dst + 1 + dst[0], n);
	dst[0] += n;
}

static void PCatNum(unsigned char *dst, short n)
{
	unsigned char digits[8];
	short i = 0;
	if (n < 0) n = 0;
	do {
		digits[i++] = '0' + n % 10;
		n /= 10;
	} while (n && i < 6);
	while (i && dst[0] < 255) dst[++dst[0]] = digits[--i];
}

static void PercentText(unsigned char *s)
{
	s[0] = 0;
	PCatNum(s, gState.battery);
	PCat(s, "\p%");
}

/* ---------------------------------------------------------------- where it goes */

/* The menu list and window list belong to whichever application is current,
 * and one that is quitting may already have freed them: don't follow a pointer
 * that can't be one. */
static Boolean GoodPtr(const void *p)
{
	unsigned long a = (unsigned long)p;
	return a >= 0x1000 && !(a & 1);
}

static Boolean GoodHandle(Handle h)
{
	return GoodPtr(h) && GoodPtr(*h);
}

static short ItemWidth(void)
{
	unsigned char s[8];
	short w = kPad + 15 + kPad;
	if (gState.flags & kHasBattery) {
		PercentText(s);
		w += 20 + 3 + StringWidth(s) + 9;
	}
	return w;
}

/* The menu bar's layout, from the current menu list: the system menus at the
 * right (the Application menu, maybe Keyboard) and the clock's space to their
 * left; nothing is drawn if the application's own menus reach that far. Help
 * is a system menu too, but since Mac OS 8 it sits after the application's.
 * Call with the Window Manager port current, in the system font. */
static Boolean FindRect(Rect *r)
{
	CGrafPtr wm;
	Handle list = LMGetMenuList();
	short barHeight = LMGetMBarHeight(), screenRight, right, appRight = 0, off, lastMenu;
	if (barHeight <= 0 || !GoodHandle(list)) return false;
	GetCWMgrPort(&wm);
	screenRight = wm->portRect.right;
	right = screenRight;
	lastMenu = *(short *)*list;
	if (lastMenu < 0 || lastMenu > 6 * 128) return false;
	for (off = 6; off <= lastMenu; off += 6) {
		MenuHandle mh = *(MenuHandle *)(*list + off);
		short left = *(short *)(*list + off + 4), titleRight;
		unsigned char *title;
		if (!GoodHandle((Handle)mh)) continue;
		title = (**mh).menuData;
		if ((**mh).menuID < 0 && (**mh).menuID != kHelpMenuID && left > screenRight / 2) {
			if (left < right) right = left;
			continue;
		}
		/* An icon title (Apple menu, others) is 0x01 then a handle */
		titleRight = left + (title[0] == 5 && title[1] == 1 ? 16 : StringWidth(title)) + 12;
		if (titleRight > appRight) appRight = titleRight;
	}
	r->top = 0;
	r->bottom = barHeight - 1;
	r->right = right - kClockRoom;
	r->left = r->right - ItemWidth();
	return r->left >= appRight;
}

/* A window over the menu bar (a screen saver, a full-screen game) wins. */
static Boolean Covered(const Rect *r)
{
	WindowPeek w;
	short n = 0;
	for (w = LMGetWindowList(); w; w = w->nextWindow) {
		Rect common;
		if (!GoodPtr(w) || ++n > 200) return true;
		if (w->visible && GoodHandle((Handle)w->strucRgn) && SectRect(&(**w->strucRgn).rgnBBox, r, &common))
			return true;
	}
	return false;
}

/* ---------------------------------------------------------------- drawing */

/* The bar's background over r, which covers it down to, not including, its
 * black line. Normally it's copied from the column just left of r, so it
 * matches the bar exactly: in 256 colours the bar's darker bottom row is a
 * grey that asking for its colour doesn't get. Highlighted, it's blue. */
static void PaintBar(const Rect *r, Boolean hilite)
{
	CGrafPtr wm;
	BitMap *screen;
	Rect band = *r;
	if (!hilite) {
		GetCWMgrPort(&wm);
		screen = (BitMap *)&((GrafPtr)wm)->portBits;
		band.left = r->left - 1;
		band.right = r->left;
		RGBForeColor((RGBColor *)&kBlack);	/* or CopyBits tints what it copies */
		RGBBackColor((RGBColor *)&kWhite);
		CopyBits(screen, screen, &band, r, srcCopy, NULL);
		return;
	}
	band.bottom = r->top + 1;
	RGBForeColor((RGBColor *)&kHiliteTop);
	PaintRect(&band);
	band.top = r->top + 1;
	band.bottom = r->bottom - 1;
	RGBForeColor((RGBColor *)&kHiliteColor);
	PaintRect(&band);
	band.top = r->bottom - 1;
	band.bottom = r->bottom;
	RGBForeColor((RGBColor *)&kHiliteBottom);
	PaintRect(&band);
}

static void DrawLine(short h1, short v1, short h2, short v2)
{
	MoveTo(h1, v1);
	LineTo(h2, v2);
}

static void DrawItem(const Rect *r, Boolean hilite)
{
	CGrafPtr wm;
	short barHeight = LMGetMBarHeight(), mid = barHeight / 2, x = r->left + kPad, fill, baseline, i, bars = Bars();
	short top = mid - 5, bottom = mid + 4;
	const RGBColor *ink = hilite ? &kWhite : &kBlack, *faint = hilite ? &kHiliteTop : &kFaint;
	Rect nub, level, dst, src;
	unsigned char pct[8];
	FontInfo fi;
	BitMap bits;

	GetCWMgrPort(&wm);
	PaintBar(r, hilite);
	RGBForeColor((RGBColor *)ink);
	RGBBackColor((RGBColor *)(hilite ? &kHiliteColor : &kBarColor));

	if (gState.flags & kHasBattery) {
		/* A 17 x 10 body with its corner pixels left out, a nub, and the
		 * charge inside */
		DrawLine(x + 1, top, x + 15, top);
		DrawLine(x + 1, bottom, x + 15, bottom);
		DrawLine(x, top + 1, x, bottom - 1);
		DrawLine(x + 16, top + 1, x + 16, bottom - 1);
		SetRect(&nub, x + 17, mid - 2, x + 19, mid + 2);
		PaintRect(&nub);
		fill = (13 * gState.battery + 50) / 100;
		if (fill < 1) fill = 1;
		if (fill > 13) fill = 13;
		SetRect(&level, x + 2, mid - 3, x + 2 + fill, mid + 3);
		PaintRect(&level);
		gProbe.h = x;
		gProbe.v = mid;
		x += 20 + 3;

		PercentText(pct);
		GetFontInfo(&fi);
		baseline = (barHeight - (fi.ascent + fi.descent)) / 2 + fi.ascent;
		MoveTo(x, baseline);
		DrawString(pct);
		x += StringWidth(pct) + 9;
	} else {
		gProbe.h = x + 7;	/* the Wi-Fi dot */
		gProbe.v = mid + 3;
	}

	/* The dot, then an arc for each bar of signal; the rest faint. Centred on
	 * the text: the top arc a row above its capitals, the dot a row below. */
	bits.rowBytes = 2;
	SetRect(&bits.bounds, 0, 0, 15, 11);
	src = bits.bounds;
	SetRect(&dst, x, mid - 6, x + 15, mid + 5);
	for (i = 0; i < 4; i++) {
		RGBForeColor((RGBColor *)((gState.flags & kWiFi) && i <= bars ? ink : faint));
		bits.baseAddr = (Ptr)kWiFiBits[i];
		CopyBits(&bits, (BitMap *)&((GrafPtr)wm)->portBits, &src, &dst, srcOr, NULL);
	}

	gDrawn = gState;
}

/* Draw it where it belongs now, with the port and its settings put back after. */
static void DrawStatus(Boolean hilite)
{
	GrafPtr savedPort;
	CGrafPtr wm;
	PenState pen;
	RGBColor fg, bg;
	short font, size, mode;
	Style face;
	RgnHandle clip = gSavedClip;
	Rect r, old;
	Boolean wasShown;

	/* Nothing here allocates in the current heap: this runs inside any
	 * application, including one whose heap is being torn down as it quits. */
	GetPort(&savedPort);
	GetCWMgrPort(&wm);
	SetPort((GrafPtr)wm);
	GetPenState(&pen);
	GetForeColor(&fg);
	GetBackColor(&bg);
	font = wm->txFont;
	size = wm->txSize;
	face = wm->txFace;
	mode = wm->txMode;
	if (clip) GetClip(clip);

	PenNormal();
	TextFont(systemFont);
	TextSize(0);
	TextFace(0);
	TextMode(srcOr);

	wasShown = gShown;
	old = gRect;
	gShown = FindRect(&r) && !Covered(&r);
	if (gShown) {
		/* Narrower than before (99% after 100%): clear what's left of the old one */
		if (wasShown && old.left < r.left && old.right == r.right) {
			old.right = r.left;
			ClipRect(&old);
			PaintBar(&old, false);
		}
		gRect = r;
		ClipRect(&r);
		DrawItem(&r, hilite);
	}

	if (clip) SetClip(clip);
	RGBForeColor(&fg);
	RGBBackColor(&bg);
	SetPenState(&pen);
	TextFont(font);
	TextSize(size);
	TextFace(face);
	TextMode(mode);
	SetPort(savedPort);
}

/* Still on screen? Something the menu bar repaints has wiped it if the pixel
 * it drew dark is back to the bar's grey. */
static Boolean StillDrawn(void)
{
	GrafPtr savedPort;
	CGrafPtr wm;
	RGBColor c;
	GetPort(&savedPort);
	GetCWMgrPort(&wm);
	SetPort((GrafPtr)wm);
	GetCPixel(gProbe.h, gProbe.v, &c);
	SetPort(savedPort);
	return c.red < 0xC000 || c.green < 0xC000 || c.blue < 0xC000;
}

/* ---------------------------------------------------------------- the menu */

static short ChimeCount(void)
{
	return gChimeNames[0] < gState.chimeCount ? gChimeNames[0] : gState.chimeCount;
}

/* The Maclock Setup control panel, in the Control Panels folder under any name */
static Boolean FindPanel(FSSpec *spec)
{
	short vRef, i;
	long dirID;
	CInfoPBRec pb;
	Str63 name;
	if (FindFolder(kOnSystemDisk, kControlPanelFolderType, kDontCreateFolder, &vRef, &dirID) != noErr) return false;
	for (i = 1;; i++) {
		pb = (CInfoPBRec){0};
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = vRef;
		pb.hFileInfo.ioDirID = dirID;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb) != noErr) return false;
		if (!(pb.hFileInfo.ioFlAttrib & ioDirMask) && pb.hFileInfo.ioFlFndrInfo.fdType == kPanelType &&
		    pb.hFileInfo.ioFlFndrInfo.fdCreator == kPanelCreator)
			return FSMakeFSSpec(vRef, dirID, name, spec) == noErr;
	}
}

/* Bring it to the front, or start it */
static void OpenPanel(void)
{
	ProcessSerialNumber psn = {0, kNoProcess};
	ProcessInfoRec info;
	LaunchParamBlockRec launch;
	FSSpec spec;
	while (GetNextProcess(&psn) == noErr) {
		info = (ProcessInfoRec){0};
		info.processInfoLength = sizeof(info);
		if (GetProcessInformation(&psn, &info) == noErr && info.processSignature == kPanelCreator) {
			SetFrontProcess(&psn);
			return;
		}
	}
	if (!FindPanel(&spec)) {
		SysBeep(10);
		return;
	}
	launch = (LaunchParamBlockRec){0};
	launch.launchBlockID = extendedBlock;
	launch.launchEPBLength = extendedBlockLen;
	launch.launchControlFlags = launchContinue | launchNoFileFlags;
	launch.launchAppSpec = &spec;
	if (LaunchApplication(&launch) != noErr) SysBeep(10);
}

static MenuHandle BuildMenus(MenuHandle *chimes)
{
	MenuHandle m = NewMenu(gMenuID, "\p"), c = NewMenu(gChimeMenuID, "\p");
	unsigned char s[64], *name = gChimeNames + 1;
	short i, item = 0, count = ChimeCount();
	if (!m || !c) {
		if (m) DisposeMenu(m);
		if (c) DisposeMenu(c);
		return NULL;
	}
	/* Items are added as "x" and then named, so a "%" or "(" in a name stays text */
	if (gState.flags & kHasBattery) {
		s[0] = 0;
		PCat(s, "\pBattery: ");
		PCatNum(s, gState.battery);
		PCat(s, gState.flags & kCharging ? "\p%, charging" : "\p%");
		AppendMenu(m, "\px");
		SetMenuItemText(m, ++item, s);
		DisableItem(m, item);
	}
	s[0] = 0;
	PCat(s, "\pWi-Fi: ");
	if (!(gState.flags & kWiFi)) PCat(s, "\pnot connected");
	else PCat(s, gState.ssid[0] ? gState.ssid : (unsigned char *)"\pconnected");
	AppendMenu(m, "\px");
	SetMenuItemText(m, ++item, s);
	DisableItem(m, item);
	AppendMenu(m, "\p(-");
	item++;
	AppendMenu(m, "\pStartup Chime");
	SetItemCmd(m, ++item, 0x1B);	/* hMenuCmd: a submenu */
	SetItemMark(m, item, gChimeMenuID);
	if (!count) DisableItem(m, item);
	AppendMenu(m, "\pDim the Screen at Night");
	CheckItem(m, ++item, (gState.flags & kDimOn) != 0);
	AppendMenu(m, "\p(-");
	AppendMenu(m, "\pMaclock Setup\xC9");

	for (i = 1; i <= count; i++) {
		AppendMenu(c, "\px");
		SetMenuItemText(c, i, name);
		name += name[0] + 1;
	}
	AppendMenu(c, "\p(-");
	AppendMenu(c, "\pNone");
	CheckItem(c, gState.chime ? gState.chime : count + 2, true);
	*chimes = c;
	return m;
}

static void DoMenu(void)
{
	MenuHandle m, c;
	ProcPtr current;
	long choice;
	unsigned long start;
	short item, first, count;
	THz zone = GetZone();

	ReadState();
	first = gState.flags & kHasBattery ? 1 : 0;
	count = ChimeCount();
	/* The menu list is the application's: use IDs it doesn't */
	for (gMenuID = kMenuID; GetMenuHandle(gMenuID) && gMenuID > kMenuID - 50; gMenuID--) {}
	for (gChimeMenuID = kChimeMenuID; GetMenuHandle(gChimeMenuID) && gChimeMenuID > 1; gChimeMenuID--) {}
	if (GetMenuHandle(gMenuID) || GetMenuHandle(gChimeMenuID)) return;
	/* In the system heap: this runs inside the application's GetNextEvent,
	 * where it doesn't expect its own heap to move */
	SetZone(LMGetSysZone());
	m = BuildMenus(&c);
	SetZone(zone);
	if (!m) return;
	InsertMenu(c, -1);	/* hierMenu */
	InsertMenu(m, -1);
	DrawStatus(true);
	/* Like the menu bar's own menus: a quick click on it leaves the menu open
	 * until the next click, and a press can drag down into it. A pop-up opened
	 * with the button still down closes when it comes up, so wait a moment
	 * for a click to finish first. */
	start = TickCount();
	while (Button()) {
		if (!PtInRect(*(Point *)0x0830, &gRect)) break;	/* Mouse: dragging into the menu */
		if (TickCount() - start > *(unsigned long *)0x02F0) break;	/* DoubleTime: a long press */
	}
	/* In case PopUpMenuSelect goes through the MenuSelect trap (and the system's
	 * patches on it look at who called): take this patch out of the way while
	 * it runs, then put back exactly what was there (another extension may have
	 * patched it since). Added while the menu didn't track; whether it's still
	 * needed now that the menu opens outside MenuSelect isn't tested. */
	current = GetToolTrap(_MenuSelect);
	SetToolTrap((ProcPtr)gOldMenuSelect, _MenuSelect);
	choice = PopUpMenuSelect(m, gRect.bottom + 1, gRect.left, 1);
	SetToolTrap(current, _MenuSelect);
	DrawStatus(false);
	DeleteMenu(gMenuID);
	DeleteMenu(gChimeMenuID);
	DisposeMenu(m);
	DisposeMenu(c);

	item = LoWord(choice);
	/* Battery (when there is one), Wi-Fi, -, Startup Chime, Dim, -, Maclock Setup */
	if (HiWord(choice) == gMenuID && item == first + 6) OpenPanel();
	else if (!gAnswering) return;	/* each request would wait a second for nothing */
	else if (HiWord(choice) == gMenuID) {
		if (item == first + 4) LinkControl(kSetDimCall, !(gState.flags & kDimOn));
	} else if (HiWord(choice) == gChimeMenuID) {
		if (item <= count) LinkControl(kSetChimeCall, item);
		else if (item == count + 2) LinkControl(kSetChimeCall, 0);
	}
	ReadState();
}

/* ---------------------------------------------------------------- patches */

static pascal void MyDrawMenuBar(void)
{
	gOldDrawMenuBar();
	if (!gBusy) DrawStatus(false);
}

/* A click on it: the menu opens at the application's next event, once the
 * system's own MenuSelect has finished (a pop-up opened from inside MenuSelect
 * shows, but its items don't follow the pointer). */
static pascal long MyMenuSelect(Point where)
{
	if (!gBusy && gShown && PtInRect(where, &gRect)) {
		gPending = true;
		DrawStatus(true);
		return 0;
	}
	return gOldMenuSelect(where);
}

/* Called after every GetNextEvent and WaitNextEvent, in whichever application
 * asked for the event. */
__attribute__((used)) void GNEHook(void)
{
	unsigned long now;
	Boolean changed = false;
	if (gBusy) return;
	/* Before the front check, which StepRestart makes its own way */
	if (gRestartWanted) {
		gBusy = true;
		StepRestart();
		gBusy = false;
	}
	if (!InFront()) return;
	gBusy = true;
	if (gPending) {
		gPending = false;
		DoMenu();
		gBusy = false;
		return;
	}
	now = TickCount();
	if (now - gLastPoll >= (gAnswering ? kPollTicks : kRetryTicks)) {
		gLastPoll = now;
		changed = ReadState() && (gState.flags != gDrawn.flags || gState.battery != gDrawn.battery ||
		                          gState.rssi != gDrawn.rssi);
		if (gAnswering && (gState.flags & kRestartAsked)) StartRestart();	/* again if asked again */
	}
	if (changed || now - gLastCheck >= kCheckTicks) {
		gLastCheck = now;
		if (changed || !gShown || !StillDrawn()) DrawStatus(false);
	}
	gBusy = false;
}

/* The filter must keep every register, then go on to the filter it replaced. */
void MyGNEFilter(void);
__asm__(
	"	.text\n"
	"	.globl MyGNEFilter\n"
	"MyGNEFilter:\n"
	"	movem.l %d0-%d2/%a0-%a1, -(%sp)\n"
	"	jsr GNEHook\n"
	"	movem.l (%sp)+, %d0-%d2/%a0-%a1\n"
	"	tst.l gOldGNE\n"
	"	beq.s 1f\n"
	"	move.l gOldGNE, -(%sp)\n"
	"1:	rts\n");

/* ---------------------------------------------------------------- start-up */

/* Restart in Basilisk II keeps the Mac's memory, and Mac OS starting again
 * can call the event filter before it sets that up afresh: unhook it, so it
 * doesn't run this code's old copy, and close the modem port. */
static pascal void ShutDown(void)
{
	gBusy = true;
	if (*(long *)0x029A == (long)MyGNEFilter) *(long *)0x029A = gOldGNE;
	CloseLink();
}

/* _GetToolTrapAddress and _SetToolTrapAddress: trap number in D0, address in A0 */
static ProcPtr GetToolTrap(short trap)
{
	register long d0 __asm__("d0") = trap;
	register ProcPtr a0 __asm__("a0");
	__asm__ volatile(".short 0xA746" : "=r"(a0), "+r"(d0) : : "d1", "d2", "a1", "cc", "memory");
	return a0;
}

static void SetToolTrap(ProcPtr p, short trap)
{
	register long d0 __asm__("d0") = trap;
	register ProcPtr a0 __asm__("a0") = p;
	__asm__ volatile(".short 0xA647" : "+r"(d0), "+r"(a0) : : "d1", "d2", "a1", "cc", "memory");
}

void _start(void)
{
	THz savedZone = GetZone();
	Handle self;

	/* Anything allocated now has to outlive the start-up sequence */
	SetZone(LMGetSysZone());
	RETRO68_RELOCATE();

	/* Not a Mini, or one too old to answer: let go of the port and stay out of the way */
	if (OpenLink() != noErr) {
		SetZone(savedZone);
		return;
	}
	{
		unsigned short n;
		MiniState s;
		if (LinkAsk(kStatusCall, 0, 0, 0, &s, sizeof(s), &n, kHelloTicks) != noErr || n < sizeof(s) ||
		    s.version != kLinkVersion) {
			CloseLink();
			SetZone(savedZone);
			return;
		}
		gState = s;
	}
	if (LinkStatus(kChimesCall, gChimeNames, sizeof(gChimeNames), NULL) != noErr) gChimeNames[0] = 0;

	gSavedClip = NewRgn();
	if (!gSavedClip) {
		SetZone(savedZone);
		return;
	}

	/* Keep this code in memory after the extension's file closes */
	self = Get1Resource('INIT', 128);
	if (self) {
		HLock(self);
		DetachResource(self);
	}

	gLastCheck = gLastPoll = TickCount();
	gOldDrawMenuBar = (DrawMenuBarProc)GetToolTrap(_DrawMenuBar);
	SetToolTrap((ProcPtr)MyDrawMenuBar, _DrawMenuBar);
	gOldMenuSelect = (MenuSelectProc)GetToolTrap(_MenuSelect);
	SetToolTrap((ProcPtr)MyMenuSelect, _MenuSelect);
	gOldGNE = *(long *)0x029A;
	*(long *)0x029A = (long)MyGNEFilter;
	ShutDwnInstall((ProcPtr)ShutDown, sdOnRestartOrPower);

	SetZone(savedZone);
}
