# Memory system calls

**This area is incomplete.** An owner's colleague is building how memory is mapped, managed,
collected and recycled; the state at handover is in `memory-state.md`.

Branch `feat/syscalls-memory`, 2026-12-01. The memory part of the syscall parity work:
brk, mmap, munmap, mremap, mprotect, msync, madvise, mincore, the mlock family,
membarrier, and in the C library `sys/mman.h`, `posix_madvise` and `malloc`.

Contents: 1 every call and its state, 2 what was built, 3 measured facts about wasm
memory and prototypes, 4 decisions for the owners, 5 what the distribution goal needs from
this area, 6 dependencies on other areas, 7 what was not tested, 8 how to repeat the
measurements, 9 sources, 10 WASM-first review (what on this branch is a Linux mechanism
carried over without adapting it to wasm).

## Summary for the owners

Built: `madvise`, `mincore`, `msync`, the `mlock` family and `membarrier`, which match
Linux in the sysparity cases. Waiting on the decisions below: `brk`, `mmap`, `munmap`,
`mremap`, `mprotect`, and a faster `malloc`. D1 to D3 block `mmap`. Each line gives the
options and the key measured number for each; no recommendation is made. Details and
caveats are in section 4; the numbers are from Node, mostly at load 4 to 6.

| Decision | Options, with the key number |
|---|---|
| D1. Who keeps a process's memory map | A: the C library (no syscall, the kernel sees nothing: no `/proc` maps, limits or fork help) / B: the kernel (one syscall per call: about 7 to 16 ns, against 1.2 us to zero 64 KiB) / C: both, with batching |
| D2. Address space allocator | freelist: 160 to 190 ns per pair, worst case 10,000 entries searched / buddy: 62 to 76 ns, wastes 1.73 to 1.83x / bitmap: 700 to 4,150 ns / segfit: 64 to 89 ns, worst case 2 steps, 1.11 to 1.13x, 16 B per page / slab: 59 to 132 ns, 1.16x at 4 KiB pages but 1.67x at 64 KiB. Layout: grow on demand, or reserve up front (costs the whole reservation per fork child today) |
| D3. Page size programs are told | A: 64 KiB, the wasm page (matches `memory.grow`; 4 KiB-aligned `munmap`, `mprotect` and guard pages get EINVAL where Linux succeeds) / B: 4 KiB, as on x86 Linux (what most software and `lx` assume; 16 times more bookkeeping per page) |
| D4. Giving memory back | A: reuse only (the peak stays) / B: explicit, `malloc_trim`-style / C: automatic (needs the fork transform in every program) / D: help the browser collect (Node kept 217 MiB for 10 s without it, gave back 127 MiB with it) / E: wait for `memory.discard` (Firefox 112; not in Chromium or Node). `pmigrate` pause: 0.7 ms plus 0.35 to 0.45 ms per MiB kept |
| D5. Private file mappings | A: copy at `mmap` (0.09 to 0.25 ms per MiB into used memory, about 1 ms per MiB into new memory) / B: the same with a size limit / C: refuse with ENODEV. No lazy option without page faults |
| D6. Shared mappings | A: refuse / B: write back at `msync` (not coherent; breaks a later `pwrite` being seen) / C: copy at switches (correct while one process runs at a time; 1.2 us per 64 KiB, 18 us per MiB per switch; same as IPC option A) / D: real shared memory (needs the Worker model and isolation headers). Also open: a bound on kernel memory for shared segments (none / a fixed total like SHMALL / per user) |
| D7. `mprotect` | A: record, do not enforce (what `lx` does) / B: enforce with a check on every load and store (not measured for native code) / C: refuse PROT_NONE |
| D8. `malloc` | A: keep (126 to 138 ms on the churn test, 8-byte alignment) / B: boundary tags and bins (7.9 to 10.6 ms; glibc 4.3; half the peak for a growing buffer; 16-byte alignment) / C: B plus large blocks through `mmap` / D: size-class slabs (not prototyped) |
| D9. Fork copying only live memory | A: copy all of memory (256 MiB with 8 MiB used: 24 to 75 ms, 256 MiB in the child) / B: copy mapped regions only (1.2 to 4.1 ms, 8 MiB) / C: copy only touched pages |

Shared memory across areas: the threads session confirmed the switch notice, the futex key
hook and the task count (D6). Copy at switches (D6 C) holds only under green threads, and
kernel writes into another process's shared segment must reach the segment's master copy;
real sharing under Workers (D6 D) needs position-independent programs first. The IPC
session agreed to one segment object owned by memory, with System V's namespace in IPC (D6);
a bound on shared segment memory is open for the owners.

## 1. Every call and its state

| Call (Linux generic number) | State | Notes |
|---|---|---|
| `madvise` (233) | built | DONTNEED zeroes; FREE and the hints succeed; REMOVE, WIPEONFORK, the guard pages, HWPOISON and SOFT_OFFLINE are EINVAL (section 2) |
| `mincore` (232) | built | every page of memory reports resident |
| `msync` (227) | built | checks and errors as Linux; nothing to write back (no file mappings) |
| `mlock`, `munlock` (228, 229), `mlock2` (284), `mlockall`, `munlockall` (230, 231) | built | no swap: always locked; RLIMIT_MEMLOCK not checked (no resource limits yet) |
| `membarrier` (283) | built | QUERY offers GLOBAL; GLOBAL returns 0 (one thread per process) |
| `posix_madvise` (libc) | built | DONTNEED accepted and ignored, as glibc |
| `brk` (214) | blocked: D1, D2 | ENOSYS |
| `mmap` (222), `munmap` (215) | blocked: D1, D2, D3, D5, D6 | ENOSYS; not declared in `sys/mman.h` |
| `mremap` (216) | blocked: D1, D2 | ENOSYS |
| `mprotect` (226) | blocked: D7 | ENOSYS |
| `malloc` and friends (libc) | works; faster design blocked: D8 | first fit, about 30 times slower than glibc on churn (section 3.6); pointers 8 bytes past a 16-byte boundary |
| `posix_memalign`, `aligned_alloc`, `memalign`, `malloc_usable_size` (libc) | missing, waits for D8 | the current allocator cannot return 16-byte aligned blocks without a layout change |

Related calls that were not in this area's list, for completeness. The kernel answers
ENOSYS to all of them today. That is also what Linux answers on a kernel without NUMA
(`mbind` 235, `get_mempolicy` 236, `set_mempolicy` 237, `migrate_pages` 238,
`move_pages` 239) and, as far as I know, on 32-bit machines for `mseal` (462, 64-bit
only). `remap_file_pages` (234) is deprecated in Linux. `process_madvise` (440),
`process_mrelease` (448), `memfd_secret` (447) and the protection keys (288 to 290) were
not looked at. The Linux facts in this paragraph are from memory, not checked against
the kernel source in this session.

## 2. What was built

Model: the current design (ARCHITECTURE.md section 6) without any new decision. A
process's whole wasm memory, from address 0 to its current size, is one private
anonymous mapping. A range is "mapped" when it lies inside the memory. A page is the
size the C library already reports (`getpagesize()` and `sysconf(_SC_PAGESIZE)`: 65536,
`libc/src/posix.c`). When D1 to D3 are decided, these calls consult the new map instead;
their checks stay.

Files: `kernel/mm.c` (new), one dispatch group in `kernel/syscall.c`, one prototype in
`kernel/kernel.h`, numbers and constants appended to `abi/abi.h`, `libc/include/sys/mman.h`
and `libc/src/mman.c` (new), `bin/mmtest.c` (new suite, in `tools/test.sh`), an opt-in
`mm` mode in `bin/kfuzz.c`.

Every check follows Linux's order and error codes on a 32-bit machine (lengths are
rounded up in 32 bits, as there):

