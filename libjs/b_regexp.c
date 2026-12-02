// SPDX-License-Identifier: GPL-2.0-or-later
/* RegExp objects and the regexp side of String's match, matchAll,
 * replace, search and split. The matcher is in re.c. */
#include "jsi.h"
#include <stdlib.h>
#include <stdio.h>

jstr *get_substitution(js_rt *rt, jstr *matched, jstr *str, uint32_t pos, jobj *caps, jsval groups, jstr *repl);
enum { RX_MATCH, RX_MATCHALL, RX_REPLACE, RX_SEARCH, RX_SPLIT };

int is_regexp(js_rt *rt, jsval v) {
  (void)rt;
  return V_ISOBJ(v) && O(v)->cls == JC_REGEXP;
}

static int set_last_index(js_rt *rt, jsval re, double v) { return set_prop(rt, re, rt->a_lastIndex, V_NUM(v)); }
static int get_last_index(js_rt *rt, jsval re, double *v) {
  jsval l;
  if (get_prop(rt, re, rt->a_lastIndex, &l) < 0) return -1;
  return to_length(rt, l, v);
}

int regexp_create(js_rt *rt, jsval pattern, jsval flags, jsval *out) {
  jstr *src, *fl;
  if (V_ISOBJ(pattern) && O(pattern)->cls == JC_REGEXP) {
    src = S(O(pattern)->u.re.src);
    fl = flags == V_UNDEF ? S(O(pattern)->u.re.flags) : to_string(rt, flags);
  } else {
    src = pattern == V_UNDEF ? ATOM_STR(rt->a_empty) : to_string(rt, pattern);
    if (!src) return -1;
    tmp_push(rt, V_STR(src));
    fl = flags == V_UNDEF ? ATOM_STR(rt->a_empty) : to_string(rt, flags);
    tmp_pop(rt, 1);
  }
  if (!fl) return -1;
  char err[160];
  void *prog = re_compile(rt, src, fl, err, sizeof err);
  if (!prog) return throw_err(rt, E_SYNTAX, "%s", err);
  jobj *o = obj_alloc(rt, JC_REGEXP, rt->regexp_proto);
  o->u.re.src = V_STR(src);
  o->u.re.flags = V_STR(fl);
  o->u.re.prog = prog;
  obj_add(rt, o, rt->a_lastIndex, V_NUM(0), P_W);
  *out = V_OBJ(o);
  return 0;
}

NATIVE(regexp_ctor) {
  jsval p = A(0), f = A(1);
  if (rt->new_target == V_UNDEF && is_regexp(rt, p) && f == V_UNDEF) { *ret = p; return 0; }
  jsval nt = rt->new_target;
  if (regexp_create(rt, p, f, ret) < 0) return -1;
  if (nt != V_UNDEF) {
    jsval pp;
    if (get_prop(rt, nt, rt->a_prototype, &pp) == 0 && V_ISOBJ(pp) && O(pp) != rt->regexp_proto) obj_set_proto(rt, O(*ret), O(pp));
  }
  return 0;
}

static void *prog_of(js_rt *rt, jsval re) {
  if (!V_ISOBJ(re) || O(re)->cls != JC_REGEXP) { THROW_TYPE("RegExp method called on incompatible receiver"); return NULL; }
  return O(re)->u.re.prog;
}

