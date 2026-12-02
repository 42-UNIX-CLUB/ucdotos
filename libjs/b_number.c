// SPDX-License-Identifier: GPL-2.0-or-later
/* Number, Boolean and Math. */
#include "jsi.h"
#include <math.h>
#include <stdio.h>

static int this_num(js_rt *rt, jsval t, double *d) {
  if (V_ISNUM(t)) { *d = v_num(t); return 0; }
  if (V_ISOBJ(t) && O(t)->cls == JC_NUMBER) { *d = v_num(O(t)->u.prim.v); return 0; }
  return THROW_TYPE("Number.prototype method requires that 'this' be a Number");
}

NATIVE(number_ctor) {
  double d = 0;
  if (argc && to_number(rt, argv[0], &d) < 0) return -1;
  if (rt->new_target != V_UNDEF) {
    jobj *o = obj_create_from_ctor(rt, rt->new_target, rt->number_proto, JC_NUMBER);
    if (!o) return -1;
    o->u.prim.v = V_NUM(d);
    *ret = V_OBJ(o);
    return 0;
  }
  *ret = V_NUM(d);
  return 0;
}

NATIVE(number_is_integer) { *ret = V_BOOL(V_ISNUM(A(0)) && isfinite(v_num(A(0))) && trunc(v_num(A(0))) == v_num(A(0))); return 0; }
NATIVE(number_is_safe_integer) {
  double d = V_ISNUM(A(0)) ? v_num(A(0)) : NAN;
  *ret = V_BOOL(isfinite(d) && trunc(d) == d && fabs(d) <= 9007199254740991.0);
  return 0;
}
NATIVE(number_is_finite) { *ret = V_BOOL(V_ISNUM(A(0)) && isfinite(v_num(A(0)))); return 0; }
NATIVE(number_is_nan) { *ret = V_BOOL(V_ISNUM(A(0)) && v_num(A(0)) != v_num(A(0))); return 0; }

NATIVE(number_to_string) {
  double d;
  if (this_num(rt, this_, &d) < 0) return -1;
  double radix = 10;
  if (A(0) != V_UNDEF && to_integer(rt, A(0), &radix) < 0) return -1;
  if (radix < 2 || radix > 36) return THROW_RANGE("toString() radix must be between 2 and 36");
  if (radix == 10) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  char buf[1200];
  dtoa_radix(d, (int)radix, buf, sizeof buf);
  *ret = V_STR(str_ascii(rt, buf, strlen(buf)));
  return 0;
}

NATIVE(number_to_fixed) {
  double d, f;
  if (this_num(rt, this_, &d) < 0 || to_integer(rt, A(0), &f) < 0) return -1;
  if (f < 0 || f > 100) return THROW_RANGE("toFixed() digits argument must be between 0 and 100");
  if (d != d || fabs(d) >= 1e21) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  char buf[256];
  dtoa_fixed(d, (int)f, buf, sizeof buf);
  *ret = V_STR(str_ascii(rt, buf, strlen(buf)));
  return 0;
}

NATIVE(number_to_precision) {
  double d, p;
  if (this_num(rt, this_, &d) < 0) return -1;
  if (A(0) == V_UNDEF) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  if (to_integer(rt, A(0), &p) < 0) return -1;
  if (!isfinite(d)) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  if (p < 1 || p > 100) return THROW_RANGE("toPrecision() argument must be between 1 and 100");
  char buf[256];
  dtoa_precision(d, (int)p, buf, sizeof buf);
  *ret = V_STR(str_ascii(rt, buf, strlen(buf)));
  return 0;
}

NATIVE(number_to_exponential) {
  double d, f = 0;
  if (this_num(rt, this_, &d) < 0) return -1;
  int autof = A(0) == V_UNDEF;
  if (!autof && to_integer(rt, A(0), &f) < 0) return -1;
  if (!isfinite(d)) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  if (f < 0 || f > 100) return THROW_RANGE("toExponential() argument must be between 0 and 100");
  char buf[256];
  dtoa_exponential(d, (int)f, autof, buf, sizeof buf);
  *ret = V_STR(str_ascii(rt, buf, strlen(buf)));
  return 0;
}

