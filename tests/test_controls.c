/*
 * test_controls.c - what the dial's and buttons' levels mean
 * (main/controls_logic.c): turning the dial both ways, a turn too fast for the
 * chip to be read at each step, and each button's press, hold and bounce
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "controls_logic.h"
#include "test.h"

/* The port with the dial's contacts at s (A then B) and both buttons up */
static uint8_t dial_at(int s)
{
	return (uint8_t)(0xFC | s);
}

/* One contact changes at a time: this order brightens, backwards dims */
static const int brighter[4] = {2, 0, 1, 3};
static const int dimmer[4] = {1, 0, 2, 3};

static controls_dial dial;
static int64_t now;

/* n steps a millisecond apart, starting from contacts at 3 or a whole turn on */
static int turn(const int *way, int n, int level)
{
	for (int i = 0; i < n; i++) level = controls_dial_read(&dial, dial_at(way[i % 4]), ++now, level);
	return level;
}

static void dial_turns(void)
{
	now = 5000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(turn(brighter, 1, 50) == 50);	/* one step alone is within the dial's play */
	now = 6000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(turn(brighter, 4, 50) == 66);	/* every two steps count, four to a step */
	CHECK(turn(brighter, 4, 66) == 82);
	CHECK(turn(brighter, 8, 82) == 100);	/* stops at full */
	CHECK(turn(brighter, 4, 100) == 100);

	/* Turning back takes five steps before it counts, then two again */
	CHECK(turn(dimmer, 4, 100) == 100);
	CHECK(controls_dial_read(&dial, dial_at(1), ++now, 100) == 80);
	CHECK(controls_dial_read(&dial, dial_at(0), ++now, 80) == 80);
	CHECK(controls_dial_read(&dial, dial_at(2), ++now, 80) == 72);

	now += 1000;
	controls_dial_start(&dial, dial_at(3));
	int level = 20;
	for (int i = 0; i < 6; i++) level = turn(dimmer, 4, level);
	CHECK(level == 0);	/* stops at dark */
}

static void dial_left_alone(void)
{
	now = 5000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(turn(brighter, 1, 50) == 50);
	now += 500;	/* a step long after the last starts counting afresh */
	CHECK(controls_dial_read(&dial, dial_at(0), ++now, 50) == 50);
	CHECK(controls_dial_read(&dial, dial_at(1), ++now, 50) == 58);

	/* The same contacts read again, and the buttons changing, turn nothing */
	CHECK(controls_dial_read(&dial, dial_at(1), ++now, 58) == 58);
	CHECK(controls_dial_read(&dial, dial_at(1) & ~CONTROLS_SW1 & ~CONTROLS_SW2, ++now, 58) == 58);
}

static void dial_too_fast(void)
{
	/* Both contacts changed between two reads: two steps the way it was going */
	now = 5000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(turn(brighter, 1, 50) == 50);	/* at 2 */
	CHECK(controls_dial_read(&dial, dial_at(1), ++now, 50) == 62);	/* past 0 unseen: three steps in all */

	now += 1000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(turn(dimmer, 1, 50) == 50);	/* at 1 */
	CHECK(controls_dial_read(&dial, dial_at(2), ++now, 50) == 38);

	/* With no step just before, there's no telling which way: nothing */
	now += 1000;
	controls_dial_start(&dial, dial_at(3));
	CHECK(controls_dial_read(&dial, dial_at(0), ++now, 50) == 50);
	CHECK(turn(brighter, 1, 50) == 50);	/* 0 to 2: a step, long ago by the next read */
	now += 100;
	CHECK(controls_dial_read(&dial, dial_at(1), ++now, 50) == 50);
}

static controls_buttons buttons;
#define UP CONTROLS_ALL_UP
#define SW1_DOWN ((uint8_t)(UP & ~CONTROLS_SW1))
#define SW2_DOWN ((uint8_t)(UP & ~CONTROLS_SW2))

