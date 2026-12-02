// SPDX-License-Identifier: GPL-2.0-or-later
/* Array: constructor and prototype methods. Methods work on any array-like
 * `this`; dense arrays take fast paths. Values that live only in C while a
 * callback runs are kept in rooted arrays. */
#include "jsi.h"
#include <math.h>
#include <stdlib.h>

static int is_dense(jsval v) {
  if (!V_ISOBJ(v)) return 0;
  jobj *a = O(v);
  return a->cls == JC_ARRAY && a->u.arr.dlen == a->u.arr.len && !(a->of & OF_SPARSE);
}

static int this_len(js_rt *rt, jsval this_, jobj **o, double *len) {
  *o = to_object(rt, this_);
  if (!*o) return -1;
  if ((*o)->cls == JC_ARRAY) { *len = (*o)->u.arr.len; return 0; }
  jsval l;
  if (get_prop(rt, V_OBJ(*o), rt->a_length, &l) < 0) return -1;
  return to_length(rt, l, len);
}
/* methods that walk the whole array count it toward the script's time slice (js_charge) */
static inline void charge_len(js_rt *rt, double len) { rt->charge += len < 1073741824.0 ? (size_t)len : 1073741824u; }

static int get_i(js_rt *rt, jobj *o, double i, jsval *out) {
  if (i < 4294967295.0) return get_index(rt, V_OBJ(o), (uint32_t)i, out);
  return get_elem(rt, V_OBJ(o), V_NUM(i), out);
}
static int set_i(js_rt *rt, jobj *o, double i, jsval v) {
  if (i < 4294967295.0) return set_index(rt, V_OBJ(o), (uint32_t)i, v);
  return set_elem(rt, V_OBJ(o), V_NUM(i), v);
}
static int has_i(js_rt *rt, jobj *o, double i) {
  if (o->cls == JC_ARRAY && i < o->u.arr.dlen) {
    if (o->u.arr.v[(uint32_t)i] != V_HOLE) return 1;
  }
  return has_elem(rt, o, V_NUM(i));
}
static int del_i(js_rt *rt, jobj *o, double i) { int r; return del_elem(rt, V_OBJ(o), V_NUM(i), &r); }
static int set_len(js_rt *rt, jobj *o, double len) {
  if (o->cls == JC_ARRAY) {
    if (o->of & OF_FROZENARR) return THROW_TYPE("Cannot assign to read only property 'length' of object");
    return arr_set_len(rt, o, (uint32_t)len);
  }
  return set_prop(rt, V_OBJ(o), rt->a_length, V_NUM(len));
}

/* ---- constructor and statics ---- */

NATIVE(array_ctor) {
  jsval nt = rt->new_target;
  jobj *a;
  if (nt != V_UNDEF && nt != V_OBJ(rt->array_ctor)) {
    a = obj_create_from_ctor(rt, nt, rt->array_proto, JC_ARRAY);
    if (!a) return -1;
  } else a = arr_new(rt, 0);
  if (argc == 1 && V_ISNUM(argv[0])) {
    double d = v_num(argv[0]);
    uint32_t n;
    if (!d_u32(d, &n)) return THROW_RANGE("Invalid array length");
    if (n <= 1u << 20) {
      arr_reserve(rt, a, n);
      for (uint32_t i = 0; i < n; i++) a->u.arr.v[i] = V_HOLE;
      a->u.arr.dlen = n;
    } else a->of |= OF_SPARSE;
    a->u.arr.len = n;
  } else {
    arr_reserve(rt, a, argc);
    for (int i = 0; i < argc; i++) a->u.arr.v[i] = argv[i];
    a->u.arr.len = a->u.arr.dlen = argc;
  }
  *ret = V_OBJ(a);
  return 0;
}

NATIVE(array_is_array) { *ret = V_BOOL(V_ISOBJ(A(0)) && O(A(0))->cls == JC_ARRAY); return 0; }

NATIVE(array_of) {
  *ret = V_OBJ(arr_from(rt, argv, argc));
  return 0;
}

