// SPDX-License-Identifier: GPL-2.0-or-later
/* String: constructor, prototype methods, the string iterator. */
#include "jsi.h"
#include <math.h>
#include <stdlib.h>

int regexp_symbol_call(js_rt *rt, jsval re, int which, jsval str, jsval arg, jsval *ret);
enum { RX_MATCH, RX_MATCHALL, RX_REPLACE, RX_SEARCH, RX_SPLIT };

static jstr *this_str(js_rt *rt, jsval t) {
  if (V_ISSTR(t)) return S(t);
  if (V_ISNULLISH(t)) { THROW_TYPE("String.prototype method called on null or undefined"); return NULL; }
  return to_string(rt, t);
}
#define THIS_STR(s) jstr *s = this_str(rt, this_); if (!s) return -1; s = str_flat(rt, s); tmp_push(rt, V_STR(s)); uint32_t tm_ = TMP_MARK(rt) - 1
#define DONE_STR() TMP_RESET(rt, tm_)

/* ---- case mapping (ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic) ---- */

uint32_t js_upper_cp(uint32_t c);
uint32_t js_lower_cp(uint32_t c);
static uint32_t to_upper_cp(uint32_t c) {
  if (c < 128) return (c >= 'a' && c <= 'z') ? c - 32 : c;
  if (c >= 0xe0 && c <= 0xfe && c != 0xf7) return c - 32;
  if (c == 0xff) return 0x178;
  if (c == 0xb5) return 0x39c;
  if (c >= 0x100 && c <= 0x17f) {
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return (c & 1) ? c : c - 1;
    if (c == 0x131) return 'I';
    if (c == 0x17f) return 'S';
    return (c & 1) ? c - 1 : c;
  }
  if (c >= 0x3b1 && c <= 0x3c9 && c != 0x3c2) return c - 32;
  if (c == 0x3c2) return 0x3a3;
  if (c >= 0x3ac && c <= 0x3af) { static const uint16_t m[] = { 0x386, 0x388, 0x389, 0x38a }; return m[c - 0x3ac]; }
  if (c == 0x3cc) return 0x38c;
  if (c == 0x3cd || c == 0x3ce) return c - 63;
  if (c >= 0x430 && c <= 0x44f) return c - 32;
  if (c >= 0x450 && c <= 0x45f) return c - 80;
  if (c >= 0x460 && c <= 0x4ff && (c & 1)) return c - 1;
  return c;
}

static uint32_t to_lower_cp(uint32_t c) {
  if (c < 128) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
  if (c >= 0xc0 && c <= 0xde && c != 0xd7) return c + 32;
  if (c == 0x178) return 0xff;
  if (c >= 0x100 && c <= 0x17f) {
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e)) return (c & 1) ? c + 1 : c;
    if (c == 0x130) return 'i';
    return (c & 1) ? c : c + 1;
  }
  if (c >= 0x391 && c <= 0x3a9 && c != 0x3a2) return c + 32;
  if (c == 0x386) return 0x3ac;
  if (c >= 0x388 && c <= 0x38a) return c + 37;
  if (c == 0x38c) return 0x3cc;
  if (c == 0x38e || c == 0x38f) return c + 63;
  if (c >= 0x410 && c <= 0x42f) return c + 32;
  if (c >= 0x400 && c <= 0x40f) return c + 80;
  if (c >= 0x460 && c <= 0x4ff && !(c & 1)) return c + 1;
  return c;
}

uint32_t js_upper_cp(uint32_t c) { return to_upper_cp(c); }
uint32_t js_lower_cp(uint32_t c) { return to_lower_cp(c); }

