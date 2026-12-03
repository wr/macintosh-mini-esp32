/*
 * board_i2c.h - the NANO's I2C bus (GPIO 7 SDA, GPIO 8 SCL), which the
 * speaker's codec and the main board's input chip share
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The bus, started the first time it's asked for; NULL if it wouldn't start */
i2c_master_bus_handle_t board_i2c_bus(void);

#ifdef __cplusplus
}
#endif
