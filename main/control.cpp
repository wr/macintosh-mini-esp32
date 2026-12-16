/*
 * control.cpp - the USB control link
 *
 * Two ports carry the log and take commands, one a line: UART0, behind the
 * USB-to-serial bridge on the P4 board's own USB-C port, and the P4's built-in
 * USB serial port (GPIO 24 and 25), which on rev 2027.01 is the socket at the
 * back of the case. tools/mac.py speaks this protocol on either. A reply goes
 * to the port that asked, and starts with "@" so it can be picked out of the log.
 *
 *   shot              screenshot: "@SHOT w h bits rowbytes", then the
 *                     palette and rows as base64 lines "@D ...", then "@END"
 *   move X Y          put the pointer at (X, Y)
 *   down / up         press or release the mouse button
 *   click X Y         move, press, release
 *   key N             press and release ADB key code N (decimal)
 *   keydown N / keyup N
 *   type TEXT         type text on a US keyboard
 *   cmd X             press Command-X
 *   chime             play the startup chime, downloading the chosen one if it
 *                     isn't on the card; "@ERR why" if there's nothing to play
 *   bars              60 s of colour stripes on the screen, one per colour wire
 *   lines             120 s of one-pixel lines, upright and flat, to show wires too slow for the clock
 *   ramp              120 s of grey, red, green and blue ramps, to show a bad colour wire
 *   wirecheck         which screen wires land on ground or a supply (restarts)
 *   press 1|2|3       act as if SW1 (shut down) or SW2 (restart) was pressed, or SW2 held 10 s (setup)
 *   pintest on|off    log "@PIN ..." when the dial or button pins change, instead of acting
 *   panel             "@PANEL n pixels differ": panel image vs the Mac's screen
 *   wifi SSID PASS    save a Wi-Fi network (both hex-encoded) and join it
 *   tz TZ             set the time zone (POSIX TZ string)
 *   net               "@NET ..." Wi-Fi and clock status
 *   radio ...         update the C5 radio's firmware: begin, data <offset> <length>
 *                     <base64> (answers "@AT n" if out of step), end;
 *                     radio version answers "@RADIO x.y.z"
 *   ping              "@PONG"
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "adb.h"
#include "control.h"
#include "esp_heap_caps.h"
#include "video_esp32.h"
#include "audio_esp32.h"
#include "board.h"
#include "net.h"
#include "board_controls.h"
#include "downloads.h"
#include "settings.h"
#include <unistd.h>
#include "esp_timer.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define CONSOLE_UART UART_NUM_0

static SemaphoreHandle_t out_lock;

enum port_t { PORT_UART, PORT_USB, PORTS };

static port_t asked;	/* where the command being handled came from */
static bool usb_ok;	/* the built-in port's driver is in */
static volatile bool usb_stalled;	/* nobody took the last reply there: drop the rest of it */

static void out_to(port_t port, const char *s, size_t n)
{
	if (port == PORT_UART) {
		uart_write_bytes(CONSOLE_UART, s, n);
		return;
	}
	/* Unlike the bridge, this port stops taking bytes when the program on the
	 * computer goes away: don't wait a second for every line of a screenshot */
	if (usb_stalled || !usb_serial_jtag_is_connected()) return;
	if (usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(1000)) == 0) usb_stalled = true;
}

static void out(const char *s, size_t n) { out_to(asked, s, n); }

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
		/* Before the Mac starts (the setup screen): send what the panel shows */
		uint16 *panel = board_lcd_framebuffer();
		uint8 *img = panel ? (uint8 *)heap_caps_malloc(BOARD_SCREEN_W * BOARD_SCREEN_H * 2, MALLOC_CAP_SPIRAM) : NULL;
		if (!img) {
			out("@ERR no screen\n", 15);
		} else {
			for (int y = 0; y < BOARD_SCREEN_H; y++) {
				const uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
				for (int x = 0; x < BOARD_SCREEN_W; x++, p += BOARD_PANEL_W) {
					uint16 v = ((*p >> 11) & 31) << 10 | ((*p >> 6) & 31) << 5 | (*p & 31);	/* RGB565 -> Mac 555 */
					img[(y * BOARD_SCREEN_W + x) * 2] = v >> 8;
					img[(y * BOARD_SCREEN_W + x) * 2 + 1] = v & 0xff;
				}
			}
			static const uint16 no_palette[256] = {0};
			int n = snprintf(head, sizeof(head), "@SHOT %d %d 16 %d\n", BOARD_SCREEN_W, BOARD_SCREEN_H, BOARD_SCREEN_W * 2);
			out(head, n);
			send_b64((const uint8 *)no_palette, 256 * 2);
			send_b64(img, BOARD_SCREEN_W * BOARD_SCREEN_H * 2);
			out("@END\n", 5);
			free(img);
		}
	} else {
		int n = snprintf(head, sizeof(head), "@SHOT %d %d %d %lu\n", w, h, bits, (unsigned long)row_bytes);
		out(head, n);
		send_b64((const uint8 *)palette, 256 * 2);
		send_b64(pixels, (size_t)row_bytes * h);
		out("@END\n", 5);
	}
	xSemaphoreGive(out_lock);
}

