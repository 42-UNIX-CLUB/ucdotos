// SPDX-License-Identifier: GPL-2.0-or-later
/* Time zones. The system clock is UTC; local time comes from, in this order:
 *  - TZ=":NAME" or TZ="NAME": a zone file (RFC 8536, "TZif") at NAME if it starts with '/',
 *    else under /usr/share/zoneinfo; a TZ that names no file is read as a POSIX TZ string;
 *  - TZ="std offset[dst[offset][,start[/time],end[/time]]]": a POSIX TZ string, with the
 *    RFC 8536 extensions (hours up to 167, negative transition times, <+03> names);
 *  - TZ unset: /etc/localtime (a zone file);
 *  - otherwise, or TZ="": UTC.
 * The image ships no zone files today (docs/syscalls/time.md, section 6), so without them
 * only POSIX TZ strings change anything. */
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

/* ---- a parsed POSIX TZ rule ---- */
struct rule_date { char kind; int n, m, w, d; long time; }; /* kind 'J', 'n' or 'M'; time in seconds */
struct posix_tz {
  char std[16], dst[16];
  long std_off, dst_off; /* seconds east of UTC (the TZ string writes them west) */
  int has_dst;
  struct rule_date start, end;
};
/* ---- a zone ---- */
struct ttype { long off; int isdst; int abbr; };
static struct {
  int loaded;
  char *tzstr;            /* the TZ value this zone was made from ("\1" = TZ unset) */
  long long *trans;       /* transition times */
  unsigned char *idx;     /* the type after each transition */
  struct ttype *types;
  char *chars;            /* abbreviations */
  int ntrans, ntypes, nchars;
  int has_rule;           /* a POSIX rule for times after the last transition (or all times) */
  struct posix_tz rule;
} Z;

char *tzname[2] = {"UTC", "UTC"};
long timezone;
int daylight;

static const char *parse_name(const char *s, char *out) {
  int n = 0;
  if (*s == '<') {
    for (s++; *s && *s != '>'; s++) if (n < 15) out[n++] = *s;
    if (*s != '>') return NULL;
    s++;
  } else {
    while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) { if (n < 15) out[n++] = *s; s++; }
  }
  out[n] = 0;
  return n >= 3 ? s : NULL;
}
/* [+-]hh[:mm[:ss]], hours up to 167 */
static const char *parse_hms(const char *s, long *out) {
  int neg = 0;
  if (*s == '+' || *s == '-') neg = *s++ == '-';
  if (*s < '0' || *s > '9') return NULL;
  long h = 0, m = 0, sec = 0;
  while (*s >= '0' && *s <= '9') h = h * 10 + (*s++ - '0');
  if (h > 167) return NULL;
  if (*s == ':') { s++; if (*s < '0' || *s > '9') return NULL; while (*s >= '0' && *s <= '9') m = m * 10 + (*s++ - '0'); }
  if (*s == ':') { s++; if (*s < '0' || *s > '9') return NULL; while (*s >= '0' && *s <= '9') sec = sec * 10 + (*s++ - '0'); }
  if (m > 59 || sec > 59) return NULL;
  *out = (h * 3600 + m * 60 + sec) * (neg ? -1 : 1);
  return s;
}
static const char *parse_num(const char *s, int *out) {
  if (*s < '0' || *s > '9') return NULL;
  int v = 0;
  while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); if (v > 100000) return NULL; }
  *out = v;
  return s;
}
static const char *parse_date(const char *s, struct rule_date *r) {
  if (*s == 'J') { r->kind = 'J'; if (!(s = parse_num(s + 1, &r->n)) || r->n < 1 || r->n > 365) return NULL; }
  else if (*s == 'M') {
    r->kind = 'M';
    if (!(s = parse_num(s + 1, &r->m)) || *s++ != '.' || !(s = parse_num(s, &r->w)) || *s++ != '.' || !(s = parse_num(s, &r->d))) return NULL;
    if (r->m < 1 || r->m > 12 || r->w < 1 || r->w > 5 || r->d > 6) return NULL;
  } else { r->kind = 'n'; if (!(s = parse_num(s, &r->n)) || r->n > 365) return NULL; }
  r->time = 7200;
  if (*s == '/' && !(s = parse_hms(s + 1, &r->time))) return NULL;
  return s;
}
/* 1 if the whole string is a valid POSIX TZ string */
static int parse_posix(const char *s, struct posix_tz *z) {
  memset(z, 0, sizeof *z);
  long off;
  if (!(s = parse_name(s, z->std)) || !(s = parse_hms(s, &off))) return 0;
  z->std_off = -off;
  if (!*s) return 1;
  if (!(s = parse_name(s, z->dst))) return 0;
  z->has_dst = 1;
  z->dst_off = z->std_off + 3600;
  if (*s && *s != ',') { if (!(s = parse_hms(s, &off))) return 0; z->dst_off = -off; }
  if (!*s) { /* no rule: the default glibc takes from its posixrules file, the US rule */
    z->start = (struct rule_date){'M', 0, 3, 2, 0, 7200};
    z->end = (struct rule_date){'M', 0, 11, 1, 0, 7200};
    return 1;
  }
  if (*s++ != ',' || !(s = parse_date(s, &z->start)) || *s++ != ',' || !(s = parse_date(s, &z->end))) return 0;
  return *s == 0;
}

