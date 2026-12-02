# Giving memory back: research and prototypes

Written 2026-12-01. Status: study. Options with facts, no recommendation. Of what is
described here, only the parts listed in section 7 are on `main`; one design (large files in
arenas) has been chosen by an owner and is being built. Everything else is a measurement in
a private tree.

The owners' objective for this work (2026-12-01): a kernel built for WebAssembly from the
ground up that any Linux distribution's userland can be compiled for. Other projects named
below are comparisons only, never direction.

The full notes, one per item with its patch, scripts and raw data, are kept outside the
repository (`.track/research/` on the development machine). This file is the summary.

## 1. How to read the figures

- Every figure comes from one loaded laptop: Node 26 and headless Chromium 158. Firefox ran
  only on a bare page (version 151, without JSPI). Safari was never tested.
- Several Chromium timings were taken on a busy machine. Where the same row was measured
  again under the quiet lock, the figure in PERFORMANCE.md is the one to use.
- "Measured" means somebody ran it; "documented" means read in a specification, an engine's
  source or a project's own pages; "inference" means neither. The notes keep the three apart.
- Two earlier figures were wrong and are not used here: a "renderer of 188 / 150 MB" was the
  sum of six Chromium renderers (the page itself is about 108 MB, section 4); a "7.06 MB
  Blink buffer" was made by the DevTools Network domain that `tools/browser.mjs` turns on (10
  of 10 runs with it on, 0 of 55 with it off).

## 2. What the platform allows

- No browser that ships today can shrink a WebAssembly memory or hand part of one back. The
  specification has no operation that reduces a memory; under Node, `memory.buffer.transfer()`,
  transferring the buffer, and `resize(0)` on a resizable view all throw. Writing zeros does
  not release pages either, as far as any source says.
- The only full release is to drop every reference to a `WebAssembly.Memory` and wait for the
  engine to collect it, or to end the Worker that owns it. UC.OS already has that unit: one
  memory per process. Kernel memory is the one memory that can never be dropped.
- **Collections.** Under Node, 2,000 memories created and dropped caused about one full
  collection per 64 to 85 MiB of new wasm memory, and no minor collection ever: the trigger is
  bytes registered, not garbage. Holding memories through a burst does not avoid collections.
- **How many memories can live at once.** The count is per renderer process, and in desktop
  Chromium no declared size or maximum changes it: 124 to 125 32-bit memories on a bare page,
  114 with UC.OS booted, 61 to 62 for 64-bit memories (measured; V8 reserves 8 GiB of address
  space for each 32-bit memory inside a 1 TB region). Workers and same-origin frames share
  the page's count. Firefox's engine: 999 (measured). Safari: 8 fast memories (3 on some
  devices), then slower bounds-checked ones (documented). A stress run on `main` with 62
  live processes and 1,500 starts had 0 failures; with 64 process slots `main` stays under
  the Chromium limit, as long as dead memories are collected.
- **More processes for one page.** A cross-site iframe, a sandboxed iframe (Chromium only),
  an iframe on another origin served with `Origin-Agent-Cluster: ?1`, or a popup opened
  without an opener each get their own renderer process and their own count: the page plus
  256 iframes held 32,015 live memories without a failure, about 11 MB each (Firefox: 32
  iframes, 32,967). But nothing shared crosses a process, so a system call across one
  becomes a message: 148 to 191 us at best against 47 in the page, and 1 MB about 2 ms each
  way. The direct system call and the copy shim cannot span it.
- **How fast memory comes back.** Removing an iframe frees its memory in under 60 ms;
  terminating a Worker frees 90% in about 0.2 s; only dropping references takes 25 to 28 s,
  unless new memories are made (0.2 s). `memory.grow` does not collect before it fails; a
  new `WebAssembly.Memory` does.
- **A data limit per renderer.** Chromium allows each renderer about 15.2 GiB of wasm
  memories and ArrayBuffers together (a 16 GiB limit), counted on their size, not on the
  pages touched: 3 memories of 4 GiB, 15 of 1 GiB or 60 of 256 MiB. Other ceilings: 750
  Workers alive, then a crash.
- No cross-browser memory pressure signal was found. Safari does not fail a grow at its cap:
  it reloads the tab.
