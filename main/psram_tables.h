/*
 * psram_tables.h - force-included into upstream's uae_cpu/memory.cpp
 *
 * Puts the 68k memory map (64K bank pointers, 256 KB) in PSRAM, which frees
 * on-chip RAM for a bigger cache. Declaring it here with a section attribute,
 * before memory.cpp defines it, carries the placement over to the definition.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "m68k.h"
#include "memory.h"

extern addrbank *mem_banks[65536] __attribute__((section(".ext_ram.bss.mem_banks")));
