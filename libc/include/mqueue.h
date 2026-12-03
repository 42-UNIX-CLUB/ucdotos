// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _MQUEUE_H
#define _MQUEUE_H
/* POSIX message queues: named, message boundaries kept, highest priority first. A queue
 * descriptor is a file descriptor: poll() works on it. */
#include <stddef_extra.h>
#include <sys/syscall.h>
#include <time.h>
#include <fcntl.h>
typedef int mqd_t;
struct mq_attr { long mq_flags, mq_maxmsg, mq_msgsize, mq_curmsgs, __reserved[4]; };
#ifndef _UCOS_SIGEVENT /* the same guard wherever struct sigevent is defined */
#define _UCOS_SIGEVENT
union sigval { int sival_int; void *sival_ptr; };
struct sigevent {
  union sigval sigev_value;
  int sigev_signo, sigev_notify;
  void (*sigev_notify_function)(union sigval);
  void *sigev_notify_attributes;
  int __pad[11];
};
#endif
#define MQ_PRIO_MAX 32768
mqd_t mq_open(const char *name, int oflag, ...);
int mq_close(mqd_t mq);
int mq_unlink(const char *name);
int mq_send(mqd_t mq, const char *msg, size_t len, unsigned prio);
int mq_timedsend(mqd_t mq, const char *msg, size_t len, unsigned prio, const struct timespec *abs_timeout);
ssize_t mq_receive(mqd_t mq, char *msg, size_t len, unsigned *prio);
ssize_t mq_timedreceive(mqd_t mq, char *msg, size_t len, unsigned *prio, const struct timespec *abs_timeout);
int mq_notify(mqd_t mq, const struct sigevent *ev);
int mq_getattr(mqd_t mq, struct mq_attr *attr);
int mq_setattr(mqd_t mq, const struct mq_attr *attr, struct mq_attr *old);
#endif
