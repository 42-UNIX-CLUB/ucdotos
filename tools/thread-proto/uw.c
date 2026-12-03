// SPDX-License-Identifier: GPL-2.0-or-later
/* memory.atomic.wait32 on an unshared memory: must trap in every engine (threads.md 5.0). */
static int w;
__attribute__((export_name("wait_unshared"))) int wait_unshared(void) { return __builtin_wasm_memory_atomic_wait32(&w, 0, -1); }