/* US keyboard: ASCII -> ADB key code, high bit = needs Shift */
static int adb_for_char(char c)
{
	static const char lower[] = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\0lj'k;\\,/nm.";
	static const char upper[] = "ASDFHGZXCV\0BQWERYT!@#$^%+(&_*)}OU{IP\0LJ\"K:|<?NM>";
	if (c == ' ') return 49;
	if (c == '\n') return 36;
	if (c == '\t') return 48;
	for (int i = 0; i < (int)sizeof(lower) - 1; i++) {
		if (lower[i] && lower[i] == c) return i;
		if (upper[i] && upper[i] == c) return i | 0x100;
	}
	if (c == '`') return 50;
	if (c == '~') return 50 | 0x100;
	return -1;
}

int control_adb_for_char(char c) { return adb_for_char(c); }

static void tap(int code)
{
	ADBKeyDown(code);
	vTaskDelay(pdMS_TO_TICKS(40));
	ADBKeyUp(code);
	vTaskDelay(pdMS_TO_TICKS(40));
}

/* "type hello" types text; "cmd o" presses Command-O */
static void type_text(const char *s)
{
	for (; *s; s++) {
		int k = adb_for_char(*s);
		if (k < 0) continue;
		if (k & 0x100) ADBKeyDown(56);
		tap(k & 0xff);
		if (k & 0x100) ADBKeyUp(56);
	}
}

/* "wifi <hex ssid> <hex password>": hex so spaces and quotes survive. The
 * password is never printed. */
static bool unhex(const char *in, char *out, size_t size)
{
	size_t n = 0;
	while (in[0] && in[1] && in[0] != ' ' && n + 1 < size) {
		unsigned v;
		if (sscanf(in, "%2x", &v) != 1) return false;
		out[n++] = (char)v;
		in += 2;
	}
	out[n] = 0;
	return true;
}

static void set_wifi(const char *args)
{
	char ssid[33], pass[65];
	const char *sp = strchr(args, ' ');
	bool ok = unhex(args, ssid, sizeof(ssid)) && (!sp || unhex(sp + 1, pass, sizeof(pass)));
	if (!sp) pass[0] = 0;
	ok = ok && ssid[0] && net_set_network(ssid, pass);
	memset(pass, 0, sizeof(pass));
	if (!ok) out("@ERR wifi\n", 10);
}

static int b64_value(char c)
{
	const char *p = strchr(b64, c);
	return (c && p) ? (int)(p - b64) : -1;
}

/* Decode base64 in place; returns the byte count, or -1 */
static int b64_decode(char *text)
{
	uint8 *out = (uint8 *)text;
	int n = 0, bits = 0;
	uint32 acc = 0;
	for (const char *p = text; *p && *p != '='; p++) {
		int v = b64_value(*p);
		if (v < 0) return -1;
		acc = (acc << 6) | (uint32)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out[n++] = (uint8)(acc >> bits);
		}
	}
	return n;
}

/* "radio begin", "radio data <offset> <length> <base64>", "radio end",
 * "radio version". The offset and length catch lost bytes and repeats: a
 * chunk is written only if it starts where the last one ended and decodes
 * to the stated length. The radio checks the whole image again at "end". */
extern volatile bool emulator_paused;

