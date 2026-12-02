// SPDX-License-Identifier: GPL-2.0-or-later
/* Large files outside the kernel's memory.
 *
 * The contents of a regular file larger than a threshold live in "arenas". An arena is a
 * WebAssembly memory the host makes on request. The kernel reaches it through a small wasm
 * module that imports the arena and the kernel's memory (boot/host.mjs, AMOD), so a copy is
 * a wasm-to-wasm call, as with the per-process copy shim; a copy between an arena and a
 * process goes straight from one to the other through a shim of its own, made on first use.
 * An arena is cut into fixed chunks. The kernel keeps the allocator: which chunks are free,
 * and which file owns each used one. An arena whose last chunk is freed is dropped: the
 * kernel tells the host, the host clears every reference, and the engine can free the whole
 * memory. An arena that is mostly empty is emptied into the others first. This is how the
 * memory of a removed file goes back to the browser; kernel memory itself never shrinks.
 *
 * A file kept this way has inode->owned == 2. inode->data then points to a table of u32:
 * t[0] is the number of chunks held, t[1 + c] names the chunk that holds bytes
 * [c * chunk, (c + 1) * chunk) of the file, 0 for a hole. inode->cap is the number of
 * entries after t[0]. Invariant: in every chunk, bytes past the file's size are zero.
 *
 * Boot parameter: ucos.arena=MIN,CHUNK,CAP,MAX,CMIN,GROW,SPARE, in KiB but for MAX and
 * SPARE. MIN is the threshold (0: off, every file stays in kernel memory), CHUNK the chunk
 * size (a power of two), CAP the most one arena holds, MAX the most arenas alive at once (1
 * to 8), CMIN what an arena must waste before it is emptied into the others, GROW how much
 * an arena's memory grows at a time (0: doubling; below 2 MiB new files are much slower),
 * SPARE for how many ms an arena that became empty is kept for the next large file (one at
 * most, 0: dropped at once; without it every new large file starts on fresh pages).
 * Without the parameter: 256,256,65536,8,4096,2048,200. */
#include "kernel.h"
#include "net.h" /* timers */

#define NARENA ARENA_MAX
#define BOUNCE 65536u

HOST(arena_new) int host_arena_new(int idx, u32 max_pages); /* table slot of r, w, z, g; or -errno */
HOST(arena_drop) void host_arena_drop(int idx);
HOST(arena_pair) int host_arena_pair(int idx, int pid);     /* table slot of in, out (arena <-> process); or -errno */

typedef void (*acopy_fn)(u32 dst, u32 src, u32 len);
typedef void (*afill_fn)(u32 dst, u32 len);
typedef int (*agrow_fn)(u32 pages);
struct owner { struct inode *ino; u32 idx; };
struct arena {
  u8 live, dirty, spare; /* dirty: a chunk was freed since the last settle; spare: empty, kept for a moment */
  acopy_fn rd, wr;      /* rd(kernel dst, arena src, len), wr(arena dst, kernel src, len) */
  afill_fn zero;
  agrow_fn grow;
  u32 pages;            /* size of the memory now */
  u32 limit;            /* chunks this arena can ever hold */
  u32 hwm;              /* chunks handed out at least once: [0, hwm) */
  u32 used, nfree;
  u32 *free;            /* stack of freed chunks below hwm (their bytes are stale) */
  struct owner *own;    /* per chunk: the file and the position in it; ino NULL when free */
};
static struct arena arenas[NARENA];
/* The two tables of each arena are allocated once and kept, for the default sizes at boot:
 * making and dropping an arena then leaves the kernel heap exactly as it was, which the
 * leak checks of ktest and kfuzz rely on (a spare arena comes and goes on a timer). */
static u32 *keep_free[NARENA];
static struct owner *keep_own[NARENA];
u32 arena_pairs[NPROC][NARENA]; /* table slot of the direct shim for (process, arena), 0: none yet */
static u8 bounce[BOUNCE];

u32 arena_min = 256u << 10, arena_shift = 18;
static u32 a_shift = 18, a_chunk = 1u << 18, a_cap_kb = 65536, a_max = NARENA, a_cmin = 4u << 20;
static u32 a_grow = 32; /* pages */
static u32 a_spare_ms = 200;  /* an arena that became empty is kept this long for the next large file (one at most); 0: dropped at once */
static struct ktimer spare_timer;
static u32 st_made, st_dropped, st_moved, st_compactions;

