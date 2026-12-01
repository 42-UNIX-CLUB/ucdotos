# Memory: state at handover (2026-12-01)

**This area is incomplete.** An owner's colleague is building how memory is mapped,
managed, collected and recycled (a new memory collection and arena system). The owner
asked for this note so the colleague starts from an exact picture. Nothing here decides
the colleague's design; the open options in `memory.md` section 4 are input for it, not
choices.

Branch `feat/syscalls-memory`, worktree `ucdotos-wt/memory`. Nothing is committed. The
kernel's memory model is unchanged: every process is one wasm memory that only grows.

## 1. Owner decisions so far

| Decision | State |
|---|---|
| D1 who keeps a process's memory map | The owner's first answer was **B, the kernel**. Their next message put all of mapping under the colleague's work, so it is not recorded in `DECISIONS.md`. Confirm it with the colleague. |
| D2 allocator and layout | Deferred to the colleague's arena system. |
| D3 page size programs are told | Deferred to the colleague. Today it is 64 KiB. |
| D4 to D9 (giving memory back, file and shared mappings, mprotect, malloc, fork copying) | Deferred to the colleague. |

## 2. What is built and tested

`kernel/mm.c` implements nine calls. They follow Linux's order of checks and its error
codes for 32-bit machines. A process's whole wasm memory counts as one private anonymous
mapping, and the page size is 64 KiB (`MM_PAGE`).

| Call | Behaviour |
|---|---|
| `madvise` | NORMAL, RANDOM, SEQUENTIAL, WILLNEED and the other hints are accepted and change nothing. DONTNEED writes zeros over the range. REMOVE, WIPEONFORK, the GUARD advice, HWPOISON and SOFT_OFFLINE give EINVAL. HUGEPAGE, MERGEABLE and COLLAPSE succeed: an assumption, marked in a comment so it can be reversed. A partly mapped range is advised on its mapped part, then ENOMEM, as Linux. |
| `mincore` | Every page reports resident. A partly mapped range fills the mapped part, then ENOMEM. |
| `msync` | Validates flags and range as Linux, then returns 0. |
| `mlock`, `munlock`, `mlock2`, `mlockall`, `munlockall` | Validate as Linux, then return 0. Nothing is ever swapped, so locking has no effect. No EPERM and no RLIMIT_MEMLOCK yet (that limit belongs to the processes area). |
| `membarrier` | QUERY and GLOBAL only. |

C library: new `include/sys/mman.h` and `src/mman.c`, with wrappers and `posix_madvise`
(glibc's behaviour: it returns the error number, and DONTNEED is a no-op). `mmap`, the
`MAP_` and `PROT_` names and `MAP_FAILED` are left out on purpose until a design exists.

Shared files touched: one case group in `kernel/syscall.c`, one prototype in
`kernel/kernel.h`, a section in `abi/abi.h` (numbers and the `MADV_`, `MS_`, `MCL_` and
`MEMBARRIER_` constants), one stale comment in `libc/src/migrate.c`.

Tests:
- `bin/mmtest.c`: 64 checks, 0 failed.
- `bin/kfuzz.c`: an opt-in `mm` mode. Its seeds pass with a kernel heap difference of 0, and `kfuzz regress` passes 7 of 7.
- `tools/test.sh`: one line, so `make test` runs mmtest. All suites are green.
- sysparity (cross-system tester, branch `feat/syscall-conformance`): 9 of 14 memory calls match the Linux kernel exactly. The other 5 are missing.

Docs: `memory.md` (summary, measurements, D1 to D9), a row in `STATUS.md`, a bullet in
`ARCHITECTURE.md` section 6, rows in `CLAUDE.md` and `DEVELOPMENT.md`.

## 3. What is not built

`brk`, `mmap`, `munmap`, `mremap` and `mprotect` answer ENOSYS. There is no new `malloc`.
The sysparity cases for all five calls are written and wait in
`bin/sysparity/memory.c` on the conformance branch. They check the build as soon as it
exists, including these Linux behaviours:
- `munmap` of a range that is already unmapped returns 0.
- `mremap` on an unmapped address gives EFAULT.
- `mmap` ignores unknown flag bits under `MAP_PRIVATE`, but gives EINVAL for them under `MAP_SHARED_VALIDATE`.
- A `MAP_SHARED` mapping sees a later `pwrite` to its file.

## 4. Known problems, measured

| Problem | Numbers |
|---|---|
| `malloc` alignment | pointers come back at 8 mod 16. `max_align_t` needs 16 |
| `malloc` speed under churn | 126 to 138 ms on the churn test. The prototype with boundary tags and bins: 7.9 to 10.6 ms. glibc: 4.3 ms |
| fork copies the whole memory | `pclone` with 256 MiB of memory and 8 MiB used: 24 to 75 ms, and 256 MiB in the child. Copying only the live part: 1.2 to 4.1 ms |
| Memory is never given back | wasm memory never shrinks. `pmigrate` costs 0.7 ms plus 0.35 to 0.45 ms per MiB kept, and the old memory returns only when the browser collects garbage: Node kept 217 MiB for 10 s without a forced collection |
| `madvise(DONTNEED)` | 1.21 to 1.31 us per 64 KiB at best, about 1.5 us in the first batch (`mmtest bench`, `memory.md` section 2): the cost of writing the zeros. The sysparity run reported 1.6 to 1.8 us, 5.6 times Linux. It commits pages that were never touched |
| 4 KiB assumptions | Linux software that unmaps or protects 4 KiB-aligned ranges gets EINVAL under 64 KiB pages |
| Kernel memory for files | one write at a large offset made the kernel claim 521 MiB from the browser, kept after the file was deleted (files area, `files.md` 3.4) |

## 5. Material the colleague can reuse or replace

Prototypes only, not wired into the kernel or the C library:
- `tools/bench/malloc/`: an allocator with boundary tags and bins, a stress test and a memory-use test.
- `tools/bench/vmalloc/`: five address-space allocators compared (free list, buddy, bitmap, segfit, slab), plus the cost of copying files eagerly. Run with `sh tools/bench/vmalloc/run.sh BUILD`.
- `tools/bench/wasm-memory.mjs`: resident memory, fill, copy and grow facts for wasm memories.
- `memory.md` section 3 has every number with its load and method.

Contracts with other areas that the colleague should know, keep or replace:
- **Shared segments (agreed with threads and IPC, `memory.md` D6):** one segment object owned by memory: `seg_create`, `seg_attach`, `seg_detach`, `seg_put`, `seg_info`, `seg_on_free`. System V's namespace stays in IPC (`ipc.md` section 6).
- **Threads (`threads.md` section 5):** a per-switch notice keyed by thread group, a `futex_key(addr)` hook so process-shared futexes key by segment and offset, and a task count so `pmigrate` can refuse a process with several threads. Kernel writes into another group's shared segment (`clear_child_tid`, robust lists) must reach the segment's master copy.
- **Processes:** `RLIMIT_AS` and `RLIMIT_DATA` cannot be enforced by the kernel today, because `memory.grow` makes no system call (`processes.md` 5.3).

## 6. Housekeeping for an owner

The session left these directories and did not delete them:
`/home/slayer/Documents/ucdotos-wt/memory-base`, and `build-memproto`,
`build-memory-malloc` and `build-memory-vm` inside the memory worktree. The three build
directories are git-ignored. `memory-base` is a registered git worktree (detached at
b46a945, used for the A/B against main); it shows in `git worktree list` and is removed
with `git worktree remove`, not by deleting the folder.