static void radio(char *args)
{
	static uint32 expected;
	char reply[48];
	bool ok = true;
	if (strcmp(args, "begin") == 0) {
		/* Pause the Mac: its memory traffic slows the screen's interrupt
		 * enough that bytes from the USB link get dropped. */
		emulator_paused = true;
		ok = net_radio_update_begin();
		expected = 0;
	}
	else if (strncmp(args, "data ", 5) == 0) {
		unsigned long offset, length;
		int used = 0;
		if (sscanf(args + 5, "%lu %lu %n", &offset, &length, &used) < 2 || !used) ok = false;
		else if (offset != expected) {
			int n = snprintf(reply, sizeof(reply), "@AT %lu\n", (unsigned long)expected);
			out(reply, n);
			return;
		} else {
			char *text = args + 5 + used;
			int n = b64_decode(text);
			if (n != (int)length) ESP_LOGE("control", "radio chunk at %lu: %d bytes, expected %lu", offset, n, length);
			ok = n == (int)length && net_radio_update_write((uint8_t *)text, (uint32_t)n);
			if (ok) expected += (uint32)n;
		}
	}
	else if (strcmp(args, "end") == 0) {
		ok = net_radio_update_finish();
		if (ok) {
			out("@OK\n", 4);
			vTaskDelay(pdMS_TO_TICKS(500));
			esp_restart();	/* bring the link up again with the new radio firmware */
		}
	}
	else if (strcmp(args, "version") == 0) {
		int n = snprintf(reply, sizeof(reply), "@RADIO ");
		n += net_radio_version(reply + n, sizeof(reply) - n);
		reply[n++] = '\n';
		out(reply, n);
		return;
	}
	else ok = false;
	if (ok) out("@OK\n", 4);
	else out("@ERR radio\n", 11);
}

static volatile bool chime_playing;	/* one chime at a time: the player's buffers are shared */

static void chime_task(void *arg)
{
	port_t port = (port_t)(intptr_t)arg;	/* another command may come in from the other port meanwhile */
	char path[96], why[200], reply[220];
	int n = 0;
	if (!settings_chime_path(path, sizeof(path), true, why, sizeof(why))) n = snprintf(reply, sizeof(reply), "@ERR %s\n", why);
	else if (!audio_play_chime(path)) n = snprintf(reply, sizeof(reply), "@ERR %s didn't play\n", path);
	else n = snprintf(reply, sizeof(reply), "@OK\n");
	out_to(port, reply, n < (int)sizeof(reply) ? n : (int)sizeof(reply) - 1);
	chime_playing = false;
	vTaskDelete(NULL);
}