static int change_case(js_rt *rt, jsval this_, int upper, jsval *ret) {
  jstr *s = this_str(rt, this_);
  if (!s) return -1;
  s = str_flat(rt, s);
  sb b; sb_init(&b);
  for (uint32_t i = 0; i < s->len; i++) {
    uint32_t c = s->p[i];
    if (upper && c == 0xdf) { sb_ascii(&b, "SS"); continue; }
    if (!upper && c == 0x3a3) {
      /* final sigma: after a letter and not before one */
      int before = i > 0 && s->p[i - 1] != ' ', after = i + 1 < s->len && s->p[i + 1] != ' ' && s->p[i + 1] > 64;
      sb_unit(&b, before && !after ? 0x3c2 : 0x3c3);
      continue;
    }
    sb_unit(&b, upper ? to_upper_cp(c) : to_lower_cp(c));
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}
NATIVE(str_to_upper) { return change_case(rt, this_, 1, ret); }
NATIVE(str_to_lower) { return change_case(rt, this_, 0, ret); }

/* ---- constructor and statics ---- */

NATIVE(string_ctor) {
  jstr *s;
  if (argc == 0) s = ATOM_STR(rt->a_empty);
  else if (V_ISSYM(argv[0]) && rt->new_target == V_UNDEF) {
    jsym *y = V_PTR(argv[0]);
    s = str_concat(rt, str_cstr(rt, "Symbol("), y->desc ? y->desc : ATOM_STR(rt->a_empty));
    s = str_concat(rt, s, str_cstr(rt, ")"));
  } else { s = to_string(rt, argv[0]); if (!s) return -1; }
  if (rt->new_target != V_UNDEF) {
    jobj *o = obj_create_from_ctor(rt, rt->new_target, rt->string_proto, JC_STRING);
    if (!o) return -1;
    o->u.prim.v = V_STR(s);
    *ret = V_OBJ(o);
    return 0;
  }
  *ret = V_STR(s);
  return 0;
}

NATIVE(string_from_char_code) {
  sb b; sb_init(&b);
  for (int i = 0; i < argc; i++) {
    uint32_t u;
    if (to_uint32(rt, argv[i], &u) < 0) { sb_free(&b); return -1; }
    sb_unit(&b, u & 0xffff);
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

NATIVE(string_from_code_point) {
  sb b; sb_init(&b);
  for (int i = 0; i < argc; i++) {
    double d;
    if (to_number(rt, argv[i], &d) < 0) { sb_free(&b); return -1; }
    if (d != trunc(d) || d < 0 || d > 0x10ffff) { sb_free(&b); return THROW_RANGE("Invalid code point %g", d); }
    sb_putc(&b, (uint32_t)d);
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

NATIVE(string_raw) {
  jobj *cooked = to_object(rt, A(0));
  if (!cooked) return -1;
  jsval raw;
  if (get_prop(rt, V_OBJ(cooked), rt->a_raw, &raw) < 0) return -1;
  long long n = js_length(rt, raw);
  if (n < 0) return -1;
  sb b; sb_init(&b);
  for (long long i = 0; i < n; i++) {
    jsval v;
    if (get_index(rt, raw, (uint32_t)i, &v) < 0) { sb_free(&b); return -1; }
    jstr *s = to_string(rt, v);
    if (!s) { sb_free(&b); return -1; }
    sb_str(rt, &b, s);
    if (i + 1 < n && i + 1 < argc) {
      jstr *t = to_string(rt, argv[i + 1]);
      if (!t) { sb_free(&b); return -1; }
      sb_str(rt, &b, t);
    }
  }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

/* ---- simple accessors ---- */

NATIVE(str_char_at) {
  THIS_STR(s);
  double i;
  if (to_integer(rt, A(0), &i) < 0) { DONE_STR(); return -1; }
  *ret = (i >= 0 && i < s->len) ? V_STR(str_char(rt, s->p[(uint32_t)i])) : V_STR(ATOM_STR(rt->a_empty));
  DONE_STR();
  return 0;
}
NATIVE(str_char_code_at) {
  THIS_STR(s);
  double i;
  if (to_integer(rt, A(0), &i) < 0) { DONE_STR(); return -1; }
  *ret = (i >= 0 && i < s->len) ? V_NUM(s->p[(uint32_t)i]) : V_NUM(NAN);
  DONE_STR();
  return 0;
}
NATIVE(str_code_point_at) {
  THIS_STR(s);
  double d;
  if (to_integer(rt, A(0), &d) < 0) { DONE_STR(); return -1; }
  if (d < 0 || d >= s->len) { *ret = V_UNDEF; DONE_STR(); return 0; }
  uint32_t i = (uint32_t)d, c = s->p[i];
  if (c >= 0xd800 && c <= 0xdbff && i + 1 < s->len && s->p[i + 1] >= 0xdc00 && s->p[i + 1] <= 0xdfff)
    c = 0x10000 + ((c - 0xd800) << 10) + (s->p[i + 1] - 0xdc00);
  *ret = V_NUM(c);
  DONE_STR();
  return 0;
}
NATIVE(str_at) {
  THIS_STR(s);
  double i;
  if (to_integer(rt, A(0), &i) < 0) { DONE_STR(); return -1; }
  if (i < 0) i += s->len;
  *ret = (i >= 0 && i < s->len) ? V_STR(str_char(rt, s->p[(uint32_t)i])) : V_UNDEF;
  DONE_STR();
  return 0;
}

NATIVE(sp_index_of) {
  THIS_STR(s);
  jstr *p = to_string(rt, A(0));
  if (!p) { DONE_STR(); return -1; }
  double pos;
  if (to_integer(rt, A(1), &pos) < 0) { DONE_STR(); return -1; }
  if (pos < 0) pos = 0;
  if (pos > s->len) pos = s->len;
  *ret = V_NUM((double)str_index_of(rt, s, p, (uint32_t)pos));
  DONE_STR();
  return 0;
}
NATIVE(sp_last_index_of) {
  THIS_STR(s);
  jstr *p = to_string(rt, A(0));
  if (!p) { DONE_STR(); return -1; }
  double pos;
  if (to_number(rt, A(1), &pos) < 0) { DONE_STR(); return -1; }
  pos = pos != pos ? INFINITY : trunc(pos);
  if (pos < 0) pos = 0;
  *ret = V_NUM((double)str_last_index_of(rt, s, p, pos > s->len ? s->len : (int64_t)pos));
  DONE_STR();
  return 0;
}

static int no_regexp(js_rt *rt, jsval v, const char *m) {
  int r = is_regexp(rt, v);
  if (r < 0) return -1;
  if (r) return THROW_TYPE("First argument to String.prototype.%s must not be a regular expression", m);
  return 0;
}

NATIVE(str_includes) {
  THIS_STR(s);
  if (no_regexp(rt, A(0), "includes") < 0) { DONE_STR(); return -1; }
  jstr *p = to_string(rt, A(0));
  if (!p) { DONE_STR(); return -1; }
  double pos;
  if (to_integer(rt, A(1), &pos) < 0) { DONE_STR(); return -1; }
  if (pos < 0) pos = 0;
  if (pos > s->len) pos = s->len;
  *ret = V_BOOL(str_index_of(rt, s, p, (uint32_t)pos) >= 0);
  DONE_STR();
  return 0;
}

NATIVE(str_starts_with) {
  THIS_STR(s);
  if (no_regexp(rt, A(0), "startsWith") < 0) { DONE_STR(); return -1; }
  jstr *p = to_string(rt, A(0));
  if (!p) { DONE_STR(); return -1; }
  p = str_flat(rt, p);
  double pos;
  if (to_integer(rt, A(1), &pos) < 0) { DONE_STR(); return -1; }
  if (pos < 0) pos = 0;
  if (pos > s->len) pos = s->len;
  uint32_t st = (uint32_t)pos;
  *ret = V_BOOL(st + p->len <= s->len && !memcmp(s->p + st, p->p, 2 * (size_t)p->len));
  DONE_STR();
  return 0;
}

NATIVE(str_ends_with) {
  THIS_STR(s);
  if (no_regexp(rt, A(0), "endsWith") < 0) { DONE_STR(); return -1; }
  jstr *p = to_string(rt, A(0));
  if (!p) { DONE_STR(); return -1; }
  p = str_flat(rt, p);
  double end = s->len;
  if (A(1) != V_UNDEF && to_integer(rt, A(1), &end) < 0) { DONE_STR(); return -1; }
  if (end < 0) end = 0;
  if (end > s->len) end = s->len;
  uint32_t e = (uint32_t)end;
  *ret = V_BOOL(p->len <= e && !memcmp(s->p + e - p->len, p->p, 2 * (size_t)p->len));
  DONE_STR();
  return 0;
}

NATIVE(str_slice) {
  THIS_STR(s);
  double a, b;
  if (to_index_rel(rt, A(0), s->len, 0, &a) < 0 || to_index_rel(rt, A(1), s->len, s->len, &b) < 0) { DONE_STR(); return -1; }
  *ret = V_STR(str_sub(rt, s, (uint32_t)a, b > a ? (uint32_t)b : (uint32_t)a));
  DONE_STR();
  return 0;
}

NATIVE(str_substring) {
  THIS_STR(s);
  double a, b = s->len;
  if (to_integer(rt, A(0), &a) < 0) { DONE_STR(); return -1; }
  if (A(1) != V_UNDEF && to_integer(rt, A(1), &b) < 0) { DONE_STR(); return -1; }
  a = fmin(fmax(a, 0), s->len); b = fmin(fmax(b, 0), s->len);
  if (a > b) { double t = a; a = b; b = t; }
  *ret = V_STR(str_sub(rt, s, (uint32_t)a, (uint32_t)b));
  DONE_STR();
  return 0;
}

NATIVE(str_substr) {
  THIS_STR(s);
  double a, n = s->len;
  if (to_integer(rt, A(0), &a) < 0) { DONE_STR(); return -1; }
  if (A(1) != V_UNDEF && to_integer(rt, A(1), &n) < 0) { DONE_STR(); return -1; }
  if (a < 0) a = fmax(a + s->len, 0);
  a = fmin(a, s->len);
  n = fmin(fmax(n, 0), s->len - a);
  *ret = V_STR(str_sub(rt, s, (uint32_t)a, (uint32_t)(a + n)));
  DONE_STR();
  return 0;
}

static int is_ws(uint16_t c) {
  return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xa0 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

static int trim(js_rt *rt, jsval this_, int where, jsval *ret) {
  jstr *s = this_str(rt, this_);
  if (!s) return -1;
  s = str_flat(rt, s);
  uint32_t a = 0, b = s->len;
  if (where & 1) while (a < b && is_ws(s->p[a])) a++;
  if (where & 2) while (b > a && is_ws(s->p[b - 1])) b--;
  *ret = V_STR(str_sub(rt, s, a, b));
  return 0;
}
NATIVE(str_trim) { return trim(rt, this_, 3, ret); }
NATIVE(str_trim_start) { return trim(rt, this_, 1, ret); }
NATIVE(str_trim_end) { return trim(rt, this_, 2, ret); }

static int pad(js_rt *rt, jsval this_, int argc, const jsval *argv, int at_start, jsval *ret) {
  jstr *s = this_str(rt, this_);
  if (!s) return -1;
  tmp_push(rt, V_STR(s));
  double len;
  if (to_length(rt, A(0), &len) < 0) { tmp_pop(rt, 1); return -1; }
  jstr *f = A(1) == V_UNDEF ? str_cstr(rt, " ") : to_string(rt, A(1));
  tmp_pop(rt, 1);
  if (!f) return -1;
  if (len <= s->len || !f->len) { *ret = V_STR(s); return 0; }
  if (len > STR_MAX) return THROW_RANGE("Invalid string length");
  f = str_flat(rt, f);
  uint32_t need = (uint32_t)len - s->len;
  sb b; sb_init(&b);
  if (!at_start) sb_str(rt, &b, s);
  for (uint32_t i = 0; i < need; i++) sb_unit(&b, f->p[i % f->len]);
  if (at_start) sb_str(rt, &b, s);
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}
NATIVE(str_pad_start) { return pad(rt, this_, argc, argv, 1, ret); }
NATIVE(str_pad_end) { return pad(rt, this_, argc, argv, 0, ret); }

NATIVE(str_repeat) {
  THIS_STR(s);
  double n;
  if (to_integer(rt, A(0), &n) < 0) { DONE_STR(); return -1; }
  if (n < 0 || isinf(n)) { DONE_STR(); return THROW_RANGE("Invalid count value: %g", n); }
  if (n * s->len > STR_MAX) { DONE_STR(); return THROW_RANGE("Invalid string length"); }
  if (!s->len || !n) { DONE_STR(); *ret = V_STR(ATOM_STR(rt->a_empty)); return 0; }   /* ''.repeat(1e15) must not loop */
  sb b; sb_init(&b);
  for (double i = 0; i < n; i++) sb_u16(&b, s->p, s->len);
  *ret = V_STR(sb_done(rt, &b));
  DONE_STR();
  return 0;
}

NATIVE(sp_concat) {
  THIS_STR(s);
  jstr *r = s;
  for (int i = 0; i < argc; i++) {
    tmp_push(rt, V_STR(r));
    jstr *t = to_string(rt, argv[i]);
    if (!t) { DONE_STR(); return -1; }
    r = str_concat(rt, r, t);
    if (!r) { DONE_STR(); return -1; }
  }
  DONE_STR();
  *ret = V_STR(r);
  return 0;
}

NATIVE(str_locale_compare) {
  THIS_STR(s);
  jstr *t = to_string(rt, A(0));
  if (!t) { DONE_STR(); return -1; }
  *ret = V_NUM(str_cmp(rt, s, t));
  DONE_STR();
  return 0;
}

NATIVE(str_normalize) { jstr *s = this_str(rt, this_); if (!s) return -1; *ret = V_STR(s); return 0; }

NATIVE(str_to_string) {
  if (V_ISSTR(this_)) { *ret = this_; return 0; }
  if (V_ISOBJ(this_) && O(this_)->cls == JC_STRING) { *ret = O(this_)->u.prim.v; return 0; }
  return THROW_TYPE("String.prototype.toString requires that 'this' be a String");
}

/* ---- replace / split / search with string patterns ---- */

/* $-substitution in a replacement string */
jstr *get_substitution(js_rt *rt, jstr *matched, jstr *str, uint32_t pos, jobj *caps, jsval groups, jstr *repl) {
  repl = str_flat(rt, repl); str = str_flat(rt, str); matched = str_flat(rt, matched);
  sb b; sb_init(&b);
  uint32_t m = caps ? caps->u.arr.len : 0;
  for (uint32_t i = 0; i < repl->len; i++) {
    uint16_t c = repl->p[i];
    if (c != '$' || i + 1 >= repl->len) { sb_unit(&b, c); continue; }
    uint16_t d = repl->p[i + 1];
    if (d == '$') { sb_unit(&b, '$'); i++; }
    else if (d == '&') { sb_str(rt, &b, matched); i++; }
    else if (d == '`') { sb_u16(&b, str->p, pos); i++; }
    else if (d == '\'') { uint32_t e = pos + matched->len; if (e < str->len) sb_u16(&b, str->p + e, str->len - e); i++; }
    else if (d >= '0' && d <= '9') {
      uint32_t n = d - '0', used = 1;
      if (i + 2 < repl->len && repl->p[i + 2] >= '0' && repl->p[i + 2] <= '9') {
        uint32_t n2 = n * 10 + (repl->p[i + 2] - '0');
        if (n2 >= 1 && n2 <= m) { n = n2; used = 2; }
      }
      if (n >= 1 && n <= m) {
        jsval cv = caps->u.arr.v[n - 1];
        if (V_ISSTR(cv)) sb_str(rt, &b, S(cv));
        i += used;
      } else sb_unit(&b, '$');
    } else if (d == '<' && groups != V_UNDEF) {
      uint32_t j = i + 2;
      while (j < repl->len && repl->p[j] != '>') j++;
      if (j >= repl->len) { sb_unit(&b, '$'); continue; }
      jstr *name = str_u16(rt, repl->p + i + 2, j - i - 2);
      jsval gv;
      if (get_prop(rt, groups, atom_str(rt, name), &gv) == 0 && gv != V_UNDEF) {
        jstr *gs = to_string(rt, gv);
        if (gs) sb_str(rt, &b, gs);
      }
      rt->has_exc = 0;
      i = j;
    } else sb_unit(&b, '$');
  }
  return sb_done(rt, &b);
}

static int replace_impl(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, int all) {
  if (V_ISNULLISH(this_)) return THROW_TYPE("String.prototype.replace called on null or undefined");
  jsval pat = A(0), rep = A(1);
  if (!V_ISNULLISH(pat)) {
    int isre = is_regexp(rt, pat);
    if (isre < 0) return -1;
    if (isre) {
      if (all) {
        jsval fl;
        if (get_prop(rt, pat, rt->a_flags, &fl) < 0) return -1;
        jstr *fs = to_string(rt, fl);
        if (!fs) return -1;
        int g = 0;
        fs = str_flat(rt, fs);
        for (uint32_t i = 0; i < fs->len; i++) if (fs->p[i] == 'g') g = 1;
        if (!g) return THROW_TYPE("replaceAll must be called with a global RegExp");
      }
      return regexp_symbol_call(rt, pat, RX_REPLACE, this_, rep, ret);
    }
  }
  jstr *s = to_string(rt, this_);
  if (!s) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_STR(s));
  jstr *ps = to_string(rt, pat);
  if (!ps) { TMP_RESET(rt, m); return -1; }
  tmp_push(rt, V_STR(ps));
  int fn = obj_is_callable(rep);
  jstr *rs = NULL;
  if (!fn) { rs = to_string(rt, rep); if (!rs) { TMP_RESET(rt, m); return -1; } tmp_push(rt, V_STR(rs)); }
  s = str_flat(rt, s); ps = str_flat(rt, ps);
  sb b; sb_init(&b);
  uint32_t last = 0;
  int64_t pos = str_index_of(rt, s, ps, 0);
  while (pos >= 0) {
    sb_u16(&b, s->p + last, (uint32_t)pos - last);
    jstr *r;
    if (fn) {
      jsval args[3] = { V_STR(ps), V_NUM((double)pos), V_STR(s) }, rv;
      if (vm_call(rt, rep, V_UNDEF, 3, args, &rv) < 0) { sb_free(&b); TMP_RESET(rt, m); return -1; }
      r = to_string(rt, rv);
      if (!r) { sb_free(&b); TMP_RESET(rt, m); return -1; }
    } else r = get_substitution(rt, ps, s, (uint32_t)pos, NULL, V_UNDEF, rs);
    sb_str(rt, &b, r);
    last = (uint32_t)pos + ps->len;
    if (!all) break;
    pos = str_index_of(rt, s, ps, last + (ps->len ? 0 : 1));
    if (!ps->len && last >= s->len) { if (pos < 0) break; }
  }
  if (last <= s->len) sb_u16(&b, s->p + last, s->len - last);
  TMP_RESET(rt, m);
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}
NATIVE(str_replace) { return replace_impl(rt, this_, argc, argv, ret, 0); }
NATIVE(str_replace_all) { return replace_impl(rt, this_, argc, argv, ret, 1); }

NATIVE(str_split) {
  if (V_ISNULLISH(this_)) return THROW_TYPE("String.prototype.split called on null or undefined");
  jsval sep = A(0);
  if (!V_ISNULLISH(sep)) {
    int isre = is_regexp(rt, sep);
    if (isre < 0) return -1;
    if (isre) return regexp_symbol_call(rt, sep, RX_SPLIT, this_, A(1), ret);
  }
  jstr *s = to_string(rt, this_);
  if (!s) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_STR(s));
  uint32_t lim = 0xffffffffu;
  if (A(1) != V_UNDEF && to_uint32(rt, A(1), &lim) < 0) { TMP_RESET(rt, m); return -1; }
  jobj *res = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(res));
  if (sep == V_UNDEF) { if (lim) arr_push(rt, res, V_STR(s)); TMP_RESET(rt, m); *ret = V_OBJ(res); return 0; }
  jstr *ss = to_string(rt, sep);
  if (!ss) { TMP_RESET(rt, m); return -1; }
  s = str_flat(rt, s); ss = str_flat(rt, ss);
  if (!lim) { TMP_RESET(rt, m); *ret = V_OBJ(res); return 0; }
  if (!ss->len) {
    for (uint32_t i = 0; i < s->len && res->u.arr.len < lim; i++) arr_push(rt, res, V_STR(str_char(rt, s->p[i])));
    TMP_RESET(rt, m);
    *ret = V_OBJ(res);
    return 0;
  }
  uint32_t last = 0;
  int64_t pos;
  while ((pos = str_index_of(rt, s, ss, last)) >= 0 && res->u.arr.len < lim) {
    arr_push(rt, res, V_STR(str_sub(rt, s, last, (uint32_t)pos)));
    last = (uint32_t)pos + ss->len;
  }
  if (res->u.arr.len < lim) arr_push(rt, res, V_STR(str_sub(rt, s, last, s->len)));
  TMP_RESET(rt, m);
  *ret = V_OBJ(res);
  return 0;
}

static int via_regexp(js_rt *rt, jsval this_, jsval pat, int which, jsval *ret) {
  if (V_ISNULLISH(this_)) return THROW_TYPE("String.prototype method called on null or undefined");
  jsval re = pat;
  int isre = V_ISNULLISH(pat) ? 0 : is_regexp(rt, pat);
  if (isre < 0) return -1;
  if (!isre) {
    jsval fl = which == RX_MATCHALL ? V_STR(str_cstr(rt, "g")) : V_UNDEF;
    if (regexp_create(rt, pat == V_UNDEF ? V_STR(ATOM_STR(rt->a_empty)) : pat, fl, &re) < 0) return -1;
  } else if (which == RX_MATCHALL) {
    jsval fl;
    if (get_prop(rt, pat, rt->a_flags, &fl) < 0) return -1;
    jstr *fs = to_string(rt, fl);
    if (!fs) return -1;
    fs = str_flat(rt, fs);
    int g = 0;
    for (uint32_t i = 0; i < fs->len; i++) if (fs->p[i] == 'g') g = 1;
    if (!g) return THROW_TYPE("matchAll must be called with a global RegExp");
  }
  tmp_push(rt, re);
  jstr *s = to_string(rt, this_);
  int r = s ? regexp_symbol_call(rt, re, which, V_STR(s), V_UNDEF, ret) : -1;
  tmp_pop(rt, 1);
  return r;
}
NATIVE(str_match) { return via_regexp(rt, this_, A(0), RX_MATCH, ret); }
NATIVE(str_match_all) { return via_regexp(rt, this_, A(0), RX_MATCHALL, ret); }
NATIVE(str_search) { return via_regexp(rt, this_, A(0), RX_SEARCH, ret); }

/* ---- iterator ---- */

NATIVE(str_iterator) {
  jstr *s = this_str(rt, this_);
  if (!s) return -1;
  jobj *it = obj_alloc(rt, JC_STRITER, rt->str_iter_proto);
  it->u.it.obj = V_STR(str_flat(rt, s));
  it->u.it.i = 0;
  *ret = V_OBJ(it);
  return 0;
}

NATIVE(str_iter_next) {
  if (!V_ISOBJ(this_) || O(this_)->cls != JC_STRITER) return THROW_TYPE("next method called on incompatible receiver");
  jobj *it = O(this_);
  jsval sv = it->u.it.obj;
  if (sv == V_UNDEF) { *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  jstr *s = str_flat(rt, S(sv));
  uint32_t i = it->u.it.i;
  if (i >= s->len) { it->u.it.obj = V_UNDEF; *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  uint32_t n = 1;
  if (s->p[i] >= 0xd800 && s->p[i] <= 0xdbff && i + 1 < s->len && s->p[i + 1] >= 0xdc00 && s->p[i + 1] <= 0xdfff) n = 2;
  it->u.it.i += n;
  *ret = V_OBJ(iter_result(rt, V_STR(n == 1 ? str_char(rt, s->p[i]) : str_u16(rt, s->p + i, 2)), 0));
  return 0;
}

/* HTML methods some old pages use */
static int html(js_rt *rt, jsval this_, const char *tag, const char *attr, jsval av, jsval *ret) {
  jstr *s = this_str(rt, this_);
  if (!s) return -1;
  sb b; sb_init(&b);
  sb_unit(&b, '<'); sb_ascii(&b, tag);
  if (attr) {
    jstr *a = to_string(rt, av);
    if (!a) { sb_free(&b); return -1; }
    sb_unit(&b, ' '); sb_ascii(&b, attr); sb_ascii(&b, "=\"");
    a = str_flat(rt, a);
    for (uint32_t i = 0; i < a->len; i++) { if (a->p[i] == '"') sb_ascii(&b, "&quot;"); else sb_unit(&b, a->p[i]); }
    sb_unit(&b, '"');
  }
  sb_unit(&b, '>'); sb_str(rt, &b, s); sb_ascii(&b, "</"); sb_ascii(&b, tag); sb_unit(&b, '>');
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}
NATIVE(str_anchor) { return html(rt, this_, "a", "name", A(0), ret); }
NATIVE(str_link) { return html(rt, this_, "a", "href", A(0), ret); }
NATIVE(str_bold) { return html(rt, this_, "b", NULL, V_UNDEF, ret); }

void init_string(js_rt *rt) {
  jobj *sp = obj_alloc(rt, JC_STRING, rt->object_proto);
  sp->u.prim.v = V_STR(ATOM_STR(rt->a_empty));
  rt->string_proto = sp;
  jobj *c = ctor_new(rt, "String", 1, string_ctor, sp);
  define_native(rt, c, "fromCharCode", string_from_char_code, 1);
  define_native(rt, c, "fromCodePoint", string_from_code_point, 1);
  define_native(rt, c, "raw", string_raw, 1);
  static const struct { const char *n; js_native f; int a; } m[] = {
    { "charAt", str_char_at, 1 }, { "charCodeAt", str_char_code_at, 1 }, { "codePointAt", str_code_point_at, 1 },
    { "at", str_at, 1 }, { "indexOf", sp_index_of, 1 }, { "lastIndexOf", sp_last_index_of, 1 },
    { "includes", str_includes, 1 }, { "startsWith", str_starts_with, 1 }, { "endsWith", str_ends_with, 1 },
    { "slice", str_slice, 2 }, { "substring", str_substring, 2 }, { "substr", str_substr, 2 },
    { "toUpperCase", str_to_upper, 0 }, { "toLowerCase", str_to_lower, 0 },
    { "toLocaleUpperCase", str_to_upper, 0 }, { "toLocaleLowerCase", str_to_lower, 0 },
    { "trim", str_trim, 0 }, { "trimStart", str_trim_start, 0 }, { "trimEnd", str_trim_end, 0 },
    { "trimLeft", str_trim_start, 0 }, { "trimRight", str_trim_end, 0 },
    { "padStart", str_pad_start, 2 }, { "padEnd", str_pad_end, 2 }, { "repeat", str_repeat, 1 },
    { "concat", sp_concat, 1 }, { "localeCompare", str_locale_compare, 1 }, { "normalize", str_normalize, 0 },
    { "toString", str_to_string, 0 }, { "valueOf", str_to_string, 0 },
    { "replace", str_replace, 2 }, { "replaceAll", str_replace_all, 2 }, { "split", str_split, 2 },
    { "match", str_match, 1 }, { "matchAll", str_match_all, 1 }, { "search", str_search, 1 },
    { "anchor", str_anchor, 1 }, { "link", str_link, 1 }, { "bold", str_bold, 0 },
  };
  for (size_t i = 0; i < sizeof m / sizeof *m; i++) define_native(rt, sp, m[i].n, m[i].f, m[i].a);
  define_native_sym(rt, sp, rt->s_iterator, "[Symbol.iterator]", str_iterator, 0);
  jobj *ip = obj_alloc(rt, JC_OBJECT, rt->iterator_proto);
  rt->str_iter_proto = ip;
  define_native(rt, ip, "next", str_iter_next, 0);
  obj_def(rt, ip, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "String Iterator")), P_C);
  define_val(rt, rt->global, "String", V_OBJ(c), P_HIDDEN);
}