NATIVE(array_from) {
  jsval src = A(0), mapfn = A(1), th = A(2);
  if (mapfn != V_UNDEF && !obj_is_callable(mapfn)) return THROW_TYPE("Array.from: when provided, the second argument must be a function");
  if (V_ISNULLISH(src)) return THROW_TYPE("Array.from requires an array-like object");
  jobj *res = arr_new(rt, 0);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(res));
  jsval itm;
  if (get_prop(rt, src, &rt->s_iterator->h, &itm) < 0) { TMP_RESET(rt, m); return -1; }
  if (!V_ISNULLISH(itm)) {
    jsval it, nx;
    if (get_iterator(rt, src, &it, &nx) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, it); tmp_push(rt, nx);
    for (uint32_t k = 0;; k++) {
      jsval v; int done;
      if (iter_step(rt, it, nx, &v, &done) < 0) { TMP_RESET(rt, m); return -1; }
      if (done) break;
      if (mapfn != V_UNDEF) {
        jsval args[2] = { v, V_NUM(k) };
        tmp_push(rt, v);
        if (vm_call(rt, mapfn, th, 2, args, &v) < 0) { iter_close(rt, it); TMP_RESET(rt, m); return -1; }
        tmp_pop(rt, 1);
      }
      arr_push(rt, res, v);
    }
  } else {
    jobj *o = to_object(rt, src);
    if (!o) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, V_OBJ(o));
    double len;
    if (this_len(rt, V_OBJ(o), &o, &len) < 0) { TMP_RESET(rt, m); return -1; }
    for (double k = 0; k < len; k++) {
      if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
      jsval v;
      if (get_i(rt, o, k, &v) < 0) { TMP_RESET(rt, m); return -1; }
      if (mapfn != V_UNDEF) {
        jsval args[2] = { v, V_NUM(k) };
        if (vm_call(rt, mapfn, th, 2, args, &v) < 0) { TMP_RESET(rt, m); return -1; }
      }
      arr_push(rt, res, v);
    }
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(res);
  return 0;
}

/* ---- mutators ---- */

NATIVE(array_push) {
  if (is_dense(this_) && (O(this_)->of & OF_EXT) && !(O(this_)->of & OF_SEALARR)) {
    jobj *a = O(this_);
    if (arr_reserve(rt, a, a->u.arr.len + argc) < 0) return -1;
    for (int i = 0; i < argc; i++) a->u.arr.v[a->u.arr.dlen++] = argv[i];
    a->u.arr.len = a->u.arr.dlen;
    *ret = V_NUM(a->u.arr.len);
    return 0;
  }
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  for (int i = 0; i < argc; i++) if (set_i(rt, o, len + i, argv[i]) < 0) return -1;
  if (set_len(rt, o, len + argc) < 0) return -1;
  *ret = V_NUM(len + argc);
  return 0;
}

NATIVE(array_pop) {
  if (is_dense(this_) && !(O(this_)->of & OF_SEALARR)) {
    jobj *a = O(this_);
    if (!a->u.arr.len) { *ret = V_UNDEF; return 0; }
    jsval v = a->u.arr.v[--a->u.arr.dlen];
    a->u.arr.len--;
    if (v == V_HOLE) { v = V_UNDEF; }
    *ret = v;
    return 0;
  }
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  if (len == 0) { *ret = V_UNDEF; return set_len(rt, o, 0); }
  if (get_i(rt, o, len - 1, ret) < 0 || del_i(rt, o, len - 1) < 0) return -1;
  return set_len(rt, o, len - 1);
}

NATIVE(array_shift) {
  if (is_dense(this_) && !(O(this_)->of & OF_SEALARR)) {
    jobj *a = O(this_);
    if (!a->u.arr.len) { *ret = V_UNDEF; return 0; }
    jsval v = a->u.arr.v[0];
    memmove(a->u.arr.v, a->u.arr.v + 1, (a->u.arr.dlen - 1) * sizeof(jsval));
    a->u.arr.dlen--; a->u.arr.len--;
    *ret = v == V_HOLE ? V_UNDEF : v;
    return 0;
  }
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  if (len == 0) { *ret = V_UNDEF; return set_len(rt, o, 0); }
  if (get_i(rt, o, 0, ret) < 0) return -1;
  jsval first = *ret;
  tmp_push(rt, first);
  for (double k = 1; k < len; k++) {
    if (native_poll(rt) < 0) { tmp_pop(rt, 1); return -1; }
    jsval v;
    if (has_i(rt, o, k)) { if (get_i(rt, o, k, &v) < 0 || set_i(rt, o, k - 1, v) < 0) { tmp_pop(rt, 1); return -1; } }
    else if (del_i(rt, o, k - 1) < 0) { tmp_pop(rt, 1); return -1; }
  }
  tmp_pop(rt, 1);
  if (del_i(rt, o, len - 1) < 0) return -1;
  *ret = first;
  return set_len(rt, o, len - 1);
}

NATIVE(array_unshift) {
  if (is_dense(this_) && (O(this_)->of & OF_EXT) && !(O(this_)->of & OF_SEALARR)) {
    jobj *a = O(this_);
    if (arr_reserve(rt, a, a->u.arr.len + argc) < 0) return -1;
    memmove(a->u.arr.v + argc, a->u.arr.v, a->u.arr.dlen * sizeof(jsval));
    for (int i = 0; i < argc; i++) a->u.arr.v[i] = argv[i];
    a->u.arr.dlen += argc; a->u.arr.len += argc;
    *ret = V_NUM(a->u.arr.len);
    return 0;
  }
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  for (double k = len; k > 0; k--) {
    if (native_poll(rt) < 0) return -1;
    jsval v;
    if (has_i(rt, o, k - 1)) { if (get_i(rt, o, k - 1, &v) < 0 || set_i(rt, o, k - 1 + argc, v) < 0) return -1; }
    else if (del_i(rt, o, k - 1 + argc) < 0) return -1;
  }
  for (int i = 0; i < argc; i++) if (set_i(rt, o, i, argv[i]) < 0) return -1;
  *ret = V_NUM(len + argc);
  return set_len(rt, o, len + argc);
}