static void handle(char *line)
{
	int a, b;
	if (strcmp(line, "shot") == 0) screenshot();
	else if (strncmp(line, "type ", 5) == 0) type_text(line + 5);
	else if (strncmp(line, "cmd ", 4) == 0 && line[4]) {
		int k = adb_for_char(line[4]);
		if (k >= 0) {
			ADBKeyDown(55);
			vTaskDelay(pdMS_TO_TICKS(40));
			tap(k & 0xff);
			ADBKeyUp(55);
		}
	}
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
	else if (strncmp(line, "wifi ", 5) == 0) set_wifi(line + 5);
	else if (strncmp(line, "radio ", 6) == 0) { radio(line + 6); return; }
	else if (strncmp(line, "tz ", 3) == 0) net_set_timezone(line + 3);
	else if (strcmp(line, "net") == 0) {
		char s[160];
		int n = net_status(s, sizeof(s));
		out(s, n);
	}
	else if (strcmp(line, "tasks") == 0) {
		/* CPU time per task since boot, one "@T" line each */
		static char buf[2048];
		vTaskGetRunTimeStats(buf);
		for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) {
			out("@T ", 3);
			out(l, strlen(l));
			out("\n", 1);
		}
	}
	else if (strcmp(line, "panel") == 0) {
		char r[48];
		int n = snprintf(r, sizeof(r), "@PANEL %d pixels differ\n", video_panel_mismatches());
		out(r, n);
	}
	else if (sscanf(line, "press %d", &a) == 1 && a >= 1 && a <= 3) {
		out("@OK\n", 4);
		board_controls_press(a);
		return;
	}
	else if (strcmp(line, "pintest on") == 0) board_controls_pin_test(true);
	else if (strcmp(line, "pintest off") == 0) board_controls_pin_test(false);
	else if (strcmp(line, "chime") == 0) {
		/* Downloading the chime takes more stack than this task has; the new task answers.
		 * HTTPS needs about as much as the settings page's server gives it. */
		if (chime_playing) {
			out("@ERR a chime is already playing\n", 32);
			return;
		}
		chime_playing = true;
		if (xTaskCreatePinnedToCore(chime_task, "chime", 12288, (void *)(intptr_t)asked, 5, NULL, 0) != pdPASS) {
			chime_playing = false;
			out("@ERR no memory\n", 15);
		}
		return;
	}
	else if (strcmp(line, "bars") == 0) {
		/* Fifteen stripes, top to bottom on the Mac's screen: black, white, then each
		 * wired colour line on its own (R5 R4 R3 R2, G5 G4 G3 G2 G1, B5 B4 B3 B2). 60 s. */
		extern volatile bool video_hold;
		static const uint16 bars[15] = {0x0000, 0xffff, 1 << 15, 1 << 14, 1 << 13, 1 << 12, 1 << 10, 1 << 9,
		                                1 << 8, 1 << 7, 1 << 6, 1 << 4, 1 << 3, 1 << 2, 1 << 1};
		uint16 *panel = board_lcd_framebuffer();
		if (panel) {
			video_hold = true;
			vTaskDelay(pdMS_TO_TICKS(100));
			for (int y = 0; y < BOARD_SCREEN_H; y++) {
				uint16 c = bars[y * 15 / BOARD_SCREEN_H];
				uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
				for (int x = 0; x < BOARD_SCREEN_W; x++, p += BOARD_PANEL_W) *p = c;
			}
			board_lcd_flush(0, BOARD_PANEL_H);
			out("@OK\n", 4);
			vTaskDelay(pdMS_TO_TICKS(60000));
			video_hold = false;
		}
		return;
	}
	else if (strcmp(line, "ramp") == 0) {
		/* Four bands, top to bottom on the Mac's screen: grey, red, green, blue, each
		 * rising in 32 steps from left to right. A colour wire that is off, stuck or
		 * swapped shows as a band that doesn't rise evenly, or a grey that isn't grey. 120 s. */
		extern volatile bool video_hold;
		uint16 *panel = board_lcd_framebuffer();
		if (panel) {
			video_hold = true;
			vTaskDelay(pdMS_TO_TICKS(100));
			for (int y = 0; y < BOARD_SCREEN_H; y++) {
				int band = y * 4 / BOARD_SCREEN_H;
				uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
				for (int x = 0; x < BOARD_SCREEN_W; x++, p += BOARD_PANEL_W) {
					int i = x * 32 / BOARD_SCREEN_W;
					uint16 r = i << 11, g = ((i << 1) | (i >> 4)) << 5, b = i;
					*p = band == 0 ? (r | g | b) : band == 1 ? r : band == 2 ? g : b;
				}
			}
			board_lcd_flush(0, BOARD_PANEL_H);
			out("@OK\n", 4);
			vTaskDelay(pdMS_TO_TICKS(120000));
			video_hold = false;
		}
		return;
	}
	else if (strcmp(line, "lines") == 0) {
		/* Four bands, top to bottom on the Mac's screen: white, red, green, blue, each drawn
		 * as one-pixel lines with black between. In the left half the lines stand upright,
		 * so the colour wires change once per panel row; in the right half they lie flat, so
		 * the wires change at every pixel. Both halves should look alike: a half that is
		 * tinted or dimmer shows wires too slow for the pixel clock. 120 s. */
		extern volatile bool video_hold;
		static const uint16 on[4] = {0xffff, 0xf800, 0x07e0, 0x001f};
		uint16 *panel = board_lcd_framebuffer();
		if (panel) {
			video_hold = true;
			vTaskDelay(pdMS_TO_TICKS(100));
			for (int y = 0; y < BOARD_SCREEN_H; y++) {
				uint16 c = on[y * 4 / BOARD_SCREEN_H];
				uint16 *p = panel + (BOARD_PANEL_W - 1 - y);
				for (int x = 0; x < BOARD_SCREEN_W; x++, p += BOARD_PANEL_W)
					*p = ((x < BOARD_SCREEN_W / 2 ? x : y) & 1) ? c : 0;
			}
			board_lcd_flush(0, BOARD_PANEL_H);
			out("@OK\n", 4);
			vTaskDelay(pdMS_TO_TICKS(120000));
			video_hold = false;
		}
		return;
	}
	else if (strcmp(line, "wirecheck") == 0) {
		/* Which screen wires land on ground or a supply at the screen end. Takes the
		 * pins from the screen, so the board restarts afterwards. */
		static const int pins[] = {26, 36, 3, 23, 5, 27, 22, 21, 48, 32, 4, 0, 33, 1, 2, 20, 47, 46};
		static const char *names[] = {"PCLK", "DE", "BL", "VSYNC", "HSYNC", "B2", "B3", "B4", "B5", "G1", "G2", "G3", "G4", "G5",
		                              "R2", "R3", "R4", "R5"};
		char r[96];
		for (int i = 0; i < 18; i++) {
			gpio_reset_pin((gpio_num_t)pins[i]);
			gpio_set_direction((gpio_num_t)pins[i], GPIO_MODE_INPUT);
			gpio_set_pull_mode((gpio_num_t)pins[i], GPIO_PULLUP_ONLY);
			vTaskDelay(pdMS_TO_TICKS(20));
			int up = gpio_get_level((gpio_num_t)pins[i]);
			gpio_set_pull_mode((gpio_num_t)pins[i], GPIO_PULLDOWN_ONLY);
			vTaskDelay(pdMS_TO_TICKS(20));
			int down = gpio_get_level((gpio_num_t)pins[i]);
			int n = snprintf(r, sizeof(r), "@WIRE %s GPIO %d %s\n", names[i], pins[i],
			                 !up && !down ? "GROUND" : up && down ? "HIGH (on a supply)" : "open (as it should be)");
			out(r, n);
		}
		out("@OK\n", 4);
		vTaskDelay(pdMS_TO_TICKS(500));
		esp_restart();
	}
	else if (strcmp(line, "ping") == 0) out("@PONG\n", 6);
	else return;
	if (strcmp(line, "shot") != 0) out("@OK\n", 4);
}