- **madvise** (DONTNEED writes zeros: that commits pages the program never touched, the
  opposite of giving memory back, and a 1 GiB range is zeroed in one kernel entry, about
  30 ms, with no yield. It is still the only way to give DONTNEED its Linux meaning, that
  the range reads as zero, without page tables. A map of touched pages (D2) removes the
  first cost; D4 is what gives memory back.) Unknown advice EINVAL, then an unaligned start EINVAL, then a length that
  rounds up past 4 GiB or a range that wraps EINVAL, then length 0 returns 0. A range that
  runs past the end of memory gets the advice on the part inside, then ENOMEM, as Linux
  does at a hole. DONTNEED and DONTNEED_LOCKED write zeros over the range (copied
  from a 64 KiB kernel buffer that is never written, so it costs the browser nothing).
  FREE does nothing, which Linux's definition allows (the contents may stay until the page
  is written again). NORMAL, RANDOM, SEQUENTIAL, WILLNEED, DONTFORK, DOFORK, KEEPONFORK,
  MERGEABLE, UNMERGEABLE, HUGEPAGE, NOHUGEPAGE, COLLAPSE, DONTDUMP, DODUMP, COLD, PAGEOUT,
  POPULATE_READ and POPULATE_WRITE succeed and change nothing. Refused with EINVAL, the
  answer of a kernel without the feature, so that programs take the fallback they already
  have: REMOVE (needs a shared mapping), WIPEONFORK (the clone primitive copies all of
  memory, so the child would keep the range), GUARD_INSTALL and GUARD_REMOVE (need a fault
  on access), HWPOISON and SOFT_OFFLINE.
  Assumed: MERGEABLE, UNMERGEABLE, HUGEPAGE, NOHUGEPAGE and COLLAPSE succeed, as on a
  kernel built with transparent huge pages and KSM; a kernel without them answers EINVAL.
  Nothing changes either way. To reverse: move them to the EINVAL group in `sys_madvise`.
  Assumed: DONTFORK is accepted although the child does get the range. A child that has
  memory Linux would have left out behaves the same unless it touches that range expecting
  a fault. To reverse: move DONTFORK to the EINVAL group in `sys_madvise`.
- **mincore**: unaligned start EINVAL, length 0 returns 0, a range that starts outside
  memory ENOMEM, a vector outside memory EFAULT; one byte per page, value 1. A range that
  runs past the end fills the vector for the pages inside, then returns ENOMEM, as Linux
  does at a hole. When both the range and the vector are bad the answer is ENOMEM: Linux
  gives EFAULT first only for a vector above the user address limit (`access_ok`), and
  here every 32-bit address is a user address, so a bad vector is one that is merely not
  mapped, which Linux too reports after the range (ENOMEM). Whether the browser has committed a
  page cannot be seen. Every page can be read without waiting, which is what resident
  promises.
- **msync**: unknown flags EINVAL, unaligned start EINVAL, MS_ASYNC with MS_SYNC EINVAL,
  a wrapping range ENOMEM, outside memory ENOMEM. A length that rounds up to 0 succeeds,
  as on 32-bit Linux.
- **mlock family**: `mlock` rounds the start down instead of refusing it (as Linux);
  wrapping range EINVAL; outside memory ENOMEM. `mlock2` refuses flags other than
  MLOCK_ONFAULT. `mlockall` refuses 0, unknown bits and MCL_ONFAULT alone.
- **membarrier**: QUERY with flags 0 returns `MEMBARRIER_CMD_GLOBAL`; GLOBAL returns 0;
  every other command, and any flags, EINVAL. With one thread per process and one process
  running at a time, every thread has passed a barrier when the call returns. The
  expedited commands need a registration per process, which would mean a field in
  `struct proc` and clearing it at exec. That is left until the threads area settles what
  a thread is here.
- **posix_madvise**: returns an error number. POSIX_MADV_DONTNEED is accepted and ignored,
  as glibc does, because POSIX lets it keep the contents while Linux's MADV_DONTNEED
  destroys them.
- `sys/mman.h` declares only what exists. `mmap`, `munmap`, `mprotect`, `mremap`, `PROT_*`
  and `MAP_*` are left out on purpose: a program that tests `#ifdef MAP_ANONYMOUS` then
  takes its path without mmap instead of failing to link.

Tests and numbers (Node 26, Intel i7-8665U, other sessions building; load given each time):

| What | Result |
|---|---|
| `mmtest` (new) | 64 checks, 0 failed |
| `make B=build-memory test` | every suite passed: ktest 344, ktest users 62, libctest 335, uconftest 66, mmtest 59, sh-tests 250, audio 37, nettest 89, router 24, platform-local 27 |
| `kfuzz regress` | 7 seeds, PASS, ktest 344 of 344 |
| `kfuzz SEED 20000 p=4 mm noktest`, seeds 7001, 7002, 7003 | PASS, kernel heap difference 0; seed 7004 with `v`: 627 of 3,000 calls were memory calls |
| `mlock` of 64 KiB | 15.7 to 18.6 ns best, 28 to 30 ns first batch (`mmtest bench`, load 7.2) |
| `madvise` DONTNEED of 64 KiB | 1.21 to 1.31 us best, about 1.5 us first batch: the same as one native `memory.fill` of 64 KiB (1.2 us, section 3.2) |
| cheap path, A/B against `main` (12 alternating runs, load 5.0 to 7.8) | best: getppid 8.14 / 8.25 ns, read 30.6 / 30.3, write 14.0 / 13.9, pipe 58.2 / 54.9, open+close 127 / 127, stat 96.5 / 91.4, clock_gettime 71.6 / 71.6. No measurable difference: every best within 2 percent except stat and pipe, which are faster on the branch and inside the spread |

The kfuzz `mm` mode is opt-in so that the kept regression seeds replay exactly as before.
DONTNEED only gets addresses inside the fuzzer's own 256 KiB buffer, because it zeroes
what it is given; every other memory call gets any address, length and value.

## 3. Measured facts about wasm memory

Everything in section 4 rests on these. Node 26 on the laptop described in
PERFORMANCE.md. Chromium uses the same engine (V8) but was not measured.

### 3.1 What memory costs the machine

`node --expose-gc tools/bench/wasm-memory.mjs`, two runs (load 0.8 and 4.2):

| Step | Resident memory added |
|---|---|
| a memory grown to 256 MiB, never touched | 0.1 to 0.4 MiB |
| 128 MiB of it touched (one byte per 4 KiB) | 132 MiB |
| the same 128 MiB written back to zero | still 132 MiB |
| the memory dropped, then garbage collection after an event loop turn | 3.5 to 5 MiB |
| zero-filling 32 MiB that were never touched | 32 MiB |

So: growing is free until a page is touched; a touched page stays for as long as the
memory exists, whatever is written to it; writing zeros to an untouched page commits it;
the only way back is to drop the whole memory.

### 3.2 memory.fill and memory.grow

| Size | memory.fill, best of 5 (load 0.8) | (load 4.2) |
|---|---|---|
| 64 KiB | 1.2 us | 2.5 us |
| 1 MiB | 18.1 us | 26.8 us |
| 16 MiB | 473 us | 544 us |
| 64 MiB | 1.95 ms | 2.23 ms |

`memory.grow`: 0.46 to 0.62 us per call when growing one 64 KiB page at a time; 2.0 to
3.9 us to grow 4096 pages (256 MiB) in one call.

### 3.3 Migration really gives memory back, when the engine collects

`clonetest migrate 128 4 HOLD` (128 MiB touched and freed, 4 MiB kept, then `pmigrate`),
with the resident memory of the Node process sampled from outside:

| Run | Resident memory while holding |
|---|---|
| no migration | 201 to 213 MiB |
| migration, forced full collection every 100 ms (a wrapper around `tools/run.mjs`) | 74 MiB |
| migration, no forced collection, watched for 10 s | 217 to 218 MiB, never dropped |

The pause was 1.25 to 2.3 ms (4,132 KiB copied of 136,448 KiB). So `pmigrate` works as
designed, and the old memory is not held by anything in `boot/host.mjs`, but the browser
gives the memory back only when its garbage collector decides to run. Under Node, with no
pressure on the JavaScript heap, it did not within 10 seconds. Whether Chromium's idle-time
collection is more eager was not measured.

### 3.4 Fork copies all of memory, including what was never touched

The clone primitive (`host.clone` in `boot/host.mjs`) copies the parent's whole memory
with one `memory.copy`. Copying a 256 MiB memory with 8 MiB touched into a fresh one
(the same operation, in `wasm-memory.mjs`):

| Copy | Time | Resident memory added |
|---|---|---|
| all 256 MiB (as `pclone` does) | 24 to 75 ms | 256 MiB |
| only the 8 MiB touched | 1.2 to 4.1 ms | 8 MiB |

Writing the zeros of the untouched pages into the child commits them (3.1). A child of a
process with a big, mostly empty memory costs the whole size.

### 3.5 What the engine offers for releasing pages

Nothing usable today. V8 in Node 26 has a flag `--experimental-wasm-memory-control` (the
memory control proposal, which plans an instruction to discard pages). With the flag on,
`WebAssembly.Memory` has no discard method, and no prefixed opcode from 0xfc 0x12 to
0xfc 0x7f compiles with an (address, length) signature. Browsers do not enable
experimental flags for web pages.

### 3.6 malloc

`ubench` row "malloc/free 200K blocks" (16 to 1040 bytes, 1,000 live), best of 9:

| Allocator | Best | Load |
|---|---|---|
| glibc, native | 4.3 to 4.5 ms | 1.6 |
| `libc/src/malloc.c` (now) | 126 to 138 ms | 0.8 to 5 |
| prototype `tools/bench/malloc/malloc-bins.c` | 7.9 to 10.6 ms | 1.6 to 5 |

Memory held after three workloads (`tools/bench/malloc/memuse.c`), in 64 KiB pages:

| Workload | now | prototype |
|---|---|---|
| ubench churn | 9 pages | 8 pages |
| 100,000 small blocks, 90 percent freed at random, then 3,000 blocks of 4 KiB | 390 pages | 391 pages |
| a buffer grown by realloc doubling to 32 MiB, freed, then 32 blocks of 1 MiB | 1,035 pages (64 MiB) | 521 pages (32 MiB) |

The prototype is about 130 lines: boundary tags (a free block merges with both neighbours
without searching), 160 segregated free lists with a bitmap to find a non-empty one, and
a realloc that grows in place into a free neighbour or, for the last block, by growing
memory. That last part is what halves the realloc workload. It returns 16-byte aligned
pointers with an 8-byte header. It passed a native 32-bit stress test with ASan and UBSan
(3 million random malloc, calloc, realloc and free per seed, contents checked, four seeds)
and runs ubench and memuse correctly in UC.OS. It was not run under the rest of the
system: no program but ubench and memuse has used it.

`max_align_t` is 16 bytes on wasm32 (checked with clang). Today's `malloc` returns
pointers that are 8 bytes past a 16-byte boundary, so a `long double` or a 16-byte
aligned type from `malloc` is misaligned. wasm does not trap on it, so nothing has
broken that anyone has seen, but C requires 16.

### 3.7 Syscall cost

A system call round trip costs about 7.3 ns warm under Node (`sysbench` getppid, load
2.2), and a memory call that does real work about 16 ns (`mlock`, above). Bookkeeping in
the kernel instead of in the C library would cost tens of nanoseconds per call, small
next to anything that maps or zeroes a page (1.2 us per 64 KiB).

### 3.8 Address space allocators, prototyped

`tools/bench/vmalloc/vmbench.c` (measurement only, not linked into anything) runs five
candidate allocators for anonymous `mmap`, `munmap` and `brk` on simulated page numbers.
No page is touched, so this is the bookkeeping alone. Each keeps a high-water mark: what
the wasm memory would have had to grow to. Checked natively first (32-bit, ASan and UBSan,
no error), then run in UC.OS under Node, two runs at load 3.7 to 4.5:

| Allocator | ns per unmap+map pair, best (first batch), 4 KiB pages | same, 64 KiB pages | high water / peak live: malloc-like, arena, growing arenas (4 KiB) | same (64 KiB) | worst search: entries or words looked at (ns) | bookkeeping |
|---|---|---|---|---|---|---|
| freelist (address-ordered extents, first fit) | 160 to 186 (233 to 327) | 131 to 136 (195 to 220) | 1.13, 1.19, 1.06 | 1.12, 1.19, 1.06 | 10,000 (7.7 to 58 us) | 8 bytes per free extent: 1,352 bytes for 500 live mappings after the churn |
| buddy (power-of-two blocks) | 62 to 76 (119 to 372) | 60 (102 to 105) | 1.83, 1.28, 1.06 | 1.73, 1.28, 1.06 | 14 (39 to 698 ns) | 10 bytes per page of address space |
| bitmap (a bit per page, first fit, word at a time) | 3,924 to 4,152 (4,721 to 6,166) | 703 to 727 (782 to 824) | 1.13, 1.19, 1.06 | 1.12, 1.19, 1.06 | 20,014 words (117 to 165 us) | 1 bit per page |
| segfit (size bins with a bitmap, boundary tags) | 75 to 85 (128 to 152) | 64 to 69 (90 to 117) | 1.13, 1.19, 1.06 | 1.11, 1.19, 1.06 | 2 (24 to 34 ns) | 16 bytes per page of address space |
| slab (classes up to 32 pages in 256-page spans, larger from a freelist) | 119 to 132 (143 to 156) | 59 to 66 (83 to 95) | 1.16, 1.19, 1.06 | 1.67, 1.37, 1.08 | 4 (26 to 45 ns) | 4 bytes per page plus 52 bytes per span |

The workloads: steady state with 500 live mappings of 16 KiB times a power of two from 1
to 128 plus 0 to 48 KiB (about 250 MiB live), each pair unmapping a random one and mapping a
new one; the same for 200,000 pairs to measure fragmentation; 3 rounds of 512 arenas of
256 KiB with 7 in 8 freed and 256 regions of 1 MiB mapped and freed in between; 1,000
regions where every other one is freed and remapped at twice the size, four times. The worst
search: 20,000 one-page mappings, every other one freed, then 200 mappings of 2 pages.

Bookkeeping per GiB of address space, for the per-page structures (they need to cover only
the memory grown so far, not 4 GiB):

| | 4 KiB pages (262,144 per GiB) | 64 KiB pages (16,384 per GiB) |
|---|---|---|
| buddy, 10 B per page | 2.5 MiB | 160 KiB |
| segfit, 16 B per page | 4 MiB | 256 KiB |
| slab, 4 B per page | 1 MiB | 64 KiB |
| bitmap, 1 bit per page | 32 KiB | 2 KiB |
| freelist | none per page; 8 B per free extent | same |

What the numbers say, without choosing: first fit on a list is cheap on average and
unbounded at worst (one map looked at 10,000 extents); the bitmap's scan makes it 25 to 50
times slower than the rest at 4 KiB pages; buddy is the fastest pair but wastes up to half
of each power-of-two block (1.73 to 1.83 on the malloc-like sizes) and cannot hand back the
rounding slack of a partial `munmap` without more bookkeeping; segfit has the low
fragmentation of first fit with a bounded search; slab is good at 4 KiB pages and loses at
64 KiB because more sizes fall into the larger classes. The timing was taken in a program,
not in the kernel; inside the kernel each call adds a system call round trip (about 7 to
16 ns, 3.7).

### 3.9 The cost of giving memory back with pmigrate

`clonetest migrate 128 LIVE` (128 MiB touched and freed, LIVE MiB kept), three runs each,
load 3.7. The pause runs from just before the call to the start of `__migrate_resume`:

| Kept | Pause (three runs) |
|---|---|
| 0 MiB (36 KiB: stack and data) | 0.68, 0.71, 0.73 ms |
| 1 MiB | 0.90, 0.91, 1.47 ms |
| 4 MiB | 1.73, 1.77, 1.83 ms |
| 16 MiB | 6.0, 6.6, 7.2 ms |
| 64 MiB | 28.5, 33.2, 37.6 ms |
| 4 MiB of a 32 MiB memory / of a 512 MiB memory | 1.67 / 2.62 ms |

So a migration costs about 0.7 ms plus 0.35 to 0.45 ms per MiB kept, plus a little per MiB
of total size. That is about 2.5 GB/s, much slower than `memory.copy` (3.2): the copy lands
in fresh pages, and committing them is most of the cost. It takes no CPU per MiB freed.

Break-even: there is no fixed point, because what it buys is memory and what it costs is a
pause. Three ways to put a threshold, with what they mean:

| Threshold | Example |
|---|---|
| a pause budget: migrate only when kept MiB x 0.4 + 0.7 ms fits it | within one 8 ms time slice: up to about 18 MiB kept |
| cost per MiB freed: pause / (total - kept) below a figure | 4 MiB kept of 128: 1.8 ms for 124 MiB, 0.015 ms per MiB; 64 kept of 128: about 30 ms for 64 MiB, 0.47 ms per MiB |
| a ratio: free at least N times what is kept | N = 1 bounds the pause at about 0.4 ms per MiB freed |

