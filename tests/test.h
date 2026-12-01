/*
 * test.h - the few lines of test framework: CHECK counts, RUN names the test
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdio.h>
#include <string.h>

static int checks, fails;

#define CHECK(x) \
	do { \
		checks++; \
		if (!(x)) fails++, printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); \
	} while (0)

/* Two strings the same; says what it got when they aren't */
#define CHECK_STR(got, want) \
	do { \
		const char *g_ = (got), *w_ = (want); \
		checks++; \
		if (strcmp(g_, w_) != 0) fails++, printf("  FAILED %s:%d: got \"%s\", wanted \"%s\"\n", __FILE__, __LINE__, g_, w_); \
	} while (0)

/* A message for the owner that says the thing it should */
#define CHECK_SAYS(got, part) \
	do { \
		const char *g_ = (got); \
		checks++; \
		if (!strstr(g_, (part))) fails++, printf("  FAILED %s:%d: \"%s\" doesn't say \"%s\"\n", __FILE__, __LINE__, g_, (part)); \
	} while (0)

#define RUN(test) \
	do { \
		printf("%s\n", #test); \
		test(); \
	} while (0)

#define DONE() (printf("%d checks, %d failed\n", checks, fails), fails ? 1 : 0)