/* Bytes from one port: each whole line is a command */
static void take(port_t port, const uint8 *p, int n)
{
	static char line[PORTS][1500];	/* radio update lines carry 1368 base64 characters */
	static size_t len[PORTS];
	for (; n > 0; n--, p++) {
		if (*p == '\r' || *p == '\n') {
			line[port][len[port]] = 0;
			if (len[port]) {
				asked = port;
				if (port == PORT_USB) usb_stalled = false;
				handle(line[port]);
			}
			len[port] = 0;
		} else if (len[port] < sizeof(line[port]) - 1) {
			line[port][len[port]++] = (char)*p;
		}
	}
}

/* One task for both ports, so commands never run at the same time and the
 * second port costs no stack */
static void control_task(void *arg)
{
	static uint8 buf[256];
	for (;;) {
		/* Returns when the buffer is full or after 10 ms, so that's how long the
		 * other port can wait; 8 KB ring below */
		int n = uart_read_bytes(CONSOLE_UART, buf, sizeof(buf), pdMS_TO_TICKS(10));
		if (n > 0) take(PORT_UART, buf, n);
		if (!usb_ok) continue;
		while ((n = usb_serial_jtag_read_bytes(buf, sizeof(buf), 0)) > 0) take(PORT_USB, buf, n);
	}
}

void control_init(void)
{
	out_lock = xSemaphoreCreateMutex();
	uart_driver_install(CONSOLE_UART, 8192, 8192, 0, NULL, 0);
	uart_vfs_dev_use_driver(CONSOLE_UART);
	/* On-chip RAM is short, so only room for one command and a little of the
	 * log: whoever sends a command waits for its answer before the next */
	usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 2048, .rx_buffer_size = 2048};
	usb_ok = usb_serial_jtag_driver_install(&usb) == ESP_OK;
	if (usb_ok) usb_serial_jtag_vfs_use_driver();	/* the log there goes through it too */
	else ESP_LOGW("control", "the built-in USB port carries the log only");
	xTaskCreatePinnedToCore(control_task, "control", 4096, NULL, 6, NULL, 0);
}
