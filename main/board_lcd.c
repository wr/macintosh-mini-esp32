/*
 * board_lcd.c - the Pi's Waveshare 2.8inch DPI LCD on the P4's parallel RGB port
 *
 * The panel needs no init commands (Waveshare's Pi overlays only set pins and
 * timing). Wiring: 13-bit colour with data enable and both syncs, as on the P4
 * interposer for the main board rev 2027.02; the panel's unused low colour bits
 * are tied to ground. See docs/wiring.md.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "board.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/lcd_cam_struct.h"

static const char *TAG = "lcd";

/* Timing from Waveshare's 28DPI-DTBO overlays: 640 x 700 clocks a frame, porches included.
 * They ask for a 26.88 MHz pixel clock (60 Hz). The P4 makes it from 160 MHz, and for that
 * the driver picks 160 / 6 = 26.67 MHz (59.5 Hz, counted on a Mini), so ask for 26.67 MHz:
 * the panel runs exactly as before and the start-up log says what it really gets. */
#define LCD_PCLK_HZ 26666667

#define PIN_PCLK 26
#define PIN_DE 36
#define PIN_BACKLIGHT 3

/* 13-bit colour: the top bits of each RGB565 channel (4 red, 5 green, 4 blue).
 * GPIO 24 and 25 are the P4's own USB serial port (the rear USB-C socket), so
 * the screen leaves them alone; GPIO 7 and 8 are I2C and GPIO 6 the main
 * board's INT line. The panel's low colour inputs are tied to ground. The panel
 * needs HSYNC and VSYNC: without them it keeps its backlight off (tried on a Pi
 * Mini by cutting them). GPIO 0 and 1 would be the 32 kHz crystal's pins; the
 * board has none. */
#define PIN_VSYNC 23
#define PIN_HSYNC 5
static const int data_pins[16] = {
	-1, 27, 22, 21, 48,     /* B2..B5 <- D1..D4 */
	-1, 32, 4, 0, 33, 1,    /* G1..G5 <- D6..D10 */
	-1, 2, 20, 47, 46,      /* R2..R5 <- D12..D15 */
};

static esp_lcd_panel_handle_t panel;
static uint16_t *fb;
static bool backlight_ready;

void board_backlight_fraction(float duty)
{
	if (!backlight_ready) return;
	if (duty < 0) duty = 0;
	if (duty > 1) duty = 1;
	ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (uint32_t)(duty * 16383.0f + 0.5f));
	ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void board_backlight(int percent) { board_backlight_fraction(percent / 100.0f); }

static void backlight_init(void)
{
	const ledc_timer_config_t timer = {
		.speed_mode = LEDC_LOW_SPEED_MODE,
		.duty_resolution = LEDC_TIMER_14_BIT,	/* fine steps for the dial's dark end */
		.timer_num = LEDC_TIMER_0,
		.freq_hz = 1000, /* same 1 kHz the Pi build uses */
		.clk_cfg = LEDC_AUTO_CLK,
	};
	const ledc_channel_config_t channel = {
		.gpio_num = PIN_BACKLIGHT,
		.speed_mode = LEDC_LOW_SPEED_MODE,
		.channel = LEDC_CHANNEL_0,
		.timer_sel = LEDC_TIMER_0,
		.duty = 0,
	};
	backlight_ready = ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&channel) == ESP_OK;
}

/* Keeping the picture in place.
 *
 * The DMA streams the frame buffer from PSRAM to the panel round and round, and
 * the panel takes a pixel every clock whether it has arrived or not. When PSRAM
 * is too busy to keep up, the panel runs dry for a moment (an underrun) and
 * every pixel after that lands late, for good: the picture rolls, and the Mac's
 * menu bar can end up at the bottom of the panel. ESP-IDF can restart the DMA in
 * each vertical blank for this, but only on the ESP32-S3; on the P4,
 * esp_lcd_rgb_panel_restart() isn't supported.
 *
 * So at the end of each frame, if the panel ran dry during it, restart the panel
 * from the top of the frame buffer the way it starts at power-up, before the next
 * frame begins. The driver would log each underrun from its interrupt, which
 * stalls that interrupt on the serial port; we take the underrun interrupt from
 * it and read the flag at the frame end instead. */
static TaskHandle_t realign_task;
static volatile uint32_t underruns;

static void take_underrun_flag(void)
{
	LCD_CAM.lc_dma_int_ena.lcd_underrun_int_ena = 0;	/* the driver's init turns it back on */
}

static IRAM_ATTR bool on_frame_end(esp_lcd_panel_handle_t p, const esp_lcd_rgb_panel_event_data_t *e, void *ctx)
{
	if (!LCD_CAM.lc_dma_int_raw.lcd_underrun_int_raw) return false;
	LCD_CAM.lc_dma_int_clr.val = 1 << 4;	/* lcd_underrun_int_clr */
	underruns++;
	BaseType_t woken = pdFALSE;
	vTaskNotifyGiveFromISR(realign_task, &woken);
	return woken == pdTRUE;
}