NATIVE(array_splice) {
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  double start, del;
  if (to_index_rel(rt, A(0), len, 0, &start) < 0) return -1;
  if (argc == 0) del = 0;
  else if (argc == 1) del = len - start;
  else {
    if (to_integer(rt, A(1), &del) < 0) return -1;
    if (del < 0) del = 0;
    if (del > len - start) del = len - start;
  }
  int ins = argc > 2 ? argc - 2 : 0;
  jobj *removed = arr_new(rt, (uint32_t)del);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(removed));
  if (is_dense(V_OBJ(o)) && (o->of & OF_EXT) && !(o->of & OF_SEALARR)) {
    uint32_t s = (uint32_t)start, d = (uint32_t)del, n = o->u.arr.len;
    for (uint32_t i = 0; i < d; i++) { jsval v = o->u.arr.v[s + i]; arr_push(rt, removed, v == V_HOLE ? V_UNDEF : v); }
    if (arr_reserve(rt, o, n - d + ins) < 0) { TMP_RESET(rt, m); return -1; }
    memmove(o->u.arr.v + s + ins, o->u.arr.v + s + d, (n - s - d) * sizeof(jsval));
    for (int i = 0; i < ins; i++) o->u.arr.v[s + i] = argv[2 + i];
    o->u.arr.len = o->u.arr.dlen = n - d + ins;
    TMP_RESET(rt, m);
    *ret = V_OBJ(removed);
    return 0;
  }
  for (double k = 0; k < del; k++) {
    if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
    if (has_i(rt, o, start + k)) {
      jsval v;
      if (get_i(rt, o, start + k, &v) < 0) { TMP_RESET(rt, m); return -1; }
      set_index(rt, V_OBJ(removed), (uint32_t)k, v);
    }
  }
  arr_set_len(rt, removed, (uint32_t)del);
  if (ins < del) {
    for (double k = start; k < len - del; k++) {
      if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
      jsval v;
      if (has_i(rt, o, k + del)) { if (get_i(rt, o, k + del, &v) < 0 || set_i(rt, o, k + ins, v) < 0) { TMP_RESET(rt, m); return -1; } }
      else if (del_i(rt, o, k + ins) < 0) { TMP_RESET(rt, m); return -1; }
    }
    for (double k = len; k > len - del + ins; k--) if (del_i(rt, o, k - 1) < 0) { TMP_RESET(rt, m); return -1; }
  } else if (ins > del) {
    for (double k = len - del; k > start; k--) {
      if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
      jsval v;
      if (has_i(rt, o, k + del - 1)) { if (get_i(rt, o, k + del - 1, &v) < 0 || set_i(rt, o, k + ins - 1, v) < 0) { TMP_RESET(rt, m); return -1; } }
      else if (del_i(rt, o, k + ins - 1) < 0) { TMP_RESET(rt, m); return -1; }
    }
  }
  for (int i = 0; i < ins; i++) if (set_i(rt, o, start + i, argv[2 + i]) < 0) { TMP_RESET(rt, m); return -1; }
  TMP_RESET(rt, m);
  if (set_len(rt, o, len - del + ins) < 0) return -1;
  *ret = V_OBJ(removed);
  return 0;
}

NATIVE(array_reverse) {
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (is_dense(V_OBJ(o)) && !(o->of & OF_FROZENARR)) {
    jsval *v = o->u.arr.v;
    for (uint32_t i = 0, j = o->u.arr.len; i + 1 < j; i++, j--) { jsval t = v[i]; v[i] = v[j - 1]; v[j - 1] = t; }
    *ret = V_OBJ(o);
    return 0;
  }
  for (double lo = 0, hi = len - 1; lo < hi; lo++, hi--) {
    if (native_poll(rt) < 0) return -1;
    jsval a, b;
    int ha = has_i(rt, o, lo), hb = has_i(rt, o, hi);
    if (ha < 0 || hb < 0) return -1;
    if (ha && get_i(rt, o, lo, &a) < 0) return -1;
    if (hb && get_i(rt, o, hi, &b) < 0) return -1;
    if (hb) { if (set_i(rt, o, lo, b) < 0) return -1; } else if (del_i(rt, o, lo) < 0) return -1;
    if (ha) { if (set_i(rt, o, hi, a) < 0) return -1; } else if (del_i(rt, o, hi) < 0) return -1;
  }
  *ret = V_OBJ(o);
  return 0;
}

NATIVE(array_fill) {
  jobj *o; double len, s, e;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (to_index_rel(rt, A(1), len, 0, &s) < 0 || to_index_rel(rt, A(2), len, len, &e) < 0) return -1;
  for (double k = s; k < e; k++) if (native_poll(rt) < 0 || set_i(rt, o, k, A(0)) < 0) return -1;
  *ret = V_OBJ(o);
  return 0;
}