static void arena_parse(const char *cmdline) {
  for (const char *c = cmdline; c && *c; c++) {
    if (!strncmp(c, " -- ", 4)) break;
    if (strncmp(c, "ucos.arena=", 11) || (c != cmdline && c[-1] != ' ')) continue;
    u32 v[7] = {256, 256, 65536, NARENA, 4096, 2048, 200};
    const char *d = c + 11;
    for (int k = 0; k < 7; k++) {
      if (*d < '0' || *d > '9') break;
      u32 n = 0;
      while (*d >= '0' && *d <= '9') n = n * 10 + (*d++ - '0');
      v[k] = n;
      if (*d == ',') d++;
    }
    u32 sh = 12; /* chunk: a power of two, 4 KiB to 16 MiB */
    while (sh < 24 && (1u << sh) < (v[1] << 10)) sh++;
    a_shift = arena_shift = sh; a_chunk = 1u << sh;
    a_cap_kb = v[2] < (a_chunk >> 10) ? (a_chunk >> 10) : v[2];
    if (a_cap_kb > (1u << 21)) a_cap_kb = 1u << 21; /* 2 GiB */
    a_max = v[3] < 1 ? 1 : v[3] > NARENA ? NARENA : v[3];
    a_cmin = v[4] << 10;
    a_grow = (v[5] + 63) >> 6;
    a_spare_ms = v[6];
    arena_min = v[0] << 10;
    return;
  }
}
void arena_setup(const char *cmdline) {
  arena_parse(cmdline);
  u32 limit = (u32)(((u64)a_cap_kb << 10) >> a_shift);
  if (!arena_min || (u64)limit * 12 * a_max > (1u << 20)) return; /* off, or tables too large to hold for nothing: made on first use */
  for (int a = 0; a < (int)a_max; a++) {
    keep_free[a] = kmalloc(limit * sizeof *keep_free[a]);
    keep_own[a] = kmalloc(limit * sizeof *keep_own[a]);
  }
}
void arena_proc_attach(int pid) { memset(arena_pairs[pid], 0, sizeof arena_pairs[pid]); } /* a new instance: the host has let its shims go */

static inline u32 mkref(int a, u32 c) { return (((u32)a << 24) | c) + 1; }
static inline int ref_a(u32 r) { return (r - 1) >> 24; }
static inline u32 ref_c(u32 r) { return (r - 1) & 0xffffff; }
static inline u32 ref_off(u32 r) { return ref_c(r) << a_shift; }
static inline u32 *tab(struct inode *i) { return (u32 *)(void *)i->data; }

