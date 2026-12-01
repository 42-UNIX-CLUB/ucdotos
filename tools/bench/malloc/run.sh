#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# The malloc prototype (malloc-bins.c) against the C library's malloc. Measurement only:
# nothing in the build links the prototype. See docs/syscalls/memory.md, decision D8.
#   sh tools/bench/malloc/run.sh build-NAME      (after make B=build-NAME)
# 1. a native 32-bit stress test of the prototype with ASan and UBSan (clang -m32)
# 2. a copy of the build, build-NAME-malloc, whose image adds /bin/ubenchb and /bin/memuseb
#    (ubench and memuse linked with the prototype) and /bin/memuse (with the C library's)
# 3. ubench's malloc row and memuse, for both allocators
set -e
B=${1:?usage: run.sh build-NAME}
D=$(dirname "$0")
T=$B-malloc
mkdir -p "$T/stage/bin"
# the native variant: memory.grow becomes an arena, the names get a pm_ prefix
sed -e 's/__builtin_wasm_memory_grow(0, pages)/fake_grow(pages)/' \
    -e 's/(unsigned char \*)(size_t)(old << 16)/(arena_base + ((size_t)old << 16))/' \
    -e 's/(((size_t)&__heap_base + 15) \& ~15u)/((size_t)(arena_base + 65536))/' \
    -e 's/^void \*malloc/void *pm_malloc/;s/^void free(void \*p)/void pm_free(void *p)/;s/^void \*calloc/void *pm_calloc/;s/^void \*realloc/void *pm_realloc/' \
    -e 's/\bmalloc(/pm_malloc(/g;s/\bfree(/pm_free(/g' \
    -e 's/^extern unsigned char __heap_base;/#include "native-shim.h"/' -e 's/^void pm_free(void \*);/void pm_free(void *);/' \
    -e 's/u32 old = /unsigned old = /' "$D/malloc-bins.c" > "$T/native-bins.c"
sed -i 's/void \*pm_pm_malloc/void *pm_malloc/;s/void pm_pm_free/void pm_free/' "$T/native-bins.c"
clang -m32 -O1 -g -fsanitize=address,undefined -w -I"$D" -o "$T/stress" "$D/stress.c" "$T/native-bins.c"
for s in 1 2 3; do "$T/stress" $s; done
CC="clang --target=wasm32-unknown-unknown -O2 -ffreestanding -nostdlib -fvisibility=hidden -Ilibc/include"
LD="-Wl,--entry=_start -Wl,-z,stack-size=1048576 -Wl,--stack-first -Wl,--fatal-warnings -Wl,--export=__stack_pointer"
$CC $LD -o "$T/stage/bin/ubenchb" "$B/obj/crt0_2.o" bin/ubench.c "$D/malloc-bins.c" "$B/libc.a"
$CC $LD -o "$T/stage/bin/memuse" "$B/obj/crt0_2.o" "$D/memuse.c" "$B/libc.a"
$CC $LD -o "$T/stage/bin/memuseb" "$B/obj/crt0_2.o" "$D/memuse.c" "$D/malloc-bins.c" "$B/libc.a"
cp "$B/kernel.wasm" "$B/initrd.tar" "$T/"
[ -e "$T/files" ] || ln -s "../$B/files" "$T/files"
tar --format=ustar --owner=0 --group=0 -rf "$T/initrd.tar" -C "$T/stage" ./bin/ubenchb ./bin/memuse ./bin/memuseb
for i in 1 2 3; do
  node tools/run.mjs --build="$T" --init=/bin/ubench --args="--only malloc --runs 9" | sed -n 's/^ *malloc /  libc      /p'
  node tools/run.mjs --build="$T" --init=/bin/ubenchb --args="--only malloc --runs 9" | sed -n 's/^ *malloc /  prototype /p'
done
echo "memuse, C library's malloc:"; node tools/run.mjs --build="$T" --init=/bin/memuse | grep -v '^\['
echo "memuse, prototype:"; node tools/run.mjs --build="$T" --init=/bin/memuseb | grep -v '^\['
