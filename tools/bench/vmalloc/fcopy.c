// SPDX-License-Identifier: GPL-2.0-or-later
/* fcopy: what an eager copy of a file into a private mapping would cost (decision D5 in
 * docs/syscalls/memory.md). MEASUREMENT ONLY. A 64 MiB file is read with pread into memory
 * that was never touched (what a new mapping would be) and into memory already touched, in
 * one call and in 64 KiB calls.   Usage: fcopy [MiB] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static __attribute__((noinline)) double rd(int fd, char *dst, size_t n, size_t chunk) {
  double t = now_ms();
  for (size_t o = 0; o < n; o += chunk) if (pread(fd, dst + o, chunk < n - o ? chunk : n - o, o) <= 0) return -1;
  return now_ms() - t;
}
int main(int argc, char **argv) {
  size_t mib = argc > 1 ? atoi(argv[1]) : 64, n = mib << 20;
  int fd = open("/tmp/fcopy.dat", O_RDWR | O_CREAT | O_TRUNC, 0600);
  char *src = malloc(1 << 20);
  memset(src, 0x5a, 1 << 20);
  for (size_t i = 0; i < mib; i++) if (write(fd, src, 1 << 20) != 1 << 20) { puts("write failed"); return 1; }
  for (int round = 0; round < 3; round++) {
    char *fresh = malloc(n), *fresh2 = malloc(n);  /* new memory: never touched */
    if (!fresh || !fresh2) { puts("no memory"); return 1; }
    double a = rd(fd, fresh, n, n), b = rd(fd, fresh, n, n), c = rd(fd, fresh2, n, 65536), d = rd(fd, fresh2, n, 65536);
    printf("%zu MiB, round %d: one call %.1f ms fresh (%.3f ms/MiB), %.1f ms touched (%.3f); 64 KiB calls %.1f ms fresh (%.3f), %.1f ms touched (%.3f)\n",
           mib, round, a, a / mib, b, b / mib, c, c / mib, d, d / mib);
    free(fresh2); free(fresh);
  }
  unlink("/tmp/fcopy.dat");
  return 0;
}