- Others: no project found shrinks a wasm heap. Emulators keep guest memory fixed and keep
  disks outside it; systems with a process per Worker free memory by ending the Worker; large
  applications keep bulk data in separate buffers; toolchains (wasi-libc, Emscripten) accept
  that memory only grows. The nearest designs to UC.OS have one memory per process. The
  upstream LLVM target for Linux on wasm is `wasm32-linux-muslwali`.

## 3. The prototypes

Each is a measurement in its own tree. Figures are before / after.

| Problem | What was tried | Result |
|---|---|---|
| Full collections during bursts of process starts | Recycled process memories: programs import their memory, the host keeps a pool and zeroes on reuse, and `malloc` uses the room already in the memory | Collections for 2,000 starts 27 to 31 down to 3 (Node). Chromium starts, best / median: `/bin/true` 152 / 194 to 137 / 148 us; `sh -c :` median 274 to 185 us. Costs 3 to 9 MiB more resident memory; slower without the `malloc` change |
| Dead processes keeping their memory alive | Clear the three kernel table entries at exit | 11 dead memories held after a burst on `main`, 0 with the change, 0.3 us per exit. On `main` (section 7) |
| Kernel memory growing for good with files | (a) grow a file in place; (b) file data in JavaScript chunks; (c) file data in separate wasm memories (arenas) | (a) 85.9 to 43.6 MiB for one file, writes 36% faster, never released: on `main`. (b) kernel flat, but 64-byte reads 3.5 times slower in Chromium. (c) kernel flat, the memory goes back after `rm` and a collection: chosen, being built (section 7) |
| Far more than 64 processes, and pages back at exit without a collection | Several processes in one memory (position-independent programs) | Works with 4 MiB regions, one memory instead of 2,001. No protection between processes, a stack overflow is silent, fork needs its own memory, programs 9.5% larger |
| A long-running process keeping its high-water mark | Moving a process to a smaller memory; `vi` with one block per line | `vi` 31.9 to 19.7 MiB after a 2.6 MB file: on `main`. Moving processes: open |
| Programs holding whole font files | Read fonts per glyph: keep the small tables (34 KB for FiraCode, 88 KB for the fallback), read each outline when it is drawn | Pixels identical over 175,656 renders. Default desktop 28.5 to 24.3 MB of wasm memory, three terminals 41.8 to 34.1 MB. Speed level, except a page of 3,300 different fallback symbols, 5 to 8% slower in Chromium |
| The 12.9 MB boot image held whole in kernel memory | A lazy image: an index at boot, data on first use, programs compiled by the host from its own copy, unused clean files evicted | Kernel memory (Node): a shell 16.1 to 3.1 MB, the default desktop 22.9 to 13.7 MB. The shell up 25% sooner (Node). Every suite passes in six modes. A failed fetch after boot gives `EIO` or a killed program; no fallback without HTTP ranges |
| Fonts and image together | The lazy image, per-glyph fonts, and image files filled 16 KiB at a time on read | Default desktop, kernel and processes: 51.5 to 34.3 MB in Node and Chromium (kernel 23.0 to 10.0). 90 suite runs in 10 modes, 0 failed. Costs under Node: the terminal as first process draws 19 to 25% later; the first read of the big font 0.5 to 5.8 ms. In Chromium (busy machine): the terminal's first frame 17.1 / 24.3 ms against 9.0 / 13.0 from a Blob, about 1.9 times; the first read of the big font 31 / 47 ms from a Blob, 138 / 218 over HTTP ranges, against 1.6 / 3.2 |
| Pixel buffers | The terminal without its own surface, no kernel framebuffer, the keys box without surfaces, the window manager without window copies | The first three: -3.7, -3.7 and -1.6 MB with no speed cost under Node. In Chromium (16 rounds under the quiet lock): the terminal without its own surface is better, main-thread time per typed character 0.876 / 0.851, no row worse; without the kernel framebuffer, UC.OS's CPU per typed character 1.605 / 1.312, main-thread time per character 1.191 / 1.102 and idle main-thread time 1.160 / 1.072, better on no row. The keys box and window manager rows were measured under Node only. The window manager without window copies -4.8 MB, but repaint and drag 2.3 to 3.8 times slower and 8 checks failing. All four: -14.0 MB, the page 108.8 to 94.5 MB in Chromium |

