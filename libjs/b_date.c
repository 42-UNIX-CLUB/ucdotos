// SPDX-License-Identifier: GPL-2.0-or-later
/* Date. UC.OS has no time zones: local time is UTC. */
#include "jsi.h"
#include <math.h>
#include <stdio.h>
#include <time.h>

#define MS_DAY 86400000.0

double date_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)(ts.tv_nsec / 1000000);
}

/* days since 1970-01-01 for a proleptic Gregorian date (month 0-11, any range) */
static double days_from_civil(double y, double m, double d) {
  y += floor(m / 12);
  m = fmod(m, 12);
  if (m < 0) m += 12;
  double yy = m < 2 ? y - 1 : y;
  double era = floor(yy / 400);
  double yoe = yy - era * 400;
  double mp = fmod(m + 10, 12); /* March = 0 */
  double doy = floor((153 * mp + 2) / 5);
  double doe = yoe * 365 + floor(yoe / 4) - floor(yoe / 100) + doy;
  return era * 146097 + doe - 719468 + (d - 1);
}

static void civil_from_days(double z, double *y, int *m, int *d) {
  z += 719468;
  double era = floor(z / 146097);
  double doe = z - era * 146097;
  double yoe = floor((doe - floor(doe / 1460) + floor(doe / 36524) - floor(doe / 146096)) / 365);
  double doy = doe - (365 * yoe + floor(yoe / 4) - floor(yoe / 100));
  double mp = floor((5 * doy + 2) / 153);
  *d = (int)(doy - floor((153 * mp + 2) / 5) + 1);
  *m = (int)(mp < 10 ? mp + 2 : mp - 10);
  *y = yoe + era * 400 + (*m < 2 ? 1 : 0);
}

static double time_clip(double t) {
  if (!isfinite(t) || fabs(t) > 8.64e15) return NAN;
  return trunc(t) + 0.0;
}

static double make_time(double y, double mo, double d, double h, double mi, double s, double ms) {
  if (!isfinite(y) || !isfinite(mo) || !isfinite(d) || !isfinite(h) || !isfinite(mi) || !isfinite(s) || !isfinite(ms)) return NAN;
  double days = days_from_civil(trunc(y), trunc(mo), trunc(d));
  return days * MS_DAY + trunc(h) * 3600000.0 + trunc(mi) * 60000.0 + trunc(s) * 1000.0 + trunc(ms);
}

typedef struct { double y; int mo, d, h, mi, s, ms, wd; } dparts;

static void split_time(double t, dparts *p) {
  double days = floor(t / MS_DAY);
  double rem = t - days * MS_DAY;
  civil_from_days(days, &p->y, &p->mo, &p->d);
  p->h = (int)(rem / 3600000.0);
  p->mi = (int)(fmod(rem, 3600000.0) / 60000.0);
  p->s = (int)(fmod(rem, 60000.0) / 1000.0);
  p->ms = (int)fmod(rem, 1000.0);
  double wd = fmod(days + 4, 7);
  if (wd < 0) wd += 7;
  p->wd = (int)wd;
}

static const char *wdays[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

/* ---- parsing ---- */

static int digits(const char *s, int n, int *out) {
  int v = 0;
  for (int i = 0; i < n; i++) { if (s[i] < '0' || s[i] > '9') return 0; v = v * 10 + (s[i] - '0'); }
  *out = v;
  return 1;
}

static double parse_iso(const char *s) {
  int sign = 1, y, mo = 1, d = 1, h = 0, mi = 0, sec = 0, ms = 0;
  const char *p = s;
  if (*p == '+' || *p == '-') {
    sign = *p == '-' ? -1 : 1;
    p++;
    if (!digits(p, 6, &y)) return NAN;
    p += 6;
  } else { if (!digits(p, 4, &y)) return NAN; p += 4; }
  y *= sign;
  int date_only = 1;
  if (*p == '-') { p++; if (!digits(p, 2, &mo)) return NAN; p += 2;
    if (*p == '-') { p++; if (!digits(p, 2, &d)) return NAN; p += 2; } }
  int tz_given = 0; double off = 0;
  if (*p == 'T' || *p == 't' || *p == ' ') {
    date_only = 0;
    p++;
    if (!digits(p, 2, &h) || p[2] != ':' || !digits(p + 3, 2, &mi)) return NAN;
    p += 5;
    if (*p == ':') {
      p++;
      if (!digits(p, 2, &sec)) return NAN;
      p += 2;
      if (*p == '.' || *p == ',') {
        p++;
        int n = 0;
        ms = 0;
        while (*p >= '0' && *p <= '9') { if (n < 3) ms = ms * 10 + (*p - '0'); n++; p++; }
        if (!n) return NAN;
        while (n < 3) { ms *= 10; n++; }
      }
    }
    if (*p == 'Z' || *p == 'z') { tz_given = 1; p++; }
    else if (*p == '+' || *p == '-') {
      int sg = *p == '-' ? -1 : 1, oh, om;
      p++;
      if (!digits(p, 2, &oh)) return NAN;
      p += 2;
      if (*p == ':') p++;
      if (!digits(p, 2, &om)) return NAN;
      p += 2;
      off = sg * (oh * 60 + om);
      tz_given = 1;
    }
  }
  (void)date_only; (void)tz_given;
  if (*p) return NAN;
  if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 24 || mi > 59 || sec > 59 || (h == 24 && (mi || sec || ms))) return NAN;
  return make_time(y, mo - 1, d, h, mi, sec, ms) - off * 60000.0;
}