NATIVE(array_copy_within) {
  jobj *o; double len, t, s, e;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (to_index_rel(rt, A(0), len, 0, &t) < 0 || to_index_rel(rt, A(1), len, 0, &s) < 0 || to_index_rel(rt, A(2), len, len, &e) < 0) return -1;
  double cnt = fmin(e - s, len - t);
  int dir = 1;
  if (s < t && t < s + cnt) { dir = -1; s += cnt - 1; t += cnt - 1; }
  for (; cnt > 0; cnt--, s += dir, t += dir) {
    jsval v;
    if (has_i(rt, o, s)) { if (get_i(rt, o, s, &v) < 0 || set_i(rt, o, t, v) < 0) return -1; }
    else if (del_i(rt, o, t) < 0) return -1;
  }
  *ret = V_OBJ(o);
  return 0;
}

/* ---- accessors ---- */

NATIVE(array_slice) {
  jobj *o; double len, s, e;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (to_index_rel(rt, A(0), len, 0, &s) < 0 || to_index_rel(rt, A(1), len, len, &e) < 0) return -1;
  uint32_t n = e > s ? (uint32_t)(e - s) : 0;
  if (is_dense(V_OBJ(o))) { *ret = V_OBJ(arr_from(rt, o->u.arr.v + (uint32_t)s, n)); return 0; }
  jobj *res = arr_new(rt, n);
  tmp_push(rt, V_OBJ(res));
  for (uint32_t i = 0; i < n; i++) {
    if (native_poll(rt) < 0) { tmp_pop(rt, 1); return -1; }
    int h = has_i(rt, o, s + i);
    if (h < 0) { tmp_pop(rt, 1); return -1; }
    jsval v = V_HOLE;
    if (h && get_i(rt, o, s + i, &v) < 0) { tmp_pop(rt, 1); return -1; }
    if (arr_push(rt, res, v) < 0) { tmp_pop(rt, 1); return -1; }
  }
  tmp_pop(rt, 1);
  *ret = V_OBJ(res);
  return 0;
}

static int spreadable(js_rt *rt, jsval v) {
  if (!V_ISOBJ(v)) return 0;
  jsval s;
  if (get_prop(rt, v, &rt->s_isConcatSpreadable->h, &s) < 0) return -1;
  if (s != V_UNDEF) return to_bool(s);
  return O(v)->cls == JC_ARRAY;
}

NATIVE(array_concat) {
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  jobj *res = arr_new(rt, 0);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(res));
  for (int i = -1; i < argc; i++) {
    jsval e = i < 0 ? V_OBJ(o) : argv[i];
    int sp = spreadable(rt, e);
    if (sp < 0) { TMP_RESET(rt, m); return -1; }
    if (!sp) { arr_push(rt, res, e); continue; }
    if (is_dense(e)) {
      jobj *a = O(e);
      if (arr_reserve(rt, res, res->u.arr.len + a->u.arr.len) < 0) { TMP_RESET(rt, m); return -1; }
      for (uint32_t k = 0; k < a->u.arr.len; k++) arr_push(rt, res, a->u.arr.v[k]);
      continue;
    }
    jobj *eo; double len;
    if (this_len(rt, e, &eo, &len) < 0) { TMP_RESET(rt, m); return -1; }
    charge_len(rt, len);
    uint32_t base = res->u.arr.len;
    for (double k = 0; k < len; k++) {
      if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
      int h = has_i(rt, eo, k);
      if (h < 0) { TMP_RESET(rt, m); return -1; }
      jsval v = V_HOLE;
      if (h && get_i(rt, eo, k, &v) < 0) { TMP_RESET(rt, m); return -1; }
      set_index(rt, V_OBJ(res), base + (uint32_t)k, v == V_HOLE ? V_HOLE : v);
    }
    arr_set_len(rt, res, base + (uint32_t)len);
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(res);
  return 0;
}

static jobj *joining[64];
static int njoining;

