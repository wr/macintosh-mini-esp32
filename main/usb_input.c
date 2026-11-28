/*
 * usb_input.c - a USB mouse and keyboard on the NANO's USB-A port
 *
 * The P4's high-speed USB port runs as a host. Mice and keyboards (or one
 * wireless dongle that is both) are put in their boot protocol, the simple
 * fixed report every PC BIOS understands, and their reports become ADB mouse
 * and key events for the Mac. The mouse is tracked here and handed to the
 * Mac as an absolute position, which is how the rest of this port moves it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "usb_input.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/hid_host.h"
#include "usb/hid_usage_keyboard.h"
#include "usb/hid_usage_mouse.h"
#include "usb/usb_host.h"

static const char *TAG = "usb";

/* The Mac side: C wrappers for adb.cpp, in main_esp32.cpp */
extern void mac_mouse_moved(int x, int y);
extern void mac_mouse_button(bool down);
extern void mac_key(int code, bool down);
#define ADBMouseMoved mac_mouse_moved
#define ADBMouseDown(b) mac_mouse_button(true)
#define ADBMouseUp(b) mac_mouse_button(false)
#define ADBKeyDown(k) mac_key((k), true)
#define ADBKeyUp(k) mac_key((k), false)

#define SCREEN_W 640
#define SCREEN_H 480

/* USB keyboard usage (0x04-0x67) -> Mac key code; 0xff = none */
static const uint8_t usage_to_mac[0x68] = {
	[0 ... 0x67] = 0xff,
	[0x04] = 0x00, [0x05] = 0x0b, [0x06] = 0x08, [0x07] = 0x02, [0x08] = 0x0e, [0x09] = 0x03,	/* a b c d e f */
	[0x0a] = 0x05, [0x0b] = 0x04, [0x0c] = 0x22, [0x0d] = 0x26, [0x0e] = 0x28, [0x0f] = 0x25,	/* g h i j k l */
	[0x10] = 0x2e, [0x11] = 0x2d, [0x12] = 0x1f, [0x13] = 0x23, [0x14] = 0x0c, [0x15] = 0x0f,	/* m n o p q r */
	[0x16] = 0x01, [0x17] = 0x11, [0x18] = 0x20, [0x19] = 0x09, [0x1a] = 0x0d, [0x1b] = 0x07,	/* s t u v w x */
	[0x1c] = 0x10, [0x1d] = 0x06,	/* y z */
	[0x1e] = 0x12, [0x1f] = 0x13, [0x20] = 0x14, [0x21] = 0x15, [0x22] = 0x17,	/* 1 2 3 4 5 */
	[0x23] = 0x16, [0x24] = 0x1a, [0x25] = 0x1c, [0x26] = 0x19, [0x27] = 0x1d,	/* 6 7 8 9 0 */
	[0x28] = 0x24, [0x29] = 0x35, [0x2a] = 0x33, [0x2b] = 0x30, [0x2c] = 0x31,	/* return esc delete tab space */
	[0x2d] = 0x1b, [0x2e] = 0x18, [0x2f] = 0x21, [0x30] = 0x1e, [0x31] = 0x2a,	/* - = [ ] \ */
	[0x32] = 0x2a, [0x33] = 0x29, [0x34] = 0x27, [0x35] = 0x32, [0x36] = 0x2b,	/* (non-US #) ; ' ` , */
	[0x37] = 0x2f, [0x38] = 0x2c,	/* . / */
	[0x3a] = 0x7a, [0x3b] = 0x78, [0x3c] = 0x63, [0x3d] = 0x76, [0x3e] = 0x60, [0x3f] = 0x61,	/* F1-F6 */
	[0x40] = 0x62, [0x41] = 0x64, [0x42] = 0x65, [0x43] = 0x6d, [0x44] = 0x67, [0x45] = 0x6f,	/* F7-F12 */
	[0x46] = 0x69, [0x47] = 0x6b, [0x48] = 0x71,	/* print screen, scroll lock, pause -> F13-F15 */
	[0x49] = 0x72, [0x4a] = 0x73, [0x4b] = 0x74, [0x4c] = 0x75, [0x4d] = 0x77, [0x4e] = 0x79,	/* help home pgup del end pgdn */
	[0x4f] = 0x3c, [0x50] = 0x3b, [0x51] = 0x3d, [0x52] = 0x3e,	/* right left down up */
	[0x53] = 0x47, [0x54] = 0x4b, [0x55] = 0x43, [0x56] = 0x4e, [0x57] = 0x45, [0x58] = 0x4c,	/* clear / * - + enter */
	[0x59] = 0x53, [0x5a] = 0x54, [0x5b] = 0x55, [0x5c] = 0x56, [0x5d] = 0x57,	/* keypad 1-5 */
	[0x5e] = 0x58, [0x5f] = 0x59, [0x60] = 0x5b, [0x61] = 0x5c, [0x62] = 0x52, [0x63] = 0x41,	/* keypad 6-9 0 . */
	[0x64] = 0x0a, [0x67] = 0x51,	/* (non-US \) keypad = */
};