/* The port held as it is for ms milliseconds: every action that came due */
static int hold(uint8_t port, int ms)
{
	int events = 0;
	for (int i = 0; i < ms; i++) events |= controls_buttons_tick(&buttons, port, ++now);
	return events;
}

static void right_button(void)
{
	now = 5000;
	controls_buttons_start(&buttons, UP);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW1_DOWN, 30) == 0);	/* not yet past its bounce */
	CHECK(hold(SW1_DOWN, 1) == CONTROLS_EV_SHUT_DOWN);	/* acts when pressed */
	CHECK(hold(SW1_DOWN, 20000) == 0);	/* once, however long it's held */
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW1_DOWN, 100) == CONTROLS_EV_SHUT_DOWN);
}

static void left_button(void)
{
	now = 5000;
	controls_buttons_start(&buttons, UP);
	CHECK(hold(SW2_DOWN, 500) == 0);	/* nothing until it's let go */
	CHECK(hold(UP, 30) == 0);
	CHECK(hold(UP, 1) == CONTROLS_EV_RESTART);
	CHECK(hold(UP, 100) == 0);

	/* Held 10 s: setup, once, and letting go afterwards does nothing */
	CHECK(hold(SW2_DOWN, 31 + 9999) == 0);
	CHECK(hold(SW2_DOWN, 1) == CONTROLS_EV_SETUP);
	CHECK(hold(SW2_DOWN, 20000) == 0);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW2_DOWN, 100) == 0);
	CHECK(hold(UP, 100) == CONTROLS_EV_RESTART);
}

static void bounce(void)
{
	now = 5000;
	controls_buttons_start(&buttons, UP);
	int events = 0;
	for (int i = 0; i < 20; i++) events |= hold(SW1_DOWN, 10) | hold(UP, 10);	/* never down for 30 ms */
	for (int i = 0; i < 20; i++) events |= hold(SW2_DOWN, 29) | hold(UP, 5);
	CHECK(events == 0);
	/* Bouncing on the way down, then held: one press */
	events = hold(SW1_DOWN, 3) | hold(UP, 2) | hold(SW1_DOWN, 4) | hold(UP, 1) | hold(SW1_DOWN, 200);
	CHECK(events == CONTROLS_EV_SHUT_DOWN);
}

static void at_the_start(void)
{
	/* The press that woke or restarted the board is still held: it doesn't
	 * count, the next one does */
	now = 5000;
	controls_buttons_start(&buttons, SW1_DOWN & SW2_DOWN);
	CHECK(hold(SW1_DOWN & SW2_DOWN, 15000) == 0);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW1_DOWN, 100) == CONTROLS_EV_SHUT_DOWN);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW2_DOWN, 100) == 0);
	CHECK(hold(UP, 100) == CONTROLS_EV_RESTART);

	/* Nothing in the first three seconds, even from a button that was up */
	now = 0;
	controls_buttons_start(&buttons, UP);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW1_DOWN, 100) == 0);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(SW2_DOWN, 100) == 0);
	CHECK(hold(UP, 100) == 0);
	CHECK(hold(UP, 3000) == 0);
	CHECK(hold(SW1_DOWN, 100) == CONTROLS_EV_SHUT_DOWN);
}

static void chip_lost(void)
{
	/* The chip stops answering while the left button is down: the firmware
	 * starts again from all up, which mustn't look like the button let go */
	now = 5000;
	controls_buttons_start(&buttons, UP);
	CHECK(hold(SW2_DOWN, 500) == 0);
	controls_buttons_start(&buttons, UP);
	CHECK(hold(UP, 20000) == 0);

	/* It answers again with the button still down: that hold doesn't count */
	controls_buttons_start(&buttons, SW2_DOWN);
	CHECK(hold(SW2_DOWN, 20000) == 0);
	CHECK(hold(UP, 100) == 0);
}

int main(void)
{
	RUN(dial_turns);
	RUN(dial_left_alone);
	RUN(dial_too_fast);
	RUN(right_button);
	RUN(left_button);
	RUN(bounce);
	RUN(at_the_start);
	RUN(chip_lost);
	return DONE();
}
