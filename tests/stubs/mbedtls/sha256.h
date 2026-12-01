/*
 * The tests' stand-in for mbedtls/sha256.h: only the download of our own disk
 * uses it, and no test downloads
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stddef.h>
#include <string.h>

typedef struct { int unused; } mbedtls_sha256_context;
static inline void mbedtls_sha256_init(mbedtls_sha256_context *c) { (void)c; }
static inline int mbedtls_sha256_starts(mbedtls_sha256_context *c, int is224) { (void)c, (void)is224; return 0; }
static inline int mbedtls_sha256_update(mbedtls_sha256_context *c, const unsigned char *d, size_t n) { (void)c, (void)d, (void)n; return 0; }
static inline int mbedtls_sha256_finish(mbedtls_sha256_context *c, unsigned char out[32]) { (void)c; memset(out, 0, 32); return 0; }
static inline void mbedtls_sha256_free(mbedtls_sha256_context *c) { (void)c; }
