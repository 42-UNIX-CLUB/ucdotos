// SPDX-License-Identifier: GPL-2.0-or-later
/* Type conversions, equality and comparison, as the language defines them,
 * and the helpers that throw errors. */
#include "jsi.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int to_bool(jsval v) {
  if (V_ISNUM(v)) { double d = v_num(v); return d == d && d != 0; }
  if (v == V_TRUE) return 1;
  if (V_ISSTR(v)) return S(v)->len != 0;
  if (V_ISOBJ(v) || V_ISSYM(v)) return 1;
  return 0;
}

static int is_ws(uint16_t c) {
  return c == 9 || c == 10 || c == 11 || c == 12 || c == 13 || c == 32 || c == 0xa0 || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 || c == 0x202f || c == 0x205f ||
         c == 0x3000 || c == 0xfeff;
}

double str_to_number(js_rt *rt, jstr *s) {
  s = str_flat(rt, s);
  uint32_t a = 0, b = s->len;
  while (a < b && is_ws(s->p[a])) a++;
  while (b > a && is_ws(s->p[b - 1])) b--;
  if (a == b) return 0;
  uint32_t n = b - a;
  const uint16_t *p = s->p + a;
  if (n > 2 && p[0] == '0' && (p[1] | 32) != 'e' && ((p[1] | 32) == 'x' || (p[1] | 32) == 'o' || (p[1] | 32) == 'b')) {
    int radix = (p[1] | 32) == 'x' ? 16 : (p[1] | 32) == 'o' ? 8 : 2;
    double v = 0;
    for (uint32_t i = 2; i < n; i++) {
      int c = p[i], d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if ((c | 32) >= 'a' && (c | 32) <= 'z') d = (c | 32) - 'a' + 10;
      else return NAN;
      if (d >= radix) return NAN;
      v = v * radix + d;
    }
    return v;
  }
  char buf[512];
  char *t = n < sizeof buf ? buf : malloc(n + 1);
  if (!t) return NAN;
  for (uint32_t i = 0; i < n; i++) { if (p[i] >= 128) { if (t != buf) free(t); return NAN; } t[i] = (char)p[i]; }
  t[n] = 0;
  double r;
  const char *q = t;
  int neg = 0;
  if (*q == '+' || *q == '-') neg = *q++ == '-';
  if (!strcmp(q, "Infinity")) r = neg ? -INFINITY : INFINITY;
  else {
    const char *end;
    r = js_strtod(t, &end);
    if (end != t + n || end == t) r = NAN;
    /* a lone sign or dot is not a number */
    else if ((*q < '0' || *q > '9') && *q != '.') r = NAN;
  }
  if (t != buf) free(t);
  return r;
}

int to_primitive(js_rt *rt, jsval v, int hint, jsval *out) {
  if (!V_ISOBJ(v)) { *out = v; return 0; }
  jsval ex;
  if (get_prop(rt, v, &rt->s_toPrimitive->h, &ex) < 0) return -1;
  if (!V_ISNULLISH(ex)) {
    if (!obj_is_callable(ex)) return THROW_TYPE("Symbol.toPrimitive is not a function");
    jsval h = V_STR(hint == 2 ? ATOM_STR(rt->a_string) : hint == 1 ? ATOM_STR(rt->a_number) : ATOM_STR(rt->a_default_));
    jsval r;
    if (vm_call(rt, ex, v, 1, &h, &r) < 0) return -1;
    if (V_ISOBJ(r)) return THROW_TYPE("Cannot convert object to primitive value");
    *out = r;
    return 0;
  }
  jatom order[2] = { rt->a_valueOf, rt->a_toString };
  if (hint == 2) { order[0] = rt->a_toString; order[1] = rt->a_valueOf; }
  for (int i = 0; i < 2; i++) {
    jsval f, r;
    if (get_prop(rt, v, order[i], &f) < 0) return -1;
    if (obj_is_callable(f)) {
      if (vm_call(rt, f, v, 0, NULL, &r) < 0) return -1;
      if (!V_ISOBJ(r)) { *out = r; return 0; }
    }
  }
  return THROW_TYPE("Cannot convert object to primitive value");
}

