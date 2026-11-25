/*
 * control.cpp - the USB control link
 *
 * The board's USB-C port is a USB-to-serial bridge on UART0, which also
 * carries the log. Lines typed into it are commands; tools/mac.py speaks
 * this protocol. Replies start with "@" so they can be picked out of the log.
 *
 *   shot              screenshot: "@SHOT w h bits rowbytes", then the
 *                     palette and rows as base64 lines "@D ...", then "@END"
 *   move X Y          put the pointer at (X, Y)
 *   down / up         press or release the mouse button
 *   click X Y         move, press, release
 *   key N             press and release ADB key code N (decimal)
 *   keydown N / keyup N
 *   ping              "@PONG"
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "adb.h"
#include "control.h"
#include "video_esp32.h"

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CONSOLE_UART UART_NUM_0

static SemaphoreHandle_t out_lock;

static void out(const char *s, size_t n)
{
	uart_write_bytes(CONSOLE_UART, s, n);
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* Send bytes as "@D <base64>\n" lines of 57 input bytes each */
static void send_b64(const uint8 *p, size_t n)
{
	char line[4 + 76 + 2];
	while (n) {
		size_t chunk = n < 57 ? n : 57;
		int o = 0;
		line[o++] = '@'; line[o++] = 'D'; line[o++] = ' ';
		for (size_t i = 0; i < chunk; i += 3) {
			uint32 v = p[i] << 16;
			if (i + 1 < chunk) v |= p[i + 1] << 8;
			if (i + 2 < chunk) v |= p[i + 2];
			line[o++] = b64[(v >> 18) & 63];
			line[o++] = b64[(v >> 12) & 63];
			line[o++] = i + 1 < chunk ? b64[(v >> 6) & 63] : '=';
			line[o++] = i + 2 < chunk ? b64[v & 63] : '=';
		}
		line[o++] = '\n';
		out(line, o);
		p += chunk;
		n -= chunk;
	}
}

static void screenshot(void)
{
	int w, h, bits;
	uint32 row_bytes;
	const uint8 *pixels;
	const uint16 *palette;
	char head[64];
	xSemaphoreTake(out_lock, portMAX_DELAY);
	if (!video_snapshot_info(&w, &h, &bits, &row_bytes, &pixels, &palette)) {
		out("@ERR no screen\n", 15);
	} else {
		int n = snprintf(head, sizeof(head), "@SHOT %d %d %d %lu\n", w, h, bits, (unsigned long)row_bytes);
		out(head, n);
		send_b64((const uint8 *)palette, 256 * 2);
		send_b64(pixels, (size_t)row_bytes * h);
		out("@END\n", 5);
	}
	xSemaphoreGive(out_lock);
}

static void handle(char *line)
{
	int a, b;
	if (strcmp(line, "shot") == 0) screenshot();
	else if (sscanf(line, "move %d %d", &a, &b) == 2) ADBMouseMoved(a, b);
	else if (sscanf(line, "click %d %d", &a, &b) == 2) {
		ADBMouseMoved(a, b);
		vTaskDelay(pdMS_TO_TICKS(60));
		ADBMouseDown(0);
		vTaskDelay(pdMS_TO_TICKS(80));
		ADBMouseUp(0);
	}
	else if (strcmp(line, "down") == 0) ADBMouseDown(0);
	else if (strcmp(line, "up") == 0) ADBMouseUp(0);
	else if (sscanf(line, "keydown %d", &a) == 1) ADBKeyDown(a);
	else if (sscanf(line, "keyup %d", &a) == 1) ADBKeyUp(a);
	else if (sscanf(line, "key %d", &a) == 1) {
		ADBKeyDown(a);
		vTaskDelay(pdMS_TO_TICKS(60));
		ADBKeyUp(a);
	}
	else if (strcmp(line, "ping") == 0) out("@PONG\n", 6);
	else return;
	if (strcmp(line, "shot") != 0) out("@OK\n", 4);
}

static void control_task(void *arg)
{
	char line[96];
	size_t len = 0;
	for (;;) {
		uint8 c;
		if (uart_read_bytes(CONSOLE_UART, &c, 1, portMAX_DELAY) != 1) continue;
		if (c == '\r' || c == '\n') {
			line[len] = 0;
			if (len) handle(line);
			len = 0;
		} else if (len < sizeof(line) - 1) {
			line[len++] = (char)c;
		}
	}
}

void control_init(void)
{
	out_lock = xSemaphoreCreateMutex();
	uart_driver_install(CONSOLE_UART, 1024, 8192, 0, NULL, 0);
	uart_vfs_dev_use_driver(CONSOLE_UART);
	xTaskCreatePinnedToCore(control_task, "control", 4096, NULL, 3, NULL, 0);
}