/* one match from lastIndex (honoring g and y); *out is the result array or null */
int regexp_exec(js_rt *rt, jsval re, jstr *s, jsval *out) {
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  s = str_flat(rt, s);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_STR(s));
  int g = re_flag(prog, 'g'), y = re_flag(prog, 'y');
  double li = 0;
  if (get_last_index(rt, re, &li) < 0) { TMP_RESET(rt, m); return -1; }
  if (!g && !y) li = 0;
  if (li > s->len) {
    if (g || y) set_last_index(rt, re, 0);
    TMP_RESET(rt, m);
    *out = V_NULL;
    return 0;
  }
  int ng = re_ncaps(prog);
  int32_t capbuf[64], *caps = ng * 2 <= 64 ? capbuf : malloc(ng * 2 * sizeof(int32_t));
  int r = re_exec(prog, s->p, s->len, (uint32_t)li, caps);
  if (r < 0) { if (caps != capbuf) free(caps); TMP_RESET(rt, m); return throw_err(rt, E_RANGE, "regular expression is too complex"); }
  if (r == 0) {
    if (caps != capbuf) free(caps);
    if ((g || y) && set_last_index(rt, re, 0) < 0) { TMP_RESET(rt, m); return -1; }
    TMP_RESET(rt, m);
    *out = V_NULL;
    return 0;
  }
  if ((g || y) && set_last_index(rt, re, caps[1]) < 0) { if (caps != capbuf) free(caps); TMP_RESET(rt, m); return -1; }
  jobj *a = arr_new(rt, ng);
  tmp_push(rt, V_OBJ(a));
  jobj *groups = NULL;
  for (int i = 0; i < ng; i++) {
    jsval v = caps[2 * i] >= 0 && caps[2 * i + 1] >= 0 ? V_STR(str_sub(rt, s, caps[2 * i], caps[2 * i + 1])) : V_UNDEF;
    arr_push(rt, a, v);
    const char *nm = re_group_name(prog, i);
    if (nm) {
      if (!groups) { groups = obj_alloc(rt, JC_OBJECT, NULL); tmp_push(rt, V_OBJ(groups)); }
      obj_def(rt, groups, atom_cstr(rt, nm), v, P_DEFAULT);
    }
  }
  obj_add(rt, a, rt->a_index, V_NUM(caps[0]), P_DEFAULT);
  obj_add(rt, a, rt->a_input, V_STR(s), P_DEFAULT);
  obj_add(rt, a, rt->a_groups, groups ? V_OBJ(groups) : V_UNDEF, P_DEFAULT);
  if (caps != capbuf) free(caps);
  TMP_RESET(rt, m);
  *out = V_OBJ(a);
  return 0;
}

NATIVE(regexp_exec_fn) {
  jstr *s = to_string(rt, A(0));
  if (!s) return -1;
  return regexp_exec(rt, this_, s, ret);
}

NATIVE(regexp_test) {
  jstr *s = to_string(rt, A(0));
  if (!s) return -1;
  jsval r;
  if (regexp_exec(rt, this_, s, &r) < 0) return -1;
  *ret = V_BOOL(r != V_NULL);
  return 0;
}

static jstr *escaped_source(js_rt *rt, jstr *src) {
  src = str_flat(rt, src);
  if (!src->len) return str_cstr(rt, "(?:)");
  sb b; sb_init(&b);
  int in_class = 0;
  for (uint32_t i = 0; i < src->len; i++) {
    uint16_t c = src->p[i];
    if (c == '\\' && i + 1 < src->len) { sb_unit(&b, c); sb_unit(&b, src->p[++i]); continue; }
    if (c == '[') in_class = 1; else if (c == ']') in_class = 0;
    if (c == '/' && !in_class) sb_ascii(&b, "\\/");
    else if (c == '\n') sb_ascii(&b, "\\n");
    else if (c == '\r') sb_ascii(&b, "\\r");
    else sb_unit(&b, c);
  }
  return sb_done(rt, &b);
}

NATIVE(regexp_to_string) {
  if (!V_ISOBJ(this_)) return THROW_TYPE("RegExp.prototype.toString called on non-object");
  jsval src, fl;
  if (get_prop(rt, this_, rt->a_source, &src) < 0 || get_prop(rt, this_, rt->a_flags, &fl) < 0) return -1;
  jstr *a = to_string(rt, src);
  if (!a) return -1;
  tmp_push(rt, V_STR(a));
  jstr *b = to_string(rt, fl);
  tmp_pop(rt, 1);
  if (!b) return -1;
  sb s; sb_init(&s);
  sb_unit(&s, '/'); sb_str(rt, &s, a); sb_unit(&s, '/'); sb_str(rt, &s, b);
  *ret = V_STR(sb_done(rt, &s));
  return 0;
}