Two costs come on top. During the move both memories exist, so the peak is the old total
plus what is kept, until the browser collects the old one (3.3). And `pmigrate` is impossible
once a process has threads in Workers (every Worker's instance holds the memory), and must be
refused for a process with green threads (threads doc section 5.8, below in D6).

### 3.10 What WebAssembly proposals offer for releasing memory

| Proposal | What it would buy | Chromium | Node | Firefox |
|---|---|---|---|---|
| Memory control (phase 3), its `memory.discard` | `MADV_DONTNEED` and `munmap` that release pages for real, with no migration and no pause; the range reads as zero afterwards, as Linux requires | not shipped. A V8 prototype exists behind `--experimental-wasm-memory-control`; in Node 26 the flag is accepted but neither a `discard` method nor an instruction was found (3.5) | same engine as Chromium, same state | implemented in Firefox 112 (bug 1804310); whether it is on by default was not checked |
| Multi-memory (shipped) | a second memory can be dropped as a whole, so kernel-owned buffers or file data could live in memories of their own. C cannot point into a second memory (clang stops on address space 1, checked by the IPC session), so it does not help a program's own `mmap` | since 120 | yes (UC.OS already needs it) | since 125 |
| Memory64 (shipped in Chrome and Firefox) | more than 4 GiB per process; nothing for giving memory back | | | |

Sources: the WebAssembly proposals list and the memory-control repository on GitHub, the
Firefox bug, and the Chromium and Mozilla intents to ship multi-memory (section 9).

### 3.11 The cost of an eager copy for a private file mapping

`tools/bench/vmalloc/fcopy.c`: a 64 MiB file read with `pread` into memory, load 6.2 (noisy):

| Into | One call | 64 KiB calls |
|---|---|---|
| memory never touched (grown for it: what a new mapping is) | 62 ms, 0.97 ms per MiB | 175 ms, 2.7 ms per MiB (first run, code still cold) |
| memory already touched | 6.0 to 16 ms, 0.09 to 0.25 ms per MiB (four runs) | 9.3 to 17 ms, 0.15 to 0.27 ms per MiB |
| 16 MiB, touched | 1.9 ms, 0.12 ms per MiB | 3.2 to 3.5 ms, 0.20 to 0.22 ms per MiB |

So an eager copy costs about 0.09 to 0.25 ms per MiB once pages exist, and up to about 1 ms
per MiB the first time, when the pages are committed as they are written. Memory: the whole
range at once.

"Lazy" (copy a page when it is first touched) needs something to happen on that touch, and
wasm loads and stores never fault. What it could mean here:
- nothing for ordinary C code: every load is a plain `i32.load`;
- a compiler pass that checks each load against a table of not-yet-loaded pages and calls
  the kernel on a miss: possible in our build and in `bin/cc`, a cost on every load of the
  whole program (the same kind of check as D7 B), not measured;
- "lazy" at a coarser grain the program agrees to: copy at `mmap`, but only the part asked
  for with `madvise(MADV_WILLNEED)` or touched through `read`-like calls, which is no longer
  `mmap`;
- a future engine feature mapping a buffer into a memory: not in any proposal I found.



No recommendation is made. Each decision lists the options with what was measured. D1 to
D3 block `mmap`, `munmap`, `mremap` and `brk`.

### D1. Who keeps the map of a process's memory

The program grows its own memory (`memory.grow`) without the kernel; `malloc` does that
today.

| Option | What it means | Facts and trade-offs |
|---|---|---|
| A. The C library only | `mmap` etc. are functions in the libc; the syscalls stay ENOSYS | No syscall per call (saves about 7 to 16 ns). The kernel cannot report `/proc/PID/maps`, cannot enforce RLIMIT_AS or RLIMIT_DATA (processes area), cannot write back a shared file mapping when a program crashes, cannot use the map for fork (D9). Programs that make the raw syscall (Go's runtime, any `syscall(SYS_mmap, ...)`) get ENOSYS |
| B. The kernel | the kernel keeps a list of regions per process; the per-process copy shim gains two functions (grow the process memory, fill a range) so the kernel can do it; the libc's `mmap` is the syscall | The real Linux signature at the syscall level. Visible in `/proc`, usable for limits, fork (D9), migration (D4) and shared mappings (D6). Costs a syscall per call (tens of ns, 3.7), a few dozen bytes of kernel memory per region, a change to the hand-assembled `SHIM` in `boot/host.mjs`, and `malloc` must grow through the kernel or the kernel must notice growth it did not make (it can read the memory size with the shim's `s()`) |
| C. Both | the libc keeps a cache of free regions and asks the kernel in batches | Fewer syscalls than B, more code than either, two copies of the truth to keep consistent |

### D2. How the address space is laid out and allocated

Memory grows only at the top. The stack is at the bottom (`--stack-first`, 1 MiB), then
data, then the heap.

| Option | Facts and trade-offs |
|---|---|
| A. Grow on demand; free regions reused first (first fit or best fit on a sorted list); `brk` succeeds only while nothing is mapped above the break, else fails as Linux does when it is out of room (the allocators that use brk fall back to mmap then) | Memory size equals the high-water mark; nothing untouched is ever grown. Fork, migration and `ps` see the real size. Small `mmap` and `malloc` share the top, so they interleave |
| B. Reserve a big zone up front by growing without touching (as `lx` does with its 1 GiB window), mmap top-down inside it, brk bottom-up | Growing untouched pages is free in resident memory (3.1), but today's fork copies the whole size and commits it (3.4: 256 MiB reserved costs 256 MiB per fork child), migration allocates the same size, and `ps` shows the reservation. Only sensible together with D9 B |

Measured candidates for the allocator itself are in 3.8. And the bookkeeping structure, for either: a sorted region array (a few dozen entries in
practice; O(n) insert, about 16 to 24 bytes per region), or a byte per page up to the
current size (O(1) lookup; 16 bytes per MiB at 64 KiB pages, 256 bytes per MiB at 4 KiB
pages), as `lx` does with one byte per page. Each page or region also needs a "touched
since grown" bit: zero-filling an untouched page commits it (3.1), so reuse must zero
only pages that were handed out before.

### D3. The page size programs are told

| Option | Facts and trade-offs |
|---|---|
| A. 65536, the wasm page (now: `getpagesize()`, `sysconf`) | `mmap` granularity matches `memory.grow`. Each small mapping takes at least 64 KiB, so a program that maps 4 KiB pieces wastes up to 60 KiB per piece in address space (only touched pages cost memory, 3.1). Linux itself runs with 64 KiB pages on some arm64 and ppc64le configurations, so portable software has to handle it; software that assumes 4096 breaks (not surveyed) |
| B. 4096, as on x86 Linux | Linux software often assumes 4096: `mprotect` or `munmap` on 4 KiB boundaries, guard pages of one 4 KiB page, glibc's malloc, jemalloc, JITs. Under A those calls get EINVAL where Linux succeeds (the sysparity cases had to use 64 KiB multiples to compare at all). Matches what most software assumes and what `lx` tells its guests (`AT_PAGESZ`). The allocator works below the 64 KiB grow unit and keeps 16 times more entries if it uses a byte per page (D2). `madvise`, `mincore`, `msync`, `mlock` built now use the reported size (`MM_PAGE` in `kernel/mm.c`), so they would change with it |

### D4. How memory is given back

What is known: untouched pages are free; touched pages stay until the whole memory is
dropped (3.1); `pmigrate` drops it and keeps only live ranges, with a pause of about 1.3 to
2.3 ms for 4 MiB live (3.3); the browser releases the old memory only when it collects
garbage (3.3); `migrate_call(fn)` restarts in `fn` with a fresh call stack, and `migrate()`
resumes right where it was called, but only in programs built with the fork transform
(`USE_FORK`; the comment in `libc/src/migrate.c` that called this "not built" was out of
date and is corrected on this branch). Options, not exclusive:

| Option | Facts and trade-offs |
|---|---|
| A. Reuse only | Freed and unmapped ranges are reused before memory grows. The peak stays claimed. What happens today |
| B. Explicit, at points the program chooses | A libc call in the shape of glibc's `malloc_trim(3)` that migrates when the free part is worth it (threshold to choose). Event-loop programs (wm, term, bar) call it at the top of their loop through `migrate_call`; `USE_FORK` programs anywhere through `migrate()`. Costs only when called |
| C. Automatic, in the libc | The libc decides at its own safe points, for example inside `free` or `munmap` when the free part passes a threshold. Only possible in `USE_FORK` programs (the stack must be saved), so for most programs it depends on building every program with the fork transform, which is not done and whose cost per program is not measured |
| D. Help the browser collect | After a migration the old memory is garbage, but nothing forces a collection. Under Node the test tools can run with `--expose-gc` and collect after `pmigrate`. Browsers have no API for it; measuring what Chromium's idle collection does is the first step |
| E. Wait for the engine | The memory control proposal (3.5) would let `MADV_DONTNEED` and `munmap` release pages for real without migration. Not available in any browser by default; no date |

The cost per MiB kept and the ways to set a threshold are in 3.9; what the engine may offer later is in 3.10.

`madvise(MADV_DONTNEED)` and `munmap` can mark their ranges as free for the next
migration under B and C, so the advice programs already give becomes useful here.

### D5. File mappings that are private (MAP_PRIVATE with a file)

wasm has no page faults, so nothing can be loaded when it is first touched. The eager copy
costs 0.09 to 0.25 ms per MiB into touched memory and up to about 1 ms per MiB into new
memory; what "lazy" could mean is in 3.11.

| Option | Facts and trade-offs |
|---|---|
| A. Copy at `mmap` time | The range is read in when mapped: as fast as one kernel-to-program copy (the shim's `o`, `memory.copy`), and the memory is spent for the whole range at once. Changes to the file after `mmap` are not seen, which POSIX leaves unspecified for MAP_PRIVATE |
| B. Copy at `mmap` time, limited | As A, but refuse (ENOMEM) mappings over a size limit, to protect the tab from mapping a huge file. A limit to choose |
| C. Refuse file mappings | ENODEV, as for files that cannot be mapped; programs that only try mmap and fall back to read (many do: SQLite, grep-like tools) keep working; programs that need it (LMDB, some loaders) fail |

### D6. Shared mappings (MAP_SHARED)

Two processes never share a memory: each instance has its own. A pointer in C reaches only
the program's memory 0, so a second, shared wasm memory per mapping cannot be reached by
ordinary C pointers.

| Option | Facts and trade-offs |
|---|---|
| A. Refuse | EINVAL for anonymous shared mappings and for writable shared file mappings; read-only shared file mappings behave as private ones (no difference unless the file changes). Honest, and programs with a fallback keep working |
| B. Write back at `msync`, `munmap` and exit (what `lx` does) | Writable shared file mappings work for one process. Other processes see the changes only after `msync`. The other direction breaks too: on Linux a `MAP_SHARED` mapping sees a later `pwrite` to its file at once; here it would keep the old bytes. Not POSIX for two processes mapping the same file at once. A crash loses the writes unless the kernel keeps the map (D1 B) |
| C. Copy on switch | Processes run one at a time and switch only inside system calls (8 ms slice, ARCHITECTURE.md section 4). The kernel can keep a shared region coherent by copying it from the process that ran last into the one about to run, whenever the running process changes, and only if both map it. Under the current single-threaded design this gives the semantics of shared memory. Cost per switch: the size of the region at memory.copy speed (3.2: about 1.2 us for 64 KiB, 18 us for 1 MiB, 0.5 ms for 16 MiB). It stops being correct the day processes run in parallel (Workers), and each switch to a process that maps nothing shared costs nothing. Needs D1 B. Not prototyped |
| D. Real shared memory | Every process involved would run in a shared memory (SharedArrayBuffer). Depends on the threads area and on the Worker decision (DECISIONS.md section 3), and on cross-origin isolation headers for the site |

#### What MAP_SHARED needs from the threads and IPC areas

Written against `docs/syscalls/threads.md` section 5 and `docs/syscalls/ipc.md` section 6 on
their branches (`feat/syscalls-threads`, `feat/syscalls-ipc`), as they stood on 2026-12-01.
The IPC doc's option A ("copy at switches") is the same mechanism as D6 C here: one
mechanism for both, whichever is chosen.

From **threads**:

1. **Who is running, at every switch** (for D6 C). Copy at switches is correct only while
   one thread group runs at a time: model G (green threads) keeps that, W, H and A do not.
   It needs the kernel to know, before any user code runs, which thread group is about to
   run. Today `proc_resumed` gives that per process. Under 5.1 and 5.2 b ("running task"
   set by the host) it must stay a per-switch notice, and the copy must be keyed by thread
   group, not by task: switching between two tasks of one group never copies.
2. **A memory shared by several thread groups** (for D6 D). 5.1 makes the memory a property
   of the thread group. Real sharing between processes under W needs two groups on one
   shared memory, which is D6 D (or IPC option B). Whether the Worker design can
   instantiate a second group on an existing shared memory, and keep descriptors,
   credentials and signals per group, is the question to answer.
3. **A futex key hook** (any option). A process-shared futex (no `FUTEX_PRIVATE_FLAG`) on a
   shared mapping must be keyed by (segment, offset), not by (process, address): two
   processes may map the segment at different addresses. 5.4 should call a function the
   memory area provides, `futex_key(addr) -> key`, that returns (segment, offset) inside a
   shared mapping and (thread group, address) elsewhere. Under D6 C the waiter's copy must
   be brought up to date before the futex compares the word: the copy runs at kernel entry
   for the resuming group, which comes before the compare, as long as the futex compare
   reads the caller's own memory after that entry hook.
4. **The number of tasks in a group**, cheaply. `pmigrate` must refuse a group with more
   than one task (5.8, G), and must not exist under W. A count in the group record is enough.
5. **memory.grow from the kernel while Workers run** (W only, with D1 B). The kernel grows a
   shared memory through the shim while other threads of the group run. The wasm spec makes
   grow on a shared memory atomic; that every Worker then sees the new size was verified in
   WORKER-PROCESSES.md. Nothing to build, only to keep in mind for the allocator's locking:
   with the allocator in the kernel (D1 B) no lock is needed, since the kernel is one thread;
   with the allocator in the libc (D1 A) it needs a real lock under W.

**Answers from the threads session** (2026-12-01, now in `threads.md` section 5 on
`feat/syscalls-threads`; copied as they stand):

1. Confirmed (5.3). Under G one stack runs at a time, and every switch goes through the
   host before the resumed task's code runs (in `block()`'s continuation or at the start of
   a new stack). The host keeps notifying at each resume as `proc_resumed` does now. The
   kernel compares the group with the one that ran last: a switch between two tasks of one
   group runs no group hook; a switch to another group runs the memory area's hook first.
   Under W, H and A groups run in parallel, so copying at switches is not correct there at
   all.
2. Yes on the instantiation side, no for programs as built today (5.8). Any Worker instance
   can import any shared memory, and descriptors, credentials and signals stay per group
   (5.1). What breaks it: every module puts its static data, stack and heap start at
   link-time addresses, so a different program would write its data segments over the
   first one's. It would need position-independent programs (`-fPIC` with a memory base
   chosen at load, that is wasm dynamic linking) or programs linked at disjoint addresses,
   plus allocators that know each other's ranges. A toolchain change; not tried.
