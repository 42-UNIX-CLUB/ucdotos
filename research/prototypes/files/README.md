# Prototypes of the files area

Benchmark programs behind numbers in `docs/syscalls/files.md` that are not part of a
test suite. Both ran on 2026-12-01 and were deleted from `bin/` afterwards; these are the
exact sources, recovered from the session log. The method, the raw output and the
environment of each run are in `files.md` section 3.

| File | Numbers it made | How to run |
|---|---|---|
| `pipebench.c` | 3.2 (pipes, before and after) | copy to `bin/` of the base tree and of the branch, `make B=build-NAME PROGS="pipebench"` in each, then alternate `node tools/run.mjs --build=build-NAME --init=/bin/pipebench` |
| `sparsebench.c` | 3.4 (a write at 256 MiB today), 4.1 (block table against extents) | copy to `bin/`, `make B=build-NAME PROGS="sparsebench"`, `node tools/run.mjs --build=build-NAME --init=/bin/sparsebench` |

The throughput figures of 3.3 come from `bin/fiotest.c` itself (`--args=bench`), which is
in the branch. Each source says at its top why it measures the way it does.

They are not built by `make`: the build only looks in `bin/`.