static void realign(void *arg)
{
	TickType_t next_log = 0;
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		/* Restarts the DMA and the panel's timing from the top of the frame buffer.
		 * This normally lands in the vertical blank, so the panel loses nothing it
		 * would show; if it's held up (a flash write), one frame tears. */
		esp_lcd_panel_init(panel);
		take_underrun_flag();
		TickType_t now = xTaskGetTickCount();
		if ((int32_t)(now - next_log) >= 0) {	/* at most once a second */
			ESP_LOGW(TAG, "screen ran short of data; picture put back in place (%lu times since start)",
			         (unsigned long)underruns);
			next_log = now + pdMS_TO_TICKS(1000);
		}
	}
}

bool board_lcd_init(void)
{
	backlight_init();

	esp_lcd_rgb_panel_config_t cfg = {
		.clk_src = LCD_CLK_SRC_DEFAULT,
		.timings = {
			.pclk_hz = LCD_PCLK_HZ,
			.h_res = BOARD_PANEL_W,
			.v_res = BOARD_PANEL_H,
			.hsync_pulse_width = 30,
			.hsync_back_porch = 65,
			.hsync_front_porch = 65,
			.vsync_pulse_width = 10,
			.vsync_back_porch = 25,
			.vsync_front_porch = 25,
			/* Which clock edge the data changes on. With 1 here the panel read the lines
			 * just as they changed: in one-pixel patterns (the "lines" control command)
			 * red never went dark, blue was noise, and greys came out pink, at 20 MHz
			 * as at 26.67. With 0 it reads them half a clock later and all 13 are clean. */
			.flags.pclk_active_neg = 0,
		},
		.data_width = 16,
		.bits_per_pixel = 16,
		.num_fbs = 1,
		/* No bounce buffers: the panel's DMA reads the frame buffer in PSRAM
		 * directly. With bounce buffers the CPU refills them line by line, and
		 * a refill missed while flash is busy (saving settings, an update)
		 * shifts the picture for good. */
		.bounce_buffer_size_px = 0,
		.dma_burst_size = 64,
		.hsync_gpio_num = PIN_HSYNC,	/* both active low, as in the overlay */
		.vsync_gpio_num = PIN_VSYNC,
		.de_gpio_num = PIN_DE,
		.pclk_gpio_num = PIN_PCLK,
		.disp_gpio_num = -1,
		.flags.fb_in_psram = 1,
	};
	for (int i = 0; i < SOC_LCDCAM_RGB_DATA_WIDTH; i++)
		cfg.data_gpio_nums[i] = i < 16 ? data_pins[i] : -1;

	esp_err_t err = esp_lcd_new_rgb_panel(&cfg, &panel);
	if (err == ESP_OK) err = esp_lcd_panel_reset(panel);
	if (err == ESP_OK) err = esp_lcd_panel_init(panel);
	if (err == ESP_OK) err = esp_lcd_rgb_panel_get_frame_buffer(panel, 1, (void **)&fb);
	if (err != ESP_OK || !fb) {
		ESP_LOGE(TAG, "RGB panel setup failed: %s", esp_err_to_name(err));
		return false;
	}
	/* Jumper wires are slow to switch: drive the screen's lines as hard as the
	 * P4 can, or a lone dark pixel between light ones comes out tinted. */
	for (int i = 0; i < 16; i++)
		if (data_pins[i] >= 0) gpio_set_drive_capability(data_pins[i], GPIO_DRIVE_CAP_3);
	gpio_set_drive_capability(PIN_PCLK, GPIO_DRIVE_CAP_3);
	gpio_set_drive_capability(PIN_DE, GPIO_DRIVE_CAP_3);
	gpio_set_drive_capability(PIN_HSYNC, GPIO_DRIVE_CAP_3);
	gpio_set_drive_capability(PIN_VSYNC, GPIO_DRIVE_CAP_3);
	memset(fb, 0, BOARD_PANEL_W * BOARD_PANEL_H * 2);
	board_lcd_flush(0, BOARD_PANEL_H);

	/* Above everything else on core 0, so the restart lands inside the vertical blank */
	const esp_lcd_rgb_panel_event_callbacks_t cbs = {.on_vsync = on_frame_end};
	if (xTaskCreatePinnedToCore(realign, "lcd realign", 3072, NULL, configMAX_PRIORITIES - 2, &realign_task, 0) != pdPASS ||
	    esp_lcd_rgb_panel_register_event_callbacks(panel, &cbs, NULL) != ESP_OK)
		ESP_LOGE(TAG, "can't watch for a slipped picture");
	else
		take_underrun_flag();

	board_backlight(100);
	ESP_LOGI(TAG, "panel up: %dx%d at %d Hz pixel clock", BOARD_PANEL_W, BOARD_PANEL_H, LCD_PCLK_HZ);
	return true;
}

uint16_t *board_lcd_framebuffer(void) { return fb; }

void board_lcd_flush(int first_row, int last_row)
{
	if (!fb || last_row <= first_row) return;
	esp_cache_msync(fb + first_row * BOARD_PANEL_W, (size_t)(last_row - first_row) * BOARD_PANEL_W * 2,
	                ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}