/* forms like "Tue Dec 01 2026 10:00:00 GMT+0000", "Tue, 01 Dec 2026 10:00:00 GMT", "December 1, 2026", "2026/12/01 10:00" */
static double parse_loose(const char *s) {
  int y = -1, mo = -1, d = -1, h = 0, mi = 0, sec = 0, nums[3], nn = 0;
  double off = 0;
  int pm = -1;
  const char *p = s;
  while (*p) {
    if ((*p | 32) >= 'a' && (*p | 32) <= 'z') {
      char w[16]; int n = 0;
      while ((*p | 32) >= 'a' && (*p | 32) <= 'z') { if (n < 15) w[n++] = *p | 32; p++; }
      w[n] = 0;
      if (n >= 3) for (int i = 0; i < 12; i++) if (w[0] == (months[i][0] | 32) && w[1] == months[i][1] && w[2] == months[i][2]) mo = i;
      if (!strcmp(w, "pm")) pm = 1;
      else if (!strcmp(w, "am")) pm = 0;
      continue;
    }
    if (*p >= '0' && *p <= '9') {
      int v = 0, n = 0;
      while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; n++; }
      if (*p == ':') {
        h = v; p++;
        mi = 0; while (*p >= '0' && *p <= '9') { mi = mi * 10 + (*p - '0'); p++; }
        if (*p == ':') { p++; sec = 0; while (*p >= '0' && *p <= '9') { sec = sec * 10 + (*p - '0'); p++; } }
        if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
        continue;
      }
      if (*p == '/' || *p == '-') {
        /* y/m/d or m/d/y */
        int a = v, b = 0, c = 0, nb = 0;
        p++;
        while (*p >= '0' && *p <= '9') { b = b * 10 + (*p - '0'); p++; }
        if (*p == '/' || *p == '-') { p++; while (*p >= '0' && *p <= '9') { c = c * 10 + (*p - '0'); p++; nb++; } }
        if (n == 4) { y = a; mo = b - 1; d = nb ? c : 1; }
        else { mo = a - 1; d = b; y = nb ? c : y; }
        continue;
      }
      if (nn < 3) nums[nn++] = v;
      if (n >= 3 && y < 0) y = v;
      continue;
    }
    if ((*p == '+' || *p == '-') && p > s && (p[-1] == 'T' || p[-1] == 'C' || p[-1] == ' ')) {
      int sg = *p == '-' ? -1 : 1, v = 0, n = 0;
      p++;
      while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; n++; }
      if (n == 4) off = sg * ((v / 100) * 60 + v % 100);
      else if (n <= 2) off = sg * v * 60;
      continue;
    }
    p++;
  }
  for (int i = 0; i < nn; i++) {
    if (nums[i] == y) continue;
    if (d < 0 && nums[i] <= 31) d = nums[i];
    else if (y < 0) y = nums[i];
  }
  if (y < 0 || mo < 0) return NAN;
  if (d < 0) d = 1;
  if (y < 100 && y >= 0) y += y < 50 ? 2000 : 1900;
  if (pm == 1 && h < 12) h += 12;
  if (pm == 0 && h == 12) h = 0;
  return make_time(y, mo, d, h, mi, sec, 0) - off * 60000.0;
}