3. Yes (5.4). With FUTEX_PRIVATE_FLAG the key is (group, address) with no lookup; without
   it, 5.4 calls `futex_key(addr)`; REQUEUE and CMP_REQUEUE key both addresses that way. The
   ordering holds: the compare reads the caller's memory inside the system call, after the
   group-switch hook. **A requirement this adds on the memory side:** the kernel also writes
   into a group's memory while another group is current. When a task is killed from another
   process, the `clear_child_tid` store and the robust-list OWNER_DIED updates (5.6) run
   inside the killer's system call. Under D6 C such a write into a shared segment through a
   non-current group's memory must be copied back to the segment, or made on the segment's
   master copy. WAKE_OP writes only the caller's own memory.
4. Added to the group record (5.1): the number of live tasks. `pmigrate` refuses a group with
   more than one task under G and does not exist under W.
5. Noted in 5.8: a kernel allocator needs no lock (one kernel thread); a libc allocator needs
   a real lock under W; under G neither needs one.

What this settles for D6: C works under G only, and needs the cross-group write rule from
answer 3; D needs a toolchain change (position-independent programs) before two processes
can share one memory under W.

From **IPC**:

1. **One kernel object for a shared segment**, used by `shmget`/`shmat`, `mmap(MAP_SHARED)`
   of an anonymous range, of a `/dev/shm` file and of a regular file. A split of the work:
   the memory area owns attaching and detaching (the address comes from the D2 allocator),
   the copy at switches or whatever D6 option is chosen, and fork and exec of attachments;
   IPC owns the System V namespace (keys, ids, permissions, `shmctl`, `IPC_RMID` meaning
   "destroy at the last detach"). The interface between them, as a proposal to agree on:
   `seg_create(size) -> seg`, `seg_attach(proc, seg, addr or 0, prot) -> addr or -errno`,
   `seg_detach(proc, addr)`, `seg_put(seg)` for the reference count.
2. **Who picks the address**. IPC option A says "the libc allocates the region, the kernel
   fills it". That holds under D1 A. Under D1 B the kernel's own map picks it, and
   `shmat(addr)` with an address becomes a `MAP_FIXED` request to the same allocator.
3. **SHMLBA** is the page size: D3.
4. **File-backed shared mappings and `pwrite`**. On Linux a `MAP_SHARED` mapping sees a later
   `pwrite` to the file. With the inode's data as the kernel's copy, a `write` to the file
   marks the kernel copy newest, so the next attached group to resume gets it (D6 C). That
   touches the file layer (files area) for one flag per inode with shared mappings.

**Agreed with the IPC session** (2026-12-01; `ipc.md` section 6 will point here):

- One segment object, owned by the memory area: attach, detach, the address, coherence
  (whichever D6 option), and fork and exec of attachments. IPC owns the System V namespace:
  keys, ids, permissions, `shmctl`, `IPC_RMID`.