NATIVE(regexp_source) {
  if (V_ISOBJ(this_) && O(this_)->cls == JC_REGEXP) { *ret = V_STR(escaped_source(rt, S(O(this_)->u.re.src))); return 0; }
  if (this_ == V_OBJ(rt->regexp_proto)) { *ret = V_STR(str_cstr(rt, "(?:)")); return 0; }
  return THROW_TYPE("RegExp.prototype.source getter called on non-RegExp object");
}

NATIVE(regexp_flags) {
  if (!V_ISOBJ(this_)) return THROW_TYPE("RegExp.prototype.flags getter called on non-object");
  static const struct { char c; const char *n; } fl[] = { { 'd', "hasIndices" }, { 'g', "global" }, { 'i', "ignoreCase" }, { 'm', "multiline" },
                                                         { 's', "dotAll" }, { 'u', "unicode" }, { 'y', "sticky" } };
  char buf[8]; int n = 0;
  for (int i = 0; i < 7; i++) {
    jsval v;
    if (get_prop(rt, this_, atom_cstr(rt, fl[i].n), &v) < 0) return -1;
    if (to_bool(v)) buf[n++] = fl[i].c;
  }
  *ret = V_STR(str_ascii(rt, buf, n));
  return 0;
}

NATIVE(regexp_flag_get) {
  char f = (char)(intptr_t)data;
  if (V_ISOBJ(this_) && O(this_)->cls == JC_REGEXP) {
    if (f == 'd') {
      jstr *s = str_flat(rt, S(O(this_)->u.re.flags));
      int has = 0;
      for (uint32_t i = 0; i < s->len; i++) if (s->p[i] == 'd') has = 1;
      *ret = V_BOOL(has);
      return 0;
    }
    *ret = V_BOOL(re_flag(O(this_)->u.re.prog, f));
    return 0;
  }
  if (this_ == V_OBJ(rt->regexp_proto)) { *ret = V_UNDEF; return 0; }
  return THROW_TYPE("RegExp flag getter called on non-RegExp object");
}

/* ---- the String methods ---- */

static uint32_t advance(jstr *s, uint32_t i, int unicode) {
  if (unicode && i + 1 < s->len && s->p[i] >= 0xd800 && s->p[i] <= 0xdbff && s->p[i + 1] >= 0xdc00 && s->p[i + 1] <= 0xdfff) return i + 2;
  return i + 1;
}

/* Global replace with a replacement string, and global match: the matcher
 * runs directly, with no result object per match. The general loops below
 * build one (an array with index, input and groups) for every match and keep
 * them all until the end: 4 million matches took 2 seconds and gigabytes.
 * Sticky expressions, and $<name> with named groups, take the general way. */
