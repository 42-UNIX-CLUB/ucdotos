// SPDX-License-Identifier: GPL-2.0-or-later
/* Global functions (parseInt, URI coding, eval...) and console. */
#include "jsi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static int is_space16(uint16_t c) {
  return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xa0 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

NATIVE(g_parse_int) {
  jstr *s = to_string(rt, A(0));
  if (!s) return -1;
  s = str_flat(rt, s);
  int32_t radix;
  if (to_int32(rt, A(1), &radix) < 0) return -1;
  uint32_t i = 0, n = s->len;
  while (i < n && is_space16(s->p[i])) i++;
  int neg = 0;
  if (i < n && (s->p[i] == '+' || s->p[i] == '-')) neg = s->p[i++] == '-';
  int strip = 1;
  if (radix) { if (radix < 2 || radix > 36) { *ret = V_NUM(NAN); return 0; } if (radix != 16) strip = 0; }
  else radix = 10;
  if (strip && i + 1 < n && s->p[i] == '0' && (s->p[i + 1] | 32) == 'x') { i += 2; radix = 16; }
  double v = 0; int any = 0;
  uint32_t start = i;
  for (; i < n; i++) {
    int c = s->p[i], d;
    if (c >= '0' && c <= '9') d = c - '0';
    else if ((c | 32) >= 'a' && (c | 32) <= 'z') d = (c | 32) - 'a' + 10;
    else break;
    if (d >= radix) break;
    v = v * radix + d; any = 1;
  }
  if (!any) { *ret = V_NUM(NAN); return 0; }
  if (radix == 10 && i - start > 15) {
    /* exact decimal for long inputs */
    char buf[400]; uint32_t k = 0;
    for (uint32_t j = start; j < i && k < sizeof buf - 1; j++) buf[k++] = (char)s->p[j];
    buf[k] = 0;
    v = js_strtod(buf, NULL);
  }
  *ret = V_NUM(neg ? -v : v);
  return 0;
}

NATIVE(g_parse_float) {
  jstr *s = to_string(rt, A(0));
  if (!s) return -1;
  s = str_flat(rt, s);
  uint32_t i = 0, n = s->len;
  while (i < n && is_space16(s->p[i])) i++;
  char buf[512]; uint32_t k = 0;
  for (uint32_t j = i; j < n && k < sizeof buf - 1 && s->p[j] < 128; j++) buf[k++] = (char)s->p[j];
  buf[k] = 0;
  const char *q = buf;
  int neg = 0;
  if (*q == '+' || *q == '-') neg = *q++ == '-';
  if (!strncmp(q, "Infinity", 8)) { *ret = V_NUM(neg ? -INFINITY : INFINITY); return 0; }
  const char *end;
  double v = js_strtod(buf, &end);
  if (end == buf) v = NAN;
  *ret = V_NUM(v);
  return 0;
}

NATIVE(g_is_nan) { double d; if (to_number(rt, A(0), &d) < 0) return -1; *ret = V_BOOL(d != d); return 0; }
NATIVE(g_is_finite) { double d; if (to_number(rt, A(0), &d) < 0) return -1; *ret = V_BOOL(isfinite(d)); return 0; }

