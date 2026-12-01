// SPDX-License-Identifier: GPL-2.0-or-later
/* Linux asm-generic system call numbers (include/uapi/asm-generic/unistd.h), for the
 * UC.OS build only: a tree whose abi.h does not name a call yet still compiles, and the
 * kernel answers ENOSYS, which the tester reports as "missing". The native build takes
 * the host's own numbers from <sys/syscall.h>. */
#ifndef SP_NUMS_H
#define SP_NUMS_H
#ifndef SYS_io_setup
#define SYS_io_setup 0
#endif
#ifndef SYS_io_destroy
#define SYS_io_destroy 1
#endif
#ifndef SYS_io_submit
#define SYS_io_submit 2
#endif
#ifndef SYS_io_cancel
#define SYS_io_cancel 3
#endif
#ifndef SYS_io_getevents
#define SYS_io_getevents 4
#endif
#ifndef SYS_setxattr
#define SYS_setxattr 5
#endif
#ifndef SYS_lsetxattr
#define SYS_lsetxattr 6
#endif
#ifndef SYS_fsetxattr
#define SYS_fsetxattr 7
#endif
#ifndef SYS_getxattr
#define SYS_getxattr 8
#endif
#ifndef SYS_lgetxattr
#define SYS_lgetxattr 9
#endif
#ifndef SYS_fgetxattr
#define SYS_fgetxattr 10
#endif
#ifndef SYS_listxattr
#define SYS_listxattr 11
#endif
#ifndef SYS_llistxattr
#define SYS_llistxattr 12
#endif
#ifndef SYS_flistxattr
#define SYS_flistxattr 13
#endif
#ifndef SYS_removexattr
#define SYS_removexattr 14
#endif
#ifndef SYS_lremovexattr
#define SYS_lremovexattr 15
#endif
#ifndef SYS_fremovexattr
#define SYS_fremovexattr 16
#endif
#ifndef SYS_getcwd
#define SYS_getcwd 17
#endif
#ifndef SYS_eventfd2
#define SYS_eventfd2 19
#endif
#ifndef SYS_epoll_create1
#define SYS_epoll_create1 20
#endif
#ifndef SYS_epoll_ctl
#define SYS_epoll_ctl 21
#endif
#ifndef SYS_epoll_pwait
#define SYS_epoll_pwait 22
#endif
#ifndef SYS_dup
#define SYS_dup 23
#endif
#ifndef SYS_dup3
#define SYS_dup3 24
#endif
#ifndef SYS_fcntl
#define SYS_fcntl 25
#endif
#ifndef SYS_inotify_init1
#define SYS_inotify_init1 26
#endif
#ifndef SYS_inotify_add_watch
#define SYS_inotify_add_watch 27
#endif
#ifndef SYS_inotify_rm_watch
#define SYS_inotify_rm_watch 28
#endif
#ifndef SYS_ioctl
#define SYS_ioctl 29
#endif
#ifndef SYS_flock
#define SYS_flock 32
#endif
#ifndef SYS_mknodat
#define SYS_mknodat 33
#endif
#ifndef SYS_mkdirat
#define SYS_mkdirat 34
#endif
#ifndef SYS_unlinkat
#define SYS_unlinkat 35
#endif
#ifndef SYS_symlinkat
#define SYS_symlinkat 36
#endif
#ifndef SYS_linkat
#define SYS_linkat 37
#endif
#ifndef SYS_renameat
#define SYS_renameat 38
#endif
#ifndef SYS_umount2
#define SYS_umount2 39
#endif
#ifndef SYS_mount
#define SYS_mount 40
#endif
#ifndef SYS_pivot_root
#define SYS_pivot_root 41
#endif
#ifndef SYS_statfs
#define SYS_statfs 43
#endif
#ifndef SYS_fstatfs
#define SYS_fstatfs 44
#endif
#ifndef SYS_truncate
#define SYS_truncate 45
#endif
#ifndef SYS_ftruncate
#define SYS_ftruncate 46
#endif
#ifndef SYS_fallocate
#define SYS_fallocate 47
#endif
#ifndef SYS_faccessat
#define SYS_faccessat 48
#endif
#ifndef SYS_chdir
#define SYS_chdir 49
#endif
#ifndef SYS_fchdir
#define SYS_fchdir 50
#endif
#ifndef SYS_chroot
#define SYS_chroot 51
#endif
#ifndef SYS_fchmod
#define SYS_fchmod 52
#endif
#ifndef SYS_fchmodat
#define SYS_fchmodat 53
#endif
#ifndef SYS_fchownat
#define SYS_fchownat 54
#endif
#ifndef SYS_fchown
#define SYS_fchown 55
#endif
#ifndef SYS_openat
#define SYS_openat 56
#endif
#ifndef SYS_close
#define SYS_close 57
#endif
#ifndef SYS_pipe2
#define SYS_pipe2 59
#endif
#ifndef SYS_getdents64
#define SYS_getdents64 61
#endif
#ifndef SYS_lseek
#define SYS_lseek 62
#endif
#ifndef SYS_read
#define SYS_read 63
#endif
#ifndef SYS_write
#define SYS_write 64
#endif
#ifndef SYS_readv
#define SYS_readv 65
#endif
#ifndef SYS_writev
#define SYS_writev 66
#endif
#ifndef SYS_pread64
#define SYS_pread64 67
#endif
#ifndef SYS_pwrite64
#define SYS_pwrite64 68
#endif
#ifndef SYS_preadv
#define SYS_preadv 69
#endif
#ifndef SYS_pwritev
#define SYS_pwritev 70
#endif
#ifndef SYS_sendfile
#define SYS_sendfile 71
#endif
#ifndef SYS_pselect6
#define SYS_pselect6 72
#endif
#ifndef SYS_ppoll
#define SYS_ppoll 73
#endif
#ifndef SYS_signalfd4
#define SYS_signalfd4 74
#endif
#ifndef SYS_vmsplice
#define SYS_vmsplice 75
#endif
#ifndef SYS_splice
#define SYS_splice 76
#endif
#ifndef SYS_tee
#define SYS_tee 77
#endif
#ifndef SYS_readlinkat
#define SYS_readlinkat 78
#endif
#ifndef SYS_newfstatat
#define SYS_newfstatat 79
#endif
#ifndef SYS_fstat
#define SYS_fstat 80
#endif
#ifndef SYS_sync
#define SYS_sync 81
#endif
#ifndef SYS_fsync
#define SYS_fsync 82
#endif
#ifndef SYS_fdatasync
#define SYS_fdatasync 83
#endif
#ifndef SYS_sync_file_range
#define SYS_sync_file_range 84
#endif
#ifndef SYS_timerfd_create
#define SYS_timerfd_create 85
#endif
#ifndef SYS_timerfd_settime
#define SYS_timerfd_settime 86
#endif
#ifndef SYS_timerfd_gettime
#define SYS_timerfd_gettime 87
#endif
#ifndef SYS_utimensat
#define SYS_utimensat 88
#endif
#ifndef SYS_personality
#define SYS_personality 92
#endif
#ifndef SYS_exit
#define SYS_exit 93
#endif
#ifndef SYS_exit_group
#define SYS_exit_group 94
#endif
#ifndef SYS_waitid
#define SYS_waitid 95
#endif
#ifndef SYS_set_tid_address
#define SYS_set_tid_address 96
#endif
#ifndef SYS_futex
#define SYS_futex 98
#endif
#ifndef SYS_set_robust_list
#define SYS_set_robust_list 99
#endif
#ifndef SYS_get_robust_list
#define SYS_get_robust_list 100
#endif
#ifndef SYS_nanosleep
#define SYS_nanosleep 101
#endif
#ifndef SYS_getitimer
#define SYS_getitimer 102
#endif
#ifndef SYS_setitimer
#define SYS_setitimer 103
#endif
#ifndef SYS_timer_create
#define SYS_timer_create 107
#endif
#ifndef SYS_timer_gettime
#define SYS_timer_gettime 108
#endif
#ifndef SYS_timer_getoverrun
#define SYS_timer_getoverrun 109
#endif
#ifndef SYS_timer_settime
#define SYS_timer_settime 110
#endif
#ifndef SYS_timer_delete
#define SYS_timer_delete 111
#endif
#ifndef SYS_clock_settime
#define SYS_clock_settime 112
#endif
#ifndef SYS_clock_gettime
#define SYS_clock_gettime 113
#endif
#ifndef SYS_clock_getres
#define SYS_clock_getres 114
#endif
#ifndef SYS_clock_nanosleep
#define SYS_clock_nanosleep 115
#endif
#ifndef SYS_sched_setparam
#define SYS_sched_setparam 118
#endif
#ifndef SYS_sched_setscheduler
#define SYS_sched_setscheduler 119
#endif
#ifndef SYS_sched_getscheduler
#define SYS_sched_getscheduler 120
#endif
#ifndef SYS_sched_getparam
#define SYS_sched_getparam 121
#endif
#ifndef SYS_sched_setaffinity
#define SYS_sched_setaffinity 122
#endif
#ifndef SYS_sched_getaffinity
#define SYS_sched_getaffinity 123
#endif
#ifndef SYS_sched_yield
#define SYS_sched_yield 124
#endif
#ifndef SYS_sched_get_priority_max
#define SYS_sched_get_priority_max 125
#endif
#ifndef SYS_sched_get_priority_min
#define SYS_sched_get_priority_min 126
#endif
#ifndef SYS_sched_rr_get_interval
#define SYS_sched_rr_get_interval 127
#endif
#ifndef SYS_kill
#define SYS_kill 129
#endif
#ifndef SYS_tkill
#define SYS_tkill 130
#endif
#ifndef SYS_tgkill
#define SYS_tgkill 131
#endif
#ifndef SYS_sigaltstack
#define SYS_sigaltstack 132
#endif
#ifndef SYS_rt_sigsuspend
#define SYS_rt_sigsuspend 133
#endif
#ifndef SYS_rt_sigaction
#define SYS_rt_sigaction 134
#endif
#ifndef SYS_rt_sigprocmask
#define SYS_rt_sigprocmask 135
#endif
#ifndef SYS_rt_sigpending
#define SYS_rt_sigpending 136
#endif
#ifndef SYS_rt_sigtimedwait
#define SYS_rt_sigtimedwait 137
#endif
#ifndef SYS_rt_sigqueueinfo
#define SYS_rt_sigqueueinfo 138
#endif
#ifndef SYS_rt_sigreturn
#define SYS_rt_sigreturn 139
#endif
#ifndef SYS_setpriority
#define SYS_setpriority 140
#endif
#ifndef SYS_getpriority
#define SYS_getpriority 141
#endif
#ifndef SYS_setregid
#define SYS_setregid 143
#endif
#ifndef SYS_setgid
#define SYS_setgid 144
#endif
#ifndef SYS_setreuid
#define SYS_setreuid 145
#endif
#ifndef SYS_setuid
#define SYS_setuid 146
#endif
#ifndef SYS_setresuid
#define SYS_setresuid 147
#endif
#ifndef SYS_getresuid
#define SYS_getresuid 148
#endif
#ifndef SYS_setresgid
#define SYS_setresgid 149
#endif
#ifndef SYS_getresgid
#define SYS_getresgid 150
#endif
#ifndef SYS_setfsuid
#define SYS_setfsuid 151
#endif
#ifndef SYS_setfsgid
#define SYS_setfsgid 152
#endif
#ifndef SYS_times
#define SYS_times 153
#endif
#ifndef SYS_setpgid
#define SYS_setpgid 154
#endif
#ifndef SYS_getpgid
#define SYS_getpgid 155
#endif
#ifndef SYS_getsid
#define SYS_getsid 156
#endif
#ifndef SYS_setsid
#define SYS_setsid 157
#endif
#ifndef SYS_getgroups
#define SYS_getgroups 158
#endif
#ifndef SYS_setgroups
#define SYS_setgroups 159
#endif
#ifndef SYS_uname
#define SYS_uname 160
#endif
#ifndef SYS_getrlimit
#define SYS_getrlimit 163
#endif
#ifndef SYS_setrlimit
#define SYS_setrlimit 164
#endif
#ifndef SYS_getrusage
#define SYS_getrusage 165
#endif
#ifndef SYS_umask
#define SYS_umask 166
#endif
#ifndef SYS_prctl
#define SYS_prctl 167
#endif
#ifndef SYS_getcpu
#define SYS_getcpu 168
#endif
#ifndef SYS_gettimeofday
#define SYS_gettimeofday 169
#endif
#ifndef SYS_settimeofday
#define SYS_settimeofday 170
#endif
#ifndef SYS_adjtimex
#define SYS_adjtimex 171
#endif
#ifndef SYS_getpid
#define SYS_getpid 172
#endif
#ifndef SYS_getppid
#define SYS_getppid 173
#endif
#ifndef SYS_getuid
#define SYS_getuid 174
#endif
#ifndef SYS_geteuid
#define SYS_geteuid 175
#endif
#ifndef SYS_getgid
#define SYS_getgid 176
#endif
#ifndef SYS_getegid
#define SYS_getegid 177
#endif
#ifndef SYS_gettid
#define SYS_gettid 178
#endif
#ifndef SYS_sysinfo
#define SYS_sysinfo 179
#endif
#ifndef SYS_mq_open
#define SYS_mq_open 180
#endif
#ifndef SYS_mq_unlink
#define SYS_mq_unlink 181
#endif
#ifndef SYS_mq_timedsend
#define SYS_mq_timedsend 182
#endif
#ifndef SYS_mq_timedreceive
#define SYS_mq_timedreceive 183
#endif
#ifndef SYS_mq_notify
#define SYS_mq_notify 184
#endif
#ifndef SYS_mq_getsetattr
#define SYS_mq_getsetattr 185
#endif
#ifndef SYS_msgget
#define SYS_msgget 186
#endif
#ifndef SYS_msgctl
#define SYS_msgctl 187
#endif
#ifndef SYS_msgrcv
#define SYS_msgrcv 188
#endif
#ifndef SYS_msgsnd
#define SYS_msgsnd 189
#endif
#ifndef SYS_semget
#define SYS_semget 190
#endif
#ifndef SYS_semctl
#define SYS_semctl 191
#endif
#ifndef SYS_semtimedop
#define SYS_semtimedop 192
#endif
#ifndef SYS_semop
#define SYS_semop 193
#endif
#ifndef SYS_shmget
#define SYS_shmget 194
#endif
#ifndef SYS_shmctl
#define SYS_shmctl 195
#endif
#ifndef SYS_shmat
#define SYS_shmat 196
#endif
#ifndef SYS_shmdt
#define SYS_shmdt 197
#endif
#ifndef SYS_socket
#define SYS_socket 198
#endif
#ifndef SYS_socketpair
#define SYS_socketpair 199
#endif
#ifndef SYS_bind
#define SYS_bind 200
#endif
#ifndef SYS_listen
#define SYS_listen 201
#endif
#ifndef SYS_accept
#define SYS_accept 202
#endif
#ifndef SYS_connect
#define SYS_connect 203
#endif
#ifndef SYS_getsockname
#define SYS_getsockname 204
#endif
#ifndef SYS_getpeername
#define SYS_getpeername 205
#endif
#ifndef SYS_sendto
#define SYS_sendto 206
#endif
#ifndef SYS_recvfrom
#define SYS_recvfrom 207
#endif
#ifndef SYS_setsockopt
#define SYS_setsockopt 208
#endif
#ifndef SYS_getsockopt
#define SYS_getsockopt 209
#endif
#ifndef SYS_shutdown
#define SYS_shutdown 210
#endif
#ifndef SYS_sendmsg
#define SYS_sendmsg 211
#endif
#ifndef SYS_recvmsg
#define SYS_recvmsg 212
#endif
#ifndef SYS_readahead
#define SYS_readahead 213
#endif
#ifndef SYS_brk
#define SYS_brk 214
#endif
#ifndef SYS_munmap
#define SYS_munmap 215
#endif
#ifndef SYS_mremap
#define SYS_mremap 216
#endif
#ifndef SYS_clone
#define SYS_clone 220
#endif
#ifndef SYS_execve
#define SYS_execve 221
#endif
#ifndef SYS_mmap
#define SYS_mmap 222
#endif
#ifndef SYS_fadvise64
#define SYS_fadvise64 223
#endif
#ifndef SYS_mprotect
#define SYS_mprotect 226
#endif
#ifndef SYS_msync
#define SYS_msync 227
#endif
#ifndef SYS_mlock
#define SYS_mlock 228
#endif
#ifndef SYS_munlock
#define SYS_munlock 229
#endif
#ifndef SYS_mlockall
#define SYS_mlockall 230
#endif
#ifndef SYS_munlockall
#define SYS_munlockall 231
#endif
#ifndef SYS_mincore
#define SYS_mincore 232
#endif
#ifndef SYS_madvise
#define SYS_madvise 233
#endif
#ifndef SYS_rt_tgsigqueueinfo
#define SYS_rt_tgsigqueueinfo 240
#endif
#ifndef SYS_accept4
#define SYS_accept4 242
#endif
#ifndef SYS_recvmmsg
#define SYS_recvmmsg 243
#endif
#ifndef SYS_wait4
#define SYS_wait4 260
#endif
#ifndef SYS_prlimit64
#define SYS_prlimit64 261
#endif
#ifndef SYS_name_to_handle_at
#define SYS_name_to_handle_at 264
#endif
#ifndef SYS_open_by_handle_at
#define SYS_open_by_handle_at 265
#endif
#ifndef SYS_clock_adjtime
#define SYS_clock_adjtime 266
#endif
#ifndef SYS_syncfs
#define SYS_syncfs 267
#endif
#ifndef SYS_sendmmsg
#define SYS_sendmmsg 269
#endif
#ifndef SYS_renameat2
#define SYS_renameat2 276
#endif
#ifndef SYS_getrandom
#define SYS_getrandom 278
#endif
#ifndef SYS_memfd_create
#define SYS_memfd_create 279
#endif
#ifndef SYS_membarrier
#define SYS_membarrier 283
#endif
#ifndef SYS_mlock2
#define SYS_mlock2 284
#endif
#ifndef SYS_copy_file_range
#define SYS_copy_file_range 285
#endif
#ifndef SYS_statx
#define SYS_statx 291
#endif
#ifndef SYS_rseq
#define SYS_rseq 293
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
#ifndef SYS_io_uring_setup
#define SYS_io_uring_setup 425
#endif
#ifndef SYS_io_uring_enter
#define SYS_io_uring_enter 426
#endif
#ifndef SYS_io_uring_register
#define SYS_io_uring_register 427
#endif
#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_clone3
#define SYS_clone3 435
#endif
#ifndef SYS_close_range
#define SYS_close_range 436
#endif
#ifndef SYS_openat2
#define SYS_openat2 437
#endif
#ifndef SYS_pidfd_getfd
#define SYS_pidfd_getfd 438
#endif
#ifndef SYS_faccessat2
#define SYS_faccessat2 439
#endif
#ifndef SYS_epoll_pwait2
#define SYS_epoll_pwait2 441
#endif
#ifndef SYS_futex_waitv
#define SYS_futex_waitv 449
#endif
#ifndef SYS_fchmodat2
#define SYS_fchmodat2 452
#endif
#endif