static int rx_fast_ok(void *prog) { return re_flag(prog, 'g') && !re_flag(prog, 'y'); }
static int has_names(void *prog) { for (int i = 0; i < re_ncaps(prog); i++) if (re_group_name(prog, i)) return 1; return 0; }
static int rx_replace_fast(js_rt *rt, jsval re, void *prog, jstr *s, jstr *rs, jsval *ret) {
  int unicode = re_flag(prog, 'u'), ng = re_ncaps(prog);
  int dollar = 0;
  for (uint32_t i = 0; i < rs->len; i++) if (rs->p[i] == '$') { dollar = 1; break; }
  int32_t capbuf[64], *caps = ng * 2 <= 64 ? capbuf : malloc(ng * 2 * sizeof(int32_t));
  if (!caps) return throw_err(rt, E_RANGE, "out of memory");
  uint32_t m = TMP_MARK(rt);
  sb b; sb_init(&b);
  uint32_t li = 0, next = 0;
  int err = 0;
  while (li <= s->len) {
    if (native_poll(rt) < 0) { err = 1; break; }
    int r = re_exec(prog, s->p, s->len, li, caps);
    if (r < 0) { throw_err(rt, E_RANGE, "regular expression is too complex"); err = 1; break; }
    if (!r) break;
    uint32_t st = (uint32_t)caps[0], en = (uint32_t)caps[1];
    if (st >= next) sb_u16(&b, s->p + next, st - next);
    if (!dollar) sb_str(rt, &b, rs);
    else {   /* $&, $1 ... need the matched text and the groups */
      jstr *matched = str_sub(rt, s, st, en);
      tmp_push(rt, V_STR(matched));
      jobj *ca = arr_new(rt, 0);
      tmp_push(rt, V_OBJ(ca));
      for (int i = 1; i < ng; i++)
        arr_push(rt, ca, caps[2 * i] >= 0 && caps[2 * i + 1] >= 0 ? V_STR(str_sub(rt, s, caps[2 * i], caps[2 * i + 1])) : V_UNDEF);
      jstr *repl = get_substitution(rt, matched, s, st, ca, V_UNDEF, rs);
      sb_str(rt, &b, repl);
      TMP_RESET(rt, m);
    }
    if (b.oom) break;
    next = en;
    li = en == st ? advance(s, en, unicode) : en;
  }
  if (caps != capbuf) free(caps);
  TMP_RESET(rt, m);
  if (err) { sb_free(&b); return -1; }
  if (next < s->len) sb_u16(&b, s->p + next, s->len - next);
  if (b.oom) { sb_free(&b); return throw_err(rt, E_RANGE, "Invalid string length"); }
  if (set_last_index(rt, re, 0) < 0) { sb_free(&b); return -1; }   /* the last, failed exec leaves 0 */
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}
static int rx_match_fast(js_rt *rt, jsval re, void *prog, jstr *s, jsval *ret) {
  int unicode = re_flag(prog, 'u'), ng = re_ncaps(prog);
  int32_t capbuf[64], *caps = ng * 2 <= 64 ? capbuf : malloc(ng * 2 * sizeof(int32_t));
  if (!caps) return throw_err(rt, E_RANGE, "out of memory");
  uint32_t m = TMP_MARK(rt);
  jobj *a = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(a));
  uint32_t li = 0;
  int err = 0;
  while (li <= s->len) {
    if (native_poll(rt) < 0) { err = 1; break; }
    int r = re_exec(prog, s->p, s->len, li, caps);
    if (r < 0) { throw_err(rt, E_RANGE, "regular expression is too complex"); err = 1; break; }
    if (!r) break;
    uint32_t st = (uint32_t)caps[0], en = (uint32_t)caps[1];
    if (arr_push(rt, a, V_STR(str_sub(rt, s, st, en))) < 0) { err = 1; break; }
    li = en == st ? advance(s, en, unicode) : en;
  }
  if (caps != capbuf) free(caps);
  TMP_RESET(rt, m);
  if (err) return -1;
  if (set_last_index(rt, re, 0) < 0) return -1;
  *ret = a->u.arr.len ? V_OBJ(a) : V_NULL;
  return 0;
}

