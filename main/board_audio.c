/*
 * board_audio.c - the NANO's speaker: ES8311 codec on I2C (GPIO 7/8) and
 * I2S (MCLK 13, BCLK 12, LRCK 10, DOUT 9), NS4150B amp switched by GPIO 53.
 *
 * Output is 16-bit stereo at the classic Mac rate (22254.5 Hz), so Mac sound
 * and the startup chime need no resampling.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"

static const char *TAG = "audio";

#define PIN_I2C_SDA 7
#define PIN_I2C_SCL 8
#define PIN_MCLK 13
#define PIN_BCLK 12
#define PIN_LRCK 10
#define PIN_DOUT 9
#define PIN_AMP 53

static esp_codec_dev_handle_t codec;

bool board_audio_init(void)
{
	i2c_master_bus_config_t bus_cfg = {
		.i2c_port = I2C_NUM_0,
		.sda_io_num = PIN_I2C_SDA,
		.scl_io_num = PIN_I2C_SCL,
		.clk_source = I2C_CLK_SRC_DEFAULT,
		.glitch_ignore_cnt = 7,
		.flags.enable_internal_pullup = true,
	};
	i2c_master_bus_handle_t bus;
	if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) {
		ESP_LOGE(TAG, "I2C bus failed");
		return false;
	}

	i2s_chan_handle_t tx;
	i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
	chan_cfg.auto_clear = true;
	chan_cfg.dma_frame_num = 512;
	if (i2s_new_channel(&chan_cfg, &tx, NULL) != ESP_OK) {
		ESP_LOGE(TAG, "I2S channel failed");
		return false;
	}
	i2s_std_config_t std_cfg = {
		.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(BOARD_AUDIO_RATE),
		.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
		.gpio_cfg = {
			.mclk = PIN_MCLK,
			.bclk = PIN_BCLK,
			.ws = PIN_LRCK,
			.dout = PIN_DOUT,
			.din = I2S_GPIO_UNUSED,
		},
	};
	std_cfg.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;
	if (i2s_channel_init_std_mode(tx, &std_cfg) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) {
		ESP_LOGE(TAG, "I2S setup failed");
		return false;
	}

	audio_codec_i2c_cfg_t i2c_cfg = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = bus};
	audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .tx_handle = tx};
	const audio_codec_ctrl_if_t *ctrl = audio_codec_new_i2c_ctrl(&i2c_cfg);
	const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&i2s_cfg);
	const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
	es8311_codec_cfg_t es_cfg = {
		.ctrl_if = ctrl,
		.gpio_if = gpio,
		.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
		.pa_pin = PIN_AMP,
		.use_mclk = true,
		.hw_gain = {.pa_voltage = 5.0, .codec_dac_voltage = 3.3},
		.mclk_div = 256,
	};
	const audio_codec_if_t *es = es8311_codec_new(&es_cfg);
	esp_codec_dev_cfg_t dev_cfg = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = es, .data_if = data};
	codec = es ? esp_codec_dev_new(&dev_cfg) : NULL;
	if (!codec) {
		ESP_LOGE(TAG, "ES8311 not found");
		return false;
	}
	esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 2, .sample_rate = BOARD_AUDIO_RATE};
	if (esp_codec_dev_open(codec, &fs) != ESP_CODEC_DEV_OK) {
		ESP_LOGE(TAG, "codec open failed");
		return false;
	}
	esp_codec_dev_set_out_vol(codec, 70);
	ESP_LOGI(TAG, "speaker ready, %d Hz", BOARD_AUDIO_RATE);
	return true;
}

/* Blocks until the samples are queued, which paces the caller. */
void board_audio_write(const int16_t *stereo, int frames)
{
	if (codec) esp_codec_dev_write(codec, (void *)stereo, frames * 4);
}

void board_audio_volume(int percent)
{
	if (codec) esp_codec_dev_set_out_vol(codec, percent);
}