/* Modifier bits: ctrl shift alt gui, left then right. The Mac has one of each:
 * control, shift, option, command. */
static const uint8_t modifier_to_mac[4] = {0x36, 0x38, 0x3a, 0x37};
#define MAC_CAPS_LOCK 0x39

/* For the web page, which sends USB key codes too: the Mac key for a USB
 * usage, modifiers (0xe0-0xe7) included, or -1. Caps lock is passed through as
 * is: browsers already send it down while locked, as a Mac's key stays. */
int usb_usage_to_mac(int usage)
{
	if (usage >= 0xe0 && usage <= 0xe7) return modifier_to_mac[usage & 3];
	if (usage == HID_KEY_CAPS_LOCK) return MAC_CAPS_LOCK;
	if (usage < 0 || usage >= (int)sizeof(usage_to_mac) || usage_to_mac[usage] == 0xff) return -1;
	return usage_to_mac[usage];
}

static int mouse_x = SCREEN_W / 2, mouse_y = SCREEN_H / 2;
static uint8_t last_keys[6], last_mods;
static bool caps_locked;

#define MIN_CLICK_US 80000
static esp_timer_handle_t release_timer;
static SemaphoreHandle_t click_lock;	/* the HID task and the release timer both touch these */
static int64_t pressed_at;
static bool mac_button_down, usb_button_down;

static void release(void *arg)
{
	xSemaphoreTake(click_lock, portMAX_DELAY);
	if (mac_button_down && !usb_button_down) {	/* not pressed again meanwhile */
		mac_button_down = false;
		ADBMouseUp(0);
	}
	xSemaphoreGive(click_lock);
}

static void mouse_report(const uint8_t *d, size_t n)
{
	if (n < 3) return;
	int dx = (int8_t)d[1], dy = (int8_t)d[2];
	if (dx || dy) {
		mouse_x += dx;
		mouse_y += dy;
		if (mouse_x < 0) mouse_x = 0;
		if (mouse_x >= SCREEN_W) mouse_x = SCREEN_W - 1;
		if (mouse_y < 0) mouse_y = 0;
		if (mouse_y >= SCREEN_H) mouse_y = SCREEN_H - 1;
		ADBMouseMoved(mouse_x, mouse_y);
	}
	/* Any button is the Mac's one button. The Mac checks it about 60 times a
	 * second, and a click that's over between two checks is lost: hold every
	 * press for at least MIN_CLICK_US, releasing it late if need be. */
	bool down = d[0] & 7;
	xSemaphoreTake(click_lock, portMAX_DELAY);
	bool was = usb_button_down;
	usb_button_down = down;
	if (down && !was) {
		esp_timer_stop(release_timer);
		if (!mac_button_down) ADBMouseDown(0);
		mac_button_down = true;
		pressed_at = esp_timer_get_time();
	}
	xSemaphoreGive(click_lock);
	if (!down && was) {
		int64_t held = esp_timer_get_time() - pressed_at;
		if (held >= MIN_CLICK_US) release(NULL);
		else esp_timer_start_once(release_timer, MIN_CLICK_US - held);
	}
}

static bool contains(const uint8_t *keys, uint8_t k)
{
	for (int i = 0; i < 6; i++)
		if (keys[i] == k) return true;
	return false;
}

static void key(uint8_t usage, bool down)
{
	if (usage == HID_KEY_CAPS_LOCK) {
		/* A Mac's caps lock key stays down while locked */
		if (!down) return;
		caps_locked = !caps_locked;
		if (caps_locked) ADBKeyDown(MAC_CAPS_LOCK);
		else ADBKeyUp(MAC_CAPS_LOCK);
		return;
	}
	if (usage >= sizeof(usage_to_mac) || usage_to_mac[usage] == 0xff) return;
	if (down) ADBKeyDown(usage_to_mac[usage]);
	else ADBKeyUp(usage_to_mac[usage]);
}

static void keyboard_report(const uint8_t *d, size_t n)
{
	if (n < 8) return;
	const uint8_t *keys = d + 2;
	if (keys[0] == 1) return;	/* "too many keys at once": keep the last state */
	/* Modifiers: left and right of each count as one */
	uint8_t mods = d[0], m_now = (mods | mods >> 4) & 15, m_was = (last_mods | last_mods >> 4) & 15;
	for (int i = 0; i < 4; i++) {
		if ((m_now & (1 << i)) && !(m_was & (1 << i))) ADBKeyDown(modifier_to_mac[i]);
		if (!(m_now & (1 << i)) && (m_was & (1 << i))) ADBKeyUp(modifier_to_mac[i]);
	}
	for (int i = 0; i < 6; i++)
		if (last_keys[i] > 3 && !contains(keys, last_keys[i])) key(last_keys[i], false);
	for (int i = 0; i < 6; i++)
		if (keys[i] > 3 && !contains(last_keys, keys[i])) key(keys[i], true);
	memcpy(last_keys, keys, 6);
	last_mods = mods;
}

