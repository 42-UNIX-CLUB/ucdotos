// SPDX-License-Identifier: GPL-2.0-or-later
/* The slow half of every system call: the kernel said -ERESTARTSYS. Park until woken (the
 * host may also return at once), then run the handlers of signals the kernel has for us,
 * then the caller makes its call again (or fails it with EINTR). Kept out of line, so the inline fast path in
 * sys/syscall.h is one compare. __sig_hook is set by sigaction() when the program installs
 * its first handler (libc/src/signal.c); a program without handlers never pays for them. */
#include <sys/syscall.h>
int (*__sig_hook)(void);
/* returns 1 when the call must fail with EINTR (a handler cut it short) */
int __syscall_wait(void) {
  __host_block();
  return __sig_hook ? __sig_hook() : 0;
}