NATIVE(number_to_locale_string) {
  double d;
  if (this_num(rt, this_, &d) < 0) return -1;
  if (!isfinite(d) || fabs(d) >= 1e21) { *ret = V_STR(num_to_str(rt, d)); return 0; }
  /* en-US style: thousands separators, up to three decimals */
  char buf[256], out[320];
  dtoa_fixed(d, 3, buf, sizeof buf);
  char *dot = strchr(buf, '.');
  if (dot) { char *e = buf + strlen(buf) - 1; while (e > dot && *e == '0') *e-- = 0; if (e == dot) *e = 0; }
  dot = strchr(buf, '.');
  int neg = buf[0] == '-';
  char *ip = buf + neg;
  int il = dot ? (int)(dot - ip) : (int)strlen(ip);
  int k = 0;
  if (neg) out[k++] = '-';
  for (int i = 0; i < il; i++) { if (i && (il - i) % 3 == 0) out[k++] = ','; out[k++] = ip[i]; }
  if (dot) { strcpy(out + k, dot); k += strlen(dot); }
  out[k] = 0;
  *ret = V_STR(str_ascii(rt, out, k));
  return 0;
}

NATIVE(number_value_of) { double d; if (this_num(rt, this_, &d) < 0) return -1; *ret = V_NUM(d); return 0; }

/* ---- Boolean ---- */

NATIVE(boolean_ctor) {
  int b = to_bool(A(0));
  if (rt->new_target != V_UNDEF) {
    jobj *o = obj_create_from_ctor(rt, rt->new_target, rt->boolean_proto, JC_BOOLEAN);
    if (!o) return -1;
    o->u.prim.v = V_BOOL(b);
    *ret = V_OBJ(o);
    return 0;
  }
  *ret = V_BOOL(b);
  return 0;
}
static int this_bool(js_rt *rt, jsval t, int *b) {
  if (V_ISBOOL(t)) { *b = t == V_TRUE; return 0; }
  if (V_ISOBJ(t) && O(t)->cls == JC_BOOLEAN) { *b = O(t)->u.prim.v == V_TRUE; return 0; }
  return THROW_TYPE("Boolean.prototype method requires that 'this' be a Boolean");
}
NATIVE(boolean_to_string) { int b; if (this_bool(rt, this_, &b) < 0) return -1; *ret = V_STR(ATOM_STR(b ? rt->a_true_ : rt->a_false_)); return 0; }
NATIVE(boolean_value_of) { int b; if (this_bool(rt, this_, &b) < 0) return -1; *ret = V_BOOL(b); return 0; }