int to_number(js_rt *rt, jsval v, double *out) {
  if (LIKELY(V_ISNUM(v))) { *out = v_num(v); return 0; }
  if (V_ISSTR(v)) { *out = str_to_number(rt, S(v)); return 0; }
  if (v == V_UNDEF) { *out = NAN; return 0; }
  if (v == V_NULL || v == V_FALSE) { *out = 0; return 0; }
  if (v == V_TRUE) { *out = 1; return 0; }
  if (V_ISSYM(v)) return THROW_TYPE("Cannot convert a Symbol value to a number");
  if (V_ISOBJ(v)) {
    jsval p;
    if (to_primitive(rt, v, 1, &p) < 0) return -1;
    return to_number(rt, p, out);
  }
  *out = NAN;
  return 0;
}

int to_numeric(js_rt *rt, jsval v, jsval *out) {
  double d;
  if (to_number(rt, v, &d) < 0) return -1;
  *out = V_NUM(d);
  return 0;
}

jstr *to_string(js_rt *rt, jsval v) {
  if (V_ISSTR(v)) return S(v);
  if (V_ISNUM(v)) return num_to_str(rt, v_num(v));
  if (v == V_UNDEF) return ATOM_STR(rt->a_undefined);
  if (v == V_NULL) return ATOM_STR(rt->a_null_);
  if (v == V_TRUE) return ATOM_STR(rt->a_true_);
  if (v == V_FALSE) return ATOM_STR(rt->a_false_);
  if (V_ISSYM(v)) { THROW_TYPE("Cannot convert a Symbol value to a string"); return NULL; }
  if (V_ISOBJ(v)) {
    jsval p;
    if (to_primitive(rt, v, 2, &p) < 0) return NULL;
    return to_string(rt, p);
  }
  return ATOM_STR(rt->a_empty);
}

jobj *to_object(js_rt *rt, jsval v) {
  if (V_ISOBJ(v)) return O(v);
  if (V_ISNULLISH(v)) { THROW_TYPE("Cannot convert undefined or null to object"); return NULL; }
  jobj *o;
  if (V_ISNUM(v)) o = obj_alloc(rt, JC_NUMBER, rt->number_proto);
  else if (V_ISSTR(v)) o = obj_alloc(rt, JC_STRING, rt->string_proto);
  else if (V_ISBOOL(v)) o = obj_alloc(rt, JC_BOOLEAN, rt->boolean_proto);
  else o = obj_alloc(rt, JC_SYMBOL, rt->symbol_proto);
  o->u.prim.v = v;
  return o;
}

int32_t to_int32_d(double d) {
  if (LIKELY(d >= -2147483648.0 && d <= 2147483647.0)) return (int32_t)d;
  if (!isfinite(d)) return 0;
  d = trunc(d);
  d = fmod(d, 4294967296.0);
  if (d < 0) d += 4294967296.0;
  return (int32_t)(uint32_t)d;
}

int to_int32(js_rt *rt, jsval v, int32_t *out) {
  double d;
  if (to_number(rt, v, &d) < 0) return -1;
  *out = to_int32_d(d);
  return 0;
}

int to_uint32(js_rt *rt, jsval v, uint32_t *out) {
  double d;
  if (to_number(rt, v, &d) < 0) return -1;
  *out = (uint32_t)to_int32_d(d);
  return 0;
}

int to_integer(js_rt *rt, jsval v, double *out) {
  double d;
  if (to_number(rt, v, &d) < 0) return -1;
  if (d != d) d = 0;
  else if (isfinite(d)) d = trunc(d) + 0.0; /* + 0.0 turns -0 into +0 */
  *out = d;
  return 0;
}

int to_length(js_rt *rt, jsval v, double *out) {
  double d;
  if (to_integer(rt, v, &d) < 0) return -1;
  if (d < 0) d = 0;
  if (d > 9007199254740991.0) d = 9007199254740991.0;
  *out = d;
  return 0;
}

/* A relative index (negative counts from the end) clamped to [0, len]. */
int to_index_rel(js_rt *rt, jsval v, double len, double dflt, double *out) {
  if (v == V_UNDEF) { *out = dflt; return 0; }
  double d;
  if (to_integer(rt, v, &d) < 0) return -1;
  if (d < 0) { d += len; if (d < 0) d = 0; }
  else if (d > len) d = len;
  *out = d;
  return 0;
}

