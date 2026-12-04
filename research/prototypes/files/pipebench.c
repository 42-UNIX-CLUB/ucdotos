// SPDX-License-Identifier: GPL-2.0-or-later
/* Pipe write + read at five sizes, one process, best of 30 batches per size.
 * The before/after program of docs/syscalls/files.md section 3.2.
 * Kept as it ran on 2026-12-01 (recovered from the session log; it was deleted from bin/
 * after the run). To run it: copy it to bin/ of both trees, build each with
 *   make B=build-NAME PROGS="pipebench"
 * and alternate
 *   node tools/run.mjs --build=build-NAME --init=/bin/pipebench
 * Why these choices:
 * - one process writes then reads: no scheduling or waking in the measured path, only the
 *   pipe code and the copies;
 * - the loop is in a noinline function called once per batch: V8 does not swap optimised
 *   code into a running loop (docs/DEVELOPMENT.md);
 * - n = 1 MiB of traffic per batch (16 MiB / size / 16), at least 200 calls, so a batch is
 *   long against the 0.1 ms clock;
 * - best of 30 batches: the figure least disturbed by other work on the machine; the cold
 *   first batch is printed too. */
#include <stdio.h>
#include <unistd.h>
#include <time.h>
static char buf[1 << 16];
static double now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6; }
static int p[2];
static __attribute__((noinline)) long batch(long size, long n) { long t = 0; for (long i = 0; i < n; i++) { t += write(p[1], buf, size); t += read(p[0], buf, size); } return t; }
int main(void) {
  pipe(p);
  long sizes[] = {64, 512, 4096, 16384, 65536};
  for (int k = 0; k < 5; k++) {
    long n = (16l << 20) / sizes[k] / 16; if (n < 200) n = 200;
    double best = 1e18, first = 0;
    for (int r = 0; r < 30; r++) { double t0 = now_ms(); batch(sizes[k], n); double t = now_ms() - t0; if (!r) first = t; if (t < best) best = t; }
    printf("pipebench %6ld B: best %8.1f ns per write+read (%6.0f MB/s), first batch %8.1f ns\n", sizes[k], best * 1e6 / n, sizes[k] * n / 1e3 / best, first * 1e6 / n);
  }
  return 0;
}