void init_number(js_rt *rt) {
  jobj *np = obj_alloc(rt, JC_NUMBER, rt->object_proto);
  np->u.prim.v = V_NUM(0);
  rt->number_proto = np;
  jobj *c = ctor_new(rt, "Number", 1, number_ctor, np);
  define_native(rt, c, "isInteger", number_is_integer, 1);
  define_native(rt, c, "isSafeInteger", number_is_safe_integer, 1);
  define_native(rt, c, "isFinite", number_is_finite, 1);
  define_native(rt, c, "isNaN", number_is_nan, 1);
  define_val(rt, c, "EPSILON", V_NUM(2.220446049250313e-16), 0);
  define_val(rt, c, "MAX_SAFE_INTEGER", V_NUM(9007199254740991.0), 0);
  define_val(rt, c, "MIN_SAFE_INTEGER", V_NUM(-9007199254740991.0), 0);
  define_val(rt, c, "MAX_VALUE", V_NUM(1.7976931348623157e308), 0);
  define_val(rt, c, "MIN_VALUE", V_NUM(5e-324), 0);
  define_val(rt, c, "NaN", V_NUM(NAN), 0);
  define_val(rt, c, "POSITIVE_INFINITY", V_NUM(INFINITY), 0);
  define_val(rt, c, "NEGATIVE_INFINITY", V_NUM(-INFINITY), 0);
  define_native(rt, np, "toString", number_to_string, 1);
  define_native(rt, np, "toFixed", number_to_fixed, 1);
  define_native(rt, np, "toPrecision", number_to_precision, 1);
  define_native(rt, np, "toExponential", number_to_exponential, 1);
  define_native(rt, np, "toLocaleString", number_to_locale_string, 0);
  define_native(rt, np, "valueOf", number_value_of, 0);
  define_val(rt, rt->global, "Number", V_OBJ(c), P_HIDDEN);

  jobj *bp = obj_alloc(rt, JC_BOOLEAN, rt->object_proto);
  bp->u.prim.v = V_FALSE;
  rt->boolean_proto = bp;
  jobj *bc = ctor_new(rt, "Boolean", 1, boolean_ctor, bp);
  define_native(rt, bp, "toString", boolean_to_string, 0);
  define_native(rt, bp, "valueOf", boolean_value_of, 0);
  define_val(rt, rt->global, "Boolean", V_OBJ(bc), P_HIDDEN);
}

/* ---- Math ---- */

typedef double (*fn1)(double);
NATIVE(math_fn1) {
  double d;
  if (to_number(rt, A(0), &d) < 0) return -1;
  *ret = V_NUM(((fn1)data)(d));
  return 0;
}

static double js_round(double x) {
  if (!isfinite(x) || x == 0) return x;
  if (x > 0 && x < 0.5) return 0.0;
  if (x < 0 && x >= -0.5) return -0.0;
  double r = floor(x);
  if (x - r >= 0.5) r += 1;
  return r;
}
static double js_sign(double x) { return x != x ? x : x > 0 ? 1 : x < 0 ? -1 : x; }
static double js_fround(double x) { return (double)(float)x; }
static double js_abs(double x) { return fabs(x); }
static double js_floor(double x) { return floor(x); }
static double js_ceil(double x) { return ceil(x); }
static double js_trunc(double x) { return trunc(x); }
static double js_sqrt(double x) { return sqrt(x); }
static double js_cbrt(double x) {
  double r = cbrt(x), k = round(r);
  return k * k * k == x ? k : r; /* exact for perfect cubes */
}

NATIVE(math_atan2) { double y, x; if (to_number(rt, A(0), &y) < 0 || to_number(rt, A(1), &x) < 0) return -1; *ret = V_NUM(atan2(y, x)); return 0; }
NATIVE(math_pow) {
  double x, y;
  if (to_number(rt, A(0), &x) < 0 || to_number(rt, A(1), &y) < 0) return -1;
  *ret = V_NUM((y != y || ((x == 1 || x == -1) && isinf(y))) ? NAN : pow(x, y));
  return 0;
}
NATIVE(math_imul) { int32_t a, b; if (to_int32(rt, A(0), &a) < 0 || to_int32(rt, A(1), &b) < 0) return -1; *ret = V_NUM((int32_t)((uint32_t)a * (uint32_t)b)); return 0; }
NATIVE(math_clz32) { uint32_t a; if (to_uint32(rt, A(0), &a) < 0) return -1; *ret = V_NUM(a ? __builtin_clz(a) : 32); return 0; }

static int minmax(js_rt *rt, int argc, const jsval *argv, jsval *ret, int is_max) {
  double r = is_max ? -INFINITY : INFINITY;
  int nan = 0;
  for (int i = 0; i < argc; i++) {
    double d;
    if (to_number(rt, argv[i], &d) < 0) return -1;
    if (d != d) nan = 1;
    else if (is_max ? (d > r || (d == 0 && r == 0 && !signbit(d))) : (d < r || (d == 0 && r == 0 && signbit(d)))) r = d;
  }
  *ret = V_NUM(nan ? NAN : r);
  return 0;
}
NATIVE(math_max) { return minmax(rt, argc, argv, ret, 1); }
NATIVE(math_min) { return minmax(rt, argc, argv, ret, 0); }

