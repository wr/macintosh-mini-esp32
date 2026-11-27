/*
 * MiniStatus.c - the Macintosh Mini's battery and Wi-Fi in the Mac OS menu bar
 *
 * A system extension for Mac OS 8.1 on the Mini (not tried on other systems).
 * It draws a battery and a Wi-Fi fan to the left of the menu bar clock, and
 * clicking them opens a menu with the Mini's quick settings.
 *
 * Prototype: the data is made up (the battery drains 1% every two minutes) and
 * choices change only what the menu shows.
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
#include <Traps.h>
#include <LowMem.h>
#include <Fonts.h>
#include <Retro68Runtime.h>

enum {
	kMenuID = 30512,	/* the pop-up menu; any ID no application uses */
	kChimeMenuID = 233,	/* its submenu; submenu IDs must be below 236 */
	kHelpMenuID = -16490,	/* kHMHelpMenuID */
	kClockRoom = 56,	/* the menu bar clock's space, left of the Application menu */
	kPad = 6,
	kCheckTicks = 30,	/* how often the event filter looks */
	kDrainTicks = 120 * 60
};

typedef pascal void (*DrawMenuBarProc)(void);
typedef pascal long (*MenuSelectProc)(Point);

static DrawMenuBarProc gOldDrawMenuBar;
static MenuSelectProc gOldMenuSelect;
long gOldGNE;	/* used from the assembly below */

static Rect gRect;	/* where it was last drawn */
static Boolean gShown, gBusy, gPending;
static RgnHandle gSavedClip;	/* in the system heap, made once */
static unsigned long gLastCheck, gLastDrain;

/* Made-up data */
static short gBattery = 82;
static Boolean gCharging = false;
static short gChime = 2;	/* item in the chime menu; 10 = None */
static Boolean gDim = true;
static short gDrawnBattery = -1;

static const unsigned char *const kChimes[] = {
	"\pMacintosh I (1984)", "\pMacintosh II (1987)", "\pMacintosh LC (1990)", "\pQuadra (1991)",
	"\pQuadra AV (1993)", "\pPower Mac (1994)", "\pPower Mac PCI", "\pTwentieth Anniversary (1997)",
};
#define CHIME_COUNT (sizeof(kChimes) / sizeof(kChimes[0]))

/* 15 x 11, one bit a pixel */
static const unsigned short kWiFiBits[11] = {
	0x0FE0, 0x3FF8, 0x600C, 0xC7C6, 0x1FF0, 0x3018, 0x07C0, 0x0FE0, 0x0000, 0x0380, 0x0380,
};

/* Mac OS 8.1's Platinum menu bar, from screenshots: a white top row, grey, a
 * darker row, then the black line. A pulled-down title is blue, lighter at the
 * top and darker at the bottom. */
static const RGBColor kBarColor = {0xDDDD, 0xDDDD, 0xDDDD};
static const RGBColor kHiliteTop = {0x9999, 0x9999, 0xDDDD};
static const RGBColor kHiliteColor = {0x4949, 0x4848, 0xBBBB};
static const RGBColor kHiliteBottom = {0x0000, 0x0000, 0xBBBB};
static const RGBColor kBlack = {0, 0, 0};
static const RGBColor kWhite = {0xFFFF, 0xFFFF, 0xFFFF};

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
	do {
		digits[i++] = '0' + n % 10;
		n /= 10;
	} while (n && i < 6);
	while (i && dst[0] < 255) dst[++dst[0]] = digits[--i];
}

