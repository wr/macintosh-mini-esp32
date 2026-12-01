/*
 * MiniPanel.r - the Macintosh Mini control panel's resources
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "Multiverse.r"

resource 'SIZE' (-1) {
	reserved,
	acceptSuspendResumeEvents,
	reserved,
	canBackground,	/* keeps up with the dial while another program is in front */
	doesActivateOnFGSwitch,
	backgroundAndForeground,
	dontGetFrontClicks,
	ignoreChildDiedEvents,
	is32BitCompatible,
	isHighLevelEventAware,
	onlyLocalHLEvents,
	notStationeryAware,
	dontUseTextEditServices,
	notDisplayManagerAware,
	reserved,
	reserved,
	384 * 1024,
	256 * 1024
};

resource 'MBAR' (128) { {128, 129, 130} };

resource 'MENU' (128) { 128, textMenuProc, allEnabled, enabled, apple, {} };

resource 'MENU' (129) {
	129, textMenuProc, allEnabled, enabled, "File",
	{
		"Close", noIcon, "W", noMark, plain;
		"-", noIcon, noKey, noMark, plain;
		"Quit", noIcon, "Q", noMark, plain;
	}
};

resource 'MENU' (130) {
	130, textMenuProc, 0, enabled, "Edit",	/* for desk accessories, and the name while it's being typed */
	{
		"Undo", noIcon, "Z", noMark, plain;
		"-", noIcon, noKey, noMark, plain;
		"Cut", noIcon, "X", noMark, plain;
		"Copy", noIcon, "C", noMark, plain;
		"Paste", noIcon, "V", noMark, plain;
		"Clear", noIcon, noKey, noMark, plain;
		"Select All", noIcon, "A", noMark, plain;
	}
};

/* A name the Mini can't take: the same words as the settings page */
resource 'ALRT' (200) {
	{0, 0, 104, 360}, 200,
	{OK, visible, sound1; OK, visible, sound1; OK, visible, sound1; OK, visible, sound1},
	alertPositionParentWindowScreen
};

resource 'DITL' (200) {
	{
		{72, 278, 92, 346}, Button { enabled, "OK" };
		{12, 74, 62, 346}, StaticText { disabled, "The name didn't change. Use up to 32 letters, numbers and hyphens, with no hyphen at either end." };
	}
};

/* Turning the web page's password off */
resource 'ALRT' (201) {
	{0, 0, 104, 360}, 201,
	{OK, visible, sound1; OK, visible, sound1; OK, visible, sound1; OK, visible, sound1},
	alertPositionParentWindowScreen
};

resource 'DITL' (201) {
	{
		{72, 266, 92, 346}, Button { enabled, "Turn Off" };
		{72, 184, 92, 252}, Button { enabled, "Cancel" };
		{12, 74, 62, 346}, StaticText { disabled, "Turn off the password for the Mini's web page? To set one again, use Settings on that page." };
	}
};

/* The pop-up menus; their items are added when the panel opens */
resource 'MENU' (131) { 131, textMenuProc, allEnabled, enabled, "Chime", {} };
resource 'MENU' (132) { 132, textMenuProc, allEnabled, enabled, "From", {} };
resource 'MENU' (133) { 133, textMenuProc, allEnabled, enabled, "Until", {} };
resource 'MENU' (134) { 134, textMenuProc, allEnabled, enabled, "Time Zone", {} };