static double parse_date(js_rt *rt, jstr *str) {
  char buf[128];
  str = str_flat(rt, str);
  uint32_t n = 0, i = 0;
  while (i < str->len && (str->p[i] == ' ' || str->p[i] == '\t')) i++;
  for (; i < str->len && n < sizeof buf - 1; i++) buf[n++] = str->p[i] < 128 ? (char)str->p[i] : ' ';
  while (n && buf[n - 1] == ' ') n--;
  buf[n] = 0;
  double t = parse_iso(buf);
  if (t != t) t = parse_loose(buf);
  return time_clip(t);
}

/* ---- methods ---- */

static int this_time(js_rt *rt, jsval t, double *out) {
  if (!V_ISOBJ(t) || O(t)->cls != JC_DATE) return THROW_TYPE("this is not a Date object.");
  *out = v_num(O(t)->u.prim.v);
  return 0;
}

NATIVE(date_ctor) {
  double t;
  if (rt->new_target == V_UNDEF) {
    t = date_now();
    dparts p; split_time(t, &p);
    char buf[96];
    snprintf(buf, sizeof buf, "%s %s %02d %04.0f %02d:%02d:%02d GMT+0000 (Coordinated Universal Time)", wdays[p.wd], months[p.mo], p.d, p.y, p.h, p.mi, p.s);
    *ret = V_STR(str_cstr(rt, buf));
    return 0;
  }
  jsval nt = rt->new_target;
  if (argc == 0) t = date_now();
  else if (argc == 1) {
    jsval v = argv[0];
    if (V_ISOBJ(v) && O(v)->cls == JC_DATE) t = v_num(O(v)->u.prim.v);
    else {
      jsval p;
      if (to_primitive(rt, v, 0, &p) < 0) return -1;
      if (V_ISSTR(p)) t = parse_date(rt, S(p));
      else { if (to_number(rt, p, &t) < 0) return -1; t = time_clip(t); }
    }
  } else {
    double f[7] = { 0, 0, 1, 0, 0, 0, 0 };
    for (int i = 0; i < 7 && i < argc; i++) if (to_number(rt, argv[i], &f[i]) < 0) return -1;
    if (isfinite(f[0])) { double yi = trunc(f[0]); if (yi >= 0 && yi <= 99) f[0] = 1900 + yi; }
    t = time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6]));
  }
  jobj *o = obj_create_from_ctor(rt, nt, rt->date_proto, JC_DATE);
  if (!o) return -1;
  o->u.prim.v = V_NUM(t);
  *ret = V_OBJ(o);
  return 0;
}

NATIVE(date_now_fn) { *ret = V_NUM(date_now()); return 0; }
NATIVE(date_parse) { jstr *s = to_string(rt, A(0)); if (!s) return -1; *ret = V_NUM(parse_date(rt, s)); return 0; }
NATIVE(date_utc) {
  double f[7] = { NAN, 0, 1, 0, 0, 0, 0 };
  for (int i = 0; i < 7 && i < argc; i++) if (to_number(rt, argv[i], &f[i]) < 0) return -1;
  if (isfinite(f[0])) { double yi = trunc(f[0]); if (yi >= 0 && yi <= 99) f[0] = 1900 + yi; }
  *ret = V_NUM(time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6])));
  return 0;
}

enum { G_TIME, G_YEAR, G_MONTH, G_DATE, G_DAY, G_HOURS, G_MINUTES, G_SECONDS, G_MS, G_TZ, G_YEAR2 };
NATIVE(date_get) {
  double t;
  if (this_time(rt, this_, &t) < 0) return -1;
  int which = (int)(intptr_t)data;
  if (t != t) { *ret = V_NUM(NAN); return 0; }
  dparts p; split_time(t, &p);
  double r;
  switch (which) {
  case G_TIME: r = t; break;
  case G_YEAR: r = p.y; break;
  case G_YEAR2: r = p.y - 1900; break;
  case G_MONTH: r = p.mo; break;
  case G_DATE: r = p.d; break;
  case G_DAY: r = p.wd; break;
  case G_HOURS: r = p.h; break;
  case G_MINUTES: r = p.mi; break;
  case G_SECONDS: r = p.s; break;
  case G_MS: r = p.ms; break;
  default: r = 0;
  }
  *ret = V_NUM(r);
  return 0;
}