- Interface: `seg_create(size) -> seg`; `seg_attach(proc, seg, addr or 0, prot) -> addr or
  -errno`; `seg_detach(proc, addr)`; `seg_put(seg)`; plus, for an exact `shmctl`:
  - `seg_info(seg, &nattch, &atime, &dtime, &lpid)`. Attach and detach (including the ones
    fork and exec make) update the count, the times and the last pid. IPC keeps `segsz`,
    `cpid`, `ctime` and the permissions.
  - `seg_on_free(seg, fn, arg)`: called at the last detach after IPC has dropped its
    reference with `seg_put` at `IPC_RMID`, so IPC frees its id slot then. Until that
    moment the id stays valid with SHM_DEST in its mode, and the key is IPC_PRIVATE at once,
    as on Linux.
- Address: under D1 A the libc allocates the region and the kernel fills it; under D1 B
  `shmat(addr)` is a MAP_FIXED request to the D2 allocator, and with SHM_RND the address
  rounds down to SHMLBA. SHMLBA is the page size (D3); `sys/shm.h` says 65536 today and will
  follow D3.
- `pwrite` coherence for file-backed shared mappings is one flag per inode in the files
  area.
- **Open, for the owners: a bound on shared segment memory.** Segment bytes are kernel
  memory, which never shrinks. IPC's own objects share a 16 MiB budget (`IPC_MEM_MAX`);
  segments count against a separate bound for all shared mappings, not that one. Options:
  no bound beyond the memory that can be grown; a fixed total (Linux's SHMALL and SHMMAX
  are its version of this); a per-user share. `seg_create` returns ENOMEM past it and
  `shmget` passes that on (Linux gives ENOSPC past SHMALL; IPC maps it).
- The copy figures agree (IPC: 1.36 us per 64 KiB through a pipe; here 1.2 us per 64 KiB
  of `memory.copy`), and `ipc.md` will cite the per-MiB figures in 3.2.

### D7. mprotect

wasm has no page protection: every byte of memory can be read and written.

| Option | Facts and trade-offs |
|---|---|
| A. Record and report, do not enforce | Returns 0 and remembers the protection for `/proc/PID/maps` (with D1 B). PROT_NONE guard pages do not fault. What `lx` does. Loaders and allocators that call mprotect routinely (RELRO, thread stack guards, JITs flipping write and execute) keep working |
| B. Enforce by instrumenting every load and store | A compiler pass in our build or in `bin/cc` that checks each access against a page table. `lx` measured the same idea in its interpreter and could not resolve the cost from the noise on this machine (LINUX-BINARIES.md section 6); for native code it would be a check on every memory access, not measured |
| C. Refuse what cannot be honoured | EACCES or ENOMEM for PROT_NONE, success for the rest. Programs that rely on a guard page learn it is missing, programs that just harden themselves break |

PROT_EXEC never means anything here: wasm cannot execute data. Generated code must become a
new wasm module through the host.

### D8. malloc

