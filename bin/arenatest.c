// SPDX-License-Identifier: GPL-2.0-or-later
/* arenatest: checks for large files kept outside kernel memory (kernel/arena.c).
 * Every check must hold with arenas off too (UCOS_ARENA=0), except those marked "arena only".
 *   arenatest [DIR]    (default /tmp) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>

static int checks, fails;
#define CHECK(name, cond) do { checks++; if (cond) printf("  ok    %s\n", name); else { fails++; printf("  FAIL  %s (errno %d: %s)\n", name, errno, strerror(errno)); } } while (0)
#define SZ (3u << 20)
static unsigned char *pat, *buf;
static unsigned char pb(unsigned k) { return (unsigned char)(k * 2654435761u >> 24) | 1; } /* never zero */
static int is_zero(const unsigned char *p, unsigned n) { for (unsigned k = 0; k < n; k++) if (p[k]) return 0; return 1; }
static long meminfo(const char *key) { /* a number from /proc/meminfo, -1 if the line is not there */
  char t[4096]; int fd = open("/proc/meminfo", O_RDONLY); if (fd < 0) return -1;
  int n = read(fd, t, sizeof t - 1); close(fd); if (n < 0) n = 0; t[n] = 0;
  char *q = strstr(t, key);
  return q ? atol(q + strlen(key)) : -1;
}
/* arenatest cap [DIR]: fill the arenas (run with a small CAP and MAX, for example UCOS_ARENA=256,256,4096,2) */
static int cap_test(const char *dir) {
  char a[256], b[256];
  snprintf(a, sizeof a, "%s/cap-a", dir); snprintf(b, sizeof b, "%s/cap-b", dir);
  int fd = open(a, O_CREAT | O_RDWR | O_TRUNC, 0644);
  unsigned total = 0; long n = 0;
  errno = 0;
  while (total < (200u << 20) && (n = write(fd, pat, 65536)) == 65536) total += n;
  int e = errno;
  printf("  note  wrote %u KiB before the write failed (returned %ld, errno %d: %s)\n", total >> 10, n, e, strerror(e));
  printf("  note  ArenaFiles %ld kB, ArenaMemory %ld kB, Arenas %ld, KernelMemory %ld kB\n", meminfo("ArenaFiles:"), meminfo("ArenaMemory:"), meminfo("Arenas:"), meminfo("KernelMemory:"));
  CHECK("the write that finds no chunk fails with ENOSPC", n == -1 && e == ENOSPC);
  struct stat st;
  CHECK("the size is what was written", !fstat(fd, &st) && (unsigned)st.st_size == total);
  int ok = 1;
  for (unsigned off = 0; off < total && ok; off += 65536) ok = pread(fd, buf, 65536, off) == 65536 && !memcmp(buf, pat, 65536);
  CHECK("everything written reads back", ok);
  CHECK("a second failing write changes nothing", pwrite(fd, pat, 65536, total) == -1 && errno == ENOSPC && !fstat(fd, &st) && (unsigned)st.st_size == total);
  /* a write that starts inside the file and runs out of chunks part of the way: the bytes that
   * went in are in the file, so they are reported (a short write), not an error with the file changed */
  memset(buf, 0x5a, 131072);
  n = pwrite(fd, buf, 131072, total - 65536);
  CHECK("a write that runs out part of the way is a short write", n == 65536 && !fstat(fd, &st) && (unsigned)st.st_size == total);
  CHECK("and what it reported is what changed", pread(fd, buf + 131072, 65536, total - 65536) == 65536 && !memcmp(buf, buf + 131072, 65536) &&
        pread(fd, buf, 65536, total - 131072) == 65536 && !memcmp(buf, pat, 65536));
  int fb = open(b, O_CREAT | O_RDWR | O_TRUNC, 0644);
  ok = 1; for (unsigned k = 0; k < 16 && ok; k++) ok = write(fb, pat + k, 65536) == 65536;
  CHECK("a new 1 MiB file can still be written (it stays in kernel memory)", ok && pread(fb, buf, 65536, 15 * 65536) == 65536 && !memcmp(buf, pat + 15, 65536));
  printf("  note  after the second file: ArenaFiles %ld kB, KernelMemory %ld kB\n", meminfo("ArenaFiles:"), meminfo("KernelMemory:"));
  close(fd); unlink(a);
  printf("  note  after rm of the first: ArenaFiles %ld kB, ArenaMemory %ld kB, Arenas %ld\n", meminfo("ArenaFiles:"), meminfo("ArenaMemory:"), meminfo("Arenas:"));
  CHECK("the arenas are empty after rm", meminfo("ArenaFiles:") == 0);
  fd = open(a, O_CREAT | O_RDWR | O_TRUNC, 0644);
  ok = 1; for (unsigned k = 0; k < 16 && ok; k++) ok = write(fd, pat + k, 65536) == 65536;
  CHECK("a large file fits again", ok && meminfo("ArenaFiles:") >= 1024);
  close(fd); close(fb); unlink(a); unlink(b);
  printf("arenatest cap: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
static int ext_on(void) {
  char t[2048]; int fd = open("/proc/meminfo", O_RDONLY); if (fd < 0) return 0;
  int n = read(fd, t, sizeof t - 1); close(fd); if (n < 0) n = 0; t[n] = 0;
  return strstr(t, "ArenaFiles:") != NULL;
}
/* arenatest settings: for tools/tests/arena-settings.mjs. A settings file is made large (so
 * its bytes move to an arena) and cut short again; it stays an arena file. The host then
 * reads it and replaces it through the kernel's backup calls while this program sleeps. */
static int settings_test(void) {
  const char *f = "/home/user/.config/term/term.uconf", *first = "arena settings check\n", *second = "replaced by the host\n";
  char got[64];
  int fd = open(f, O_CREAT | O_RDWR | O_TRUNC, 0644);
  int ok = fd >= 0 && write(fd, first, strlen(first)) == (int)strlen(first);
  for (unsigned k = 0; ok && k < 300; k++) ok = write(fd, pat, 1024) == 1024;
  ok = ok && !ftruncate(fd, strlen(first)) && !fchown(fd, 1000, 1000);
  CHECK("a settings file made large and cut short", ok && pread(fd, got, sizeof got, 0) == (int)strlen(first) && !memcmp(got, first, strlen(first)));
  long held = meminfo("ArenaFiles:");
  printf("arena-settings: ready, ArenaFiles %ld\n", held);
  fflush(stdout);
  usleep(600000);
  close(fd);
  fd = open(f, O_RDONLY);
  int n = fd >= 0 ? read(fd, got, sizeof got) : -1;
  CHECK("after the host's write the file holds the new bytes", n == (int)strlen(second) && !memcmp(got, second, n));
  if (held >= 0) CHECK("arena only: the old chunks were given back", meminfo("ArenaFiles:") == 0);
  printf("arenatest settings: %d checks, %d failed\n", checks, fails);
  return fails != 0;
}
int main(int argc, char **argv) {
  int cap = argc > 1 && !strcmp(argv[1], "cap");
  const char *dir = argc > 1 + cap ? argv[1 + cap] : "/tmp";
  char a[256], b[256];
  snprintf(a, sizeof a, "%s/ext-a", dir); snprintf(b, sizeof b, "%s/ext-b", dir);
  pat = malloc(SZ); buf = malloc(SZ);
  for (unsigned k = 0; k < SZ; k++) pat[k] = pb(k);
  if (cap) return cap_test(dir);
  if (argc > 1 && !strcmp(argv[1], "settings")) return settings_test();
  int on = ext_on();
  printf("arenatest: arenas %s\n", on ? "on" : "off");
  unlink(a); unlink(b);

  /* growth in odd pieces, across the threshold */
  int fd = open(a, O_CREAT | O_RDWR | O_TRUNC, 0644);
  unsigned off = 0; int ok = 1;
  for (unsigned n = 1; off < SZ; n = n * 3 % 70001 + 1) { if (n > SZ - off) n = SZ - off; if (write(fd, pat + off, n) != (ssize_t)n) { ok = 0; break; } off += n; }
  CHECK("write 3 MiB in odd pieces", ok && off == SZ);
  struct stat st;
  CHECK("size after the writes", !fstat(fd, &st) && st.st_size == SZ);
  CHECK("lseek to 0", lseek(fd, 0, SEEK_SET) == 0);
  off = 0; ok = 1;
  for (unsigned n = 7; off < SZ; n = n * 5 % 90001 + 1) { if (n > SZ - off) n = SZ - off; if (read(fd, buf + off, n) != (ssize_t)n) { ok = 0; break; } off += n; }
  CHECK("read back in odd pieces", ok && !memcmp(pat, buf, SZ));
  CHECK("read at the end gives 0", read(fd, buf, 100) == 0);
  /* pread and pwrite across chunk edges (256 KiB and 1 MiB) */
  CHECK("pread across 256 KiB", pread(fd, buf, 1000, 262144 - 500) == 1000 && !memcmp(buf, pat + 262144 - 500, 1000));
  CHECK("pread across 1 MiB", pread(fd, buf, 70000, 1048576 - 35000) == 70000 && !memcmp(buf, pat + 1048576 - 35000, 70000));
  memset(buf, 0xee, 3000);
  CHECK("pwrite across 1 MiB", pwrite(fd, buf, 3000, 1048576 - 1500) == 3000);
  CHECK("pwrite kept the offset", lseek(fd, 0, SEEK_CUR) == (off_t)SZ);
  CHECK("pwrite read back", pread(fd, buf + 4096, 3002, 1048576 - 1501) == 3002 && buf[4096] == pat[1048576 - 1501] && buf[4097] == 0xee && buf[4096 + 3000] == 0xee && buf[4096 + 3001] == pat[1048576 + 1500]);
  CHECK("short read near the end", pread(fd, buf, 5000, SZ - 100) == 100);
  /* bad addresses */
  CHECK("read to a bad address: EFAULT", pread(fd, (void *)0xfffff000u, 4096, 0) == -1 && errno == EFAULT);
  CHECK("write from a bad address: EFAULT", pwrite(fd, (void *)0xfffff000u, 4096, 0) == -1 && errno == EFAULT);
  CHECK("size unchanged after the faults", !fstat(fd, &st) && st.st_size == SZ);
  /* truncate down inside a chunk, then up: the tail must read as zero */
  CHECK("ftruncate down to 1 MiB + 5000", !ftruncate(fd, 1048576 + 5000) && !fstat(fd, &st) && st.st_size == 1048576 + 5000);
  CHECK("ftruncate up to 2 MiB", !ftruncate(fd, 2u << 20) && !fstat(fd, &st) && st.st_size == (2u << 20));
  CHECK("kept bytes intact", pread(fd, buf, 100, 1048576 + 4900) == 100 && !memcmp(buf, pat + 1048576 + 4900, 100));
  CHECK("cut bytes read as zero", pread(fd, buf, (1u << 20) - 5000, 1048576 + 5000) == (1 << 20) - 5000 && is_zero(buf, (1u << 20) - 5000));
  /* seek past the end and write: a hole */
  CHECK("lseek past the end", lseek(fd, 5u << 20, SEEK_SET) == (5 << 20));
  CHECK("write after a hole", write(fd, "tail", 4) == 4 && !fstat(fd, &st) && st.st_size == (5u << 20) + 4);
  CHECK("the hole reads as zero", pread(fd, buf, 3u << 20, 2u << 20) == (3 << 20) && is_zero(buf, 3u << 20));
  CHECK("the tail is there", pread(fd, buf, 10, 5u << 20) == 4 && !memcmp(buf, "tail", 4));
  close(fd);
  /* O_APPEND */
  fd = open(a, O_WRONLY | O_APPEND);
  CHECK("O_APPEND writes at the end", fd >= 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, "more", 4) == 4 && !fstat(fd, &st) && st.st_size == (5u << 20) + 8);
  close(fd);
  /* hard link, and a file that stays open after its last name goes */
  CHECK("link", !link(a, b) && !stat(b, &st) && st.st_nlink == 2);
  fd = open(b, O_RDWR);
  CHECK("read through the second name", pread(fd, buf, 8, 5u << 20) == 8 && !memcmp(buf, "tailmore", 8));
  CHECK("unlink the first name", !unlink(a) && !fstat(fd, &st) && st.st_nlink == 1 && st.st_size == (5u << 20) + 8);
  CHECK("unlink the last name, file still open", !unlink(b) && !fstat(fd, &st) && st.st_nlink == 0);
  CHECK("read from the unlinked file", pread(fd, buf, 100, 0) == 100 && !memcmp(buf, pat, 100));
  CHECK("write to the unlinked file", pwrite(fd, pat, 1u << 20, 6u << 20) == (1 << 20) && pread(fd, buf, 1u << 20, 6u << 20) == (1 << 20) && !memcmp(buf, pat, 1u << 20));
  close(fd);
  /* truncate to nothing, then a small file again */
  fd = open(a, O_CREAT | O_RDWR, 0644);
  write(fd, pat, 1u << 20);
  CHECK("ftruncate to 0", !ftruncate(fd, 0) && !fstat(fd, &st) && st.st_size == 0 && pread(fd, buf, 10, 0) == 0);
  CHECK("small again", pwrite(fd, "abc", 3, 0) == 3 && pread(fd, buf, 10, 0) == 3 && !memcmp(buf, "abc", 3));
  CHECK("grow again past the hole", pwrite(fd, pat, 4096, 1u << 20) == 4096 && pread(fd, buf, 4096, (1u << 20) - 4096) == 4096 && is_zero(buf, 4096) && pread(fd, buf, 4096, 1u << 20) == 4096 && !memcmp(buf, pat, 4096));
  /* sparse: 1 GiB costs nothing */
  CHECK("ftruncate to 1 GiB", !ftruncate(fd, 1u << 30) && !fstat(fd, &st) && st.st_size == (1 << 30));
  if (on) CHECK("arena only: 1 GiB file holds under 8 MiB", (unsigned long long)st.st_blocks * 512 < (8u << 20));
  CHECK("read far inside the 1 GiB file", pread(fd, buf, 65536, 900u << 20) == 65536 && is_zero(buf, 65536));
  CHECK("write at the end of the 1 GiB file", pwrite(fd, "z", 1, (1u << 30) - 1) == 1 && pread(fd, buf, 2, (1u << 30) - 1) == 1 && buf[0] == 'z');
  CHECK("back to 3 bytes", !ftruncate(fd, 3) && pread(fd, buf, 10, 0) == 3 && !memcmp(buf, "abc", 3));
  if (on) CHECK("arena only: blocks given back", !fstat(fd, &st) && (unsigned long long)st.st_blocks * 512 <= (1u << 20));
  close(fd);
  /* a program that lives outside: copy sh (larger than the threshold) and run it */
  int src = open("/bin/sh", O_RDONLY);
  fd = open(b, O_CREAT | O_WRONLY | O_TRUNC, 0755);
  long n, total = 0;
  while ((n = read(src, buf, 65536)) > 0) { if (write(fd, buf, n) != n) break; total += n; }
  close(src); close(fd);
  printf("  note  /bin/sh is %ld bytes\n", total);
  char cmd[600];
  snprintf(cmd, sizeof cmd, "%s -c 'exit 7'", b);
  int rc = system(cmd);
  CHECK("spawn a copied program", WIFEXITED(rc) && WEXITSTATUS(rc) == 7);
  snprintf(cmd, sizeof cmd, "exec %s -c 'exit 9'", b);
  rc = system(cmd);
  CHECK("execve a copied program", WIFEXITED(rc) && WEXITSTATUS(rc) == 9);
  snprintf(cmd, sizeof cmd, "cmp -s /bin/sh %s", b);
  CHECK("cmp with the original", system(cmd) == 0);
  /* apt is the one program over 256 KiB besides doom: the copy must run like the original */
  snprintf(cmd, sizeof cmd, "cp /bin/apt %s && %s --help > /dev/null 2>&1", b, b);
  int r1 = system("/bin/apt --help > /dev/null 2>&1"), r2 = system(cmd);
  CHECK("a copied program over the threshold runs like the original", WIFEXITED(r1) && r1 == r2 && !stat(b, &st) && st.st_size > 262144);
  unlink(a); unlink(b);
  /* a 1 MiB file written after a 20 MiB one, then the large one removed: the small one must be
   * intact wherever its chunks are now (with compaction they move to another arena) */
  fd = open(a, O_CREAT | O_RDWR | O_TRUNC, 0644);
  ok = 1; for (unsigned k = 0; k < 20 && ok; k++) ok = write(fd, pat, 1u << 20) == (1 << 20);
  int fb = open(b, O_CREAT | O_RDWR | O_TRUNC, 0644);
  ok = ok && write(fb, pat + 5, 1u << 20) == (1 << 20);
  CHECK("a 20 MiB file, then a 1 MiB file", ok);
  long comp0 = meminfo("ArenaCompact:"), mem0 = meminfo("ArenaMemory:"), n0 = meminfo("Arenas:");
  close(fd);
  CHECK("rm of the 20 MiB file", !unlink(a));
  CHECK("the 1 MiB file is intact", pread(fb, buf, 1u << 20, 0) == (1 << 20) && !memcmp(buf, pat + 5, 1u << 20));
  if (on) {
    long comp1 = meminfo("ArenaCompact:");
    printf("  note  arenas %ld -> %ld, arena memory %ld -> %ld kB, compactions %ld, moved %ld kB\n", n0, meminfo("Arenas:"), mem0, meminfo("ArenaMemory:"), comp1 - comp0, meminfo("ArenaMoved:"));
    if (comp1 > comp0) CHECK("arena only: after compaction the arenas hold under 6 MiB, a spare one aside", meminfo("ArenaMemory:") - meminfo("ArenaSpare:") < 6144);
  }
  CHECK("write into the moved file", pwrite(fb, "moved", 5, 300000) == 5 && pread(fb, buf, 7, 299999) == 7 && buf[0] == pat[5 + 299999] && !memcmp(buf + 1, "moved", 5) && buf[6] == pat[5 + 300005]);
  close(fb); unlink(b);
  if (on) {
    printf("  note  at the end: ArenaFiles %ld kB, ArenaMemory %ld kB, Arenas %ld, made %ld, dropped %ld\n", meminfo("ArenaFiles:"), meminfo("ArenaMemory:"), meminfo("Arenas:"), meminfo("ArenaMade:"), meminfo("ArenaDropped:"));
    CHECK("arena only: nothing held once every large file is gone", meminfo("ArenaFiles:") == 0 && meminfo("ArenaMemory:") == meminfo("ArenaSpare:"));
  }
  { /* a large remote file: fetched on first use, then an ordinary file, so it moves to an arena too */
    const char *rp = "/usr/share/tests/remote/large.txt", *last = "line 8999 of a large file sent compressed\n";
    long before = meminfo("ArenaFiles:");
    int rf = open(rp, O_RDONLY);
    unsigned got = 0; long n;
    while (rf >= 0 && got < SZ && (n = read(rf, buf + got, SZ - got)) > 0) got += n;
    CHECK("a large remote file reads whole, and lies in an arena when arenas are on",
          rf >= 0 && !fstat(rf, &st) && got == (unsigned)st.st_size && got > 262144 && !memcmp(buf + got - strlen(last), last, strlen(last)) &&
          (!on || meminfo("ArenaFiles:") - before >= 256));
    if (rf >= 0) close(rf);
  }
  printf("arenatest: %d checks, %d failed\n", checks, fails);
  return fails ? 1 : 0;
}
