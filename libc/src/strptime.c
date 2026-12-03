// SPDX-License-Identifier: GPL-2.0-or-later
/* strptime: the POSIX conversions, plus the glibc ones scripts use (%s, %z, %F, %T, %e,
 * %k, %l, %P). Only the fields a conversion names are set; when the year, month and day
 * are all known, tm_wday and tm_yday are filled in as glibc does. Locale: "C" only. */
#include <time.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

static const char *const days[] = {"sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday"};
static const char *const months[] = {"january", "february", "march", "april", "may", "june", "july",
                                     "august", "september", "october", "november", "december"};

/* a full or three-letter name from list (case does not matter); the index or -1 */
static int name(const char **sp, const char *const *list, int n) {
  for (int i = 0; i < n; i++) {
    size_t full = strlen(list[i]);
    if (!strncasecmp(*sp, list[i], full)) { *sp += full; return i; }
    if (!strncasecmp(*sp, list[i], 3)) { *sp += 3; return i; }
  }
  return -1;
}
/* up to width digits, within [lo, hi]; spaces before are skipped */
static int num(const char **sp, int width, int lo, int hi, int *out) {
  const char *s = *sp;
  while (isspace((unsigned char)*s)) s++;
  int neg = 0;
  if (lo < 0 && (*s == '-' || *s == '+')) { neg = *s == '-'; s++; }
  if (!isdigit((unsigned char)*s)) return 0;
  long v = 0;
  for (int i = 0; i < width && isdigit((unsigned char)*s); i++) v = v * 10 + (*s++ - '0');
  if (neg) v = -v;
  if (v < lo || v > hi) return 0;
  *out = (int)v;
  *sp = s;
  return 1;
}

char *strptime(const char *s, const char *fmt, struct tm *tm) {
  int century = -1, year2 = -1, pm = -1, have_y = 0, have_m = 0, have_d = 0, have_yday = 0, v;
  for (; *fmt; fmt++) {
    if (isspace((unsigned char)*fmt)) { while (isspace((unsigned char)*s)) s++; continue; }
    if (*fmt != '%') { if (*s++ != *fmt) return NULL; continue; }
    fmt++;
    if (*fmt == 'E' || *fmt == 'O') fmt++;
    switch (*fmt) {
    case '%': if (*s++ != '%') return NULL; break;
    case 'a': case 'A': if ((v = name(&s, days, 7)) < 0) return NULL; tm->tm_wday = v; break;
    case 'b': case 'B': case 'h': if ((v = name(&s, months, 12)) < 0) return NULL; tm->tm_mon = v; have_m = 1; break;
    case 'c': if (!(s = strptime(s, "%a %b %e %H:%M:%S %Y", tm))) return NULL; have_y = have_m = have_d = 1; break;
    case 'C': if (!num(&s, 2, 0, 99, &century)) return NULL; have_y = 1; break;
    case 'd': case 'e': if (!num(&s, 2, 1, 31, &tm->tm_mday)) return NULL; have_d = 1; break;
    case 'D': case 'x': if (!(s = strptime(s, "%m/%d/%y", tm))) return NULL; have_y = have_m = have_d = 1; break;
    case 'F': if (!(s = strptime(s, "%Y-%m-%d", tm))) return NULL; have_y = have_m = have_d = 1; break;
    case 'H': case 'k': if (!num(&s, 2, 0, 23, &tm->tm_hour)) return NULL; pm = -1; break;
    case 'I': case 'l': if (!num(&s, 2, 1, 12, &tm->tm_hour)) return NULL; if (pm < 0) pm = -2; break;
    case 'j': if (!num(&s, 3, 1, 366, &v)) return NULL; tm->tm_yday = v - 1; have_yday = 1; break;
    case 'm': if (!num(&s, 2, 1, 12, &v)) return NULL; tm->tm_mon = v - 1; have_m = 1; break;
    case 'M': if (!num(&s, 2, 0, 59, &tm->tm_min)) return NULL; break;
    case 'n': case 't': while (isspace((unsigned char)*s)) s++; break;
    case 'p': case 'P':
      if (!strncasecmp(s, "am", 2)) pm = 0; else if (!strncasecmp(s, "pm", 2)) pm = 1; else return NULL;
      s += 2;
      break;
    case 'r': if (!(s = strptime(s, "%I:%M:%S %p", tm))) return NULL; break;
    case 'R': if (!(s = strptime(s, "%H:%M", tm))) return NULL; break;
    case 'S': if (!num(&s, 2, 0, 60, &tm->tm_sec)) return NULL; break;
    case 'T': case 'X': if (!(s = strptime(s, "%H:%M:%S", tm))) return NULL; break;
    case 'u': if (!num(&s, 1, 1, 7, &v)) return NULL; tm->tm_wday = v % 7; break;
    case 'w': if (!num(&s, 1, 0, 6, &tm->tm_wday)) return NULL; break;
    case 'U': case 'W': case 'V': if (!num(&s, 2, 0, 53, &v)) return NULL; break; /* read, not used (as glibc) */
    case 'g': if (!num(&s, 2, 0, 99, &v)) return NULL; break;
    case 'G': if (!num(&s, 4, 0, 9999, &v)) return NULL; break;
    case 'y': if (!num(&s, 2, 0, 99, &year2)) return NULL; have_y = 1; break;
    case 'Y': if (!num(&s, 4, -9999, 9999, &v)) return NULL; tm->tm_year = v - 1900; have_y = 1; century = -1; year2 = -1; break;
    case 's': {
      while (isspace((unsigned char)*s)) s++;
      char *e;
      long long t = strtoll(s, &e, 10);
      if (e == s) return NULL;
      s = e;
      time_t tt = (time_t)t;
      localtime_r(&tt, tm);
      have_y = have_m = have_d = 0;
      break;
    }
    case 'z': {
      while (isspace((unsigned char)*s)) s++;
      if (*s == 'Z') { s++; tm->tm_gmtoff = 0; break; }
      if (*s != '+' && *s != '-') return NULL;
      int neg = *s++ == '-', h, m = 0;
      if (!isdigit((unsigned char)s[0]) || !isdigit((unsigned char)s[1])) return NULL;
      h = (s[0] - '0') * 10 + (s[1] - '0'); s += 2;
      if (*s == ':') s++;
      if (isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[1])) { m = (s[0] - '0') * 10 + (s[1] - '0'); s += 2; }
      if (h > 24 || m > 59) return NULL;
      tm->tm_gmtoff = (neg ? -1 : 1) * (h * 3600L + m * 60L);
      break;
    }
    case 'Z': while (isalpha((unsigned char)*s)) s++; break; /* a zone name: skipped, as glibc */
    default: return NULL;
    }
  }
  if (pm >= 0 && tm->tm_hour <= 12) tm->tm_hour = tm->tm_hour % 12 + (pm ? 12 : 0);
  if (century >= 0 || year2 >= 0) {
    int c = century >= 0 ? century : (year2 < 69 ? 20 : 19); /* POSIX: 69-99 are 1969-1999, 00-68 are 2000-2068 */
    int y = year2 >= 0 ? year2 : 0;
    tm->tm_year = c * 100 + y - 1900;
  }
  if (have_y && have_m && have_d) { /* fill in the weekday and the day of the year */
    struct tm c = {0};
    c.tm_year = tm->tm_year; c.tm_mon = tm->tm_mon; c.tm_mday = tm->tm_mday; c.tm_hour = 12;
    timegm(&c);
    tm->tm_wday = c.tm_wday;
    if (!have_yday) tm->tm_yday = c.tm_yday;
  }
  return (char *)s;
}
