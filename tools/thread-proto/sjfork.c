// SPDX-License-Identifier: GPL-2.0-or-later
/* Prototype check: setjmp/longjmp (wasm exceptions) in a program that also goes through
 * the fork stack transform, and a thread-local variable built with -matomics. */
#include <stdio.h>
#include <unistd.h>
#include <sys/wait.h>
typedef struct { void *id; unsigned label; struct { void *env; int val; } arg; } jmp_buf[1];
int setjmp(jmp_buf) __attribute__((returns_twice));
void longjmp(jmp_buf, int) __attribute__((noreturn));
static jmp_buf jb;
_Thread_local int tl = 4;
__attribute__((noinline)) static void deep(int n) { if (n == 0) longjmp(jb, 9); deep(n - 1); }
int main(void) {
  int r = setjmp(jb);
  if (r == 0) deep(5);
  printf("setjmp returned %d (expect 9), tl %d\n", r, tl);
  pid_t p = fork();
  if (p == 0) {
    r = setjmp(jb);             /* setjmp and longjmp inside the child */
    if (r == 0) deep(3);
    tl = 77;
    printf("child: longjmp gave %d, tl %d\n", r, tl);
    _exit(r == 9 ? 0 : 1);
  }
  int st; waitpid(p, &st, 0);
  printf("parent: child status %d, tl %d (expect 0 and 4)\n", WEXITSTATUS(st), tl);
  return 0;
}