static int uri_encode(js_rt *rt, jsval v, const char *keep, jsval *ret) {
  jstr *s = to_string(rt, v);
  if (!s) return -1;
  s = str_flat(rt, s);
  sb b; sb_init(&b);
  for (uint32_t i = 0; i < s->len; i++) {
    uint32_t c = s->p[i];
    if (c < 128 && (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || strchr(keep, (int)c))) { sb_unit(&b, c); continue; }
    if (c >= 0xdc00 && c <= 0xdfff) { sb_free(&b); return throw_err(rt, E_URI, "URI malformed"); }
    if (c >= 0xd800 && c <= 0xdbff) {
      if (i + 1 >= s->len || s->p[i + 1] < 0xdc00 || s->p[i + 1] > 0xdfff) { sb_free(&b); return throw_err(rt, E_URI, "URI malformed"); }
      c = 0x10000 + ((c - 0xd800) << 10) + (s->p[++i] - 0xdc00);
    }
    unsigned char u[4]; int n;
    if (c < 0x80) { u[0] = c; n = 1; }
    else if (c < 0x800) { u[0] = 0xc0 | (c >> 6); u[1] = 0x80 | (c & 0x3f); n = 2; }
    else if (c < 0x10000) { u[0] = 0xe0 | (c >> 12); u[1] = 0x80 | ((c >> 6) & 0x3f); u[2] = 0x80 | (c & 0x3f); n = 3; }
    else { u[0] = 0xf0 | (c >> 18); u[1] = 0x80 | ((c >> 12) & 0x3f); u[2] = 0x80 | ((c >> 6) & 0x3f); u[3] = 0x80 | (c & 0x3f); n = 4; }
    for (int k = 0; k < n; k++) { char h[4]; snprintf(h, sizeof h, "%%%02X", u[k]); sb_ascii(&b, h); }
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

static int hexd(int c) { if (c >= '0' && c <= '9') return c - '0'; c |= 32; if (c >= 'a' && c <= 'f') return c - 'a' + 10; return -1; }

static int uri_decode(js_rt *rt, jsval v, const char *reserved, jsval *ret) {
  jstr *s = to_string(rt, v);
  if (!s) return -1;
  s = str_flat(rt, s);
  sb b; sb_init(&b);
  for (uint32_t i = 0; i < s->len; i++) {
    uint16_t c = s->p[i];
    if (c != '%') { sb_unit(&b, c); continue; }
    if (i + 2 >= s->len || hexd(s->p[i + 1]) < 0 || hexd(s->p[i + 2]) < 0) goto bad;
    unsigned u = hexd(s->p[i + 1]) * 16 + hexd(s->p[i + 2]);
    if (u < 0x80) {
      if (strchr(reserved, (int)u) && u) { sb_u16(&b, s->p + i, 3); }
      else sb_unit(&b, u);
      i += 2;
      continue;
    }
    int n = (u & 0xe0) == 0xc0 ? 2 : (u & 0xf0) == 0xe0 ? 3 : (u & 0xf8) == 0xf0 ? 4 : 0;
    if (!n) goto bad;
    uint32_t cp = n == 2 ? u & 0x1f : n == 3 ? u & 0x0f : u & 0x07;
    uint32_t j = i + 3;
    for (int k = 1; k < n; k++, j += 3) {
      if (j + 2 >= s->len + 0 || s->p[j] != '%' || hexd(s->p[j + 1]) < 0 || hexd(s->p[j + 2]) < 0) goto bad;
      unsigned d = hexd(s->p[j + 1]) * 16 + hexd(s->p[j + 2]);
      if ((d & 0xc0) != 0x80) goto bad;
      cp = (cp << 6) | (d & 0x3f);
    }
    if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) goto bad;
    sb_putc(&b, cp);
    i = j - 1;
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
bad:
  sb_free(&b);
  return throw_err(rt, E_URI, "URI malformed");
}

NATIVE(g_encode_uri_component) { return uri_encode(rt, A(0), "-_.!~*'()", ret); }
NATIVE(g_encode_uri) { return uri_encode(rt, A(0), "-_.!~*'();/?:@&=+$,#", ret); }
NATIVE(g_decode_uri_component) { return uri_decode(rt, A(0), "", ret); }
NATIVE(g_decode_uri) { return uri_decode(rt, A(0), ";/?:@&=+$,#", ret); }

NATIVE(g_eval) {
  /* indirect eval: global scope */
  if (!V_ISSTR(A(0))) { *ret = A(0); return 0; }
  size_t n;
  char *u = str_to_utf8(rt, S(A(0)), &n);
  char err[256]; int line;
  funcbc *fb = js_compile(rt, u, n, "<eval>", 0, err, sizeof err, &line);
  free(u);
  if (!fb) return throw_err(rt, E_SYNTAX, "%s", err);
  tmp_push(rt, V_P(fb));
  int r = vm_run_top(rt, fb, ret);
  tmp_pop(rt, 1);
  return r;
}

NATIVE(g_queue_microtask) {
  if (!obj_is_callable(A(0))) return THROW_TYPE("queueMicrotask requires a function");
  enqueue_job(rt, JOB_CALL, A(0), V_UNDEF, V_UNDEF, V_UNDEF);
  return 0;
}

/* ---- console ---- */

static void inspect(js_rt *rt, sb *b, jsval v, int depth, jobj **seen, int nseen, int top);

static void inspect_key(js_rt *rt, sb *b, jsval k) {
  if (V_ISSYM(k)) { sb_unit(b, '['); inspect(rt, b, k, 0, NULL, 0, 1); sb_unit(b, ']'); return; }
  jstr *s = str_flat(rt, S(k));
  int ident = s->len > 0;
  for (uint32_t i = 0; i < s->len; i++) {
    uint16_t c = s->p[i];
    if (!(((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_' || c == '$' || (i && c >= '0' && c <= '9'))) ident = 0;
  }
  if (ident) sb_str(rt, b, s);
  else { sb_unit(b, '\''); sb_str(rt, b, s); sb_unit(b, '\''); }
}

static void inspect_props(js_rt *rt, sb *b, jobj *o, int depth, jobj **seen, int nseen, int *count, int skip_index) {
  shape *s = o->sh;
  for (uint32_t i = 0; i < s->n; i++) {
    if (!(s->props[i].attrs & P_E)) continue;
    jatom k = s->props[i].key; uint32_t ix;
    if (skip_index && !ATOM_ISSYM(k) && str_is_index(rt, ATOM_STR(k), &ix)) continue;
    if ((*count)++) sb_ascii(b, ", ");
    if (*count > 100) { sb_ascii(b, "..."); return; }
    inspect_key(rt, b, atom_val(k));
    sb_ascii(b, ": ");
    if (s->props[i].attrs & P_ACC) sb_ascii(b, "[Getter/Setter]");
    else inspect(rt, b, o->slots[i], depth + 1, seen, nseen, 0);
  }
}

static jstr *ctor_name(js_rt *rt, jobj *o) {
  jobj *p = obj_proto(o);
  if (!p) return NULL;
  int i = shape_find(p->sh, rt->a_constructor);
  if (i < 0 || (p->sh->props[i].attrs & P_ACC) || !V_ISOBJ(p->slots[i])) return NULL;
  jsval n = func_name(rt, O(p->slots[i]));
  return V_ISSTR(n) && S(n)->len ? S(n) : NULL;
}

static void inspect(js_rt *rt, sb *b, jsval v, int depth, jobj **seen, int nseen, int top) {
  if (V_ISSTR(v)) {
    if (top) { sb_str(rt, b, S(v)); return; }
    sb_unit(b, '\''); sb_str(rt, b, S(v)); sb_unit(b, '\'');
    return;
  }
  if (V_ISNUM(v)) {
    double d = v_num(v);
    if (d == 0 && signbit(d)) { sb_ascii(b, "-0"); return; }
    sb_str(rt, b, num_to_str(rt, d));
    return;
  }
  if (V_ISSYM(v)) {
    jsym *s = V_PTR(v);
    sb_ascii(b, "Symbol(");
    if (s->desc) sb_str(rt, b, s->desc);
    sb_unit(b, ')');
    return;
  }
  if (!V_ISOBJ(v)) { sb_str(rt, b, to_string(rt, v)); return; }
  jobj *o = O(v);
  for (int i = 0; i < nseen; i++) if (seen[i] == o) { sb_ascii(b, "[Circular]"); return; }
  jobj *seen2[16];
  if (nseen < 16) { if (nseen) memcpy(seen2, seen, nseen * sizeof(jobj *)); seen2[nseen++] = o; }
  else { sb_ascii(b, "[Object]"); return; }
  switch (o->cls) {
  case JC_FUNCTION: case JC_NATIVE: case JC_BOUND: {
    jsval n = func_name(rt, o);
    int is_class = o->cls == JC_FUNCTION && (o->u.fn.fb->flags & FB_CLASSCTOR);
    sb_ascii(b, is_class ? "[class " : "[Function");
    if (V_ISSTR(n) && S(n)->len) { if (!is_class) sb_ascii(b, ": "); sb_str(rt, b, S(n)); }
    else if (!is_class) sb_ascii(b, " (anonymous)"); else sb_ascii(b, "(anonymous)");
    sb_unit(b, ']');
    return;
  }
  case JC_ERROR: {
    int i = shape_find(o->sh, rt->a_stack);
    if (i >= 0 && V_ISSTR(o->slots[i])) { sb_str(rt, b, S(o->slots[i])); return; }
    jsval m = V_UNDEF;
    get_prop(rt, v, rt->a_message, &m);
    rt->has_exc = 0;
    sb_ascii(b, "Error");
    if (V_ISSTR(m)) { sb_ascii(b, ": "); sb_str(rt, b, S(m)); }
    return;
  }
  case JC_DATE: case JC_REGEXP: {
    jsval r;
    int pend = rt->has_exc; jsval pe = rt->exc;
    if (call_method(rt, v, o->cls == JC_DATE ? atom_cstr(rt, "toISOString") : rt->a_toString, 0, NULL, &r) == 0 && V_ISSTR(r)) sb_str(rt, b, S(r));
    else sb_ascii(b, o->cls == JC_DATE ? "Invalid Date" : "/regexp/");
    rt->has_exc = pend; rt->exc = pe;
    return;
  }
  case JC_BOOLEAN: case JC_NUMBER: case JC_STRING: case JC_SYMBOL:
    sb_ascii(b, o->cls == JC_BOOLEAN ? "[Boolean: " : o->cls == JC_NUMBER ? "[Number: " : o->cls == JC_STRING ? "[String: " : "[Symbol: ");
    inspect(rt, b, o->u.prim.v, depth + 1, seen2, nseen, 0);
    sb_unit(b, ']');
    return;
  case JC_PROMISE:
    sb_ascii(b, "Promise { ");
    if (o->u.pr.state == 0) sb_ascii(b, "<pending>");
    else { if (o->u.pr.state == 2) sb_ascii(b, "<rejected> "); inspect(rt, b, o->u.pr.value, depth + 1, seen2, nseen, 0); }
    sb_ascii(b, " }");
    return;
  case JC_MAP: case JC_SET: {
    jmap *m = o->u.map;
    char buf[48];
    snprintf(buf, sizeof buf, "%s(%u) {", o->cls == JC_MAP ? "Map" : "Set", m ? m->live : 0);
    sb_ascii(b, buf);
    if (depth > 2) { sb_ascii(b, " ... }"); return; }
    int cnt = 0;
    for (uint32_t i = 0; m && i < m->n; i++) {
      if (m->dead[i]) continue;
      sb_ascii(b, cnt++ ? ", " : " ");
      inspect(rt, b, m->k[i], depth + 1, seen2, nseen, 0);
      if (o->cls == JC_MAP) { sb_ascii(b, " => "); inspect(rt, b, m->v[i], depth + 1, seen2, nseen, 0); }
    }
    sb_ascii(b, cnt ? " }" : "}");
    return;
  }
  case JC_ARRAY: case JC_ARGUMENTS: {
    if (depth > 2) { sb_ascii(b, "[Array]"); return; }
    uint32_t n = o->u.arr.len;
    if (!n && !o->sh->n) { sb_ascii(b, "[]"); return; }
    sb_ascii(b, "[ ");
    int cnt = 0, holes = 0;
    for (uint32_t i = 0; i < n; i++) {
      if (cnt >= 100) { char buf[48]; snprintf(buf, sizeof buf, ", ... %u more items", n - i); sb_ascii(b, buf); break; }
      jsval e = i < o->u.arr.dlen ? o->u.arr.v[i] : V_HOLE;
      if (e == V_HOLE && (o->of & OF_SPARSE)) { int k = shape_find(o->sh, atom_index(rt, i)); if (k >= 0) e = o->slots[k]; }
      if (e == V_HOLE) { holes++; continue; }
      if (holes) { char buf[48]; snprintf(buf, sizeof buf, "%s<%d empty item%s>", cnt ? ", " : "", holes, holes > 1 ? "s" : ""); sb_ascii(b, buf); cnt++; holes = 0; }
      if (cnt++) sb_ascii(b, ", ");
      inspect(rt, b, e, depth + 1, seen2, nseen, 0);
    }
    if (holes) { char buf[48]; snprintf(buf, sizeof buf, "%s<%d empty item%s>", cnt ? ", " : "", holes, holes > 1 ? "s" : ""); sb_ascii(b, buf); cnt++; }
    if (o->cls == JC_ARRAY) inspect_props(rt, b, o, depth, seen2, nseen, &cnt, 1);
    sb_ascii(b, " ]");
    return;
  }
  default: break;
  }
  jstr *cn = ctor_name(rt, o);
  int plain = !cn || str_eq_ascii(rt, cn, "Object");
  if (depth > 2) { sb_unit(b, '['); if (plain) sb_ascii(b, "Object"); else sb_str(rt, b, cn); sb_unit(b, ']'); return; }
  if (!obj_proto(o)) sb_ascii(b, "[Object: null prototype] ");
  else if (!plain) { sb_str(rt, b, cn); sb_unit(b, ' '); }
  int cnt = 0;
  sb_unit(b, '{');
  size_t mark = b->n;
  sb_unit(b, ' ');
  inspect_props(rt, b, o, depth, seen2, nseen, &cnt, 0);
  if (!cnt) { b->n = mark; sb_unit(b, '}'); }
  else sb_ascii(b, " }");
}

int format_values(js_rt *rt, int argc, const jsval *argv, jstr **out) {
  sb b; sb_init(&b);
  int i = 0;
  if (argc && V_ISSTR(argv[0])) {
    jstr *f = str_flat(rt, S(argv[0]));
    int a = 1;
    for (uint32_t k = 0; k < f->len; k++) {
      uint16_t c = f->p[k];
      if (c == '%' && k + 1 < f->len) {
        uint16_t d = f->p[k + 1];
        if (d == '%') { sb_unit(&b, '%'); k++; continue; }
        if ((d == 's' || d == 'd' || d == 'i' || d == 'f' || d == 'o' || d == 'O' || d == 'j' || d == 'c') && a < argc) {
          jsval v = argv[a++];
          k++;
          if (d == 'c') continue;
          if (d == 's') { if (V_ISSTR(v)) sb_str(rt, &b, S(v)); else inspect(rt, &b, v, 1, NULL, 0, 1); }
          else if (d == 'd' || d == 'i' || d == 'f') {
            double x;
            if (to_number(rt, v, &x) < 0) { rt->has_exc = 0; x = NAN; }
            if (d != 'f' && isfinite(x)) x = trunc(x);
            sb_str(rt, &b, num_to_str(rt, x));
          } else inspect(rt, &b, v, 0, NULL, 0, 0);
          continue;
        }
      }
      sb_unit(&b, c);
    }
    i = a;
    if (i < argc) sb_unit(&b, ' ');
  }
  for (; i < argc; i++) {
    inspect(rt, &b, argv[i], 0, NULL, 0, 1);
    if (i + 1 < argc) sb_unit(&b, ' ');
  }
  *out = sb_done(rt, &b);
  return 0;
}

static int console_out(js_rt *rt, int level, int argc, const jsval *argv, const char *prefix) {
  jstr *s;
  format_values(rt, argc, argv, &s);
  if (prefix) s = str_concat(rt, str_cstr(rt, prefix), s);
  size_t n;
  char *u = str_to_utf8(rt, s, &n);
  if (u) { js_print(rt, level, u, n); free(u); }
  return 0;
}

NATIVE(console_log) { (void)ret; return console_out(rt, (int)(intptr_t)data, argc, argv, NULL); }
NATIVE(console_assert) {
  if (to_bool(A(0))) return 0;
  return console_out(rt, 2, argc > 1 ? argc - 1 : 0, argv + 1, "Assertion failed: ");
}

NATIVE(perf_now) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  *ret = V_NUM((double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6);
  return 0;
}

void init_global(js_rt *rt) {
  jobj *g = rt->global;
  define_val(rt, g, "globalThis", V_OBJ(g), P_HIDDEN);
  define_val(rt, g, "NaN", V_NUM(NAN), 0);
  define_val(rt, g, "Infinity", V_NUM(INFINITY), 0);
  define_val(rt, g, "undefined", V_UNDEF, 0);
  define_native(rt, g, "parseInt", g_parse_int, 2);
  define_native(rt, g, "parseFloat", g_parse_float, 1);
  define_native(rt, g, "isNaN", g_is_nan, 1);
  define_native(rt, g, "isFinite", g_is_finite, 1);
  define_native(rt, g, "encodeURIComponent", g_encode_uri_component, 1);
  define_native(rt, g, "encodeURI", g_encode_uri, 1);
  define_native(rt, g, "decodeURIComponent", g_decode_uri_component, 1);
  define_native(rt, g, "decodeURI", g_decode_uri, 1);
  define_native(rt, g, "eval", g_eval, 1);
  define_native(rt, g, "queueMicrotask", g_queue_microtask, 1);
  /* Number.parseInt and parseFloat are the same functions */
  jsval nc;
  if (!get_prop(rt, V_OBJ(g), atom_cstr(rt, "Number"), &nc) && V_ISOBJ(nc)) {
    jsval f;
    get_prop(rt, V_OBJ(g), atom_cstr(rt, "parseInt"), &f); define_val(rt, O(nc), "parseInt", f, P_HIDDEN);
    get_prop(rt, V_OBJ(g), atom_cstr(rt, "parseFloat"), &f); define_val(rt, O(nc), "parseFloat", f, P_HIDDEN);
  }
  jobj *con = obj_new(rt);
  static const struct { const char *n; int level; } fns[] = { { "log", 0 }, { "info", 0 }, { "debug", 0 }, { "trace", 0 }, { "warn", 1 }, { "error", 2 } };
  for (size_t i = 0; i < sizeof fns / sizeof *fns; i++) {
    jobj *f = native_new(rt, fns[i].n, 0, console_log, (void *)(intptr_t)fns[i].level);
    define_val(rt, con, fns[i].n, V_OBJ(f), P_DEFAULT);
  }
  define_native(rt, con, "assert", console_assert, 0);
  define_val(rt, g, "console", V_OBJ(con), P_HIDDEN);
  jobj *perf = obj_new(rt);
  define_native(rt, perf, "now", perf_now, 0);
  define_val(rt, g, "performance", V_OBJ(perf), P_HIDDEN);
}
