/*
 * controls_logic.c - what the dial's and buttons' levels mean
 *
 * Same behaviour as the Pi build (macintosh-mini maclock-build/
 * brightness_control.py and button_handler.py):
 * - The dial is decoded from its gray code. Clockwise brightens; brightness
 *   follows how far it turned.
 * - SW1 (right) shuts down when pressed.
 * - SW2 (left) restarts the Mac when let go; held for 10 s, it starts setup.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "controls_logic.h"

/* Dial feel, from the Pi build */
#define LEVEL_PER_COUNT 4
#define DIAL_DIRECTION (-1)	/* clockwise brightens, as on a compact Mac */
#define DEADBAND 1
#define REVERSE_DEADBAND 4
#define IDLE_RESET_MS 400
/* The chip is read when it says something changed, so a fast turn can change
 * both contacts between two reads. That is two steps, the same way as the step
 * before it if that was this recent; otherwise there is no telling which way. */
#define SKIP_MS 20

#define DEBOUNCE_MS 30
#define HOLD_MS 10000	/* holding the left button this long starts Wi-Fi setup */
#define START_GRACE_MS 3000	/* ignore the buttons this long after start-up or waking */

static const int8_t transition[16] = {
	0, -1, 1, 0,
	1, 0, 0, -1,
	-1, 0, 0, 1,
	0, 1, -1, 0,
};

static int dial_state(uint8_t port)
{
	return ((port & CONTROLS_DIAL_A) ? 2 : 0) | ((port & CONTROLS_DIAL_B) ? 1 : 0);
}

void controls_dial_start(controls_dial *d, uint8_t port)
{
	*d = (controls_dial){.state = dial_state(port)};
}

int controls_dial_read(controls_dial *d, uint8_t port, int64_t now_ms, int level)
{
	int s = dial_state(port);
	int step = transition[(d->state << 2) | s];
	if ((d->state ^ s) == 3) step = (d->last_step && now_ms - d->last_step_ms <= SKIP_MS) ? 2 * d->last_step : 0;
	d->state = s;
	if (!step) return level;
	if (now_ms - d->last_step_ms > IDLE_RESET_MS) d->accum = 0;
	d->last_step = step > 0 ? 1 : -1;
	d->last_step_ms = now_ms;

	d->accum += step * DIAL_DIRECTION;
	int dir = d->accum > 0 ? 1 : -1;
	int need = (d->last_dir && dir != d->last_dir) ? REVERSE_DEADBAND : DEADBAND;
	if (d->accum * dir > need) {
		level += d->accum * LEVEL_PER_COUNT;
		level = level < 0 ? 0 : (level > 100 ? 100 : level);
		d->last_dir = dir;
		d->accum = 0;
	}
	return level;
}

static const uint8_t sw_bit[2] = {CONTROLS_SW1, CONTROLS_SW2};

/* Start from the buttons as they are, and only count a press once a button has
 * been seen up: the press that woke or restarted the board is often still held,
 * or bouncing, then. */
void controls_buttons_start(controls_buttons *b, uint8_t port)
{
	for (int i = 0; i < 2; i++) {
		b->stable[i] = (port & sw_bit[i]) ? 1 : 0;
		b->differs_ms[i] = -1;
		b->armed[i] = b->stable[i] == 1;
		b->down_ms[i] = -1;
	}
}

/* Active low, debounced. The right one acts when pressed; the left one
 * restarts when let go, or starts Wi-Fi setup once held 10 s. */
int controls_buttons_tick(controls_buttons *b, uint8_t port, int64_t now_ms)
{
	int events = 0;
	for (int i = 0; i < 2; i++) {
		int v = (port & sw_bit[i]) ? 1 : 0;
		if (v == b->stable[i]) {
			b->differs_ms[i] = -1;
			continue;
		}
		if (b->differs_ms[i] < 0) b->differs_ms[i] = now_ms;
		if (now_ms - b->differs_ms[i] < DEBOUNCE_MS) continue;
		b->stable[i] = v;
		b->differs_ms[i] = -1;
		bool live = b->armed[i] && now_ms >= START_GRACE_MS;
		if (v == 0) {
			b->down_ms[i] = now_ms;
			if (i == 0 && live) events |= CONTROLS_EV_SHUT_DOWN;
		} else {
			if (i == 1 && live && b->down_ms[1] >= 0) events |= CONTROLS_EV_RESTART;
			b->armed[i] = true;
			b->down_ms[i] = -1;
		}
	}
	if (b->stable[1] == 0 && b->down_ms[1] >= 0 && b->armed[1] && now_ms - b->down_ms[1] >= HOLD_MS) {
		b->down_ms[1] = -1;	/* once per hold; letting go afterwards does nothing */
		events |= CONTROLS_EV_SETUP;
	}
	return events;
}
