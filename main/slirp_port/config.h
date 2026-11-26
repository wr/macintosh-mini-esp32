/*
 * config.h - what Basilisk II's slirp (third_party/macemu/BasiliskII/src/slirp)
 * needs to know about the ESP32: newlib's C library and lwIP's sockets.
 * Only the slirp sources see this file.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#define HAVE_UNISTD_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1
#define HAVE_STDINT_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_STRERROR 1
#define HAVE_STRDUP 1
#define HAVE_INET_ATON 1
#define SIZEOF_VOID_P 4	/* slirp_config.h sets SIZEOF_CHAR_P from this */
#define SIZEOF_CHAR_P 4
#define SIZEOF_SHORT 2
#define SIZEOF_INT 4
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

/* newlib's ctype.h takes the name _P for a character class; slirp uses it for
 * its prototype macro. Load ctype.h now (it's guarded) and give _P to slirp. */
#include <ctype.h>
#undef _P
#define _P(x) x