const char *typeof_str(jsval v) {
  if (V_ISNUM(v)) return "number";
  if (V_ISSTR(v)) return "string";
  if (v == V_UNDEF) return "undefined";
  if (V_ISBOOL(v)) return "boolean";
  if (V_ISSYM(v)) return "symbol";
  if (V_ISOBJ(v)) return obj_is_callable(v) ? "function" : "object";
  return "object";
}

jatom typeof_atom(js_rt *rt, jsval v) {
  if (V_ISNUM(v)) return rt->a_number;
  if (V_ISSTR(v)) return rt->a_string;
  if (v == V_UNDEF) return rt->a_undefined;
  if (V_ISBOOL(v)) return rt->a_boolean;
  if (V_ISSYM(v)) return rt->a_symbol;
  if (V_ISOBJ(v) && obj_is_callable(v)) return rt->a_function;
  return rt->a_object;
}

int strict_eq(js_rt *rt, jsval a, jsval b) {
  if (V_ISNUM(a) && V_ISNUM(b)) return v_num(a) == v_num(b);
  if (V_ISSTR(a) && V_ISSTR(b)) return str_eq(rt, S(a), S(b));
  return a == b;
}

int same_value_zero(js_rt *rt, jsval a, jsval b) {
  if (V_ISNUM(a) && V_ISNUM(b)) {
    double x = v_num(a), y = v_num(b);
    return x == y || (x != x && y != y);
  }
  return strict_eq(rt, a, b);
}

int same_value(js_rt *rt, jsval a, jsval b) {
  if (V_ISNUM(a) && V_ISNUM(b)) {
    double x = v_num(a), y = v_num(b);
    if (x != x) return y != y;
    if (x == 0 && y == 0) return signbit(x) == signbit(y);
    return x == y;
  }
  return strict_eq(rt, a, b);
}

int loose_eq(js_rt *rt, jsval a, jsval b, int *res) {
  for (;;) {
    if (V_ISNUM(a) && V_ISNUM(b)) { *res = v_num(a) == v_num(b); return 0; }
    if (V_ISSTR(a) && V_ISSTR(b)) { *res = str_eq(rt, S(a), S(b)); return 0; }
    if (TAGOF(a) == TAGOF(b) && !V_ISNUM(a)) {
      if (TAGOF(a) == TAG_SPECIAL) { *res = a == b || (V_ISNULLISH(a) && V_ISNULLISH(b)); return 0; }
      *res = a == b; return 0;
    }
    if (V_ISNULLISH(a) || V_ISNULLISH(b)) { *res = V_ISNULLISH(a) && V_ISNULLISH(b); return 0; }
    if (V_ISNUM(a) && V_ISSTR(b)) { *res = v_num(a) == str_to_number(rt, S(b)); return 0; }
    if (V_ISSTR(a) && V_ISNUM(b)) { *res = str_to_number(rt, S(a)) == v_num(b); return 0; }
    if (V_ISBOOL(a)) { a = V_NUM(a == V_TRUE); continue; }
    if (V_ISBOOL(b)) { b = V_NUM(b == V_TRUE); continue; }
    if (V_ISOBJ(a) && !V_ISOBJ(b)) {
      if (to_primitive(rt, a, 0, &a) < 0) return -1;
      continue;
    }
    if (V_ISOBJ(b) && !V_ISOBJ(a)) {
      if (to_primitive(rt, b, 0, &b) < 0) return -1;
      continue;
    }
    *res = 0;
    return 0;
  }
}

/* a < b. res: 1 true, 0 false, 2 undefined (NaN involved). */
int js_less(js_rt *rt, jsval a, jsval b, int left_first, int *res) {
  jsval pa, pb;
  if (left_first) {
    if (to_primitive(rt, a, 1, &pa) < 0) return -1;
    if (to_primitive(rt, b, 1, &pb) < 0) return -1;
  } else {
    if (to_primitive(rt, b, 1, &pb) < 0) return -1;
    if (to_primitive(rt, a, 1, &pa) < 0) return -1;
  }
  if (V_ISSTR(pa) && V_ISSTR(pb)) { *res = str_cmp(rt, S(pa), S(pb)) < 0; return 0; }
  double x, y;
  if (to_number(rt, pa, &x) < 0 || to_number(rt, pb, &y) < 0) return -1;
  if (x != x || y != y) { *res = 2; return 0; }
  *res = x < y;
  return 0;
}

