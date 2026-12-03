// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef _TIME_H
#define _TIME_H
#include <stddef_extra.h>
#include <sys/syscall.h>
/* The system clock is UTC. localtime, mktime and strftime follow TZ (a POSIX TZ string or
 * a zone file under /usr/share/zoneinfo) or /etc/localtime, else UTC (libc/src/tz.c). */
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; const char *tm_zone; };
typedef long clock_t;
#define CLOCKS_PER_SEC 1000000
typedef int clockid_t;
time_t time(time_t *);
clock_t clock(void);
int clock_gettime(clockid_t, struct timespec *);
int nanosleep(const struct timespec *, struct timespec *);
struct tm *gmtime(const time_t *);
struct tm *localtime(const time_t *);
struct tm *gmtime_r(const time_t *, struct tm *);
struct tm *localtime_r(const time_t *, struct tm *);
time_t mktime(struct tm *);
time_t timegm(struct tm *);
double difftime(time_t, time_t);
char *asctime(const struct tm *);
char *asctime_r(const struct tm *, char *);
char *ctime(const time_t *);
size_t strftime(char *, size_t, const char *, const struct tm *);
char *strptime(const char *, const char *, struct tm *);
char *ctime_r(const time_t *, char *);
/* time zones (libc/src/tz.c) */
extern char *tzname[2];
extern long timezone;
extern int daylight;
void tzset(void);
/* clocks and POSIX timers (libc/src/timer.c) */
int clock_getres(clockid_t, struct timespec *);
int clock_settime(clockid_t, const struct timespec *);
int clock_nanosleep(clockid_t, int, const struct timespec *, struct timespec *);
int clock_getcpuclockid(pid_t, clockid_t *);
#define TIME_UTC 1
int timespec_get(struct timespec *, int);
int timespec_getres(struct timespec *, int);
struct itimerspec { struct timespec it_interval, it_value; };
typedef int timer_t;
#ifndef _UCOS_SIGEVENT
#define _UCOS_SIGEVENT
union sigval { int sival_int; void *sival_ptr; };
struct sigevent {
  union sigval sigev_value;
  int sigev_signo, sigev_notify;
  union {
    int _pad[13];
    int _tid; /* SIGEV_THREAD_ID */
    struct { void (*_function)(union sigval); void *_attribute; } _sigev_thread;
  } _sigev_un;
};
#define sigev_notify_thread_id _sigev_un._tid
#define sigev_notify_function _sigev_un._sigev_thread._function
#define sigev_notify_attributes _sigev_un._sigev_thread._attribute
#endif
int timer_create(clockid_t, struct sigevent *, timer_t *);
int timer_settime(timer_t, int, const struct itimerspec *, struct itimerspec *);
int timer_gettime(timer_t, struct itimerspec *);
int timer_getoverrun(timer_t);
int timer_delete(timer_t);
#endif
