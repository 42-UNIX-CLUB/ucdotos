#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The address space allocator prototypes (vmbench.c) and the eager file copy (fcopy.c), in
# UC.OS. Measurement only: nothing in the build links them. docs/syscalls/memory.md 3.8, 3.11.
#   sh tools/bench/vmalloc/run.sh build-NAME      (after make B=build-NAME)
# Makes build-NAME-vm, a copy of the build whose image adds /bin/vmbench and /bin/fcopy.
set -e
B=${1:?usage: run.sh build-NAME}
D=$(dirname "$0")
T=$B-vm
mkdir -p "$T/stage/bin"
CC="clang --target=wasm32-unknown-unknown -O2 -ffreestanding -nostdlib -fvisibility=hidden -Ilibc/include"
LD="-Wl,--entry=_start -Wl,-z,stack-size=1048576 -Wl,--stack-first -Wl,--fatal-warnings -Wl,--export=__stack_pointer"
$CC $LD -o "$T/stage/bin/vmbench" "$B/obj/crt0_2.o" "$D/vmbench.c" "$B/libc.a"
$CC $LD -o "$T/stage/bin/fcopy" "$B/obj/crt0_2.o" "$D/fcopy.c" "$B/libc.a"
cp "$B/kernel.wasm" "$B/initrd.tar" "$T/"
[ -e "$T/files" ] || ln -s "../$B/files" "$T/files"
tar --format=ustar --owner=0 --group=0 -rf "$T/initrd.tar" -C "$T/stage" ./bin/vmbench ./bin/fcopy
for pg in 4096 65536; do node tools/run.mjs --build="$T" --init=/bin/vmbench --args="$pg" | grep -v '^\['; done
node tools/run.mjs --build="$T" --init=/bin/fcopy --args=64 | grep MiB
