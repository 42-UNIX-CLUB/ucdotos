# Thread model prototypes

The prototypes, benchmarks and raw results behind `docs/syscalls/threads.md`. Not part of the
default build.

```sh
make B=build-NAME && sh tools/thread-proto/build.sh build-NAME   # build them (threads.md 9)
cd tools/thread-proto && node gt.mjs test                        # each command: threads.md 9 and 12
```

- `results/`: the raw output of every run quoted in threads.md, one file per experiment
  (threads.md section 12 says which figure comes from which file).
- `variants/`: the kernel and host variants of threads.md 5.2. `python3 mkvariants.py
  SYSCALL_C HOST_MJS OUTDIR` writes `syscall-b.c` and `host-a.mjs`; `S=OUTDIR TREE=CHECKOUT
  ab.sh ROUNDS` runs `sysbench` interleaved on today's code, variant a and variant b. Use a
  private checkout: `ab.sh` swaps `boot/host.mjs` while it runs (threads.md 12.9).
