/*
 * board_controls.h - brightness dial and buttons
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { CONTROLS_SHUT_DOWN, CONTROLS_RESTART } controls_action;
typedef void (*controls_action_fn)(controls_action action);

void board_controls_init(controls_action_fn fn);	/* runs fn from the controls task */
void board_controls_sleep(void);	/* deep sleep until the right button */
void board_controls_press(int button);
void board_controls_pin_test(bool on);	/* log pin changes instead of acting */	/* 1 = SW1 (shut down), 2 = SW2 (restart) */

#ifdef __cplusplus
}
#endif