NATIVE(math_hypot) {
  double s = 0, mx = 0;
  int inf = 0, nan = 0;
  double vals[64];
  int n = argc < 64 ? argc : 64;
  for (int i = 0; i < n; i++) {
    if (to_number(rt, argv[i], &vals[i]) < 0) return -1;
    if (isinf(vals[i])) inf = 1;
    if (vals[i] != vals[i]) nan = 1;
    if (fabs(vals[i]) > mx) mx = fabs(vals[i]);
  }
  if (inf) { *ret = V_NUM(INFINITY); return 0; }
  if (nan) { *ret = V_NUM(NAN); return 0; }
  if (mx == 0) { *ret = V_NUM(0); return 0; }
  for (int i = 0; i < n; i++) { double t = vals[i] / mx; s += t * t; }
  *ret = V_NUM(mx * sqrt(s));
  return 0;
}

NATIVE(math_random) {
  uint64_t x = rt->rng;
  x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
  rt->rng = x;
  uint64_t r = x * 0x2545f4914f6cdd1dull;
  *ret = V_NUM((double)(r >> 11) / 9007199254740992.0);
  return 0;
}

void init_math(js_rt *rt) {
  jobj *m = obj_new(rt);
  static const struct { const char *n; fn1 f; } f1[] = {
    { "abs", js_abs }, { "acos", acos }, { "acosh", acosh }, { "asin", asin }, { "asinh", asinh }, { "atan", atan },
    { "atanh", atanh }, { "cbrt", js_cbrt }, { "ceil", js_ceil }, { "cos", cos }, { "cosh", cosh }, { "exp", exp },
    { "expm1", expm1 }, { "floor", js_floor }, { "fround", js_fround }, { "log", log }, { "log1p", log1p },
    { "log10", log10 }, { "log2", log2 }, { "round", js_round }, { "sign", js_sign }, { "sin", sin }, { "sinh", sinh },
    { "sqrt", js_sqrt }, { "tan", tan }, { "tanh", tanh }, { "trunc", js_trunc },
  };
  for (size_t i = 0; i < sizeof f1 / sizeof *f1; i++) {
    jobj *f = native_new(rt, f1[i].n, 1, math_fn1, (void *)f1[i].f);
    define_val(rt, m, f1[i].n, V_OBJ(f), P_HIDDEN);
  }
  define_native(rt, m, "atan2", math_atan2, 2);
  define_native(rt, m, "pow", math_pow, 2);
  define_native(rt, m, "imul", math_imul, 2);
  define_native(rt, m, "clz32", math_clz32, 1);
  define_native(rt, m, "max", math_max, 2);
  define_native(rt, m, "min", math_min, 2);
  define_native(rt, m, "hypot", math_hypot, 2);
  define_native(rt, m, "random", math_random, 0);
  define_val(rt, m, "E", V_NUM(M_E), 0);
  define_val(rt, m, "LN10", V_NUM(M_LN10), 0);
  define_val(rt, m, "LN2", V_NUM(M_LN2), 0);
  define_val(rt, m, "LOG10E", V_NUM(M_LOG10E), 0);
  define_val(rt, m, "LOG2E", V_NUM(M_LOG2E), 0);
  define_val(rt, m, "PI", V_NUM(M_PI), 0);
  define_val(rt, m, "SQRT1_2", V_NUM(M_SQRT1_2), 0);
  define_val(rt, m, "SQRT2", V_NUM(M_SQRT2), 0);
  obj_def(rt, m, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Math")), P_C);
  define_val(rt, rt->global, "Math", V_OBJ(m), P_HIDDEN);
}