/* setters: data is the first field (G_MS .. G_YEAR); arguments fill that field and the following smaller ones */
NATIVE(date_set) {
  double t;
  if (this_time(rt, this_, &t) < 0) return -1;
  int which = (int)(intptr_t)data;
  if (which == G_TIME) {
    double v;
    if (to_number(rt, A(0), &v) < 0) return -1;
    t = time_clip(v);
    O(this_)->u.prim.v = V_NUM(t);
    *ret = V_NUM(t);
    return 0;
  }
  double a[4];
  int n = argc < 4 ? argc : 4;
  for (int i = 0; i < n; i++) if (to_number(rt, argv[i], &a[i]) < 0) return -1;
  if (!n) { a[0] = NAN; n = 1; }
  if (t != t) { if (which != G_YEAR) { *ret = V_NUM(NAN); return 0; } t = 0; }
  dparts p; split_time(t, &p);
  double f[7] = { p.y, p.mo, p.d, p.h, p.mi, p.s, p.ms };
  int start;
  switch (which) {
  case G_YEAR: start = 0; if (n > 3) n = 3; break;
  case G_MONTH: start = 1; if (n > 2) n = 2; break;
  case G_DATE: start = 2; n = 1; break;
  case G_HOURS: start = 3; break;
  case G_MINUTES: start = 4; if (n > 3) n = 3; break;
  case G_SECONDS: start = 5; if (n > 2) n = 2; break;
  default: start = 6; n = 1;
  }
  for (int i = 0; i < n; i++) f[start + i] = a[i];
  t = time_clip(make_time(f[0], f[1], f[2], f[3], f[4], f[5], f[6]));
  O(this_)->u.prim.v = V_NUM(t);
  *ret = V_NUM(t);
  return 0;
}

static int fmt(js_rt *rt, jsval this_, int kind, jsval *ret) {
  double t;
  if (this_time(rt, this_, &t) < 0) return -1;
  char buf[128];
  if (t != t) {
    if (kind == 0) return THROW_RANGE("Invalid time value");
    *ret = V_STR(str_cstr(rt, "Invalid Date"));
    return 0;
  }
  dparts p; split_time(t, &p);
  char ys[16];
  if (p.y >= 0 && p.y <= 9999) snprintf(ys, sizeof ys, "%04.0f", p.y);
  else snprintf(ys, sizeof ys, "%c%06.0f", p.y < 0 ? '-' : '+', fabs(p.y));
  int hr12 = p.h % 12 == 0 ? 12 : p.h % 12;
  switch (kind) {
  case 0: snprintf(buf, sizeof buf, "%s-%02d-%02dT%02d:%02d:%02d.%03dZ", ys, p.mo + 1, p.d, p.h, p.mi, p.s, p.ms); break;
  case 1: snprintf(buf, sizeof buf, "%s %s %02d %04.0f %02d:%02d:%02d GMT+0000 (Coordinated Universal Time)", wdays[p.wd], months[p.mo], p.d, p.y, p.h, p.mi, p.s); break;
  case 2: snprintf(buf, sizeof buf, "%s %s %02d %04.0f", wdays[p.wd], months[p.mo], p.d, p.y); break;
  case 3: snprintf(buf, sizeof buf, "%02d:%02d:%02d GMT+0000 (Coordinated Universal Time)", p.h, p.mi, p.s); break;
  case 4: snprintf(buf, sizeof buf, "%s, %02d %s %04.0f %02d:%02d:%02d GMT", wdays[p.wd], p.d, months[p.mo], p.y, p.h, p.mi, p.s); break;
  case 5: snprintf(buf, sizeof buf, "%d/%d/%.0f", p.mo + 1, p.d, p.y); break;
  case 6: snprintf(buf, sizeof buf, "%d:%02d:%02d %s", hr12, p.mi, p.s, p.h < 12 ? "AM" : "PM"); break;
  default: snprintf(buf, sizeof buf, "%d/%d/%.0f, %d:%02d:%02d %s", p.mo + 1, p.d, p.y, hr12, p.mi, p.s, p.h < 12 ? "AM" : "PM"); break;
  }
  *ret = V_STR(str_cstr(rt, buf));
  return 0;
}
NATIVE(date_fmt) { return fmt(rt, this_, (int)(intptr_t)data, ret); }

NATIVE(date_to_json) {
  jsval tv;
  if (to_primitive(rt, this_, 1, &tv) < 0) return -1;
  if (V_ISNUM(tv) && !isfinite(v_num(tv))) { *ret = V_NULL; return 0; }
  return call_method(rt, this_, atom_cstr(rt, "toISOString"), 0, NULL, ret);
}