static int rx_replace(js_rt *rt, jsval re, jstr *s, jsval rep, jsval *ret) {
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  int global = re_flag(prog, 'g'), unicode = re_flag(prog, 'u');
  if (rx_fast_ok(prog) && !obj_is_callable(rep) && !has_names(prog)) {
    jstr *rs = to_string(rt, rep);
    if (!rs) return -1;
    uint32_t m = TMP_MARK(rt);
    s = str_flat(rt, s); tmp_push(rt, V_STR(s));
    rs = str_flat(rt, rs); tmp_push(rt, V_STR(rs));
    int r = set_last_index(rt, re, 0) < 0 ? -1 : rx_replace_fast(rt, re, prog, s, rs, ret);
    TMP_RESET(rt, m);
    return r;
  }
  uint32_t m = TMP_MARK(rt);
  s = str_flat(rt, s);
  tmp_push(rt, V_STR(s));
  int fn = obj_is_callable(rep);
  jstr *rs = NULL;
  if (!fn) { rs = to_string(rt, rep); if (!rs) { TMP_RESET(rt, m); return -1; } tmp_push(rt, V_STR(rs)); }
  if (global && set_last_index(rt, re, 0) < 0) { TMP_RESET(rt, m); return -1; }
  jobj *results = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(results));
  for (;;) {
    jsval r;
    if (regexp_exec(rt, re, s, &r) < 0) { TMP_RESET(rt, m); return -1; }
    if (r == V_NULL) break;
    arr_push(rt, results, r);
    if (!global) break;
    jsval m0;
    get_index(rt, r, 0, &m0);
    jstr *ms = to_string(rt, m0);
    if (!ms) { TMP_RESET(rt, m); return -1; }
    if (!ms->len) {
      double li;
      if (get_last_index(rt, re, &li) < 0) { TMP_RESET(rt, m); return -1; }
      set_last_index(rt, re, advance(s, (uint32_t)li, unicode));
    }
  }
  sb b; sb_init(&b);
  uint32_t next = 0;
  for (uint32_t k = 0; k < results->u.arr.len; k++) {
    jsval r = results->u.arr.v[k], idx, groups, m0;
    if (get_index(rt, r, 0, &m0) < 0) goto fail;
    jstr *matched = to_string(rt, m0);
    if (!matched) goto fail;
    if (get_prop(rt, r, rt->a_index, &idx) < 0 || get_prop(rt, r, rt->a_groups, &groups) < 0) goto fail;
    double pos = V_ISNUM(idx) ? v_num(idx) : 0;
    if (pos > s->len) pos = s->len;
    long long ncap = js_length(rt, r);
    jobj *caps = arr_new(rt, 0);
    tmp_push(rt, V_OBJ(caps));
    for (long long i = 1; i < ncap; i++) {
      jsval c;
      if (get_index(rt, r, (uint32_t)i, &c) < 0) goto fail;
      arr_push(rt, caps, c);
    }
    jstr *repl;
    if (fn) {
      int na = 0;
      jsval *args = malloc((ncap + 4) * sizeof(jsval));
      args[na++] = V_STR(matched);
      for (uint32_t i = 0; i < caps->u.arr.len; i++) args[na++] = caps->u.arr.v[i];
      args[na++] = V_NUM(pos);
      args[na++] = V_STR(s);
      if (groups != V_UNDEF) args[na++] = groups;
      jsval rv;
      int e = vm_call(rt, rep, V_UNDEF, na, args, &rv);
      free(args);
      if (e < 0) goto fail;
      repl = to_string(rt, rv);
      if (!repl) goto fail;
    } else repl = get_substitution(rt, matched, s, (uint32_t)pos, caps, groups, rs);
    tmp_pop(rt, 1);
    if (pos >= next) {
      sb_u16(&b, s->p + next, (uint32_t)pos - next);
      sb_str(rt, &b, repl);
      next = (uint32_t)pos + matched->len;
    }
  }
  if (next < s->len) sb_u16(&b, s->p + next, s->len - next);
  TMP_RESET(rt, m);
  *ret = V_STR(sb_done(rt, &b));
  return 0;
fail:
  sb_free(&b);
  TMP_RESET(rt, m);
  return -1;
}