static void interface_event(hid_host_device_handle_t dev, const hid_host_interface_event_t event, void *arg)
{
	hid_host_dev_params_t p;
	if (hid_host_device_get_params(dev, &p) != ESP_OK) return;
	if (event == HID_HOST_INTERFACE_EVENT_INPUT_REPORT) {
		uint8_t data[64];
		size_t len = 0;
		if (hid_host_device_get_raw_input_report_data(dev, data, sizeof(data), &len) != ESP_OK) return;
		if (p.proto == HID_PROTOCOL_MOUSE) mouse_report(data, len);
		else if (p.proto == HID_PROTOCOL_KEYBOARD) keyboard_report(data, len);
	} else if (event == HID_HOST_INTERFACE_EVENT_DISCONNECTED) {
		ESP_LOGI(TAG, "%s unplugged", p.proto == HID_PROTOCOL_MOUSE ? "mouse" : "keyboard");
		if (p.proto == HID_PROTOCOL_KEYBOARD) {	/* let go of anything held */
			for (int i = 0; i < 6; i++) if (last_keys[i] > 3) key(last_keys[i], false);
			for (int i = 0; i < 4; i++) if ((last_mods | last_mods >> 4) & (1 << i)) ADBKeyUp(modifier_to_mac[i]);
			memset(last_keys, 0, sizeof(last_keys));
			last_mods = 0;
		}
		hid_host_device_close(dev);
	}
}

/* Connections arrive in the HID driver's task, which mustn't open devices itself */
static QueueHandle_t connected;

static void device_event(hid_host_device_handle_t dev, const hid_host_driver_event_t event, void *arg)
{
	if (event == HID_HOST_DRIVER_EVENT_CONNECTED) xQueueSend(connected, &dev, 0);
}

static void connect_task(void *arg)
{
	for (;;) {
		hid_host_device_handle_t dev;
		if (xQueueReceive(connected, &dev, portMAX_DELAY) != pdTRUE) continue;
		hid_host_dev_params_t p;
		if (hid_host_device_get_params(dev, &p) != ESP_OK) continue;
		if (p.proto != HID_PROTOCOL_MOUSE && p.proto != HID_PROTOCOL_KEYBOARD) continue;	/* no boot protocol */
		const hid_host_device_config_t cfg = {.callback = interface_event};
		if (hid_host_device_open(dev, &cfg) != ESP_OK) continue;
		hid_class_request_set_protocol(dev, HID_REPORT_PROTOCOL_BOOT);
		if (p.proto == HID_PROTOCOL_KEYBOARD) hid_class_request_set_idle(dev, 0, 0);
		if (hid_host_device_start(dev) == ESP_OK)
			ESP_LOGI(TAG, "%s plugged in", p.proto == HID_PROTOCOL_MOUSE ? "mouse" : "keyboard");
	}
}

static void usb_task(void *arg)
{
	const usb_host_config_t host = {.intr_flags = ESP_INTR_FLAG_LEVEL1};
	if (usb_host_install(&host) != ESP_OK) {
		ESP_LOGE(TAG, "USB host failed");
		vTaskDelete(NULL);
	}
	xTaskNotifyGive((TaskHandle_t)arg);
	for (;;) {
		uint32_t flags;
		usb_host_lib_handle_events(portMAX_DELAY, &flags);
		if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
	}
}

void usb_input_init(void)
{
	connected = xQueueCreate(4, sizeof(hid_host_device_handle_t));
	click_lock = xSemaphoreCreateMutex();
	const esp_timer_create_args_t t = {.callback = release, .name = "click"};
	esp_timer_create(&t, &release_timer);
	xTaskCreatePinnedToCore(usb_task, "usb", 4096, xTaskGetCurrentTaskHandle(), 5, NULL, 0);
	ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
	const hid_host_driver_config_t cfg = {
		.create_background_task = true,
		.task_priority = 5,
		.stack_size = 4096,
		.core_id = 0,
		.callback = device_event,
	};
	if (hid_host_install(&cfg) != ESP_OK) {
		ESP_LOGE(TAG, "HID driver failed");
		return;
	}
	xTaskCreatePinnedToCore(connect_task, "usb connect", 4096, NULL, 5, NULL, 0);
	ESP_LOGI(TAG, "USB-A port ready for a mouse and keyboard");
}
