/*
 * board_controls.c - the Maclock's brightness dial and two buttons
 *
 * On rev 2027.01 the main board passes them through the link to a TCA9554 on
 * the P4 interposer, an input chip on the NANO's I2C bus (address 0x20): P0
 * dial B, P1 dial A, P2 SW1 (right), P3 SW2 (left). The chip pulls its INT
 * line (GPIO 6) low when any of them changes and lets go once its inputs are
 * read, so the chip is read then, and every 100 ms in case a change was
 * missed. What the levels mean is in controls_logic.c:
 * - The dial brightens clockwise; brightness eases into each new level and
 *   goes through a gamma curve so the whole arc is useful.
 * - SW1 (right) shuts down: PRAM and disks are saved, the screen goes dark
 *   and the board sleeps until SW1 is pressed again.
 * - SW2 (left) restarts the Mac when let go; held for 10 s, it starts setup.
 *
 * Without the chip (a P4 board on its own, without the interposer) the
 * dial stays where the settings left it, only the USB "press" command and the
 * web page work the buttons, and the chip is looked for again every 2 s.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"
#include "board_controls.h"
#include "board_i2c.h"
#include "controls_logic.h"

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

#define PIN_INT 6	/* low when the dial or a button changed; a low-power pin, so it can wake the board */
#define CHIP_ADDR 0x20
#define CHIP_HZ 400000
#define CHIP_WAIT_MS 20
enum { REG_INPUT, REG_OUTPUT, REG_POLARITY, REG_CONFIG };	/* in REG_CONFIG a 1 makes the pin an input */

#define REFRESH_MS 100	/* read the chip this often even if INT stayed high */
#define PROBE_MS 2000	/* look for a missing chip this often */
#define READS_PER_PASS 8	/* so a stuck INT line can't starve the buttons and backlight */

#define RAMP_PER_TICK 1.0f
#define GAMMA 2.2f
#define MIN_DUTY 0.02f	/* lowest visible level; 0 is fully dark */

static volatile int dial_level = 100;	/* 0-100 */
static controls_action_fn on_action;
static volatile bool pin_test;	/* report pin changes instead of acting on them */

static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t chip;
static volatile bool chip_ok;	/* the chip answered last time */
static volatile uint8_t port = CONTROLS_ALL_UP;	/* its inputs as last read */
static TaskHandle_t task;

static esp_err_t chip_write(uint8_t reg, uint8_t value)
{
	const uint8_t out[2] = {reg, value};
	return i2c_master_transmit(chip, out, 2, CHIP_WAIT_MS);
}

static esp_err_t chip_read(uint8_t reg, uint8_t *value)
{
	return i2c_master_transmit_receive(chip, &reg, 1, value, 1, CHIP_WAIT_MS);
}

/* All eight pins as inputs, read as they are. Also undoes what
 * board_controls_sleep set. Reading the inputs lets go of INT. */
static bool chip_start(void)
{
	uint8_t p;
	if (!chip || i2c_master_probe(bus, CHIP_ADDR, CHIP_WAIT_MS) != ESP_OK) return false;
	if (chip_write(REG_POLARITY, 0x00) != ESP_OK || chip_write(REG_CONFIG, 0xFF) != ESP_OK) return false;
	if (chip_read(REG_INPUT, &p) != ESP_OK) return false;
	port = p;
	return true;
}

static void IRAM_ATTR on_int(void *arg)
{
	BaseType_t woken = pdFALSE;
	vTaskNotifyGiveFromISR(task, &woken);
	portYIELD_FROM_ISR(woken);
}

static void apply_backlight(float level)
{
	float duty = level <= 0 ? 0 : MIN_DUTY + (1.0f - MIN_DUTY) * powf(level / 100.0f, GAMMA);
	board_backlight_fraction(duty);
}

static void act(int events)
{
	if (!on_action) return;
	if (events & CONTROLS_EV_SHUT_DOWN) on_action(CONTROLS_SHUT_DOWN);
	if (events & CONTROLS_EV_RESTART) on_action(CONTROLS_RESTART);
	if (events & CONTROLS_EV_SETUP) on_action(CONTROLS_SETUP);
}