static int rx_split(js_rt *rt, jsval re, jstr *s, jsval limit, jsval *ret) {
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  uint32_t lim = 0xffffffffu;
  if (limit != V_UNDEF && to_uint32(rt, limit, &lim) < 0) return -1;
  s = str_flat(rt, s);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_STR(s));
  jobj *a = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(a));
  *ret = V_OBJ(a);
  if (!lim) { TMP_RESET(rt, m); return 0; }
  int ng = re_ncaps(prog);
  int32_t *caps = malloc(ng * 2 * sizeof(int32_t));
  /* the program must not be sticky or global for this search */
  if (!s->len) {
    int r = re_exec(prog, s->p, 0, 0, caps);
    if (r < 0) { free(caps); TMP_RESET(rt, m); return throw_err(rt, E_RANGE, "regular expression is too complex"); }
    if (r == 0) arr_push(rt, a, V_STR(s));
    free(caps);
    TMP_RESET(rt, m);
    return 0;
  }
  uint32_t p = 0, q = 0;
  int sticky = re_flag(prog, 'y');
  while (q < s->len) {
    int r = re_exec(prog, s->p, s->len, q, caps);
    if (r < 0) { free(caps); TMP_RESET(rt, m); return throw_err(rt, E_RANGE, "regular expression is too complex"); }
    if (r == 0) { if (sticky) { q++; continue; } break; }
    uint32_t ms = caps[0], me = caps[1];
    if (ms >= s->len) break;
    if (me == ms && ms == p) { q = ms + 1; continue; }
    arr_push(rt, a, V_STR(str_sub(rt, s, p, ms)));
    if (a->u.arr.len >= lim) { free(caps); TMP_RESET(rt, m); return 0; }
    for (int i = 1; i < ng; i++) {
      jsval v = caps[2 * i] >= 0 ? V_STR(str_sub(rt, s, caps[2 * i], caps[2 * i + 1])) : V_UNDEF;
      arr_push(rt, a, v);
      if (a->u.arr.len >= lim) { free(caps); TMP_RESET(rt, m); return 0; }
    }
    p = me;
    q = me == ms ? me + 1 : me;
  }
  free(caps);
  arr_push(rt, a, V_STR(str_sub(rt, s, p, s->len)));
  TMP_RESET(rt, m);
  return 0;
}

static int rx_match(js_rt *rt, jsval re, jstr *s, jsval *ret) {
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  if (!re_flag(prog, 'g')) return regexp_exec(rt, re, s, ret);
  if (rx_fast_ok(prog)) {
    uint32_t m = TMP_MARK(rt);
    s = str_flat(rt, s); tmp_push(rt, V_STR(s));
    int r = set_last_index(rt, re, 0) < 0 ? -1 : rx_match_fast(rt, re, prog, s, ret);
    TMP_RESET(rt, m);
    return r;
  }
  int unicode = re_flag(prog, 'u');
  if (set_last_index(rt, re, 0) < 0) return -1;
  uint32_t m = TMP_MARK(rt);
  s = str_flat(rt, s);
  tmp_push(rt, V_STR(s));
  jobj *a = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(a));
  for (;;) {
    jsval r, m0;
    if (regexp_exec(rt, re, s, &r) < 0) { TMP_RESET(rt, m); return -1; }
    if (r == V_NULL) break;
    get_index(rt, r, 0, &m0);
    arr_push(rt, a, m0);
    if (V_ISSTR(m0) && !S(m0)->len) {
      double li;
      if (get_last_index(rt, re, &li) < 0) { TMP_RESET(rt, m); return -1; }
      set_last_index(rt, re, advance(s, (uint32_t)li, unicode));
    }
  }
  TMP_RESET(rt, m);
  *ret = a->u.arr.len ? V_OBJ(a) : V_NULL;
  return 0;
}

static int rx_search(js_rt *rt, jsval re, jstr *s, jsval *ret) {
  double prev;
  if (get_last_index(rt, re, &prev) < 0) return -1;
  if (set_last_index(rt, re, 0) < 0) return -1;
  jsval r;
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  /* search ignores g and y for the start position but keeps sticky semantics */
  s = str_flat(rt, s);
  int ng = re_ncaps(prog);
  int32_t *caps = malloc(ng * 2 * sizeof(int32_t));
  int x = re_exec(prog, s->p, s->len, 0, caps);
  int pos = x == 1 ? caps[0] : -1;
  free(caps);
  if (x < 0) return throw_err(rt, E_RANGE, "regular expression is too complex");
  if (set_last_index(rt, re, prev) < 0) return -1;
  (void)r;
  *ret = V_NUM(pos);
  return 0;
}

