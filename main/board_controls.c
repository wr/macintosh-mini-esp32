/*
 * board_controls.c - the Maclock's brightness dial and two buttons
 *
 * Same behaviour as the Pi build (macintosh-mini maclock-build/
 * brightness_control.py and button_handler.py):
 * - The dial is sampled every millisecond and decoded from its gray code.
 *   Clockwise brightens; brightness follows how far it turned, eases into
 *   each new level and goes through a gamma curve so the whole arc is useful.
 * - SW1 (right) shuts down: PRAM and disks are saved, the screen goes dark
 *   and the board sleeps until SW1 is pressed again.
 * - SW2 (left) restarts the Mac when let go; held for 10 s, it starts setup.
 *
 * Pins: on the main board rev 2027.02 the dial and buttons sit behind its
 * TCA9554 on I2C, which this file doesn't read yet (CONTROLS_WIRED is 0): the
 * pins they used to have (GPIO 20, 21, 36) are the screen's now. Until it
 * does, the dial stays where the settings left it and only the USB "press"
 * command and the web page work the buttons.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"
#include "board_controls.h"

#include <math.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "controls";

#define CONTROLS_WIRED 0	/* 1 once the TCA9554 is read */
#define PIN_INT 6	/* the main board's INT line: low when the dial or a button changes; wakes the board */

enum { IN_DIAL_A, IN_DIAL_B, IN_SW1, IN_SW2 };	/* SW1 right: shut down; SW2 left: restart the Mac */

/* One input's level: 1 is released (or the dial's contact open), 0 is to ground */
static int input(int which)
{
	(void)which;
	return 1;
}

/* Dial feel, from the Pi build */
#define LEVEL_PER_COUNT 4
#define DIAL_DIRECTION (-1)	/* clockwise brightens, as on a compact Mac */
#define DEADBAND 1
#define REVERSE_DEADBAND 4
#define IDLE_RESET_MS 400
#define RAMP_PER_TICK 1.0f
#define GAMMA 2.2f
#define MIN_DUTY 0.02f	/* lowest visible level; 0 is fully dark */

#define DEBOUNCE_MS 30
#define HOLD_MS 10000	/* holding the left button this long starts Wi-Fi setup */
#define START_GRACE_MS 3000	/* ignore the buttons this long after start-up or waking */

static const int8_t transition[16] = {
	0, -1, 1, 0,
	1, 0, 0, -1,
	-1, 0, 0, 1,
	0, 1, -1, 0,
};

static volatile int dial_level = 100;	/* 0-100 */
static controls_action_fn on_action;
static volatile bool pin_test;	/* report pin changes instead of acting on them */

static void apply_backlight(float level)
{
	float duty = level <= 0 ? 0 : MIN_DUTY + (1.0f - MIN_DUTY) * powf(level / 100.0f, GAMMA);
	board_backlight_fraction(duty);
}

static void controls_task(void *arg)
{
	int state = (input(IN_DIAL_A) << 1) | input(IN_DIAL_B);
	int accum = 0, last_dir = 0;
	int64_t last_count_ms = 0;
	float shown = (float)dial_level;
	const int sw_pins[2] = {IN_SW1, IN_SW2};
	/* Start from the buttons' current state, only count a press once a button
	 * has been seen up, and not in the first few seconds: the press that woke
	 * or restarted the board is often still held, or bouncing, then. */
	int sw_stable[2] = {input(IN_SW1), input(IN_SW2)}, sw_since[2] = {0, 0};
	bool sw_armed[2] = {sw_stable[0] == 1, sw_stable[1] == 1};
	int64_t sw_down_ms[2] = {-1, -1};
	apply_backlight(shown);

	int last_raw[4] = {-1, -1, -1, -1};
	const int test_pins[4] = {IN_DIAL_A, IN_DIAL_B, IN_SW1, IN_SW2};
	const char *test_names[4] = {"Dial A", "Dial B", "SW1", "SW2"};
	for (;;) {
		vTaskDelay(1);
		int64_t now = esp_timer_get_time() / 1000;

		if (pin_test) {
			for (int i = 0; i < 4; i++) {
				int v = input(test_pins[i]);
				if (v != last_raw[i]) {
					if (last_raw[i] >= 0)
						printf("@PIN %s %s\n", test_names[i], v ? "released" : "to ground");
					last_raw[i] = v;
				}
			}
			continue;
		}

		/* dial */
		int s = (input(IN_DIAL_A) << 1) | input(IN_DIAL_B);
		int step = transition[(state << 2) | s] * DIAL_DIRECTION;
		state = s;
		if (step) {
			if (now - last_count_ms > IDLE_RESET_MS) accum = 0;
			last_count_ms = now;
			accum += step;
			int dir = accum > 0 ? 1 : -1;
			int need = (last_dir && dir != last_dir) ? REVERSE_DEADBAND : DEADBAND;
			if (accum * dir > need) {
				int level = dial_level + accum * LEVEL_PER_COUNT;
				dial_level = level < 0 ? 0 : (level > 100 ? 100 : level);
				last_dir = dir;
				accum = 0;
			}
		}
		if (shown != dial_level) {
			float target = (float)dial_level;
			shown += (target > shown) ? fminf(RAMP_PER_TICK, target - shown) : -fminf(RAMP_PER_TICK, shown - target);
			apply_backlight(shown);
		}

		/* Buttons: active low, debounced. The right one acts when pressed; the
		 * left one restarts when let go, or starts Wi-Fi setup once held 10 s. */
		for (int i = 0; i < 2; i++) {
			int v = input(sw_pins[i]);
			if (v != sw_stable[i]) {
				if (++sw_since[i] >= DEBOUNCE_MS) {
					sw_stable[i] = v;
					sw_since[i] = 0;
					bool live = sw_armed[i] && now >= START_GRACE_MS && on_action;
					if (v == 0) {
						sw_down_ms[i] = now;
						if (i == 0 && live) on_action(CONTROLS_SHUT_DOWN);
					} else {
						if (i == 1 && live && sw_down_ms[1] >= 0) on_action(CONTROLS_RESTART);
						sw_armed[i] = true;
						sw_down_ms[i] = -1;
					}
				}
			} else {
				sw_since[i] = 0;
			}
		}
		if (sw_stable[1] == 0 && sw_down_ms[1] >= 0 && sw_armed[1] && now - sw_down_ms[1] >= HOLD_MS && on_action) {
			sw_down_ms[1] = -1;	/* once per hold; letting go afterwards does nothing */
			on_action(CONTROLS_SETUP);
		}
	}
}

