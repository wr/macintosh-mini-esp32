/*
 * timer_esp32.cpp - Time Manager clock on esp_timer, and the 68k's rest
 *
 * tm_time_t is microseconds since boot. The Mac's wall clock comes from the
 * host's time() plus the local time zone offset in prefs ("tzoffset").
 * When Mac OS is idle the 68k sleeps until the Mac's next interrupt.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "main.h"
#include "macos_util.h"
#include "timer.h"
#include "prefs.h"
#include "mac_busy.h"

#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

uint64 GetTicks_usec(void) { return (uint64)esp_timer_get_time(); }

void Delay_usec(uint64 usec)
{
	if (usec >= 2000)
		vTaskDelay(pdMS_TO_TICKS(usec / 1000));
	else
		esp_rom_delay_us((uint32_t)usec);
}

void timer_current_time(tm_time_t &t) { t = esp_timer_get_time(); }
void timer_add_time(tm_time_t &res, tm_time_t a, tm_time_t b) { res = a + b; }
void timer_sub_time(tm_time_t &res, tm_time_t a, tm_time_t b) { res = a - b; }
int timer_cmp_time(tm_time_t a, tm_time_t b) { return a < b ? -1 : (a > b ? 1 : 0); }

/* Mac time: positive = milliseconds, negative = -microseconds */
void timer_mac2host_time(tm_time_t &res, int32 mactime)
{
	res = mactime > 0 ? (tm_time_t)mactime * 1000 : -(tm_time_t)mactime;
}

int32 timer_host2mac_time(tm_time_t hosttime)
{
	if (hosttime < 0) return 0;
	if (hosttime > 0x7fffffff) return (int32)(hosttime / 1000);
	return -(int32)hosttime;
}

void Microseconds(uint32 &hi, uint32 &lo)
{
	uint64 t = GetTicks_usec();
	hi = (uint32)(t >> 32);
	lo = (uint32)t;
}

/* Seconds since 1 Jan 1904, local time */
uint32 TimerDateTime(void)
{
	return TimeToMacTime(time(NULL)) + PrefsFindInt32("tzoffset");
}

/* ---------------------------------------------------------------- rest when idle */

/* With the "idlewait" pref, Mac OS's idle loop calls idle_wait() whenever no
 * events are waiting (upstream's SynchIdleTime patch). The 68k then sleeps
 * until something gives the Mac an interrupt: the 60 Hz and 1 Hz ticks, ADB
 * mouse and keys, sound, the network. Each of those sets its interrupt flag
 * and then calls TriggerInterrupt(), which calls idle_resume(). The modem port
 * and the disks answer inside the 68k's own calls, so nothing waits on them.
 * A semaphore rather than a task notification: drivers the 68k calls into
 * (the card, the network) may wait on notifications of their own. */
static StaticSemaphore_t wake_buf;
static SemaphoreHandle_t wake;
static volatile uint32 asleep_usec;	/* time spent asleep since boot; wraps every 71 minutes */

void idle_wait(void)
{
	if (!wake) __atomic_store_n(&wake, xSemaphoreCreateBinaryStatic(&wake_buf), __ATOMIC_SEQ_CST);
	xSemaphoreTake(wake, 0);	/* wakes from before: the 68k has seen those interrupts */
	if (__atomic_load_n(&InterruptFlags, __ATOMIC_SEQ_CST)) return;	/* one is waiting to be taken */
	uint32 t = (uint32)esp_timer_get_time();
	xSemaphoreTake(wake, pdMS_TO_TICKS(20));	/* the 60 Hz tick comes first; this is in case it stops */
	asleep_usec += (uint32)esp_timer_get_time() - t;
}

void idle_resume(void)
{
	SemaphoreHandle_t w = __atomic_load_n(&wake, __ATOMIC_SEQ_CST);
	if (w) xSemaphoreGive(w);
}

/* The share of the last few seconds the 68k was awake, and the same for core
 * 0, which runs everything else (from its idle task's run time; both counters
 * are microseconds) */
#define BUSY_SECONDS 3
static volatile int busy_percent, board_busy;

void mac_busy_update(void)
{
	static uint32 at[BUSY_SECONDS], asleep[BUSY_SECONDS], idle0[BUSY_SECONDS];	/* the oldest is at [i] */
	static int i;
	static bool started;
	uint32 now = (uint32)esp_timer_get_time(), slept = asleep_usec;
	uint32 rest0 = (uint32)ulTaskGetIdleRunTimeCounterForCore(0);
	if (!started) {	/* count from the Mac's start, not the board's */
		for (int k = 0; k < BUSY_SECONDS; k++) {
			at[k] = now;
			asleep[k] = slept;
			idle0[k] = rest0;
		}
		started = true;
		return;
	}
	uint32 span = now - at[i], idle = slept - asleep[i], spare = rest0 - idle0[i];
	at[i] = now;
	asleep[i] = slept;
	idle0[i] = rest0;
	i = (i + 1) % BUSY_SECONDS;
	if (span == 0) return;
	if (idle > span) idle = span;
	if (spare > span) spare = span;
	busy_percent = (int)(100 - (uint64)idle * 100 / span);
	board_busy = (int)(100 - (uint64)spare * 100 / span);
}

int mac_busy_percent(void) { return busy_percent; }
int board_busy_percent(void) { return board_busy; }