static void controls_task(void *arg)
{
	controls_dial dial;
	controls_buttons buttons;
	controls_dial_start(&dial, port);
	controls_buttons_start(&buttons, port);
	float shown = (float)dial_level;
	apply_backlight(shown);

	int64_t last_read_ms = 0, last_probe_ms = 0, last_ramp_ms = 0;
	bool was_test = false;
	uint8_t test_port = port;
	const uint8_t test_bits[4] = {CONTROLS_DIAL_A, CONTROLS_DIAL_B, CONTROLS_SW1, CONTROLS_SW2};
	const char *test_names[4] = {"Dial A", "Dial B", "SW1", "SW2"};
	for (;;) {
		ulTaskNotifyTake(pdTRUE, 1);	/* INT, or a millisecond */
		int64_t now = esp_timer_get_time() / 1000;
		bool test = pin_test;
		bool restart = test != was_test;	/* the dial and buttons start again from the port as it is */
		if (restart) test_port = port;
		was_test = test;

		if (chip_ok) {
			for (int n = 0; n < READS_PER_PASS && (gpio_get_level(PIN_INT) == 0 || now - last_read_ms >= REFRESH_MS); n++) {
				uint8_t p;
				last_read_ms = now;
				if (chip_read(REG_INPUT, &p) != ESP_OK) {
					/* A chip that stopped answering is not a button let go */
					ESP_LOGW(TAG, "the input chip stopped answering");
					chip_ok = false;
					port = CONTROLS_ALL_UP;
					last_probe_ms = now;
					restart = true;
					break;
				}
				port = p;
				if (!test && !restart) {
					int level = dial_level, turned = controls_dial_read(&dial, p, now, level);
					if (turned != level) dial_level = turned;
				}
			}
		} else if (now - last_probe_ms >= PROBE_MS) {
			last_probe_ms = now;
			if (chip_start()) {
				ESP_LOGI(TAG, "the input chip answers");
				chip_ok = true;
				last_read_ms = now;
				restart = true;
			}
		}
		if (restart) {
			controls_dial_start(&dial, port);
			controls_buttons_start(&buttons, port);
		}

		if (now != last_ramp_ms && shown != dial_level) {
			float target = (float)dial_level;
			shown += (target > shown) ? fminf(RAMP_PER_TICK, target - shown) : -fminf(RAMP_PER_TICK, shown - target);
			apply_backlight(shown);
		}
		last_ramp_ms = now;

		if (test) {
			uint8_t p = port;
			for (int i = 0; i < 4; i++)
				if ((p ^ test_port) & test_bits[i])
					printf("@PIN %s %s\n", test_names[i], (p & test_bits[i]) ? "released" : "to ground");
			test_port = p;
			continue;
		}
		act(controls_buttons_tick(&buttons, port, now));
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
		.intr_type = GPIO_INTR_NEGEDGE,
	};
	gpio_config(&in);

	bus = board_i2c_bus();
	const i2c_device_config_t dev = {
		.dev_addr_length = I2C_ADDR_BIT_LEN_7,
		.device_address = CHIP_ADDR,
		.scl_speed_hz = CHIP_HZ,
	};
	if (bus && i2c_master_bus_add_device(bus, &dev, &chip) != ESP_OK) chip = NULL;
	chip_ok = chip_start();
	if (!chip_ok) ESP_LOGW(TAG, "no input chip at I2C 0x%02X (P4 interposer rev 2027.01): dial and buttons off", CHIP_ADDR);

	xTaskCreatePinnedToCore(controls_task, "controls", 3072, NULL, 7, &task, 0);
	esp_err_t err = gpio_install_isr_service(0);
	if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) gpio_isr_handler_add(PIN_INT, on_int, NULL);
	/* without the interrupt the task still looks at INT every millisecond */
}

/* Sleep until the right button. The dial and the left button become outputs
 * held low for the night, so only the right button can pull INT low (GPIO 6 is
 * a low-power pin that can wake the chip); chip_start undoes it at the next
 * start. Without the chip nothing wakes the board but its reset button. */
void board_controls_sleep(void)
{
	board_backlight_fraction(0);
	uint8_t p;
	if (chip_ok) {
		while (chip_read(REG_INPUT, &p) == ESP_OK && !(p & CONTROLS_SW1)) vTaskDelay(pdMS_TO_TICKS(10));	/* wait for release */
		vTaskDelay(pdMS_TO_TICKS(50));
		chip_write(REG_OUTPUT, 0x00);
		chip_write(REG_CONFIG, (uint8_t)~(CONTROLS_DIAL_A | CONTROLS_DIAL_B | CONTROLS_SW2));
		chip_read(REG_INPUT, &p);	/* lets go of INT */
	}
	gpio_isr_handler_remove(PIN_INT);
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
	uint8_t p = port;
	pin_test = on;
	printf("@PINTEST %s: %sDial A %s, Dial B %s, SW1 %s, SW2 %s\n", on ? "on" : "off",
	       chip_ok ? "" : "no input chip; ",
	       (p & CONTROLS_DIAL_A) ? "high" : "LOW", (p & CONTROLS_DIAL_B) ? "high" : "LOW",
	       (p & CONTROLS_SW1) ? "high" : "LOW", (p & CONTROLS_SW2) ? "high" : "LOW");
}