## 4. Where the page's memory goes

Chromium 158 headless, proportional set size, median of 5:

- The page's own renderer: 108.5 MB with `main`'s behaviour, 66.1 MB with the fonts, image and
  block-fill prototypes together. An empty page is 18.4 MB.
- Wasm memories: 51.5 MB in size, 37.0 MB of it resident (`main`); 34.3 MB and 20.4 MB
  (combined prototypes).
- Stacks: 9.44 MB reserved over 9 programs, 0.07 MB touched.
- Pixels of one desktop: 22 to 26 MB over six buffers (section 3).
- The boot image was in the page twice on `main` as measured: in the kernel and as a
  JavaScript array kept alive by the backup dialog. The second copy is gone on `main`
  (section 7).
- Not UC.OS's: Chromium's own code pages 15.3 MB, its `malloc` 14.2 MB (4.3 in an empty page).
- Further leads, not tried: the audio service process (19.4 MB, started by the audio context
  made at boot), dropping caches while the tab is hidden (4 to 12 MB), the module cache (1.9 MB
  per 50 programs).

## 5. Boot and where the image bytes live

Measured on a busy machine; medians are noisy.

- With the image filled on demand, the terminal as first process makes 10 fetches before its
  first frame: 0.4 to 1.6 ms each from a Blob, 3 to 7 ms each over HTTP ranges. A recorded boot
  profile fetched in one request (the desktop's 41 requests become 1, 1.14 MB) brings the first
  frame back near the old figure (best / median 9.9 / 15.9 ms from a Blob, 10.0 / 14.8 over
  ranges, against 9.0 / 13.0 before), but costs 17 to 22 ms before the kernel starts. A stale
  profile breaks nothing; it reads and compiles what the boot does not need.
- Where the image is kept (Blob, HTTP ranges, Cache API, OPFS, IndexedDB): the page's memory
  is 52 to 55 MB for all of them, against 84.9 MB the old way, and 69.7 MB the old way with
  the image streamed into kernel memory and nothing kept (the nearest to what `main` does
  now, which was not measured itself). These are proportional set sizes without file pages,
  so they cannot be compared with section 4's totals. A Blob or IndexedDB costs the browser
  process about 4.5 to 5 MB more than HTTP ranges, the Cache API or OPFS. A first visit
  shows its first frame in 605 ms (ranges) to 1,176 ms (OPFS); later visits in 231 to 257 ms
  from any stored source.
- Offline, the stored sources boot and read; HTTP ranges give `EIO` in a running system and do
  not boot. A changed image over ranges reads wrong bytes unless each answer is checked against
  its ETag; with the check, the read fails cleanly.

## 6. Reading studies

Reading only; claims are labelled by source in the notes.

- No project preempts running wasm. Parallel threads are Workers on a shared memory, which
  needs cross-origin isolation in every browser. A signal inside a loop needs checks compiled
  into the loop (about 10% reported elsewhere, 26 to 79% measured here earlier).
- No wasm C library and no Linux-on-wasm kernel gives memory back on `munmap`. Clang cannot
  address a second memory from C.
- Chromium on Android and Windows ARM64 reserves a memory's declared maximum instead of 8 GiB
  (inference from V8's source, no device tested). In Safari, a shared memory reserves its
  declared maximum inside a 64 GiB cage (documented).
- Elsewhere, `fork` copies the whole memory; one runtime does `vfork` without a copy, using
  setjmp/longjmp. In Buildroot, 725 of 2,835 packages need an MMU (`fork`).
- `wasm-ld` 23.1.5 has `--cooperative-threading` and `--page-size`; V8 has no custom page
  sizes. Chrome 137 has Document-Isolation-Policy, another way to cross-origin isolation.
- The module cache: about 38 KB per program, never freed (measured); that is where the 1.9 MB
  per 50 programs of section 4 comes from.

## 7. What is on `main`, and what is open

On `main`:
- The kernel table entries of an exited process are cleared (ARCHITECTURE.md section 2).
- A file grows in place in kernel memory; unix socket buffers start at 4 KiB and grow; `vi`
  keeps a line's text with its header (PERFORMANCE.md section 11).
- The page lets go of the boot image after the backup dialog has hashed it.

Chosen and being built: large files outside kernel memory, in arenas (DECISIONS.md, decision
of 2026-12-01).

Open choices these results raise, for the owners:
- The `malloc` change (a program starts with 17 pages instead of 18) and programs importing
  their memory (the pool).
- What happens at the arenas' cap, and whether to keep a spare arena.
- The default stack size (open from before).
- The lazy image, per-glyph fonts and fewer pixel buffers: each trades memory for a cost
  listed in section 3.
- Several processes in one memory: more processes and no collection at exit, against no
  protection between them (position-independent programs), or against checked loads and
  stores (section 9).


## 8. Compared with other systems that run in a page

A comparison only, never a direction: the owners see the other systems as ports, not
designed for WebAssembly from the ground up. Headless Chromium 158, 7 runs each, best / median, on a
loaded machine (load 4 to 8 at best, up to 23) without the quiet lock. UC.OS `main` is
`c1df8c6`; "combined" is `8ec4882` with the memory prototypes, so the two differ by more
than the prototypes. Kandelo, linux-wasm and tombl/linux are their hosted builds served
locally, not built from source; v86 runs a 128 MiB Buildroot guest.

The systems are not alike, and the figures must be read with that:
- UC.OS is a graphical desktop of 9 processes; the others are a terminal on a Linux or
  Linux-like kernel.
- UC.OS starts `/bin/true` with `spawn` of a small program of its own; the others `fork` and
  `exec` BusyBox or coreutils.
- UC.OS has no `dd`, so its file rows come from a C program, and three of the others have no
  compiler, so they used `dd`.
- Kandelo ran smaller loop counts, because its rows did not end in time.

| | UC.OS main | UC.OS combined | Kandelo | linux-wasm | tombl/linux | v86 |
|---|---|---|---|---|---|---|
| Cold boot to prompt, ms | 453 / 520 | 471 / 621 | 7,940 / 8,798 | 1,621 / 2,277 | 3,360 / 3,824 | 8,122 / 8,350 |
| Bytes to prompt, cold, uncompressed | 5.55 MB | 5.89 MB | 9.15 MB | 30.96 MB | 4.77 MB | 12.59 MB |
| Idle page, Pss MB, median | 87.2 | 62.3 | 180.0 | 310.9 | 322.1 | 180.6 |
| Wasm memories: count / size MB / resident MB | 13 / 53.5 / 36.2 | 14 / 39.9 / 21.8 | 8 / 64.6 / 24.4 | 4 / 545.0 / 23.9 | 6 / 535.2 / 59.8 | 4 / 150.6 / 57.7 |
| Workers | 0 | 0 | 3 | 39 | 67 | 1 |
| Start of `/bin/true`, ms | 0.310 / 0.409 | 0.268 / 0.371 | 226.6 / 256.3 | 41.5 / 46.4 | 31.1 / 34.0 | 10.7 / 11.8 |
| `getppid`, ns | 14.9 / 16.1 | 13.4 / 15.6 | 99,846 / 103,380 | no compiler | no compiler | no compiler |
| Pipe, `head` to `wc`, MB/s | 270 / 238 | 294 / 237 | 2.0 / 1.6 | 47.3 / 35.1 | did not return | 12.7 / 10.9 |
| 32 MiB file in 4 KiB units, write / read ms (best) | 29.6 / 3.7 | 20.6 / 3.8 | 1,329 / 1,053 | 104 / 62 (`dd`) | 168 / 156 (`dd`) | 611 / 173 (`dd`) |
| Shell arithmetic loop, us per round | 4.73 / 6.17 | 4.25 / 5.52 | 17.8 / 22.3 | 8.29 / 11.2 | 12.4 / 13.0 | 151 / 169 |
| Compiled loop, ns per round | 2.2 / 2.3 | 2.2 / 2.3 | 2.3 / 2.5 | | | |
| Kernel module, bytes | 153,594 | 159,183 | 2,959,443 | 29,966,656 | 3,005,206 | emulator 1,994,187 |

Single runs:
- Processes alive at once: UC.OS reaches 54 sleeping, then its table of 64 is full, with
  the page at about 90 MB; Kandelo 40 at 1,242 MB, and the 60th fails with "fork: Out of
  memory" at 1,683 MB; linux-wasm 40 at 2,306 MB, and `vfork` fails between 41 and 80.
- Five minutes of starting `/bin/true`: UC.OS 604,200 starts, the page at 97 to 103 MB;
  Kandelo's kernel Worker trapped after about 700; linux-wasm 5,800 starts, the page at 719
  to 785 MB.
- `fork`: a subshell costs 120.6 / 139.3 ms on Kandelo, 38.6 / 46.6 on linux-wasm, 3.4 / 3.7
  on v86. UC.OS's shell runs subshells inside itself, so it has no comparable row; `fork`
  from C was not run anywhere.

Where UC.OS is behind:
- A CPU loop without system calls (`awk`) drops the page to 2 frames in 2 s and answers after
  422 ms; the others' pages are not affected, because their programs run in Workers.
- Ctrl+C did not end a five-minute shell loop on UC.OS (fixed on `main` since 2026-12-02: one
  press stops a loop of short programs, ARCHITECTURE.md section 8).
- There is no `dd`.
- Deleting a 32 MiB file gave nothing back on the `main` measured (before the arenas);
  Kandelo's page was 40 MB lower 30 s after.

Not run: wasmer.sh and WebVM (hosted only), builds from source, a quiet machine, and most of
the single-run rows for tombl/linux and v86.

## 9. Isolated processes in one memory

A measurement in a private tree, not on `main`; no design chosen. It differs from the
"several processes in one memory" row of section 3: programs are not built differently.
A rewriter in the host (about 400 lines) changes each program when it is loaded: the program
imports one shared memory, lives in a region of it, and every load and store gets a check.
The kernel is unchanged. Under Node, 7 or more rounds on a loaded machine, ratios against
the unchanged path (best, median):

| Mode | Isolation, as tested | Tight loops | Doom timedemo | 2,000 starts | Code size |
|---|---|---|---|---|---|
| add (base only) | none: the attacker read and changed the victim's data | 1.06 to 1.25 | no row counts | 0.81, 0.86 | +18.1% |
| wmask (stores masked) | reads leak, writes contained | 1.10 to 1.52 | 1.16, 1.23 | 3.18, 3.23 | +28.9% |
| mask | no read or write outside; a wild pointer wraps silently | 1.29 to 1.70 | 1.16, 1.29 | 2.99, 2.95 | +44.7% |
| trap | no read or write outside; every attempt traps | 1.13 to 2.07 | 1.29, 1.24 | 3.03, 3.17 | +72.7% |
| mask, small growing regions | as mask | 1.26 to 1.76 | 1.15, 1.19 | no row counts | +33.1% |
| trap, small growing regions | as trap, exact to the program's size | 1.23 to 2.08 | 1.13, 1.33 | no row counts | +77.2% |

- Isolation is as tested only: 86 checks of the rewriter and an attack script. No fuzzing, no
  outside review, and Spectre is not addressed. One hole in its parser was found by reading
  and closed; the rewritten programs were byte for byte the same before and after, for all
  125 programs in 7 modes, but the suites were not run again with the fixed file.
- What it gains: one wasm memory for 2,000 starts instead of 2,001, with full collections 21
  to 29 down to 2 to 5 per round; a region can be reused at once at exit. 960 programs as
  2 MiB regions of one memory in Chromium, against about 114 with a memory each. In UC.OS the
  limit stays the kernel's 64 process slots.
- What it costs: tight loops 1.13 to 2.08 times slower, Doom's timedemo 1.13 to 1.33, code 33
  to 77% larger. The slow starts in the fixed-region modes come from zeroing 16 MiB at each
  exit; with small regions they go (in Chromium, 3 rounds: 2,000 starts at 0.67 to 0.83 of
  the unchanged path, tight loops 1.27 to 2.09). All 125 programs are rewritten in every mode,
  none refused, in 105 to 164 ms; boot to the shell is 5 to 25 ms later.
- Suites: the trap modes pass all 9. The mask modes fail one kernel check: a crashing child
  is not killed, because its wild access is masked.
- Open: a region has a fixed ceiling (a 32 MiB `malloc` fails in a 16 MiB region; `forktest`
  16 of 17 with larger sizes); nothing goes back to the system; resident memory with 63
  sleeping programs is 1.1 GiB in the fixed modes and 215 to 252 MiB with small regions,
  against 91 MiB today. Firefox and Safari not run.
