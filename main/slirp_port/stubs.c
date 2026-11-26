/*
 * stubs.c - Unix calls slirp links against but never needs here
 *
 * They serve slirp's "run a program" redirections and pseudo-terminals,
 * which this port doesn't use; each fails.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <errno.h>
#include <sys/types.h>

int chown(const char *path, uid_t owner, gid_t group) { errno = ENOSYS; return -1; }
uid_t getuid(void) { return 0; }
int dup2(int a, int b) { errno = ENOSYS; return -1; }
int execvp(const char *file, char *const argv[]) { errno = ENOSYS; return -1; }
