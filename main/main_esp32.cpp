/*
 * main_esp32.cpp - start-up, memory, interrupts and the 68k thread
 *
 * Core 1 runs only the 68k interpreter. Core 0 runs the 60 Hz tick, the
 * video converter, sound and the USB control link.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "rom_patches.h"
#include "macos_util.h"
#include "timer.h"
#include "user_strings.h"
#include "xpram.h"
#include "video.h"
#include "board.h"
#include "control.h"
#include "video_esp32.h"
#include "audio_esp32.h"
#include "net.h"
#include "board_controls.h"
#include "settings.h"
#include "setup.h"
#include "update.h"
#include "usb_input.h"
#include "mac_link.h"
#include "web_auth.h"
#include "mac_busy.h"
#include "adb.h"
#include "disks.h"
#include "mac_pause.h"

#include <dirent.h>
#include <strings.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "main";

int CPUType;
bool CPUIs68060;
int FPUType;
bool TwentyFourBitAddressing;
char *vde_sock;

uint32 InterruptFlags = 0;
uint16 emulated_ticks;
bool tick_inhibit;	/* set by the core while the Mac must not get ticks */

/* ---------------------------------------------------------------- alerts */

void ErrorAlert(const char *text) { ESP_LOGE(TAG, "%s", text); }
void WarningAlert(const char *text) { ESP_LOGW(TAG, "%s", text); }
bool ChoiceAlert(const char *text, const char *pos, const char *neg)
{
	ESP_LOGW(TAG, "%s (answering %s)", text, neg);
	return false;
}

void QuitEmulator(void)
{
	ESP_LOGW(TAG, "Mac quit; restarting");
	SaveXPRAM();
	vTaskDelay(pdMS_TO_TICKS(200));
	esp_restart();
}

void FlushCodeCache(void *start, uint32 size) { (void)start; (void)size; }

/* ---------------------------------------------------------------- mutexes */

struct B2_mutex {
	SemaphoreHandle_t sem;
};

B2_mutex *B2_create_mutex(void)
{
	B2_mutex *m = new B2_mutex;
	m->sem = xSemaphoreCreateMutex();
	return m;
}
void B2_lock_mutex(B2_mutex *m) { xSemaphoreTake(m->sem, portMAX_DELAY); }
void B2_unlock_mutex(B2_mutex *m) { xSemaphoreGive(m->sem); }
void B2_delete_mutex(B2_mutex *m)
{
	vSemaphoreDelete(m->sem);
	delete m;
}

/* ---------------------------------------------------------------- interrupts */

void SetInterruptFlag(uint32 flag) { __atomic_fetch_or(&InterruptFlags, flag, __ATOMIC_SEQ_CST); }
void ClearInterruptFlag(uint32 flag) { __atomic_fetch_and(&InterruptFlags, ~flag, __ATOMIC_SEQ_CST); }

/* Called by the interpreter every 65536 instructions. */
static volatile uint32 instr_blocks;	/* 65536-instruction blocks run */
static volatile uint32 best_block_cycles = 0xffffffff;	/* fastest block since the last report */
volatile bool emulator_paused;	/* set while the radio is being updated, or a disk copied */
static volatile bool emulator_parked;	/* the 68k is waiting in here */
void cpu_do_check_ticks(void)
{
	if (emulator_paused) {
		emulator_parked = true;
		while (emulator_paused) vTaskDelay(pdMS_TO_TICKS(50));
		emulator_parked = false;
	}
	static uint32 last;
	uint32 now = esp_cpu_get_cycle_count();
	uint32 d = now - last;
	last = now;
	if (d < best_block_cycles) best_block_cycles = d;
	instr_blocks++;
}

static uint8 last_xpram[XPRAM_SIZE];

