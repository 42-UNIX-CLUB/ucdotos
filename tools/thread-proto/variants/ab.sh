#!/bin/bash
# Rebuilt from the session record (threads.md section 12.9).
# interleaved runs of sysbench: base, (a) mutable pid global, (b) kernel running-task lookup
# Usage: S=DIR TREE=DIR ab.sh ROUNDS
#   S holds host.mjs.orig (boot/host.mjs of the tree) and host-a.mjs (from mkvariants.py);
#   TREE is the checkout with build-threads (base) and build-thr-b (variant b) built.
# Like the original, it copies host-a.mjs over TREE/boot/host.mjs for the (a) runs and puts the
# original back on exit: run it only in a private worktree that nobody else builds from.
# The original had S and TREE written in; everything else is unchanged.
cd "$TREE" || exit 1   # added in the rebuild: the original had the path written in
trap 'cp $S/host.mjs.orig boot/host.mjs' EXIT
for i in $(seq 1 $1); do
  for v in base a b; do
    case $v in base) cp $S/host.mjs.orig boot/host.mjs; B=build-threads;; a) cp $S/host-a.mjs boot/host.mjs; B=build-threads;; b) cp $S/host.mjs.orig boot/host.mjs; B=build-thr-b;; esac
    echo "$v $(cut -d' ' -f1 /proc/loadavg) $(node tools/run.mjs --build=$B --init=/bin/sysbench 2>&1 | grep -E '^ +getppid' | awk '{print $2, $4}')"
  done
done