NATIVE(array_join) {
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  jstr *sep = NULL;
  if (A(0) != V_UNDEF) { sep = to_string(rt, A(0)); if (!sep) return -1; }
  for (int i = 0; i < njoining; i++) if (joining[i] == o) { *ret = V_STR(ATOM_STR(rt->a_empty)); return 0; }
  if (njoining >= 64) return THROW_RANGE("Maximum call stack size exceeded");
  joining[njoining++] = o;
  uint32_t m = TMP_MARK(rt);
  if (sep) tmp_push(rt, V_STR(sep));
  sb b; sb_init(&b);
  int err = 0;
  for (double k = 0; k < len; k++) {
    if (b.oom) break;   /* past the longest string: stop now, not after len rounds */
    if (native_poll(rt) < 0) { err = 1; break; }
    if (k > 0) { if (sep) sb_str(rt, &b, sep); else sb_unit(&b, ','); }
    jsval v;
    if (get_i(rt, o, k, &v) < 0) { err = 1; break; }
    if (V_ISNULLISH(v)) continue;
    if (V_ISSTR(v)) { sb_str(rt, &b, S(v)); continue; }
    jstr *s = to_string(rt, v);
    if (!s) { err = 1; break; }
    sb_str(rt, &b, s);
  }
  njoining--;
  TMP_RESET(rt, m);
  if (err) { sb_free(&b); return -1; }
  if (b.oom) { sb_free(&b); return THROW_RANGE("Invalid string length"); }
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

NATIVE(array_to_string) {
  jsval j;
  if (get_prop(rt, this_, rt->a_join, &j) < 0) return -1;
  if (obj_is_callable(j)) return vm_call(rt, j, this_, 0, NULL, ret);
  return call_method(rt, V_OBJ(rt->object_proto), rt->a_toString, 0, NULL, ret);
}

NATIVE(array_index_of) {
  jobj *o; double len, k;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (to_index_rel(rt, A(1), len, 0, &k) < 0) return -1;
  jsval x = A(0);
  if (is_dense(V_OBJ(o))) {
    for (uint32_t i = (uint32_t)k; i < o->u.arr.len; i++) if (o->u.arr.v[i] != V_HOLE && strict_eq(rt, o->u.arr.v[i], x)) { *ret = V_NUM(i); return 0; }
    *ret = V_NUM(-1);
    return 0;
  }
  for (; k < len; k++) {
    if (native_poll(rt) < 0) return -1;
    int h = has_i(rt, o, k);
    if (h < 0) return -1;
    if (!h) continue;
    jsval v;
    if (get_i(rt, o, k, &v) < 0) return -1;
    if (strict_eq(rt, v, x)) { *ret = V_NUM(k); return 0; }
  }
  *ret = V_NUM(-1);
  return 0;
}

NATIVE(array_last_index_of) {
  jobj *o; double len, k;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (argc > 1) {
    if (to_integer(rt, A(1), &k) < 0) return -1;
    if (k < 0) k += len; else if (k > len - 1) k = len - 1;
  } else k = len - 1;
  for (; k >= 0; k--) {
    if (native_poll(rt) < 0) return -1;
    int h = has_i(rt, o, k);
    if (h < 0) return -1;
    if (!h) continue;
    jsval v;
    if (get_i(rt, o, k, &v) < 0) return -1;
    if (strict_eq(rt, v, A(0))) { *ret = V_NUM(k); return 0; }
  }
  *ret = V_NUM(-1);
  return 0;
}

NATIVE(array_includes) {
  jobj *o; double len, k;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  if (to_index_rel(rt, A(1), len, 0, &k) < 0) return -1;
  for (; k < len; k++) {
    if (native_poll(rt) < 0) return -1;
    jsval v;
    if (get_i(rt, o, k, &v) < 0) return -1;
    if (same_value_zero(rt, v, A(0))) { *ret = V_TRUE; return 0; }
  }
  *ret = V_FALSE;
  return 0;
}

NATIVE(array_at) {
  jobj *o; double len, k;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  if (to_integer(rt, A(0), &k) < 0) return -1;
  if (k < 0) k += len;
  if (k < 0 || k >= len) { *ret = V_UNDEF; return 0; }
  return get_i(rt, o, k, ret);
}

/* ---- iteration with callbacks ---- */

enum { IT_FOREACH, IT_MAP, IT_FILTER, IT_SOME, IT_EVERY, IT_FIND, IT_FINDINDEX, IT_FINDLAST, IT_FINDLASTINDEX };

static int iterate(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, int kind) {
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  jsval fn = A(0), th = A(1);
  if (!obj_is_callable(fn)) return THROW_TYPE("%s is not a function", typeof_str(fn));
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  jobj *res = NULL;
  if (kind == IT_MAP) { res = arr_new(rt, (uint32_t)fmin(len, 1 << 20)); tmp_push(rt, V_OBJ(res)); }   /* grows past that if needed */
  if (kind == IT_FILTER) { res = arr_new(rt, 0); tmp_push(rt, V_OBJ(res)); }
  int back = kind == IT_FINDLAST || kind == IT_FINDLASTINDEX;
  int skip_holes = kind <= IT_EVERY;
  for (double i = back ? len - 1 : 0; back ? i >= 0 : i < len; i += back ? -1 : 1) {
    if (native_poll(rt) < 0) goto fail;
    jsval v;
    if (skip_holes) {
      if (o->cls == JC_ARRAY && i < o->u.arr.dlen && o->u.arr.v[(uint32_t)i] != V_HOLE) v = o->u.arr.v[(uint32_t)i];
      else {
        int h = has_i(rt, o, i);
        if (h < 0) goto fail;
        if (!h) { if (kind == IT_MAP && i < 4294967295.0) { set_index(rt, V_OBJ(res), (uint32_t)i, V_HOLE); } continue; }
        if (get_i(rt, o, i, &v) < 0) goto fail;
      }
    } else if (get_i(rt, o, i, &v) < 0) goto fail;
    jsval args[3] = { v, V_NUM(i), V_OBJ(o) }, r;
    tmp_push(rt, v);
    if (vm_call(rt, fn, th, 3, args, &r) < 0) goto fail;
    tmp_pop(rt, 1);
    switch (kind) {
    case IT_MAP:
      if (i < res->u.arr.dlen || i == res->u.arr.len) { if (i == res->u.arr.len) arr_push(rt, res, r); else res->u.arr.v[(uint32_t)i] = r; }
      else set_index(rt, V_OBJ(res), (uint32_t)i, r);
      break;
    case IT_FILTER: if (to_bool(r)) arr_push(rt, res, v); break;
    case IT_SOME: if (to_bool(r)) { *ret = V_TRUE; TMP_RESET(rt, m); return 0; } break;
    case IT_EVERY: if (!to_bool(r)) { *ret = V_FALSE; TMP_RESET(rt, m); return 0; } break;
    case IT_FIND: case IT_FINDLAST: if (to_bool(r)) { *ret = v; TMP_RESET(rt, m); return 0; } break;
    case IT_FINDINDEX: case IT_FINDLASTINDEX: if (to_bool(r)) { *ret = V_NUM(i); TMP_RESET(rt, m); return 0; } break;
    }
  }
  TMP_RESET(rt, m);
  switch (kind) {
  case IT_MAP: arr_set_len(rt, res, (uint32_t)len); *ret = V_OBJ(res); break;
  case IT_FILTER: *ret = V_OBJ(res); break;
  case IT_SOME: *ret = V_FALSE; break;
  case IT_EVERY: *ret = V_TRUE; break;
  case IT_FINDINDEX: case IT_FINDLASTINDEX: *ret = V_NUM(-1); break;
  default: *ret = V_UNDEF;
  }
  return 0;
fail:
  TMP_RESET(rt, m);
  return -1;
}

NATIVE(array_for_each) { return iterate(rt, this_, argc, argv, ret, IT_FOREACH); }
NATIVE(array_map) { return iterate(rt, this_, argc, argv, ret, IT_MAP); }
NATIVE(array_filter) { return iterate(rt, this_, argc, argv, ret, IT_FILTER); }
NATIVE(array_some) { return iterate(rt, this_, argc, argv, ret, IT_SOME); }
NATIVE(array_every) { return iterate(rt, this_, argc, argv, ret, IT_EVERY); }
NATIVE(array_find) { return iterate(rt, this_, argc, argv, ret, IT_FIND); }
NATIVE(array_find_index) { return iterate(rt, this_, argc, argv, ret, IT_FINDINDEX); }
NATIVE(array_find_last) { return iterate(rt, this_, argc, argv, ret, IT_FINDLAST); }
NATIVE(array_find_last_index) { return iterate(rt, this_, argc, argv, ret, IT_FINDLASTINDEX); }

static int reduce(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, int right) {
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1;
  jsval fn = A(0);
  if (!obj_is_callable(fn)) return THROW_TYPE("%s is not a function", typeof_str(fn));
  double k = right ? len - 1 : 0;
  jsval acc;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  if (argc > 1) acc = argv[1];
  else {
    for (;;) {
      if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
      if (right ? k < 0 : k >= len) { TMP_RESET(rt, m); return THROW_TYPE("Reduce of empty array with no initial value"); }
      int h = has_i(rt, o, k);
      if (h < 0) { TMP_RESET(rt, m); return -1; }
      if (h) { if (get_i(rt, o, k, &acc) < 0) { TMP_RESET(rt, m); return -1; } k += right ? -1 : 1; break; }
      k += right ? -1 : 1;
    }
  }
  for (; right ? k >= 0 : k < len; k += right ? -1 : 1) {
    if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
    int h = has_i(rt, o, k);
    if (h < 0) { TMP_RESET(rt, m); return -1; }
    if (!h) continue;
    jsval v;
    if (get_i(rt, o, k, &v) < 0) { TMP_RESET(rt, m); return -1; }
    jsval args[4] = { acc, v, V_NUM(k), V_OBJ(o) };
    tmp_push(rt, acc); tmp_push(rt, v);
    if (vm_call(rt, fn, V_UNDEF, 4, args, &acc) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_pop(rt, 2);
  }
  TMP_RESET(rt, m);
  *ret = acc;
  return 0;
}
NATIVE(array_reduce) { return reduce(rt, this_, argc, argv, ret, 0); }
NATIVE(array_reduce_right) { return reduce(rt, this_, argc, argv, ret, 1); }

/* ---- sort: stable merge sort over a rooted copy ---- */

typedef struct { js_rt *rt; jsval cmp; jobj *keys; int err; } sortctx;

static int sort_less_eq(sortctx *sc, jsval a, jsval b, uint32_t ia, uint32_t ib) {
  /* returns 1 when a should come before or with b */
  js_rt *rt = sc->rt;
  if (a == V_UNDEF) return b == V_UNDEF;
  if (b == V_UNDEF) return 1;
  if (sc->cmp != V_UNDEF) {
    jsval args[2] = { a, b }, r;
    if (vm_call(rt, sc->cmp, V_UNDEF, 2, args, &r) < 0) { sc->err = 1; return 1; }
    double d;
    if (V_ISNUM(r)) d = v_num(r);
    else if (to_number(rt, r, &d) < 0) { sc->err = 1; return 1; }
    return !(d > 0);
  }
  if (V_ISNUM(a) && V_ISNUM(b) && 0) return v_num(a) <= v_num(b);
  jstr *sa = S(sc->keys->u.arr.v[ia]), *sb2 = S(sc->keys->u.arr.v[ib]);
  return str_cmp(rt, sa, sb2) <= 0;
}

/* sorts idx[] (indices into vals) */
static void msort(sortctx *sc, const jsval *vals, uint32_t *idx, uint32_t *tmp, uint32_t n) {
  for (uint32_t w = 1; w < n && !sc->err; w *= 2) {
    for (uint32_t lo = 0; lo < n && !sc->err; lo += 2 * w) {
      uint32_t mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
      uint32_t i = lo, j = mid, k = lo;
      while (i < mid && j < hi) {
        if (sort_less_eq(sc, vals[idx[i]], vals[idx[j]], idx[i], idx[j])) tmp[k++] = idx[i++];
        else tmp[k++] = idx[j++];
        if (sc->err) return;
      }
      while (i < mid) tmp[k++] = idx[i++];
      while (j < hi) tmp[k++] = idx[j++];
      for (k = lo; k < hi; k++) idx[k] = tmp[k];
    }
  }
}

static int num_cmp_asc(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

NATIVE(array_sort) {
  jsval cmp = A(0);
  if (cmp != V_UNDEF && !obj_is_callable(cmp)) return THROW_TYPE("The comparison function must be either a function or undefined");
  jobj *o; double len;
  if (this_len(rt, this_, &o, &len) < 0) return -1; charge_len(rt, len);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  /* collect present values */
  jobj *vals = arr_new(rt, (uint32_t)len);
  tmp_push(rt, V_OBJ(vals));
  uint32_t holes = 0;
  for (double k = 0; k < len; k++) {
    if (native_poll(rt) < 0) { TMP_RESET(rt, m); return -1; }
    int h = has_i(rt, o, k);
    if (h < 0) { TMP_RESET(rt, m); return -1; }
    if (!h) { holes++; continue; }
    jsval v;
    if (get_i(rt, o, k, &v) < 0) { TMP_RESET(rt, m); return -1; }
    arr_push(rt, vals, v);
  }
  uint32_t n = vals->u.arr.len;
  sortctx sc = { rt, cmp, NULL, 0 };
  uint32_t *idx = malloc((n + 1) * sizeof(uint32_t)), *tmp = malloc((n + 1) * sizeof(uint32_t));
  for (uint32_t i = 0; i < n; i++) idx[i] = i;
  int all_num = cmp == V_UNDEF;
  if (cmp == V_UNDEF) {
    /* string keys, computed once */
    sc.keys = arr_new(rt, n);
    tmp_push(rt, V_OBJ(sc.keys));
    for (uint32_t i = 0; i < n; i++) {
      jsval v = vals->u.arr.v[i];
      if (!V_ISNUM(v)) all_num = 0;
      jstr *s = v == V_UNDEF ? ATOM_STR(rt->a_empty) : to_string(rt, v);
      if (!s) { free(idx); free(tmp); TMP_RESET(rt, m); return -1; }
      arr_push(rt, sc.keys, V_STR(s));
    }
    (void)all_num;
  }
  msort(&sc, vals->u.arr.v, idx, tmp, n);
  if (sc.err) { free(idx); free(tmp); TMP_RESET(rt, m); return -1; }
  /* write back: sorted values, then holes */
  jobj *sorted = arr_new(rt, n);
  tmp_push(rt, V_OBJ(sorted));
  for (uint32_t i = 0; i < n; i++) arr_push(rt, sorted, vals->u.arr.v[idx[i]]);
  free(idx); free(tmp);
  for (uint32_t i = 0; i < n; i++) if (set_i(rt, o, i, sorted->u.arr.v[i]) < 0) { TMP_RESET(rt, m); return -1; }
  for (uint32_t i = n; i < n + holes; i++) if (del_i(rt, o, i) < 0) { TMP_RESET(rt, m); return -1; }
  TMP_RESET(rt, m);
  *ret = V_OBJ(o);
  (void)num_cmp_asc;
  return 0;
}

/* ---- flat ---- */

static int flatten(js_rt *rt, jobj *res, jsval src, double depth, jsval mapfn, jsval th, int lvl) {
  if (lvl > 200) return THROW_RANGE("Maximum call stack size exceeded");
  jobj *o; double len;
  if (this_len(rt, src, &o, &len) < 0) return -1; charge_len(rt, len);
  tmp_push(rt, V_OBJ(o));
  for (double k = 0; k < len; k++) {
    if (native_poll(rt) < 0) { tmp_pop(rt, 1); return -1; }
    int h = has_i(rt, o, k);
    if (h < 0) { tmp_pop(rt, 1); return -1; }
    if (!h) continue;
    jsval v;
    if (get_i(rt, o, k, &v) < 0) { tmp_pop(rt, 1); return -1; }
    if (mapfn != V_UNDEF) {
      jsval args[3] = { v, V_NUM(k), V_OBJ(o) };
      if (vm_call(rt, mapfn, th, 3, args, &v) < 0) { tmp_pop(rt, 1); return -1; }
    }
    if (depth > 0 && V_ISOBJ(v) && O(v)->cls == JC_ARRAY) {
      tmp_push(rt, v);
      int e = flatten(rt, res, v, depth - 1, V_UNDEF, V_UNDEF, lvl + 1);
      tmp_pop(rt, 1);
      if (e < 0) { tmp_pop(rt, 1); return -1; }
    } else arr_push(rt, res, v);
  }
  tmp_pop(rt, 1);
  return 0;
}

NATIVE(array_flat) {
  double d = 1;
  if (A(0) != V_UNDEF && to_integer(rt, A(0), &d) < 0) return -1;
  jobj *res = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(res));
  int e = flatten(rt, res, this_, d, V_UNDEF, V_UNDEF, 0);
  tmp_pop(rt, 1);
  *ret = V_OBJ(res);
  return e;
}

NATIVE(array_flat_map) {
  if (!obj_is_callable(A(0))) return THROW_TYPE("flatMap mapper function is not callable");
  jobj *res = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(res));
  int e = flatten(rt, res, this_, 1, A(0), A(1), 0);
  tmp_pop(rt, 1);
  *ret = V_OBJ(res);
  return e;
}

/* ---- iterators ---- */

static int make_iter(js_rt *rt, jsval this_, int kind, jsval *ret) {
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  *ret = V_OBJ(array_iter_new(rt, V_OBJ(o), kind));
  return 0;
}
NATIVE(array_keys) { return make_iter(rt, this_, 0, ret); }
NATIVE(array_values) { return make_iter(rt, this_, 1, ret); }
NATIVE(array_entries) { return make_iter(rt, this_, 2, ret); }

void init_array(js_rt *rt) {
  jobj *ap = rt->array_proto;
  jobj *c = ctor_new(rt, "Array", 1, array_ctor, ap);
  rt->array_ctor = c;
  define_native(rt, c, "isArray", array_is_array, 1);
  define_native(rt, c, "of", array_of, 0);
  define_native(rt, c, "from", array_from, 1);
  static const struct { const char *n; js_native f; int a; } m[] = {
    { "push", array_push, 1 }, { "pop", array_pop, 0 }, { "shift", array_shift, 0 }, { "unshift", array_unshift, 1 },
    { "splice", array_splice, 2 }, { "reverse", array_reverse, 0 }, { "fill", array_fill, 1 }, { "copyWithin", array_copy_within, 2 },
    { "slice", array_slice, 2 }, { "concat", array_concat, 1 }, { "join", array_join, 1 }, { "toString", array_to_string, 0 },
    { "toLocaleString", array_to_string, 0 },
    { "indexOf", array_index_of, 1 }, { "lastIndexOf", array_last_index_of, 1 }, { "includes", array_includes, 1 }, { "at", array_at, 1 },
    { "forEach", array_for_each, 1 }, { "map", array_map, 1 }, { "filter", array_filter, 1 }, { "some", array_some, 1 },
    { "every", array_every, 1 }, { "find", array_find, 1 }, { "findIndex", array_find_index, 1 }, { "findLast", array_find_last, 1 },
    { "findLastIndex", array_find_last_index, 1 }, { "reduce", array_reduce, 1 }, { "reduceRight", array_reduce_right, 1 },
    { "sort", array_sort, 1 }, { "flat", array_flat, 0 }, { "flatMap", array_flat_map, 1 }, { "keys", array_keys, 0 },
    { "entries", array_entries, 0 },
  };
  for (size_t i = 0; i < sizeof m / sizeof *m; i++) define_native(rt, ap, m[i].n, m[i].f, m[i].a);
  jobj *values = native_new(rt, "values", 0, array_values, NULL);
  rt->array_values_fn = V_OBJ(values);
  obj_def(rt, ap, atom_cstr(rt, "values"), V_OBJ(values), P_HIDDEN);
  obj_def(rt, ap, &rt->s_iterator->h, V_OBJ(values), P_HIDDEN);
  define_val(rt, rt->global, "Array", V_OBJ(c), P_HIDDEN);
}