static void one_second(void)
{
	WriteMacInt32(0x20c, TimerDateTime());
	SetInterruptFlag(INTFLAG_1HZ);
	TriggerInterrupt();
	mac_busy_update();

	static int seconds;
	static uint32 last_blocks;
	if (seconds % 10 == 9) {
		uint32 b = instr_blocks;
		uint32 best = best_block_cycles;
		best_block_cycles = 0xffffffff;
		extern volatile uint32 disk_reads, disk_read_kb, disk_read_us;
		static uint32 lr, lk, lu;
		ESP_LOGI(TAG, "on-chip RAM free: %u KB (largest block %u KB)", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
		         (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
		ESP_LOGI(TAG, "68k: %.1f MIPS average, %.1f MIPS flat out (%lu cycles per instruction), busy %d%%; disk: %lu reads, %lu KB, %lu ms",
		         (b - last_blocks) * 65536.0 / 10e6, 400.0 * 65536 / best, (unsigned long)(best / 65536), mac_busy_percent(),
		         (unsigned long)(disk_reads - lr), (unsigned long)(disk_read_kb - lk), (unsigned long)((disk_read_us - lu) / 1000));
		lr = disk_reads; lk = disk_read_kb; lu = disk_read_us;
		last_blocks = b;
	}
	if (++seconds >= 60) {
		seconds = 0;
		if (memcmp(last_xpram, XPRAM, XPRAM_SIZE)) {
			video_hook_frame_banks();
	memcpy(last_xpram, XPRAM, XPRAM_SIZE);
			SaveXPRAM();
		}
	}
}

/* 60.15 Hz, like the real VBL */
static void tick_task(void *arg)
{
	TickType_t last = xTaskGetTickCount();
	uint64 next = GetTicks_usec();
	int ticks = 0;
	for (;;) {
		next += 16625;
		int64 wait = (int64)(next - GetTicks_usec());
		if (wait > 1000) vTaskDelay(pdMS_TO_TICKS(wait / 1000));
		if (++ticks >= 60) {
			ticks = 0;
			one_second();
		}
		if (tick_inhibit) continue;
		if (ROMVersion != ROM_VERSION_CLASSIC || HasMacStarted()) {
			SetInterruptFlag(INTFLAG_60HZ);
			TriggerInterrupt();
		}
		(void)last;
	}
}

static void cpu_task(void *arg)
{
	ESP_LOGI(TAG, "68k running on core %d", xPortGetCoreID());
	Start680x0();
	QuitEmulator();
}

/* ---------------------------------------------------------------- USB mouse and keyboard */

bool mac_started_flag(void);

extern "C" void mac_mouse_moved(int x, int y) { if (mac_started_flag()) ADBMouseMoved(x, y); }
extern "C" void mac_mouse_button(bool down) { if (!mac_started_flag()) return; if (down) ADBMouseDown(0); else ADBMouseUp(0); }
extern "C" void mac_key(int code, bool down) { if (!mac_started_flag()) return; if (down) ADBKeyDown(code); else ADBKeyUp(code); }

/* ---------------------------------------------------------------- buttons */

extern void SysFlushAll(void);

static volatile bool mac_started;
bool mac_started_flag(void) { return mac_started; }
extern "C" bool mac_running(void) { return mac_started; }

extern "C" void mac_about(int *cpu, uint32_t *ram)
{
	*cpu = mac_started ? CPUType : 0;
	*ram = mac_started ? RAMSize : 0;
}

/* The 68k checks for a pause every 65536 instructions, about 20 ms. Between
 * instructions no disk call is half done, so after a flush the files are whole. */
extern "C" bool mac_pause(void)
{
	if (!mac_started) return true;
	emulator_paused = true;
	for (int i = 0; i < 100 && !emulator_parked; i++) vTaskDelay(pdMS_TO_TICKS(20));
	if (!emulator_parked) {
		emulator_paused = false;
		ESP_LOGW(TAG, "the 68k didn't stop");
		return false;
	}
	SaveXPRAM();
	SysFlushAll();
	ESP_LOGI(TAG, "Mac paused");
	return true;
}

extern "C" void mac_resume(void)
{
	if (!mac_started || !emulator_paused) return;
	emulator_paused = false;
	ESP_LOGI(TAG, "Mac carries on");
}

/* Save PRAM and the disk, then restart, shut down or start setup */
static void stop_now(controls_action action)
{
	if (mac_started) {
		SaveXPRAM();
		SysFlushAll();
		/* The owner used the Mac and chose to stop: this version works */
		if (esp_timer_get_time() > 120 * 1000000LL) update_keep_running_version();
	}
	if (action == CONTROLS_SHUT_DOWN) board_controls_sleep();
	if (action == CONTROLS_SETUP) {
		web_auth_set(NULL);	/* the way back in when the pages' password is forgotten */
		setup_request_next_start();
	}
	esp_restart();
}

static void restart_now(void) { stop_now(CONTROLS_RESTART); }

/* Restart asks Mac OS first, so applications can ask to save (mac_link.h).
 * Not while the Mac is held still: it can't answer then. */
static void on_button(controls_action action)
{
	if (action == CONTROLS_RESTART && mac_started && !emulator_paused) mac_link_restart();
	else stop_now(action);
}

/* ---------------------------------------------------------------- start-up */



static bool has_suffix(const char *name, const char *suffix)
{
	size_t n = strlen(name), s = strlen(suffix);
	return n > s && strcasecmp(name + n - s, suffix) == 0;
}

/* First file in the card's root ending in one of the suffixes, or false. */
static bool find_on_card(const char *const *suffixes, char *path, size_t size)
{
	DIR *dir = opendir(BOARD_CARD_DIR);
	if (!dir) return false;
	bool found = false;
	struct dirent *e;
	while (!found && (e = readdir(dir))) {
		if (e->d_name[0] == '.') continue;
		for (int i = 0; suffixes[i] && !found; i++) {
			if (has_suffix(e->d_name, suffixes[i]) || strcasecmp(e->d_name, suffixes[i]) == 0) {
				snprintf(path, size, "%s/%s", BOARD_CARD_DIR, e->d_name);
				found = true;
			}
		}
	}
	closedir(dir);
	return found;
}

/* Every mounted disk on the card, the startup disk first: the Mac starts from
 * the first one that can (Basilisk II clears its own startup-disk setting). A
 * prefs file on the card that names disks keeps them. Disks deleted in the
 * Disks window go first, before the Mac has them open. */
extern "C" void disks_add_prefs(void)
{
	disks_delete_marked();
	if (PrefsFindString("disk")) return;
	disk_info_t *d = (disk_info_t *)heap_caps_malloc(DISKS_MAX * sizeof(disk_info_t), MALLOC_CAP_SPIRAM);
	int n = d ? disks_list(d, DISKS_MAX) : 0;
	char path[300];
	disks_given(NULL);
	for (int i = 0; i < n; i++) {
		if (!d[i].mounted) continue;
		snprintf(path, sizeof(path), "%s/%s", BOARD_CARD_DIR, d[i].file);
		PrefsAddString("disk", path);
		disks_given(d[i].file);
		ESP_LOGI(TAG, "%s%s", d[i].startup ? "startup disk: " : "disk: ", path);
	}
	free(d);
}

/* Settings the prefs file leaves out: the disks, and a ROM under any name
 * ("ROM", "68K.ROM", "Q650.ROM"...). */
static void find_card_files(void)
{
	char path[300];
	disks_add_prefs();
	static const char *const roms[] = {"ROM", ".rom", NULL};
	const char *rom = PrefsFindString("rom");
	FILE *f = rom ? fopen(rom, "rb") : NULL;
	if (f) fclose(f);
	else if (find_on_card(roms, path, sizeof(path))) PrefsReplaceString("rom", path);
}

static bool load_rom(void)
{
	const char *path = PrefsFindString("rom");
	FILE *f = path ? fopen(path, "rb") : NULL;
	if (!f) {
		ESP_LOGE(TAG, "no ROM file at %s", path ? path : "(none)");
		return false;
	}
	fseek(f, 0, SEEK_END);
	ROMSize = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (ROMSize != 512 * 1024 && ROMSize != 1024 * 1024) {
		ESP_LOGE(TAG, "ROM is %lu bytes; a 68k ROM is 512 KB or 1 MB", (unsigned long)ROMSize);
		fclose(f);
		return false;
	}
	ROMBaseHost = (uint8 *)heap_caps_malloc(ROMSize, MALLOC_CAP_SPIRAM);
	bool ok = ROMBaseHost && fread(ROMBaseHost, 1, ROMSize, f) == ROMSize;
	fclose(f);
	if (ok) ESP_LOGI(TAG, "ROM %s, checksum %02X%02X%02X%02X", path,
	                 ROMBaseHost[0], ROMBaseHost[1], ROMBaseHost[2], ROMBaseHost[3]);
	return ok;
}

extern "C" void app_main(void)
{
	ESP_LOGI(TAG, "Macintosh Mini ESP32");
	control_init();

	if (!board_lcd_init()) ESP_LOGE(TAG, "screen failed; carrying on without it");
	setup_wait_for_card();

	net_init();	/* after the card: the C5 link shares the SD controller */
	board_controls_init(on_button);
	audio_board_init();
	setup_run(setup_requested());
	settings_start_dimmer();
	mac_link_start();
	mac_link_start_restarts(restart_now);

	char chime[96];
	if (settings_chime_path(chime, sizeof(chime), false, NULL, 0)) audio_play_chime(chime);

	int argc = 0;
	char **argv = NULL;
	PrefsInit(NULL, argc, argv);
	find_card_files();

	RAMSize = PrefsFindInt32("ramsize") & 0xfff00000;
	size_t free_psram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
	const size_t reserve = 4 * 1024 * 1024;	/* ROM, frame buffers, panel */
	if (RAMSize + reserve > free_psram) RAMSize = (free_psram - reserve) & 0xfff00000;
	if (RAMSize < 8 * 1024 * 1024) {
		ESP_LOGE(TAG, "%s", GetString(STR_NO_PSRAM_ERR));
		return;
	}
	RAMBaseHost = (uint8 *)heap_caps_calloc(1, RAMSize, MALLOC_CAP_SPIRAM);
	if (!RAMBaseHost) {
		ESP_LOGE(TAG, "%s", GetString(STR_NO_PSRAM_ERR));
		return;
	}
	ESP_LOGI(TAG, "Mac RAM: %lu MB", (unsigned long)(RAMSize >> 20));

	if (!load_rom()) return;

	/* AppleTalk over Wi-Fi takes its address from the Wi-Fi one: give the
	 * radio a few seconds to join before the Mac's network starts */
	for (int i = 0; i < 100 && net_has_saved_network() && !net_connected(); i++) vTaskDelay(pdMS_TO_TICKS(100));

	if (!InitAll(NULL)) {
		ESP_LOGE(TAG, "Basilisk II init failed");
		return;
	}
	video_hook_frame_banks();
	memcpy(last_xpram, XPRAM, XPRAM_SIZE);

	mac_started = true;
	usb_input_init();
	xTaskCreatePinnedToCore(tick_task, "tick", 4096, NULL, 10, NULL, 0);
	/* Low priority: the 68k only rests while Mac OS is idle, so anything else
	 * that lands on core 1 (lwIP, Wi-Fi, timers) has to be able to preempt it. */
	/* The 68k's stack is reserved at build time in on-chip RAM, so it can't
	 * lose out at start-up to Wi-Fi and the bigger cache. */
	static StackType_t cpu_stack[24 * 1024 / sizeof(StackType_t)];
	static StaticTask_t cpu_tcb;
	xTaskCreateStaticPinnedToCore(cpu_task, "68k", sizeof(cpu_stack) / sizeof(StackType_t), NULL, 5, cpu_stack, &cpu_tcb, 1);
	update_start();
}
