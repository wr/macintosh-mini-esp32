/*
 * controls_logic.h - what the dial's and buttons' levels mean
 *
 * Takes the input chip's port byte and the time, and says how bright the
 * screen should be and which button action is due. No hardware in here, so the
 * tests in tests/ run it as it is.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The P4 interposer rev 2027.01's TCA9554, which the main board's dial and
 * buttons reach through the link: a bit is 1 when the button is up or the
 * dial's contact is open, 0 when it is to ground */
#define CONTROLS_DIAL_B 0x01
#define CONTROLS_DIAL_A 0x02
#define CONTROLS_SW1 0x04	/* right: shut down */
#define CONTROLS_SW2 0x08	/* left: restart the Mac; held 10 s, setup */
#define CONTROLS_ALL_UP 0xFF	/* also what a missing chip counts as */

typedef struct {
	int state;	/* the dial's two contacts, A then B */
	int accum;	/* steps not yet turned into brightness */
	int last_dir;	/* the way brightness last moved */
	int last_step;	/* the way the dial last stepped */
	int64_t last_step_ms;
} controls_dial;

void controls_dial_start(controls_dial *d, uint8_t port);
/* The dial's contacts as just read: returns the brightness (0-100) after them */
int controls_dial_read(controls_dial *d, uint8_t port, int64_t now_ms, int level);

#define CONTROLS_EV_SHUT_DOWN 1
#define CONTROLS_EV_RESTART 2
#define CONTROLS_EV_SETUP 4

typedef struct {
	int stable[2];	/* SW1, SW2 after debouncing: 1 up, 0 down */
	int64_t differs_ms[2];	/* since when the level has differed from stable; -1 if it doesn't */
	bool armed[2];	/* seen up since the start */
	int64_t down_ms[2];	/* when it went down; -1 if up or already acted on */
} controls_buttons;

void controls_buttons_start(controls_buttons *b, uint8_t port);
/* Call about every millisecond with the port as last read and the time since
 * the board started: returns the CONTROLS_EV_ actions now due */
int controls_buttons_tick(controls_buttons *b, uint8_t port, int64_t now_ms);

#ifdef __cplusplus
}
#endif
