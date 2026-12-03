/*
 * board_i2c.c - the NANO's I2C bus (GPIO 7 SDA, GPIO 8 SCL), which the
 * speaker's codec and the main board's input chip share
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board_i2c.h"

#include "esp_log.h"

static const char *TAG = "i2c";

#define PIN_I2C_SDA 7
#define PIN_I2C_SCL 8

/* First asked for by board_controls_init, from the start-up task before sound
 * starts, so two tasks never make it at once */
i2c_master_bus_handle_t board_i2c_bus(void)
{
	static i2c_master_bus_handle_t bus;
	if (bus) return bus;
	const i2c_master_bus_config_t cfg = {
		.i2c_port = I2C_NUM_0,
		.sda_io_num = PIN_I2C_SDA,
		.scl_io_num = PIN_I2C_SCL,
		.clk_source = I2C_CLK_SRC_DEFAULT,
		.glitch_ignore_cnt = 7,
		.flags.enable_internal_pullup = true,
	};
	if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) {
		ESP_LOGE(TAG, "I2C bus failed");
		bus = NULL;
	}
	return bus;
}