int ordinary_has_instance(js_rt *rt, jsval c, jsval v, int *res) {
  if (!obj_is_callable(c)) { *res = 0; return 0; }
  if (O(c)->cls == JC_BOUND) return instance_of(rt, v, O(c)->u.bound.target, res);
  if (!V_ISOBJ(v)) { *res = 0; return 0; }
  jsval p;
  if (get_prop(rt, c, rt->a_prototype, &p) < 0) return -1;
  if (!V_ISOBJ(p)) return THROW_TYPE("Function has non-object prototype in instanceof check");
  for (jobj *o = obj_proto(O(v)); o; o = obj_proto(o))
    if (o == O(p)) { *res = 1; return 0; }
  *res = 0;
  return 0;
}

int instance_of(js_rt *rt, jsval v, jsval c, int *res) {
  if (!V_ISOBJ(c)) return THROW_TYPE("Right-hand side of 'instanceof' is not an object");
  jsval h;
  if (get_prop(rt, c, &rt->s_hasInstance->h, &h) < 0) return -1;
  if (!V_ISNULLISH(h) && !(V_ISOBJ(h) && O(h)->cls == JC_NATIVE && O(h)->u.nat.data == (void *)rt)) {
    jsval r;
    if (vm_call(rt, h, c, 1, &v, &r) < 0) return -1;
    *res = to_bool(r);
    return 0;
  }
  if (!obj_is_callable(c)) return THROW_TYPE("Right-hand side of 'instanceof' is not callable");
  return ordinary_has_instance(rt, c, v, res);
}

/* ---- errors ---- */

static const char *err_names[] = { "Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "URIError", "EvalError", "AggregateError" };

jobj *make_error(js_rt *rt, int kind, jstr *msg) {
  jobj *e = obj_alloc(rt, JC_ERROR, rt->err_protos[kind]);
  tmp_push(rt, V_OBJ(e));
  if (msg) obj_add(rt, e, rt->a_message, V_STR(msg), P_HIDDEN);
  error_set_stack(rt, e);
  tmp_pop(rt, 1);
  return e;
}

void error_set_stack(js_rt *rt, jobj *e) {
  /* "Name: message" followed by the call stack */
  sb b; sb_init(&b);
  jsval nm, msg;
  int pend = rt->has_exc; jsval pe = rt->exc;
  rt->has_exc = 0;
  jobj *p = e;
  int i;
  nm = V_UNDEF; msg = V_UNDEF;
  for (; p; p = obj_proto(p)) if ((i = shape_find(p->sh, rt->a_name)) >= 0 && !(p->sh->props[i].attrs & P_ACC)) { nm = p->slots[i]; break; }
  for (p = e; p; p = obj_proto(p)) if ((i = shape_find(p->sh, rt->a_message)) >= 0 && !(p->sh->props[i].attrs & P_ACC)) { msg = p->slots[i]; break; }
  if (V_ISSTR(nm)) sb_str(rt, &b, S(nm)); else sb_ascii(&b, "Error");
  if (V_ISSTR(msg) && S(msg)->len) { sb_ascii(&b, ": "); sb_str(rt, &b, S(msg)); }
  jstr *st = build_stack(rt);
  if (st && st->len) { sb_unit(&b, '\n'); sb_str(rt, &b, st); }
  jstr *s = sb_done(rt, &b);
  obj_def(rt, e, rt->a_stack, V_STR(s), P_HIDDEN);
  rt->has_exc = pend; rt->exc = pe;
}

int throw_val(js_rt *rt, jsval v) {
  rt->exc = v;
  rt->has_exc = 1;
  current_location(rt, &rt->exc_file, &rt->exc_line, 0);
  return -1;
}

int throw_err(js_rt *rt, int kind, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  jobj *e = make_error(rt, kind, str_utf8(rt, buf, strlen(buf)));
  return throw_val(rt, V_OBJ(e));
}

const char *err_name(int kind) { return err_names[kind]; }

/* A short description of a value for error messages. Never throws. */
jstr *val_to_display(js_rt *rt, jsval v) {
  if (V_ISSTR(v)) return S(v);
  if (V_ISSYM(v)) return str_cstr(rt, "Symbol()");
  if (V_ISOBJ(v)) {
    if (obj_is_callable(v)) return str_cstr(rt, "function");
    if (O(v)->cls == JC_ARRAY) return str_cstr(rt, "[object Array]");
    return str_cstr(rt, "[object Object]");
  }
  return to_string(rt, v);
}
