// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _UNISTD_H
#define _UNISTD_H
#include <stddef_extra.h>
#include <sys/syscall.h>
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1
ssize_t read(int, void *, size_t);
ssize_t write(int, const void *, size_t);
int close(int);
off_t lseek(int, off_t, int);
int dup(int);
int dup2(int, int);
int pipe(int[2]);
int pipe2(int[2], int);
int chdir(const char *);
char *getcwd(char *, size_t);
int unlink(const char *);
int rmdir(const char *);
int access(const char *, int);
int isatty(int);
int ftruncate(int, off_t);
pid_t getpid(void);
pid_t getppid(void);
uid_t getuid(void);
unsigned sleep(unsigned);
int usleep(unsigned);
void _exit(int) __attribute__((noreturn));
/* spawn: this system has no fork yet. fdmap[i] (i = 0..2) is the parent's fd that becomes the child's fd i, or -1. */
pid_t spawn(const char *path, char *const argv[], char *const envp[], const int fdmap[3]);
pid_t spawnp(const char *file, char *const argv[], const int fdmap[3]); /* searches $PATH */
extern char **environ;
/* process groups and sessions (the kernel may answer ENOSYS) */
int setpgid(pid_t, pid_t);
pid_t getpgid(pid_t);
pid_t getpgrp(void);
pid_t setsid(void);
pid_t tcgetpgrp(int);
int tcsetpgrp(int, pid_t);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int gethostname(char *, size_t);
long sysconf(int);
int getpagesize(void);
#define _SC_ARG_MAX 0
#define _SC_CHILD_MAX 1
#define _SC_CLK_TCK 2
#define _SC_OPEN_MAX 4
#define _SC_PAGESIZE 30
#define _SC_PAGE_SIZE 30
#define _SC_NPROCESSORS_CONF 83
#define _SC_NPROCESSORS_ONLN 84
#define _SC_PHYS_PAGES 85
/* getopt (POSIX; a leading ':' in optstring reports a missing argument as ':') */
int getopt(int, char *const[], const char *);
extern char *optarg;
extern int optind, opterr, optopt;
/* terminal names (libc/src/tools_compat.c) */
char *ttyname(int);
/* ---- file system: links, owners, syncing, credentials (libc/src/fs_posix.c) ---- */
#include <sys/types.h>
int symlink(const char *, const char *);
int symlinkat(const char *, int, const char *);
ssize_t readlink(const char *, char *, size_t);
ssize_t readlinkat(int, const char *, char *, size_t);
int link(const char *, const char *);
int linkat(int, const char *, int, const char *, int);
int unlinkat(int, const char *, int);
int fchdir(int);
int chroot(const char *);
int truncate(const char *, off_t);
int fsync(int);
int fdatasync(int);
int syncfs(int);
void sync(void);
int faccessat(int, const char *, int, int);
int eaccess(const char *, int);
int euidaccess(const char *, int);
int chown(const char *, uid_t, gid_t);
int lchown(const char *, uid_t, gid_t);
int fchown(int, uid_t, gid_t);
int fchownat(int, const char *, uid_t, gid_t, int);
ssize_t pread(int, void *, size_t, off_t);
ssize_t pwrite(int, const void *, size_t, off_t);
int setuid(uid_t);
int setgid(gid_t);
int seteuid(uid_t);
int setegid(gid_t);
int setreuid(uid_t, uid_t);
int setregid(gid_t, gid_t);
int setresuid(uid_t, uid_t, uid_t);
int setresgid(gid_t, gid_t, gid_t);
int getresuid(uid_t *, uid_t *, uid_t *);
int getresgid(gid_t *, gid_t *, gid_t *);
int getgroups(int, gid_t *);
int setgroups(size_t, const gid_t *);
int lockf(int, int, off_t);
#define F_ULOCK 0
#define F_LOCK 1
#define F_TLOCK 2
#define F_TEST 3
/* fork and exec (libc/src/fork.c, exec.c). fork() and vfork() work only in programs built
 * with the stack transform (USE_FORK; see docs/ARCHITECTURE.md section 5); elsewhere they
 * fail with ENOSYS. fork_call(fn, arg) works everywhere: the child runs fn(arg) and exits. */
pid_t fork(void);
pid_t vfork(void);
pid_t fork_call(int (*fn)(void *), void *arg);
int execve(const char *, char *const[], char *const[]);
int execv(const char *, char *const[]);
int execvp(const char *, char *const[]);
int execvpe(const char *, char *const[], char *const[]);
int execl(const char *, const char *, ...);
int execlp(const char *, const char *, ...);
int execle(const char *, const char *, ...);
unsigned alarm(unsigned);
int pause(void);
/* Move this process into a fresh memory that holds only its live data (libc/src/migrate.c):
 * on success the call stack is dropped and fn() runs in the new instance; -1 on failure. */
int migrate_call(void (*fn)(void));
int migrate(void); /* the same, carrying on where it was called: needs the stack transform (USE_FORK) */
int __migrate_ranges(unsigned *out, int cap, unsigned low);
/* ---- appended (libc/src/fileio.c) ---- */
#ifndef _LOFF_T_DEFINED
#define _LOFF_T_DEFINED
typedef long long loff_t;
#endif
ssize_t copy_file_range(int, loff_t *, int, loff_t *, size_t, unsigned);
int close_range(unsigned, unsigned, int);
#endif