static int arena_make(int idx) {
  struct arena *A = &arenas[idx];
  u32 limit = (u32)(((u64)a_cap_kb << 10) >> a_shift);
  if (limit > 0xffffff) limit = 0xffffff;
  if (!keep_free[idx]) keep_free[idx] = kmalloc(limit * sizeof *keep_free[idx]);
  if (!keep_own[idx]) keep_own[idx] = kmalloc(limit * sizeof *keep_own[idx]);
  u32 *fr = keep_free[idx];
  struct owner *ow = keep_own[idx];
  if (!fr || !ow) return -ENOMEM;
  memset(ow, 0, limit * sizeof *ow);
  int slot = host_arena_new(idx, (u32)(((u64)limit << a_shift) + 65535) >> 16);
  if (slot <= 0) return -ENOMEM;
  memset(A, 0, sizeof *A);
  A->rd = (acopy_fn)(usize)slot; A->wr = (acopy_fn)(usize)(slot + 1);
  A->zero = (afill_fn)(usize)(slot + 2); A->grow = (agrow_fn)(usize)(slot + 3);
  A->limit = limit; A->free = fr; A->own = ow; A->live = 1;
  st_made++;
  return 0;
}
static void arena_unmake(int idx) {
  struct arena *A = &arenas[idx];
  host_arena_drop(idx);
  memset(A, 0, sizeof *A);
  for (int p = 0; p < NPROC; p++) arena_pairs[p][idx] = 0;
  st_dropped++;
}
/* A chunk for (ino, idx), in any arena but excl. *fresh: its bytes are zero already. */
static u32 chunk_alloc(struct inode *ino, u32 idx, int excl, int *fresh) {
  for (int pass = 0; pass < 2; pass++) {
    for (int a = 0; a < (int)a_max; a++) {
      struct arena *A = &arenas[a];
      if (a == excl) continue;
      if (!A->live) {
        if (!pass || arena_make(a)) continue; /* second pass: no live arena has room, make one */
      }
      u32 c;
      A->spare = 0;
      if (A->nfree) { c = A->free[--A->nfree]; *fresh = 0; }
      else if (A->hwm < A->limit) {
        u32 need = (u32)((((u64)A->hwm + 1) << a_shift) + 65535) >> 16;
        if (need > A->pages) {
          u32 top = (u32)(((u64)A->limit << a_shift) + 65535) >> 16;
          u32 want = a_grow ? A->pages + a_grow : A->pages * 2;
          if (want < need) want = need;
          if (want > top) want = top;
          if (A->grow(want - A->pages) < 0) {
            if (A->grow(need - A->pages) < 0) { A->limit = A->hwm; if (!A->used && !A->hwm) arena_unmake(a); continue; } /* the engine refused: this arena is full */
            want = need;
          }
          A->pages = want;
        }
        c = A->hwm++; *fresh = 1;
      } else continue;
      A->used++;
      A->own[c].ino = ino; A->own[c].idx = idx;
      return mkref(a, c);
    }
  }
  return 0;
}
static void chunk_free(u32 r) {
  struct arena *A = &arenas[ref_a(r)];
  u32 c = ref_c(r);
  A->own[c].ino = NULL;
  A->free[A->nfree++] = c;
  A->used--;
  A->dirty = 1;
}
/* Move every chunk of arena a into the others, then drop it. Stops early if there is no room. */
static void arena_compact(int a) {
  struct arena *A = &arenas[a];
  st_compactions++;
  for (u32 c = 0; c < A->hwm && A->used; c++) {
    struct inode *ino = A->own[c].ino;
    if (!ino) continue;
    int fresh;
    u32 idx = A->own[c].idx, r = chunk_alloc(ino, idx, a, &fresh);
    if (!r) return;
    struct arena *B = &arenas[ref_a(r)];
    for (u32 o = 0; o < a_chunk; o += BOUNCE) {
      u32 n = a_chunk - o < BOUNCE ? a_chunk - o : BOUNCE;
      A->rd((u32)(usize)bounce, (c << a_shift) + o, n);
      B->wr(ref_off(r) + o, (u32)(usize)bounce, n);
    }
    tab(ino)[1 + idx] = r;
    A->own[c].ino = NULL; A->used--; A->free[A->nfree++] = c;
    st_moved++;
  }
}
/* The spare arena's time is up: if nothing took it, it goes. Runs outside any system call. */
static void spare_fire(void *arg) {
  (void)arg;
  for (int a = 0; a < NARENA; a++) if (arenas[a].live && arenas[a].spare && !arenas[a].used) arena_unmake(a);
}
/* After chunks were freed: drop the arenas that became empty, compact the ones mostly empty. */
static void arena_settle(void) {
  for (int a = 0; a < NARENA; a++) {
    struct arena *A = &arenas[a];
    if (!A->live || !A->dirty) continue;
    A->dirty = 0;
    if (A->used && A->used * 4 <= A->hwm && (u64)(A->hwm - A->used) << a_shift >= a_cmin) arena_compact(a);
    if (A->used) continue;
    int spares = 0;
    for (int b = 0; b < NARENA; b++) if (b != a && arenas[b].live && arenas[b].spare) spares++;
    if (a_spare_ms && !spares) { /* kept, empty: every chunk below the high-water mark is stale and free */
      A->nfree = 0;
      for (u32 c = A->hwm; c-- > 0;) A->free[A->nfree++] = c;
      A->spare = 1;
      timer_set(&spare_timer, a_spare_ms, spare_fire, NULL);
      continue;
    }
    arena_unmake(a);
  }
}

static copy_fn pair_get(int a, int out) {
  u32 s = arena_pairs[cur->pid][a];
  if (!s) {
    int r = host_arena_pair(a, cur->pid);
    if (r <= 0) return NULL;
    arena_pairs[cur->pid][a] = s = r;
  }
  return (copy_fn)(usize)(s + out);
}
/* user 0: ptr is in kernel memory. user 1: in the current process. 0 or -EFAULT. */
int arena_read(struct inode *i, u32 off, int user, u32 ptr, u32 len) {
  u32 *t = tab(i), mask = a_chunk - 1;
  while (len) {
    u32 c = off >> a_shift, o = off & mask, n = len < a_chunk - o ? len : a_chunk - o;
    u32 r = t && c < i->cap ? t[1 + c] : 0;
    if (!r) { /* a hole */
      if (!user) memset((void *)(usize)ptr, 0, n);
      else {
        memset(bounce, 0, n < BOUNCE ? n : BOUNCE);
        for (u32 d = 0; d < n; d += BOUNCE) if (copy_to_user(ptr + d, bounce, n - d < BOUNCE ? n - d : BOUNCE)) return -EFAULT;
      }
    } else {
      struct arena *A = &arenas[ref_a(r)];
      copy_fn f;
      if (!user) A->rd(ptr, ref_off(r) + o, n);
      else if ((f = pair_get(ref_a(r), 1))) { if (f(ptr, ref_off(r) + o, n)) return -EFAULT; }
      else for (u32 d = 0; d < n; d += BOUNCE) {
        u32 m = n - d < BOUNCE ? n - d : BOUNCE;
        A->rd((u32)(usize)bounce, ref_off(r) + o + d, m);
        if (copy_to_user(ptr + d, bounce, m)) return -EFAULT;
      }
    }
    off += n; ptr += n; len -= n;
  }
  return 0;
}
/* 0, -EFAULT, or -ENOSPC (no chunk: the caller must cut back what lies past the size).
 * *done, when given, is how many bytes were copied before that: whole chunks' worth, in order. */