NATIVE(date_to_primitive) {
  if (!V_ISOBJ(this_)) return THROW_TYPE("Date.prototype[Symbol.toPrimitive] called on non-object");
  jstr *h = V_ISSTR(A(0)) ? S(A(0)) : NULL;
  if (!h) return THROW_TYPE("Invalid hint");
  int as_num = str_eq_ascii(rt, h, "number");
  if (!as_num && !str_eq_ascii(rt, h, "string") && !str_eq_ascii(rt, h, "default")) return THROW_TYPE("Invalid hint");
  jatom order[2] = { as_num ? rt->a_valueOf : rt->a_toString, as_num ? rt->a_toString : rt->a_valueOf };
  for (int i = 0; i < 2; i++) {
    jsval f, r;
    if (get_prop(rt, this_, order[i], &f) < 0) return -1;
    if (obj_is_callable(f)) {
      if (vm_call(rt, f, this_, 0, NULL, &r) < 0) return -1;
      if (!V_ISOBJ(r)) { *ret = r; return 0; }
    }
  }
  return THROW_TYPE("Cannot convert object to primitive value");
}

void init_date(js_rt *rt) {
  jobj *dp = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  rt->date_proto = dp;
  jobj *c = ctor_new(rt, "Date", 7, date_ctor, dp);
  define_native(rt, c, "now", date_now_fn, 0);
  define_native(rt, c, "parse", date_parse, 1);
  define_native(rt, c, "UTC", date_utc, 7);
  static const struct { const char *n; int w; } getters[] = {
    { "getTime", G_TIME }, { "valueOf", G_TIME }, { "getFullYear", G_YEAR }, { "getUTCFullYear", G_YEAR }, { "getYear", G_YEAR2 },
    { "getMonth", G_MONTH }, { "getUTCMonth", G_MONTH }, { "getDate", G_DATE }, { "getUTCDate", G_DATE },
    { "getDay", G_DAY }, { "getUTCDay", G_DAY }, { "getHours", G_HOURS }, { "getUTCHours", G_HOURS },
    { "getMinutes", G_MINUTES }, { "getUTCMinutes", G_MINUTES }, { "getSeconds", G_SECONDS }, { "getUTCSeconds", G_SECONDS },
    { "getMilliseconds", G_MS }, { "getUTCMilliseconds", G_MS }, { "getTimezoneOffset", G_TZ },
  };
  for (size_t i = 0; i < sizeof getters / sizeof *getters; i++)
    obj_def(rt, dp, atom_cstr(rt, getters[i].n), V_OBJ(native_new(rt, getters[i].n, 0, date_get, (void *)(intptr_t)getters[i].w)), P_HIDDEN);
  static const struct { const char *n; int w, a; } setters[] = {
    { "setTime", G_TIME, 1 }, { "setFullYear", G_YEAR, 3 }, { "setUTCFullYear", G_YEAR, 3 }, { "setMonth", G_MONTH, 2 },
    { "setUTCMonth", G_MONTH, 2 }, { "setDate", G_DATE, 1 }, { "setUTCDate", G_DATE, 1 }, { "setHours", G_HOURS, 4 },
    { "setUTCHours", G_HOURS, 4 }, { "setMinutes", G_MINUTES, 3 }, { "setUTCMinutes", G_MINUTES, 3 },
    { "setSeconds", G_SECONDS, 2 }, { "setUTCSeconds", G_SECONDS, 2 }, { "setMilliseconds", G_MS, 1 }, { "setUTCMilliseconds", G_MS, 1 },
  };
  for (size_t i = 0; i < sizeof setters / sizeof *setters; i++)
    obj_def(rt, dp, atom_cstr(rt, setters[i].n), V_OBJ(native_new(rt, setters[i].n, setters[i].a, date_set, (void *)(intptr_t)setters[i].w)), P_HIDDEN);
  static const struct { const char *n; int k; } fmts[] = {
    { "toISOString", 0 }, { "toString", 1 }, { "toDateString", 2 }, { "toTimeString", 3 }, { "toUTCString", 4 }, { "toGMTString", 4 },
    { "toLocaleDateString", 5 }, { "toLocaleTimeString", 6 }, { "toLocaleString", 7 },
  };
  for (size_t i = 0; i < sizeof fmts / sizeof *fmts; i++)
    obj_def(rt, dp, atom_cstr(rt, fmts[i].n), V_OBJ(native_new(rt, fmts[i].n, 0, date_fmt, (void *)(intptr_t)fmts[i].k)), P_HIDDEN);
  define_native(rt, dp, "toJSON", date_to_json, 1);
  jobj *tp = native_new(rt, "[Symbol.toPrimitive]", 1, date_to_primitive, NULL);
  obj_def(rt, dp, &rt->s_toPrimitive->h, V_OBJ(tp), P_C);
  define_val(rt, rt->global, "Date", V_OBJ(c), P_HIDDEN);
}
