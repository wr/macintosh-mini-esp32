/*
 * timer_esp32.cpp - Time Manager clock on esp_timer
 *
 * tm_time_t is microseconds since boot. The Mac's wall clock comes from the
 * host's time() plus the local time zone offset in prefs ("tzoffset").
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "sysdeps.h"
#include "macos_util.h"
#include "timer.h"
#include "prefs.h"

#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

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

/* The CPU core spins in STOP until an interrupt; nothing to do here yet. */
void idle_wait(void) {}
void idle_resume(void) {}
