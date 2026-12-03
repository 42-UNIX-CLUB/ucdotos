// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype runtime for setjmp/longjmp through WebAssembly exception handling. Built
 * without -wasm-enable-sjlj. The tag __c_longjmp is defined in sjtag.s. */
typedef struct { void *id; unsigned label; struct { void *env; int val; } arg; } jmp_buf[1];
/* the runtime clang calls */
void __wasm_setjmp(void *env, unsigned label, void *id) { jmp_buf *j = env; (*j)->id = id; (*j)->label = label; }
unsigned __wasm_setjmp_test(void *env, void *id) { jmp_buf *j = env; return (*j)->id == id ? (*j)->label : 0; }
void __wasm_longjmp(void *env, int val) {
  jmp_buf *j = env;
  (*j)->arg.env = env; (*j)->arg.val = val ? val : 1;
  __builtin_wasm_throw(1, &(*j)->arg);
}

