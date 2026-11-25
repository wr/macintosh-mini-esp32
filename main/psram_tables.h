/*
 * psram_tables.h - force-included into upstream's uae_cpu/memory.cpp
 *
 * The 68k memory map (256 KB of bank pointers) lives in PSRAM so the
 * on-chip RAM is free for Wi-Fi. Declaring it here, with a section
 * attribute, before memory.cpp defines it carries the placement over to
 * the definition. The cache keeps the busy entries close.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "m68k.h"
#include "memory.h"

extern addrbank *mem_banks[65536] __attribute__((section(".ext_ram.bss.mem_banks")));
