// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _GLOB_H
#define _GLOB_H
#include <stddef.h>
/* glob(3), POSIX (libc/src/glob.c) */
typedef struct {
  size_t gl_pathc; /* names found */
  char **gl_pathv; /* the names, after gl_offs empty slots, then NULL */
  size_t gl_offs;  /* empty slots to leave at the front (GLOB_DOOFFS) */
} glob_t;
#define GLOB_ERR 0x01      /* stop at a directory that cannot be read */
#define GLOB_MARK 0x02     /* add a slash to each directory found */
#define GLOB_NOSORT 0x04   /* leave the names in directory order */
#define GLOB_DOOFFS 0x08   /* use gl_offs */
#define GLOB_NOCHECK 0x10  /* no match: return the pattern itself */
#define GLOB_APPEND 0x20   /* add to the results of an earlier call */
#define GLOB_NOESCAPE 0x40 /* a backslash is an ordinary character */
#define GLOB_PERIOD 0x80   /* GNU: a leading dot may be matched by a wildcard */
#define GLOB_NOSPACE 1
#define GLOB_ABORTED 2
#define GLOB_NOMATCH 3
int glob(const char *pattern, int flags, int (*errfunc)(const char *path, int err), glob_t *g);
void globfree(glob_t *g);
#endif