int arena_write_n(struct inode *i, u32 off, int user, u32 ptr, u32 len, u32 *done) {
  u32 mask = a_chunk - 1, start = off;
  if (done) *done = 0;
  while (len) {
    if (done) *done = off - start;
    u32 c = off >> a_shift, o = off & mask, n = len < a_chunk - o ? len : a_chunk - o;
    if (!i->data || c >= i->cap) { /* the table grows */
      u32 cap = i->cap < 16 ? 16 : i->cap;
      while (cap <= c) cap *= 2;
      u32 *nt = kzalloc((1 + cap) * sizeof *nt);
      if (!nt) return -ENOSPC;
      if (i->data) { memcpy(nt, i->data, (1 + i->cap) * sizeof *nt); kfree(i->data); }
      i->data = (u8 *)nt; i->cap = cap;
    }
    u32 *t = tab(i), r = t[1 + c];
    if (!r) {
      int fresh;
      r = chunk_alloc(i, c, -1, &fresh);
      if (!r) return -ENOSPC;
      t[1 + c] = r; t[0]++;
      if (!fresh && n != a_chunk) arenas[ref_a(r)].zero(ref_off(r), a_chunk); /* a reused chunk holds old bytes */
    }
    struct arena *A = &arenas[ref_a(r)];
    copy_fn f;
    if (!user) A->wr(ref_off(r) + o, ptr, n);
    else if ((f = pair_get(ref_a(r), 0))) { if (f(ref_off(r) + o, ptr, n)) return -EFAULT; }
    else for (u32 d = 0; d < n; d += BOUNCE) {
      u32 m = n - d < BOUNCE ? n - d : BOUNCE;
      if (copy_from_user(bounce, ptr + d, m)) return -EFAULT;
      A->wr(ref_off(r) + o + d, (u32)(usize)bounce, m);
    }
    off += n; ptr += n; len -= n;
  }
  if (done) *done = off - start;
  return 0;
}
int arena_write(struct inode *i, u32 off, int user, u32 ptr, u32 len) { return arena_write_n(i, off, user, ptr, len, NULL); }
/* Free the chunks past size and zero the rest of the last one. size 0: the table goes too. */
void arena_trunc(struct inode *i, u32 size) {
  u32 *t = tab(i);
  if (!t) return;
  u32 keep = (u32)(((u64)size + a_chunk - 1) >> a_shift);
  for (u32 c = keep; c < i->cap && t[0]; c++) if (t[1 + c]) { chunk_free(t[1 + c]); t[1 + c] = 0; t[0]--; }
  if (!size) { kfree(t); i->data = NULL; i->cap = 0; }
  else if ((size & (a_chunk - 1)) && keep - 1 < i->cap && t[keep]) {
    u32 r = t[keep], o = size & (a_chunk - 1);
    arenas[ref_a(r)].zero(ref_off(r) + o, a_chunk - o);
  }
  arena_settle();
}
/* 512-byte blocks held by i; i NULL: by all files */
u32 arena_blocks(struct inode *i) {
  u32 n = 0;
  if (i) n = i->data ? tab(i)[0] : 0;
  else for (int a = 0; a < NARENA; a++) n += arenas[a].used;
  return n << (a_shift - 9);
}
int arena_status(char *buf, u32 cap) {
  u32 live = 0, pages = 0, spare = 0;
  for (int a = 0; a < NARENA; a++) if (arenas[a].live) { live++; pages += arenas[a].pages; if (arenas[a].spare) spare += arenas[a].pages; }
  return snprintf(buf, cap, "ArenaFiles:     %8u kB\nArenaMemory:    %8u kB\nArenaSpare:     %8u kB\nArenas:         %8u\nArenaMade:      %8u\nArenaDropped:   %8u\nArenaMoved:     %8u kB\nArenaCompact:   %8u\n",
                  arena_blocks(NULL) / 2, pages * 64, spare * 64, live, st_made, st_dropped, st_moved << (a_shift - 10), st_compactions);
}
