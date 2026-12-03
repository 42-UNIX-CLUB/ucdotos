#!/bin/sh
# Builds the thread prototypes in this folder (docs/syscalls/threads.md section 9).
# Usage: sh tools/thread-proto/build.sh [B]   (B: a build directory with libc.a and wasmfork,
# needed only for the fork and setjmp check sjfork)
set -e
cd "$(dirname "$0")"
F="--target=wasm32 -O2 -nostdlib -ffreestanding"
# green threads: TLS needs -matomics at compile time; tlsmut.mjs makes __tls_base writable
clang $F -matomics -mbulk-memory gt.c -o gt0.wasm -Wl,--no-entry -Wl,--export=__stack_pointer \
  -Wl,--export=__tls_base -Wl,-z,stack-size=1048576 -Wl,--stack-first -Wl,--export-table
node tlsmut.mjs gt0.wasm gt.wasm
# Worker threads: a shared, imported memory
clang $F -matomics -mbulk-memory wt.c -o wt.wasm -Wl,--no-entry -Wl,--shared-memory -Wl,--import-memory \
  -Wl,--max-memory=268435456 -Wl,--export=__stack_pointer -Wl,--export=__wasm_init_tls \
  -Wl,-z,stack-size=65536 -Wl,--stack-first
# setjmp and longjmp through wasm exceptions
E="$F -mexception-handling"
clang $E -c sjrt.c -o sjrt.o
clang $E -c sjtag.s -o sjtag.o
clang $E -mllvm -wasm-enable-sjlj -mllvm -wasm-use-legacy-eh=false -c sjlj.c -o sjlj.o
clang $E sjlj.o sjrt.o sjtag.o -o sjlj.wasm -Wl,--no-entry
# the TLS lowering check
clang $F tls.c -o tls-plain.wasm -Wl,--export=addr -Wl,--export-if-defined=__tls_base
clang $F -matomics -mbulk-memory tls.c -o tls-atomics.wasm -Wl,--export=addr -Wl,--export-if-defined=__tls_base
clang $F -matomics -mbulk-memory tls2.c -o tls2.wasm -Wl,--export=addr_a -Wl,--export=addr_b -Wl,--export=addr_c -Wl,--export=__tls_base
clang $F -matomics -mbulk-memory tls2.c -o tls2s.wasm -Wl,--shared-memory -Wl,--max-memory=1048576 \
  -Wl,--export=__tls_size -Wl,--export=__tls_align -Wl,--export=addr_a -Wl,--export=addr_b -Wl,--export=addr_c -Wl,--export=__tls_base
# the trampoline benchmark
clang $F trk.c -o trk.wasm -Wl,--no-entry
clang $F trp.c -o trp.wasm -Wl,--no-entry
clang $F trk2.c -o trk2.wasm -Wl,--no-entry
# Q1 hand-offs through a stand-in kernel (model H and W), and a wait on an unshared memory
clang $F -matomics -mbulk-memory h.c -o h.wasm -Wl,--no-entry -Wl,--shared-memory -Wl,--import-memory \
  -Wl,--max-memory=268435456 -Wl,--export=__stack_pointer -Wl,--export=__wasm_init_tls \
  -Wl,-z,stack-size=65536 -Wl,--stack-first
clang $F -matomics -mbulk-memory uw.c -o uw.wasm -Wl,--no-entry
clang $F -matomics -mbulk-memory pw.c -o pw.wasm -Wl,--no-entry -Wl,--shared-memory -Wl,--import-memory \
  -Wl,--max-memory=268435456 -Wl,--export=__stack_pointer -Wl,--export=__wasm_init_tls \
  -Wl,-z,stack-size=65536 -Wl,--stack-first
if [ -n "$1" ]; then
  B=../../$1
  C="--target=wasm32-unknown-unknown -O2 -ffreestanding -nostdlib -fvisibility=hidden -I../../libc/include -mexception-handling"
  L="-Wl,--entry=_start -Wl,-z,stack-size=1048576 -Wl,--stack-first -Wl,--fatal-warnings -Wl,--export=__stack_pointer"
  clang $C -mllvm -wasm-enable-sjlj -mllvm -wasm-use-legacy-eh=false $L -o sjfork.wasm $B/obj/crt0_2.o sjfork.c sjrt.o sjtag.o $B/libc.a
  $B/wasmfork sjfork.wasm sjfork-forked.wasm || echo "wasmfork refused sjfork.wasm (expected today, see section 6)"
fi