NATIVE(rxiter_next) {
  if (!V_ISOBJ(this_) || O(this_)->cls != JC_REGEXPITER) return THROW_TYPE("next method called on incompatible receiver");
  jobj *it = O(this_);
  if (it->u.rit.done) { *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  jsval r;
  if (regexp_exec(rt, it->u.rit.re, S(it->u.rit.str), &r) < 0) return -1;
  if (r == V_NULL) { it->u.rit.done = 1; *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  if (!it->u.rit.global) it->u.rit.done = 1;
  else {
    jsval m0;
    get_index(rt, r, 0, &m0);
    if (V_ISSTR(m0) && !S(m0)->len) {
      double li;
      if (get_last_index(rt, it->u.rit.re, &li) < 0) return -1;
      set_last_index(rt, it->u.rit.re, advance(str_flat(rt, S(it->u.rit.str)), (uint32_t)li, it->u.rit.unicode));
    }
  }
  tmp_push(rt, r);
  *ret = V_OBJ(iter_result(rt, r, 0));
  tmp_pop(rt, 1);
  return 0;
}

static int rx_match_all(js_rt *rt, jsval re, jstr *s, jsval *ret) {
  void *prog = prog_of(rt, re);
  if (!prog) return -1;
  jsval clone;
  if (regexp_create(rt, re, O(re)->u.re.flags, &clone) < 0) return -1;
  tmp_push(rt, clone);
  double li;
  if (get_last_index(rt, re, &li) < 0 || set_last_index(rt, clone, li) < 0) { tmp_pop(rt, 1); return -1; }
  jobj *it = obj_alloc(rt, JC_REGEXPITER, rt->regexp_iter_proto);
  it->u.rit.re = clone;
  it->u.rit.str = V_STR(s);
  it->u.rit.global = re_flag(prog, 'g');
  it->u.rit.unicode = re_flag(prog, 'u');
  tmp_pop(rt, 1);
  *ret = V_OBJ(it);
  return 0;
}

int regexp_symbol_call(js_rt *rt, jsval re, int which, jsval str, jsval arg, jsval *ret) {
  jstr *s = to_string(rt, str);
  if (!s) return -1;
  tmp_push(rt, V_STR(s));
  int r;
  switch (which) {
  case RX_MATCH: r = rx_match(rt, re, s, ret); break;
  case RX_MATCHALL: r = rx_match_all(rt, re, s, ret); break;
  case RX_REPLACE: r = rx_replace(rt, re, s, arg, ret); break;
  case RX_SEARCH: r = rx_search(rt, re, s, ret); break;
  default: r = rx_split(rt, re, s, arg, ret); break;
  }
  tmp_pop(rt, 1);
  return r;
}

void init_regexp(js_rt *rt) {
  jobj *rp = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  rt->regexp_proto = rp;
  jobj *c = ctor_new(rt, "RegExp", 2, regexp_ctor, rp);
  define_native(rt, rp, "exec", regexp_exec_fn, 1);
  define_native(rt, rp, "test", regexp_test, 1);
  define_native(rt, rp, "toString", regexp_to_string, 0);
  define_getter(rt, rp, "source", regexp_source);
  define_getter(rt, rp, "flags", regexp_flags);
  static const struct { char c; const char *n; } fl[] = { { 'g', "global" }, { 'i', "ignoreCase" }, { 'm', "multiline" },
    { 's', "dotAll" }, { 'u', "unicode" }, { 'y', "sticky" }, { 'd', "hasIndices" } };
  for (int i = 0; i < 7; i++) {
    char buf[32];
    snprintf(buf, sizeof buf, "get %s", fl[i].n);
    jobj *g = native_new(rt, buf, 0, regexp_flag_get, (void *)(intptr_t)fl[i].c);
    obj_def_acc(rt, rp, atom_cstr(rt, fl[i].n), V_OBJ(g), V_UNDEF, P_C);
  }
  rt->regexp_iter_proto = obj_alloc(rt, JC_OBJECT, rt->iterator_proto);
  define_native(rt, rt->regexp_iter_proto, "next", rxiter_next, 0);
  obj_def(rt, rt->regexp_iter_proto, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "RegExp String Iterator")), P_C);
  define_val(rt, rt->global, "RegExp", V_OBJ(c), P_HIDDEN);
}