void board_controls_init(controls_action_fn fn)
{
	on_action = fn;
	/* Waking from sleep leaves the INT pin in low-power mode with no pull-up,
	 * where it drifts. */
	if (rtc_gpio_is_valid_gpio(PIN_INT)) rtc_gpio_deinit(PIN_INT);
	const gpio_config_t in = {
		.pin_bit_mask = 1ULL << PIN_INT,
		.mode = GPIO_MODE_INPUT,
		.pull_up_en = GPIO_PULLUP_ENABLE,
	};
	gpio_config(&in);
	xTaskCreatePinnedToCore(controls_task, "controls", 3072, NULL, 7, NULL, 0);
	if (!CONTROLS_WIRED) ESP_LOGW(TAG, "dial and buttons not read yet (main board rev 2027.02's I2C chip)");
}

/* Sleep until the INT line goes low: a button press or a turn of the dial (GPIO 6 is a
 * low-power pin that can wake the chip). */
void board_controls_sleep(void)
{
	board_backlight_fraction(0);
	while (input(IN_SW1) == 0) vTaskDelay(pdMS_TO_TICKS(10));	/* wait for release */
	vTaskDelay(pdMS_TO_TICKS(50));
	/* Keep INT pulled up while asleep so only a real change wakes the board */
	rtc_gpio_init(PIN_INT);
	rtc_gpio_set_direction(PIN_INT, RTC_GPIO_MODE_INPUT_ONLY);
	rtc_gpio_pullup_en(PIN_INT);
	rtc_gpio_pulldown_dis(PIN_INT);
	esp_sleep_enable_ext1_wakeup_io(1ULL << PIN_INT, ESP_EXT1_WAKEUP_ANY_LOW);
	ESP_LOGI(TAG, "shut down; press the right button to start again");
	vTaskDelay(pdMS_TO_TICKS(50));
	esp_deep_sleep_start();
}

/* For the USB "press" command: act as if a button was pressed (3 = left held 10 s) */
void board_controls_press(int button)
{
	if (on_action) on_action(button == 1 ? CONTROLS_SHUT_DOWN : button == 3 ? CONTROLS_SETUP : CONTROLS_RESTART);
}

void board_controls_set_action(controls_action_fn fn) { on_action = fn; }

int board_controls_level(void) { return dial_level; }

void board_controls_set_level(int percent)
{
	dial_level = percent < 0 ? 0 : percent > 100 ? 100 : percent;	/* the controls task eases to it */
}

/* For the USB "pintest on|off" command */
void board_controls_pin_test(bool on)
{
	pin_test = on;
	printf("@PINTEST %s: Dial A %s, Dial B %s, SW1 %s, SW2 %s\n", on ? "on" : "off",
	       input(IN_DIAL_A) ? "high" : "LOW", input(IN_DIAL_B) ? "high" : "LOW",
	       input(IN_SW1) ? "high" : "LOW", input(IN_SW2) ? "high" : "LOW");
}
