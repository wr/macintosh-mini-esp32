/*
 * sysdeps.h - Basilisk II system dependencies for the ESP32-P4
 *
 * The 68k core is upstream Basilisk II (third_party/macemu). This header
 * tells it what the host looks like: a 32-bit little-endian RISC-V running
 * ESP-IDF, with the classic UAE CPU in "memory banks" addressing mode.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef SYSDEPS_H
#define SYSDEPS_H

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "user_strings_esp32.h"

/* Emulation model: UAE 68040 interpreter, every Mac access through the bank
 * table (no MMU tricks needed, works with RAM and ROM anywhere in PSRAM). */
#define REAL_ADDRESSING 0
#define DIRECT_ADDRESSING 0
#define EMULATED_68K 1
#define USE_PREFETCH_BUFFER 0
#define ROM_IS_WRITE_PROTECTED 1
#define SAVE_MEMORY_BANKS 1

#define SUPPORTS_EXTFS 0
#define SUPPORTS_UDP_TUNNEL 1	/* AppleTalk over Wi-Fi, ether_esp32.cpp */

/* Sizes the core's #if tests read. long double is 128-bit software maths on
 * RISC-V, so the FPU emulation uses double (64-bit) registers. */
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8
#define SIZEOF_VOID_P 4
#define SIZEOF_FLOAT 4
#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_DOUBLE 16

/* Basic types */
typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef unsigned int uint32;	/* upstream expects int, not long */
typedef int int32;
#ifndef _UINT64
typedef uint64_t uint64;
#define _UINT64
#endif
typedef int64_t int64;
#define VAL64(a) (a##LL)
#define UVAL64(a) (a##uLL)
typedef uint32 uintptr;
typedef int32 intptr;
typedef int64 loff_t_b2;
#define loff_t loff_t_b2
#ifndef HAVE_CADDR_T
typedef char *caddr_t;
#endif

/* Time Manager clock: microseconds since boot */
typedef int64 tm_time_t;

#define UNKNOWN_FLOAT_FORMAT 0
#define IEEE_FLOAT_FORMAT 1
#define VAX_FLOAT_FORMAT 2
#define IBM_FLOAT_FORMAT 3
#define C4X_FLOAT_FORMAT 4
#define HOST_FLOAT_FORMAT IEEE_FLOAT_FORMAT

#define uae_s8 int8
#define uae_u8 uint8
#define uae_s16 int16
#define uae_u16 uint16
#define uae_s32 int32
#define uae_u32 uint32
#define uae_s64 int64
#define uae_u64 uint64
typedef uae_u32 uaecptr;

extern uint64 GetTicks_usec(void);
extern void Delay_usec(uint64 usec);

/* Network byte order helpers some core files use without including them */
#ifndef htons
static inline uint16 htons(uint16 x) { return __builtin_bswap16(x); }
static inline uint16 ntohs(uint16 x) { return __builtin_bswap16(x); }
static inline uint32 htonl(uint32 x) { return __builtin_bswap32(x); }
static inline uint32 ntohl(uint32 x) { return __builtin_bswap32(x); }
#endif

/* Big-endian Mac memory on a little-endian host. 68020+ code may access
 * words and longs at odd addresses, so every access goes through memcpy,
 * which the compiler turns into the cheapest safe load. */
static inline uae_u32 do_get_mem_long(uae_u32 *a) { uint32 x; memcpy(&x, a, 4); return __builtin_bswap32(x); }
static inline uae_u32 do_get_mem_word(uae_u16 *a) { uint16 x; memcpy(&x, a, 2); return __builtin_bswap16(x); }
static inline void do_put_mem_long(uae_u32 *a, uae_u32 v) { v = __builtin_bswap32(v); memcpy(a, &v, 4); }
static inline void do_put_mem_word(uae_u16 *a, uae_u32 v) { uint16 x = __builtin_bswap16((uint16)v); memcpy(a, &x, 2); }
#define HAVE_OPTIMIZED_BYTESWAP_32
static inline uae_u32 do_byteswap_32(uae_u32 v) { return __builtin_bswap32(v); }
#define HAVE_OPTIMIZED_BYTESWAP_16
static inline uae_u32 do_byteswap_16(uae_u32 v) { return __builtin_bswap16((uint16)v); }

#define do_get_mem_byte(a) ((uae_u32) * ((uae_u8 *)(a)))
#define do_put_mem_byte(a, v) (*(uae_u8 *)(a) = (v))

#define call_mem_get_func(func, addr) ((*func)(addr))
#define call_mem_put_func(func, addr, v) ((*func)(addr, v))
#define __inline__ inline
#define CPU_EMU_SIZE 0
#undef NO_INLINE_MEMORY_ACCESS
#undef MD_HAVE_MEM_1_FUNCS
#define ENUMDECL typedef enum
#define ENUMNAME(name) name
#define write_log printf
#define ASM_SYM(a)
#ifndef REGPARAM
#define REGPARAM
#endif
#define REGPARAM2
#ifndef UNUSED
#define UNUSED(x) ((void)x)
#endif
#define unlikely(x) __builtin_expect(!!(x), 0)
#define likely(x) __builtin_expect(!!(x), 1)
#define ALWAYS_INLINE inline __attribute__((always_inline))
#define memptr uint32

/* The interpreter's 64K-entry opcode table (256 KB) lives in PSRAM, like the
 * memory map (psram_tables.h), so on-chip RAM can go to a bigger cache; the cache keeps
 * the busy entries close. This declaration comes before upstream's, and its
 * section attribute carries over to the definition in newcpu.cpp. */
#ifdef __cplusplus
extern void (*cpufunctbl[65536])(uae_u32) __attribute__((section(".ext_ram.bss.cpufunctbl")));
#endif

#endif /* SYSDEPS_H */
