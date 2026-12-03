// SPDX-License-Identifier: GPL-2.0-or-later
/* sigbench through the fork stack transform (USE_FORK): what the transform costs in loops.
 * The fork() reference (never reached) links the fork machinery, so the transform has work. */
#define SIGBENCH_FORK 1
#include "../sigbench/sigbench.c"