static int leap(long long y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static long long days_from_civil(long long y, int m, int d) {
  y -= m <= 2;
  long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
  long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static long long year_of(long long t) { /* the civil year of a UTC second count */
  long long days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
  long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
  long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  long long mp = (5 * doy + 2) / 153;
  return yoe + era * 400 + (mp >= 10);
}
/* local seconds (since 1970, in the zone's time before the change) of a rule date in year y */
static long long rule_time(const struct rule_date *r, long long y) {
  static const int mdays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  long long d0 = days_from_civil(y, 1, 1), day;
  if (r->kind == 'J') day = d0 + r->n - 1 + (leap(y) && r->n >= 60);
  else if (r->kind == 'n') day = d0 + r->n;
  else {
    long long first = days_from_civil(y, r->m, 1);
    int wd = (int)(((first % 7) + 11) % 7); /* 1970-01-01 was a Thursday */
    int len = mdays[r->m - 1] + (r->m == 2 && leap(y));
    int dom = (r->d - wd + 7) % 7 + (r->w - 1) * 7;
    while (dom >= len) dom -= 7;
    day = first + dom;
  }
  return day * 86400 + r->time;
}
/* offset, dst flag and name of a rule at UTC time t */
static void rule_at(const struct posix_tz *z, long long t, long *off, int *isdst, const char **name) {
  *off = z->std_off; *isdst = 0; *name = z->std;
  if (!z->has_dst) return;
  long long y = year_of(t + z->std_off);
  for (long long yy = y - 1; yy <= y + 1; yy++) { /* the period that contains t may start in the year before */
    long long s = rule_time(&z->start, yy) - z->std_off, e = rule_time(&z->end, yy) - z->dst_off;
    int in = s < e ? (t >= s && t < e) : (t >= s || t < e);
    if (s >= e) in = yy == y ? (t >= s || t < e) : 0;
    if (in) { *off = z->dst_off; *isdst = 1; *name = z->dst; return; }
  }
}

/* ---- zone files ---- */
static long long be(const unsigned char *p, int n) {
  unsigned long long v = 0;
  for (int i = 0; i < n; i++) v = v << 8 | p[i];
  if (n == 4) return (long long)(int)(unsigned)v;
  return (long long)v;
}
static void zone_free(void) {
  free(Z.trans); free(Z.idx); free(Z.types); free(Z.chars);
  Z.trans = 0; Z.idx = 0; Z.types = 0; Z.chars = 0;
  Z.ntrans = Z.ntypes = Z.nchars = 0; Z.has_rule = 0;
}
static int load_buf(const unsigned char *buf, long n);
/* 1 if the file was a zone file and is now loaded */
static int load_file(const char *path) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  /* the largest zone files are under 4 KiB; read into the heap, freed when parsed */
  long cap = 4096, n = 0, r;
  unsigned char *buf = malloc(cap);
  while (buf && (r = read(fd, buf + n, cap - n)) > 0) {
    n += r;
    if (n == cap) { if (cap >= 1 << 20) break; unsigned char *nb = realloc(buf, cap * 2); if (!nb) { free(buf); buf = 0; break; } buf = nb; cap *= 2; }
  }
  close(fd);
  int ok = buf && load_buf(buf, n);
  free(buf);
  return ok;
}
static int load_buf(const unsigned char *buf, long n) {
  if (n < 44 || memcmp(buf, "TZif", 4)) return 0;
  const unsigned char *p = buf, *end = buf + n;
  int ver = buf[4], tsz = 4;
  for (int pass = 0; pass < 2; pass++) {
    if (end - p < 44 || memcmp(p, "TZif", 4)) return 0;
    long isut = be(p + 20, 4), isstd = be(p + 24, 4), leapc = be(p + 28, 4), timec = be(p + 32, 4), typec = be(p + 36, 4), charc = be(p + 40, 4);
    if (timec < 0 || typec < 1 || typec > 256 || charc < 0 || leapc < 0 || isut < 0 || isstd < 0) return 0;
    long size = timec * tsz + timec + typec * 6 + charc + leapc * (tsz + 4) + isstd + isut;
    p += 44;
    if (end - p < size) return 0;
    if (pass == 0 && ver >= '2') { p += size; tsz = 8; continue; } /* skip the 32-bit block */
    zone_free();
    Z.trans = malloc((timec ? timec : 1) * sizeof *Z.trans);
    Z.idx = malloc(timec ? timec : 1);
    Z.types = malloc(typec * sizeof *Z.types);
    Z.chars = malloc(charc + 1);
    if (!Z.trans || !Z.idx || !Z.types || !Z.chars) { zone_free(); return 0; }
    for (long i = 0; i < timec; i++) Z.trans[i] = be(p + i * tsz, tsz);
    p += timec * tsz;
    for (long i = 0; i < timec; i++) { Z.idx[i] = p[i]; if (p[i] >= typec) { zone_free(); return 0; } }
    p += timec;
    for (long i = 0; i < typec; i++, p += 6) {
      Z.types[i].off = (long)be(p, 4); Z.types[i].isdst = p[4]; Z.types[i].abbr = p[5] < charc ? p[5] : 0;
    }
    memcpy(Z.chars, p, charc); Z.chars[charc] = 0;
    p += charc + leapc * (tsz + 4) + isstd + isut;
    Z.ntrans = (int)timec; Z.ntypes = (int)typec; Z.nchars = (int)charc;
    /* the footer: a POSIX TZ string for times after the last transition */
    if (ver >= '2' && p < end && *p == '\n') {
      char foot[128];
      int k = 0;
      for (p++; p < end && *p != '\n' && k < 127; p++) foot[k++] = (char)*p;
      foot[k] = 0;
      if (k && parse_posix(foot, &Z.rule)) Z.has_rule = 1;
    }
    return 1;
  }
  return 0;
}

static void set_names(void) {
  if (Z.ntypes) {
    /* the names in use at the last transition, as glibc */
    int last = Z.ntrans ? Z.idx[Z.ntrans - 1] : 0;
    tzname[0] = tzname[1] = Z.chars + Z.types[last].abbr;
    timezone = -Z.types[last].off; daylight = 0;
    for (int i = 0; i < Z.ntypes; i++) {
      if (Z.types[i].isdst) { tzname[1] = Z.chars + Z.types[i].abbr; daylight = 1; }
      else if (!Z.types[last].isdst || i == 0) { tzname[0] = Z.chars + Z.types[i].abbr; timezone = -Z.types[i].off; }
    }
    if (!Z.types[last].isdst) { tzname[0] = Z.chars + Z.types[last].abbr; timezone = -Z.types[last].off; }
  }
  if (Z.has_rule) {
    tzname[0] = Z.rule.std; tzname[1] = Z.rule.has_dst ? Z.rule.dst : Z.rule.std;
    timezone = -Z.rule.std_off; daylight = Z.rule.has_dst;
  }
  if (!Z.ntypes && !Z.has_rule) { tzname[0] = tzname[1] = "UTC"; timezone = 0; daylight = 0; }
}

void tzset(void) {
  const char *tz = getenv("TZ");
  const char *key = tz ? tz : "\1";
  if (Z.loaded && Z.tzstr && !strcmp(Z.tzstr, key)) return;
  zone_free();
  free(Z.tzstr);
  Z.tzstr = strdup(key);
  Z.loaded = 1;
  if (!tz) load_file("/etc/localtime");
  else if (*tz) {
    const char *name = *tz == ':' ? tz + 1 : tz;
    char path[256];
    int ok = 0;
    if (*name == '/') ok = load_file(name);
    else if (*name && !strstr(name, "..") && strlen(name) < 200) {
      strcpy(path, "/usr/share/zoneinfo/");
      strcat(path, name);
      ok = load_file(path);
    }
    if (!ok && *tz != ':' && parse_posix(tz, &Z.rule)) Z.has_rule = 1;
    else if (!ok && *tz != ':') { /* not a valid string: UTC under the name it gave, as glibc */
      memset(&Z.rule, 0, sizeof Z.rule);
      int k = 0;
      while (k < 15 && ((tz[k] >= 'A' && tz[k] <= 'Z') || (tz[k] >= 'a' && tz[k] <= 'z'))) { Z.rule.std[k] = tz[k]; k++; }
      if (k < 3) strcpy(Z.rule.std, "UTC");
      Z.has_rule = 1;
    }
  }
  set_names();
}

/* offset (seconds east), dst flag and name at UTC time t; used by localtime and mktime */
void __tz_at(long long t, long *off, int *isdst, const char **name) {
  tzset();
  if (Z.ntypes && (!Z.has_rule || (Z.ntrans && t < Z.trans[Z.ntrans - 1]) || !Z.ntrans)) {
    int ty = 0;
    if (Z.ntrans && t >= Z.trans[0]) {
      int lo = 0, hi = Z.ntrans - 1; /* the last transition at or before t */
      while (lo < hi) { int mid = (lo + hi + 1) / 2; if (Z.trans[mid] <= t) lo = mid; else hi = mid - 1; }
      ty = Z.idx[lo];
    }
    if (!(Z.has_rule && Z.ntrans && t >= Z.trans[Z.ntrans - 1])) {
      *off = Z.types[ty].off; *isdst = Z.types[ty].isdst; *name = Z.chars + Z.types[ty].abbr;
      return;
    }
  }
  if (Z.has_rule) { rule_at(&Z.rule, t, off, isdst, name); return; }
  *off = 0; *isdst = 0; *name = "UTC";
}

/* The zone's offset with the given dst flag nearest to t, for mktime when tm_isdst
 * contradicts the zone. 1 if there is one. */
int __tz_alt(long long t, int dst, long *off) {
  tzset();
  if (Z.has_rule && (!Z.ntrans || t >= Z.trans[Z.ntrans - 1])) {
    if (!dst) { *off = Z.rule.std_off; return 1; }
    if (Z.rule.has_dst) { *off = Z.rule.dst_off; return 1; }
    return 0;
  }
  if (!Z.ntypes) return 0;
  int lo = 0; /* the last transition at or before t, then outward */
  while (lo + 1 < Z.ntrans && Z.trans[lo + 1] <= t) lo++;
  for (int k = 0; k < Z.ntrans; k++) {
    int i = lo - k, j = lo + k;
    if (i >= 0 && Z.types[Z.idx[i]].isdst == dst) { *off = Z.types[Z.idx[i]].off; return 1; }
    if (j < Z.ntrans && Z.types[Z.idx[j]].isdst == dst) { *off = Z.types[Z.idx[j]].off; return 1; }
  }
  for (int i = 0; i < Z.ntypes; i++) if (Z.types[i].isdst == dst) { *off = Z.types[i].off; return 1; }
  return 0;
}