| Option | Facts and trade-offs |
|---|---|
| A. Keep it | About 30 times slower than glibc on churn (3.6); 8-byte alignment where C requires 16; no `posix_memalign` or `aligned_alloc` |
| B. The prototype's design: boundary tags, segregated lists, in-place realloc | 7.9 to 10.6 ms against 126 to 138 ms on churn (about 1.8 to 2.4 times glibc); the same memory on the fragmenting workloads; half the peak for a buffer grown by realloc; 16-byte alignment; about 130 lines. `posix_memalign` fits in it. Holes for migration (`__malloc_holes`) can be listed from its free lists |
| C. B, plus large blocks through `mmap` | Blocks above a threshold come from `mmap` and go back with `munmap`, so the address space allocator (D2) reuses them for anything and a migration sees them as free. `realloc` of a large block can use `mremap`. Needs D1 to D3 |
| D. Size-class slabs (in the style of musl's mallocng or jemalloc) | Bounded fragmentation and whole pages that empty out, which suits D4. More code; not prototyped, no numbers |

### D9. Fork copying only live memory

Not strictly a memory call, but the map from D1 B and D2 makes it possible. Today
`host.clone` copies the whole memory (3.4: 256 MiB with 8 MiB live takes 24 to 75 ms and
commits 256 MiB in the child; copying only the live part takes 1.2 to 4.1 ms and commits
8 MiB). Options: A leave it; B copy only the mapped regions plus the stack and data (the
host already does this for `pmigrate`, range by range); C copy only what is mapped and was
touched since it was handed out. Belongs with whoever owns `kernel/fork.c` and
`boot/host.mjs`; the processes area was not given fork itself.

### Linux behaviours the design must keep

From the sysparity cases for `mmap`, `munmap`, `mremap`, `brk` and `mprotect`
(`feat/syscall-conformance`); whatever D1 to D7 choose, these stay:

- `munmap` of a range that is not mapped, or only partly mapped, returns 0.
- `mremap` of an address that is not mapped gives EFAULT.
- `mmap` ignores unknown flag bits with MAP_PRIVATE and MAP_SHARED, and gives EINVAL for
  them with MAP_SHARED_VALIDATE.
- A MAP_SHARED mapping of a file sees a later `pwrite` to that file (D6 B breaks this; D6 C
  needs the IPC item 4 above).

## 5. What the distribution goal needs from this area

Today a distribution's programs run through `lx` (riscv64), which keeps the guest's
address space inside a window of its own memory (`bin/lx/mem.c`) and emulates `brk`,
`mmap`, `munmap`, `mremap`, `mprotect`, `madvise`, `msync`, `mincore` and `mlock` itself
(LINUX-BINARIES.md section 7.2). It makes no memory call to this kernel.

| Call | Does `lx` emulate it now | Better in the kernel for `lx`? | Does a native wasm program need it? |
|---|---|---|---|
| brk, mmap, munmap, mremap | yes, inside its window | no: guest addresses are offsets in the engine's window, which the kernel does not see | yes: allocators (glibc and musl malloc, Python's arenas, Go's runtime) and file mapping code in ported software |
| mprotect | yes, recorded, not enforced by default | no | yes, as a call that succeeds (loaders, allocators, JITs) |
| madvise, mincore, msync, mlock | yes | no | yes, now built |
| membarrier | not listed in LINUX-BINARIES.md | no | rarely (userspace RCU, managed runtimes), now built |
| MAP_SHARED between processes | write-back only, no sharing | yes: only the kernel can make two processes' memory agree (D6 C or D) | yes, for databases and IPC (LMDB, PostgreSQL's shared buffers, X11's MIT-SHM) |

What `lx` would gain from this area is reclamation. Its window is grown once; pages a
guest frees stay committed in the engine for good (3.1). `lx` cannot use `migrate()` (the
fork transform refuses its tail calls), but its interpreter keeps the whole guest state in
memory, so `migrate_call()` with a function that re-enters the interpreter loop at a guest
syscall boundary would work in principle, keeping only the guest pages that are mapped.
Not tried.

## 6. Dependencies on other areas

- **threads**: what a thread is decides membarrier's expedited commands, per-thread
  `madvise` races, and D6 D. A shared-memory model would also change D1 (several threads
  growing one memory) and D9.
- **processes**: RLIMIT_MEMLOCK for the mlock family, RLIMIT_AS and RLIMIT_DATA for `mmap`
  and `brk` (both need D1 B to be enforced by the kernel); `/proc/PID/maps` and
  `/proc/PID/smaps` content.
- **ipc**: `shmat` and `shm_open` with MAP_SHARED are D6; System V shared memory attaches
  through the same address space allocator (D2).
- **linux-only**: `memfd_create` is a file; mapping it shared is D6.
- **files**: file-backed mappings read through the file layer (D5); sparse files would
  make `ftruncate` plus `mmap` cheap.

## 7. Not tested

- Chromium and Firefox: every number in section 3 is from Node. Browser garbage
  collection timing (3.3) is the one most likely to differ.
- `madvise(MADV_DONTNEED)` over very large ranges: zeroing 1 GiB would take about 30 ms in
  one system call with no chance to yield, and would commit any untouched page of the
  range. Not measured beyond 64 KiB in UC.OS (section 3.2 measures the fill alone).
- The allocator prototype in real programs (only ubench and memuse used it), its
  behaviour when another part of the program grows memory too (the path exists, it was not
  exercised), and its code size.
- The reaction of real ported software to the EINVAL answers in section 2.
- The C library's headers expose every `SYS_` and constant name of `abi/abi.h`:
  `unistd.h`, `errno.h`, `fcntl.h` and 17 other headers include it, and `sys/mman.h`
  follows them. A program with its own macro of the same name gets a redefinition. Fixing
  it means splitting `abi/abi.h` for the whole C library, not for one header.

## 8. How to repeat the measurements

```sh
node --expose-gc tools/bench/wasm-memory.mjs                                 # section 3.1, 3.2, 3.4
node tools/run.mjs --build=B --init=/bin/clonetest --args="migrate 128 4 2"   # 3.3; sample the node process's VmRSS
node tools/run.mjs --build=B --init=/bin/clonetest --args="migrate 128 4 2 nomig"
node tools/run.mjs --build=B --init=/bin/mmtest                               # the checks
node tools/run.mjs --build=B --init=/bin/mmtest --args=bench                  # mlock and DONTNEED cost
node tools/run.mjs --build=B --init=/bin/kfuzz --args="SEED 20000 p=4 mm noktest"
sh tools/bench/malloc/run.sh B                                                # 3.6: stress test, ubench, memuse
node tools/bench/ab.mjs --a=BASE_TREE:BASE_BUILD --b=.:B --runs=12 \
     --args="--json --only getppid,read,write,pipe,open_close,stat,clock_gettime"
sh tools/bench/vmalloc/run.sh B                                               # 3.8 allocators, 3.11 eager copy
for live in 0 1 4 16 64; do node tools/run.mjs --build=B --init=/bin/clonetest --args="migrate 128 $live"; done   # 3.9
```

For 3.3 with forced collection, start `tools/run.mjs` from a small module that calls
`setInterval(() => gc(), 100).unref()` and imports it, under `node --expose-gc`.

## 9. Sources for 3.10

- WebAssembly proposals list (memory control at phase 3): https://github.com/WebAssembly/proposals
- memory.discard discussion: https://github.com/WebAssembly/memory-control/issues/6
- Firefox, "Implement memory.discard wasm instruction": https://bugzilla.mozilla.org/show_bug.cgi?id=1804310
- Chromium intent to ship multi-memory: https://groups.google.com/a/chromium.org/g/blink-dev/c/WSrXwhKeSas
- Mozilla intent to ship multi-memory: https://groups.google.com/a/mozilla.org/g/dev-platform/c/U8Byr8LyUcg
- Support tables: https://caniuse.com/wf-wasm-multi-memory

## 10. WASM-first review

The owner, 2026-12-04: the kernel and its system calls must be designed for WebAssembly
from the start. This section lists every part of this branch that carries a Linux
mechanism over without adapting it to wasm. Each entry gives what it is, where it is, why it
does not fit wasm, what it costs, and what a wasm-first version could look like. Nothing
here is fixed or chosen. The area now belongs to the colleague's memory system
(`memory-state.md`), so these are inputs for that design. Line numbers are for commit
6e9d306. A cost is marked as measured only where section 2 or 3 gives the method;
everything else comes from reading the code.

The facts about wasm that the entries depend on (section 3.1): a wasm memory only grows;
an untouched page costs no resident memory; any write commits a page, a write of zeros
included; a committed page stays until the whole memory is dropped; there are no page
tables, no faults and no protection inside a memory; and address 0 is an ordinary
address.

### 10.1 madvise(MADV_DONTNEED) writes zeros

- **Where:** `kernel/mm.c:76-79`, and `zero_range` at `kernel/mm.c:33-40`.
- **Linux mechanism:** DONTNEED drops the page table entries, so the pages go back to the
  system and read as zero on the next touch.
- **Why it does not fit wasm:** there is nothing to drop. The only way to make the range
  read as zero is to write zeros, and writing commits every untouched page in the range.
  The call therefore does the opposite of what programs use it for: it can raise resident
  memory and never lowers it.
- **Cost, measured:**
  - 1.21 to 1.31 us per 64 KiB at best (section 2, `mmtest bench`);
  - zero-filling 32 MiB that were never touched added 32 MiB of resident memory (3.1).
- **Cost, estimated:** a 1 GiB range is about 30 ms in one kernel entry, with no yield
  (from the `memory.fill` rate in 3.2; not run).
- **Wasm-first version, possible shapes:**
  - a per-page "touched since grown" bit (D2), so untouched pages are skipped and nothing
    new is committed;
  - DONTNEED marks the pages reclaimable, and a migration (`pmigrate`, D4) leaves them out
    of the new memory;
  - `memory.discard` (3.10), where an engine has it: it releases and zeroes in one step,
    which is the Linux meaning exactly;
  - long ranges split across kernel entries (`-ERESTARTSYS` with progress), so one call
    cannot hold the tab.

### 10.2 Zeros come from a kernel buffer instead of memory.fill

- **Where:** `static u8 zeros[65536]` at `kernel/mm.c:17`; the copy loop at
  `kernel/mm.c:33-40`.
- **Why it does not fit wasm:** wasm has an instruction to fill a range, `memory.fill`.
  The kernel cannot run it on a program's memory because the copy shim offers only copy
  in and copy out. So the kernel copies from 64 KiB of its own memory, one shim call per
  64 KiB.
- **Cost:**
  - 64 KiB of kernel memory;
  - 16 shim calls per MiB.
  - At 64 KiB, DONTNEED (copy) took 1.21 to 1.31 us and one `memory.fill` took 1.2 us
    (3.2), so no difference showed at that size. Larger sizes were not compared.
  - The code comment says reading the buffer costs the browser nothing because the
    buffer is never written. That was not measured.
- **Wasm-first version:** a fill function in the per-process shim (the same change D1 B
  already lists for growing memory), so a range is zeroed with one `memory.fill` on the
  program's own memory.

### 10.3 MADV_FREE does nothing

- **Where:** `kernel/mm.c:45`; comment at `kernel/mm.c:74-75`.
- **Linux mechanism:** FREE lets the kernel reclaim the pages lazily, under memory
  pressure.
- **Why it does not fit wasm:** doing nothing is a correct FREE (the old contents may
  stay), but it reclaims nothing ever. FREE is the advice that best matches what wasm can
  actually do: reclaim later, at a moment the system picks.
- **Cost:** one system call, 7 to 16 ns (3.7). The memory that is not reclaimed was not
  measured.
- **Wasm-first version:** record the range as reclaimable (needs the page map of D1 B or
  D2). A later trim or migration (D4) leaves it out, or `memory.discard` releases it
  where an engine has it.

### 10.4 Hints for Linux features that wasm does not have are accepted

- **Where:** `kernel/mm.c:44-53`.
- **The advice values:**
  - RANDOM, SEQUENTIAL, WILLNEED: page cache readahead;
  - COLD, PAGEOUT: swap;
  - MERGEABLE, UNMERGEABLE: KSM;
  - HUGEPAGE, NOHUGEPAGE, COLLAPSE: transparent huge pages;
  - DONTDUMP, DODUMP: core dumps;
  - POPULATE_READ, POPULATE_WRITE: fault pages in ahead of time.
- **Why it does not fit wasm:** none of these mechanisms exists. Success is reported for
  all of them; for KSM and huge pages that is an assumption (the comment at
  `kernel/mm.c:47-49`), since a Linux kernel without the feature answers EINVAL.
  POPULATE is the only one whose promise holds on wasm: every page inside a memory can be
  used without a fault.
- **Cost:** one system call each, 7 to 16 ns (3.7), for no effect.
- **Wasm-first version, possible shapes:**
  - give some of them a wasm meaning:
    - WILLNEED could start loading file data under D5;
    - PAGEOUT or COLD could mark pages as candidates for leaving out at a migration (D4);
    - POPULATE_WRITE could commit pages on purpose, to move the cost out of a time-critical
      part;
  - refuse the rest with EINVAL, as a kernel without the feature does;
  - answer them in the C library without a system call.

### 10.5 MADV_DONTFORK is accepted, but fork still copies the range

- **Where:** `kernel/mm.c:46`, for DONTFORK, DOFORK and KEEPONFORK. WIPEONFORK is refused
  at `kernel/mm.c:56-61`.
- **Linux mechanism:** after DONTFORK, the child has no mapping at that address.
- **Why it does not fit wasm:** the clone primitive (`boot/host.mjs`, `kernel/fork.c`)
  copies the whole memory with one `memory.copy`. So DONTFORK returns 0 while the child
  still gets the range: success is reported for something that does not happen.
- **Cost, measured:** fork copies everything. For 256 MiB with 8 MiB used, that is 24 to
  75 ms and 256 MiB in the child, against 1.2 to 4.1 ms for the live part only (3.4).
- **Wasm-first version:** pclone takes a list of ranges to copy (D9 B). DONTFORK and
  WIPEONFORK then become entries left out of the list, or zeroed in it, so both advice
  values gain a real effect and fork gets cheaper.

### 10.6 mincore says every page is resident

- **Where:** `kernel/mm.c:83-102`.
- **Linux mechanism:** mincore reports which pages are in RAM, as opposed to never faulted
  in or swapped out.
- **Why it does not fit wasm:** in wasm the real answer differs. An untouched page is not
  resident (3.1), but the kernel cannot see which pages the engine has committed, so it
  reports every page as resident. What the answer actually means here is "can be used
  without waiting". A program that uses mincore to estimate its footprint, or to find
  pages it never touched, gets a wrong picture.
- **Cost:** one copy per 256 pages of vector. Not measured on its own.
- **Wasm-first version:** answer from a "touched since grown" map (D2). Under 3.1 that map
  matches resident memory exactly, as long as only the kernel and the C library grow
  memory. Alternatively, keep the current answer and document its meaning.

### 10.7 The mlock family only checks its arguments

- **Where:** `lock_range` at `kernel/mm.c:115-123`, `sys_mlockall` at `kernel/mm.c:125-128`,
  and the dispatch at `kernel/mm.c:145-148`.
- **Linux mechanism:** mlock keeps pages out of swap. It is also counted against
  RLIMIT_MEMLOCK.
- **Why it does not fit wasm:** there is no swap. A browser can drop a whole tab, but
  never single pages, so there is nothing to pin. The call is a system call that checks
  its arguments and returns 0. MCL_FUTURE and MLOCK_ONFAULT change nothing, and
  RLIMIT_MEMLOCK is not counted.
- **Cost, measured:** 15.7 to 18.6 ns per call (section 2).
- **Wasm-first version, possible shapes:**
  - give it the one meaning wasm can use: these pages must not be moved, left out or
    released by a trim, migration or discard (D4);
  - if it stays without a meaning, answer it in the C library with no system call;
  - count RLIMIT_MEMLOCK once the processes area has limits.

### 10.8 msync has nothing to write back

- **Where:** `kernel/mm.c:104-113`.
- **Linux mechanism:** msync writes the dirty pages of a file mapping back to the file. The
  kernel finds them through the dirty bits in the page tables.
- **Why it does not fit wasm:** there are no file mappings yet, so returning 0 is correct
  today. Under D5 or D6 B, though, there is no dirty bit to tell which pages changed. A
  write-back would have to copy the whole range, compare it against a saved copy, or
  check every store (the same kind of check as D7 B).
- **Cost:** one system call today. Write-back was not measured. The copy rate in 3.11
  (0.09 to 0.25 ms per MiB into touched memory) is the nearest figure.
- **Wasm-first version:** decided together with D5 and D6. In the IPC agreement (D6 C),
  the copy happens at process switches instead of at msync.

### 10.9 membarrier assumes one CPU at a time

- **Where:** `kernel/mm.c:130-138`.
- **Linux mechanism:** an interrupt to every CPU running a thread of the process, so all
  of them pass a barrier.
- **Why it does not fit wasm:** with one thread, and processes running one at a time, the
  answer is correct. Under the threads area's Worker model (W), threads run at the same
  time in separate Workers. A Worker cannot be interrupted, and wasm has `atomic.fence`
  but no way to make another Worker run one, so GLOBAL returning 0 at once would then be
  wrong.
- **Cost:** one system call.
- **Wasm-first version:** keep the current answer under green threads (G). Under W, the
  barrier could complete when every Worker of the group has passed its next system call
  or a fence (an epoch counter in shared memory), which means waiting.

### 10.10 A 64 KiB page exposed through interfaces designed around 4 KiB

- **Where:**
  - `MM_PAGE` at `kernel/mm.c:13`, used by every alignment check in the file;
  - `getpagesize` and `sysconf(_SC_PAGESIZE)` at `libc/src/posix.c:77` and `:84`
    (on `main`, not changed by this branch).
- **Why it does not fit wasm:** the Linux calls take a page-aligned address and count in
  pages, and software built for x86 assumes 4096 bytes. Here the reported page is the
  wasm grow unit, so:
  - a 4 KiB-aligned `madvise` or `msync` start gets EINVAL where Linux succeeds;
  - a program that sizes the mincore vector with a hard-coded 4096 receives 1 byte per
    64 KiB, and reads its remaining bytes as left over;
  - the sysparity cases had to use 64 KiB multiples to compare at all.
- **Fit:** Linux itself runs with 64 KiB pages on some arm64 and ppc64le configurations,
  so portable software already handles a page that is not 4096 bytes.
- **Cost:** the share of distribution software that hard-codes 4096 was not surveyed.
- **Wasm-first version:** D3. Possible shapes:
  - keep 64 KiB everywhere;
  - report 4 KiB and keep a finer map below the grow unit;
  - take 4 KiB-aligned arguments while booking in 64 KiB.

### 10.11 Address 0 counts as mapped

- **Where:** `mapped` and `mapped_prefix` at `kernel/mm.c:20-28`, used by every call in the
  file.
- **Linux mechanism:** the lowest pages are never mapped (`mmap_min_addr`), so a range
  starting at 0 gives ENOMEM.
- **Why it does not fit wasm:** address 0 is an ordinary wasm address. Programs are linked
  with `--stack-first` (Makefile, ULDFLAGS), so the first 1 MiB is the stack.
  - From reading the code (not run): `madvise(0, 65536, MADV_DONTNEED)` returns 0 and
    zeroes the deepest 64 KiB of the stack, where Linux gives ENOMEM.
  - The kernel's own `user_ok` (`kernel/proc.c:8-11`) refuses address 0, so the two
    checks disagree.
- **Cost:** a call that Linux refuses changes memory here. No program is known to do this.
- **Wasm-first version:** a layout where the low addresses are reserved and refused (D2),
  or memory calls that check through `user_ok`.

### 10.12 The whole memory counts as one mapping

- **Where:** the model at `kernel/mm.c:4-7`.
- **Linux mechanism:** an address space with holes, separate regions and a protection for
  each region.
- **Why it does not fit wasm:** a wasm memory is one range from 0 to its size, with no
  holes and no protection. Every answer in the file follows from treating it as one
  private anonymous mapping. Without D1, that is all the kernel can know.
- **Cost:** no gap from Linux shows for programs that only use the memory they were
  given. Programs that expect holes, or `mprotect` (D7), see a difference.
- **Wasm-first version:** D1 and D2 decide what the map is. The point here is only that
  every answer above is relative to this model.

### 10.13 The C library makes a system call for each call

- **Where:** `libc/src/mman.c:6-13`.
- **Why it does not fit wasm:** every wrapper enters the kernel, including mlock, munlock,
  mlockall and munlockall, which keep no state in the kernel. On wasm a system call is
  cheap but not free.
- **Cost, measured:** 7.3 ns for a bare round trip, 15.7 to 18.6 ns for mlock (3.7 and
  section 2).
- **Fits Linux semantics:** `posix_madvise` ignoring POSIX_MADV_DONTNEED
  (`libc/src/mman.c:15-23`) matches glibc and has no cost on wasm.
- **Wasm-first version:**
  - answer the stateless calls in the C library, after the same argument checks;
  - or keep the system call, because the Linux signature at the system call level is
    what programs that call `syscall()` directly need (Go's runtime, for example).

### 10.14 The prototypes under tools/bench

- **`tools/bench/malloc/malloc-bins.c`:**
  - It grows memory with `memory.grow` directly (`:49`), which is wasm-first already: no
    `brk`. It never gives memory back (no trim; a freed block stays committed, 3.1).
  - Its `calloc` (`:99-104`) writes zeros over memory just grown, which is already zero.
    That commits pages that were never touched, the same cost as 10.1. A wasm-first
    `calloc` would skip the memset for memory taken straight from `memory.grow`.
  - Its chunk layout follows dlmalloc, a design made for `brk` and `mmap`.
- **`tools/bench/vmalloc/vmbench.c`:**
  - The default page is 4096 bytes and the simulated space is 1 GiB of 4 KiB pages
    (`:22-24`), which is the Linux picture; 65536 has to be passed as an argument (both
    were run, 3.8).
  - It measures bookkeeping only. It has no "touched since grown" bit, and no cost for the
    grow-only rule beyond the high-water mark. So waste counted as "fragmentation" stands
    for address space here, not resident memory.
  - Buddy's rounding to a power of two is a Linux page-allocator design. In wasm the
    rounding raises the high-water mark, which never comes down.
- **`tools/bench/vmalloc/fcopy.c`:** measures `pread` into program memory, the only option
  available today. Data in a memory of its own (multi-memory) would be closer to wasm, but
  C cannot address a second memory (3.10).
- **`tools/bench/wasm-memory.mjs`:** measures wasm memories themselves. Nothing in it comes
  from Linux.
- **Reviewed, nothing to list:** the tests (`bin/mmtest.c`, the `mm` mode in `bin/kfuzz.c`)
  check the Linux behaviours above. They are correct for that purpose and would follow any
  change made to the calls.