static void PercentText(unsigned char *s)
{
	s[0] = 0;
	PCatNum(s, gBattery);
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
	PercentText(s);
	return kPad + 20 + 3 + StringWidth(s) + 9 + 15 + kPad;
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

static void DrawItem(const Rect *r, Boolean hilite)
{
	CGrafPtr wm;
	short barHeight = LMGetMBarHeight(), mid = barHeight / 2, x = r->left + kPad, fill, baseline;
	Rect body, nub, level, dst, src, band;
	unsigned char pct[8];
	FontInfo fi;
	BitMap bits;

	/* r covers the bar down to, not including, its black line */
	GetCWMgrPort(&wm);
	band = *r;
	band.top = r->top + 1;
	band.bottom = r->bottom - 1;
	RGBForeColor((RGBColor *)(hilite ? &kHiliteColor : &kBarColor));
	PaintRect(&band);
	if (hilite) {
		band.top = r->top;
		band.bottom = r->top + 1;
		RGBForeColor((RGBColor *)&kHiliteTop);
		PaintRect(&band);
		band.top = r->bottom - 1;
		band.bottom = r->bottom;
		RGBForeColor((RGBColor *)&kHiliteBottom);
		PaintRect(&band);
	}
	RGBForeColor((RGBColor *)(hilite ? &kWhite : &kBlack));
	RGBBackColor((RGBColor *)(hilite ? &kHiliteColor : &kBarColor));

	/* Battery: a 17 x 10 body, a nub, and the charge inside */
	SetRect(&body, x, mid - 5, x + 17, mid + 5);
	FrameRect(&body);
	SetRect(&nub, x + 17, mid - 2, x + 19, mid + 2);
	PaintRect(&nub);
	fill = (13 * gBattery + 50) / 100;
	if (fill < 1) fill = 1;
	SetRect(&level, x + 2, mid - 3, x + 2 + fill, mid + 3);
	PaintRect(&level);
	x += 20 + 3;

	PercentText(pct);
	GetFontInfo(&fi);
	baseline = (barHeight - (fi.ascent + fi.descent)) / 2 + fi.ascent;
	MoveTo(x, baseline);
	DrawString(pct);
	x += StringWidth(pct) + 9;

	bits.baseAddr = (Ptr)kWiFiBits;
	bits.rowBytes = 2;
	SetRect(&bits.bounds, 0, 0, 15, 11);
	src = bits.bounds;
	SetRect(&dst, x, mid - 5, x + 15, mid + 6);
	CopyBits(&bits, (BitMap *)&((GrafPtr)wm)->portBits, &src, &dst, srcOr, NULL);

	gDrawnBattery = gBattery;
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
	Rect r;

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

	gShown = FindRect(&r) && !Covered(&r);
	if (gShown) {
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

/* Still on screen? Its battery outline's top-left pixel is black when it is. */
static Boolean StillDrawn(void)
{
	GrafPtr savedPort;
	CGrafPtr wm;
	RGBColor c;
	GetPort(&savedPort);
	GetCWMgrPort(&wm);
	SetPort((GrafPtr)wm);
	GetCPixel(gRect.left + kPad, LMGetMBarHeight() / 2 - 5, &c);
	SetPort(savedPort);
	return c.red < 0x4000 && c.green < 0x4000 && c.blue < 0x4000;
}

/* ---------------------------------------------------------------- the menu */

static ProcPtr GetToolTrap(short trap);
static void SetToolTrap(ProcPtr p, short trap);

static MenuHandle BuildMenus(MenuHandle *chimes)
{
	MenuHandle m = NewMenu(kMenuID, "\p"), c = NewMenu(kChimeMenuID, "\p");
	unsigned char s[64];
	short i;
	if (!m || !c) {
		if (m) DisposeMenu(m);
		if (c) DisposeMenu(c);
		return NULL;
	}
	/* Items are added as "x" and then named, so a "%" or "(" in a name stays text */
	s[0] = 0;
	PCat(s, "\pBattery: ");
	PCatNum(s, gBattery);
	PCat(s, gCharging ? "\p%, charging" : "\p%");
	AppendMenu(m, "\px");
	SetMenuItemText(m, 1, s);
	DisableItem(m, 1);
	AppendMenu(m, "\px");
	SetMenuItemText(m, 2, "\pWi-Fi: Home Network");
	DisableItem(m, 2);
	AppendMenu(m, "\p(-");
	AppendMenu(m, "\pStartup Chime");
	SetItemCmd(m, 4, 0x1B)	/* hMenuCmd: a submenu */;
	SetItemMark(m, 4, kChimeMenuID);
	AppendMenu(m, "\pDim the Screen at Night");
	CheckItem(m, 5, gDim);
	AppendMenu(m, "\p(-");
	AppendMenu(m, "\pMacintosh Mini Settings\xC9");

	for (i = 0; i < (short)CHIME_COUNT; i++) {
		AppendMenu(c, "\px");
		SetMenuItemText(c, i + 1, kChimes[i]);
	}
	AppendMenu(c, "\p(-");
	AppendMenu(c, "\pNone");
	CheckItem(c, gChime, true);
	*chimes = c;
	return m;
}

static void DoMenu(void)
{
	MenuHandle m, c;
	ProcPtr current;
	long choice;
	unsigned long start;
	THz zone = GetZone();
	/* In the system heap: this runs inside the application's GetNextEvent,
	 * where it doesn't expect its own heap to move */
	SetZone(LMGetSysZone());
	m = BuildMenus(&c);
	SetZone(zone);
	if (!m) return;
	InsertMenu(c, -1);	/* hierMenu */
	InsertMenu(m, -1);
	DrawStatus(true);
	/* In case PopUpMenuSelect goes through the MenuSelect trap (and the system's
	 * patches on it look at who called): take this patch out of the way while
	 * it runs, then put back exactly what was there (another extension may have
	 * patched it since). Added while the menu didn't track; whether it's still
	 * needed now that the menu opens outside MenuSelect isn't tested. */
	/* Like the menu bar's own menus: a quick click on it leaves the menu open
	 * until the next click, and a press can drag down into it. A pop-up opened
	 * with the button still down closes when it comes up, so wait a moment
	 * for a click to finish first. */
	start = TickCount();
	while (Button()) {
		if (!PtInRect(*(Point *)0x0830, &gRect)) break;	/* Mouse: dragging into the menu */
		if (TickCount() - start > *(unsigned long *)0x02F0) break;	/* DoubleTime: a long press */
	}
	current = GetToolTrap(_MenuSelect);
	SetToolTrap((ProcPtr)gOldMenuSelect, _MenuSelect);
	choice = PopUpMenuSelect(m, gRect.bottom + 1, gRect.left, 1);
	SetToolTrap(current, _MenuSelect);
	DrawStatus(false);
	DeleteMenu(kMenuID);
	DeleteMenu(kChimeMenuID);
	DisposeMenu(m);
	DisposeMenu(c);

	if (HiWord(choice) == kMenuID) {
		switch (LoWord(choice)) {
		case 5: gDim = !gDim; break;
		case 7: SysBeep(10); break;	/* the control panel isn't built yet */
		}
	} else if (HiWord(choice) == kChimeMenuID && LoWord(choice) != CHIME_COUNT + 1) {
		gChime = LoWord(choice);
	}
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
	if (gBusy) return;
	if (gPending) {
		gPending = false;
		gBusy = true;
		DoMenu();
		gBusy = false;
		return;
	}
	now = TickCount();
	if (now - gLastCheck < kCheckTicks) return;
	gLastCheck = now;
	if (now - gLastDrain >= kDrainTicks) {
		gLastDrain = now;
		if (gBattery > 5) gBattery--;
	}
	gBusy = true;
	if (!gShown || gBattery != gDrawnBattery || !StillDrawn()) DrawStatus(false);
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

	/* Keep this code in memory after the extension's file closes */
	self = Get1Resource('INIT', 128);
	if (self) {
		HLock(self);
		DetachResource(self);
	}

	gSavedClip = NewRgn();
	gLastCheck = gLastDrain = TickCount();
	gOldDrawMenuBar = (DrawMenuBarProc)GetToolTrap(_DrawMenuBar);
	SetToolTrap((ProcPtr)MyDrawMenuBar, _DrawMenuBar);
	gOldMenuSelect = (MenuSelectProc)GetToolTrap(_MenuSelect);
	SetToolTrap((ProcPtr)MyMenuSelect, _MenuSelect);
	gOldGNE = *(long *)0x029A;
	*(long *)0x029A = (long)MyGNEFilter;

	SetZone(savedZone);
}
