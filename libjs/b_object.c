// SPDX-License-Identifier: GPL-2.0-or-later
/* Object and Function: constructors, static methods, prototypes. */
#include "jsi.h"
#include <stdlib.h>
#include <stdio.h>

static int key_atom(js_rt *rt, jsval k, jatom *a) {
  uint32_t idx;
  int r = to_key(rt, k, a, &idx);
  if (r < 0) return -1;
  if (r == 1) *a = atom_index(rt, idx);
  return 0;
}

NATIVE(object_ctor) {
  jsval nt = rt->new_target;
  if (nt != V_UNDEF && nt != V_OBJ(rt->object_ctor)) {
    jobj *o = obj_create_from_ctor(rt, nt, rt->object_proto, JC_OBJECT);
    if (!o) return -1;
    *ret = V_OBJ(o);
    return 0;
  }
  jsval v = A(0);
  if (V_ISNULLISH(v)) { *ret = V_OBJ(obj_new(rt)); return 0; }
  jobj *o = to_object(rt, v);
  if (!o) return -1;
  *ret = V_OBJ(o);
  return 0;
}

/* own enumerable string keys, values or entries */
static int own_enum(js_rt *rt, jsval v, int what, jsval *ret) {
  jobj *o = to_object(rt, v);
  if (!o) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  jobj *keys;
  if (get_own_keys(rt, o, 1 | 4, &keys) < 0) { TMP_RESET(rt, m); return -1; }
  if (what == 0) { TMP_RESET(rt, m); *ret = V_OBJ(keys); return 0; }
  tmp_push(rt, V_OBJ(keys));
  jobj *res = arr_new(rt, keys->u.arr.len);
  tmp_push(rt, V_OBJ(res));
  for (uint32_t i = 0; i < keys->u.arr.len; i++) {
    jsval k = keys->u.arr.v[i], pv;
    if (get_elem(rt, V_OBJ(o), k, &pv) < 0) { TMP_RESET(rt, m); return -1; }
    if (what == 1) arr_push(rt, res, pv);
    else {
      jsval pair[2] = { k, pv };
      arr_push(rt, res, V_OBJ(arr_from(rt, pair, 2)));
    }
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(res);
  return 0;
}
NATIVE(object_keys) { return own_enum(rt, A(0), 0, ret); }
NATIVE(object_values) { return own_enum(rt, A(0), 1, ret); }
NATIVE(object_entries) { return own_enum(rt, A(0), 2, ret); }

NATIVE(object_assign) {
  jobj *t = to_object(rt, A(0));
  if (!t) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(t));
  for (int i = 1; i < argc; i++) {
    if (V_ISNULLISH(argv[i])) continue;
    jobj *s = to_object(rt, argv[i]);
    if (!s) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, V_OBJ(s));
    jobj *keys;
    if (get_own_keys(rt, s, 3, &keys) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, V_OBJ(keys));
    for (uint32_t k = 0; k < keys->u.arr.len; k++) {
      jsval key = keys->u.arr.v[k], pv; uint32_t at; int found;
      if (get_own_prop(rt, s, key, &pv, &at, &found) < 0) { TMP_RESET(rt, m); return -1; }
      if (!found || !(at & P_E)) continue;
      if (get_elem(rt, V_OBJ(s), key, &pv) < 0 || set_elem(rt, V_OBJ(t), key, pv) < 0) { TMP_RESET(rt, m); return -1; }
    }
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(t);
  return 0;
}

/* apply a property descriptor object to o[key] */
static int define_from_desc(js_rt *rt, jobj *o, jsval key, jsval desc) {
  if (!V_ISOBJ(desc)) return THROW_TYPE("Property description must be an object");
  jatom names[6] = { rt->a_enumerable, rt->a_configurable, rt->a_value, rt->a_writable, rt->a_get, rt->a_set };
  jsval vals[6]; int has[6];
  for (int i = 0; i < 6; i++) {
    has[i] = has_prop(rt, O(desc), names[i]);
    vals[i] = V_UNDEF;
    if (has[i] && get_prop(rt, desc, names[i], &vals[i]) < 0) return -1;
  }
  int is_acc = has[4] || has[5];
  if (is_acc && (has[2] || has[3])) return THROW_TYPE("Invalid property descriptor. Cannot both specify accessors and a value or writable attribute");
  if (has[4] && vals[4] != V_UNDEF && !obj_is_callable(vals[4])) return THROW_TYPE("Getter must be a function");
  if (has[5] && vals[5] != V_UNDEF && !obj_is_callable(vals[5])) return THROW_TYPE("Setter must be a function");
  jsval cur; uint32_t cat = 0; int found;
  if (get_own_prop(rt, o, key, &cur, &cat, &found) < 0) return -1;
  if (found && !(cat & P_C)) {
    /* a non-configurable property: only a writable value may change, or writable may turn off */
    int bad = (has[1] && to_bool(vals[1])) || (has[0] && to_bool(vals[0]) != !!(cat & P_E)) || is_acc != !!(cat & P_ACC);
    if (!bad && !(cat & P_ACC) && !(cat & P_W)) bad = (has[3] && to_bool(vals[3])) || (has[2] && !same_value(rt, vals[2], cur));
    if (bad) {
      jstr *ks = V_ISSYM(key) ? NULL : to_string(rt, key);
      char *k = ks ? str_to_utf8(rt, ks, NULL) : NULL;
      int r = THROW_TYPE("Cannot redefine property: %s", k ? k : "");
      free(k);
      return r;
    }
  }
  if (!found && !(o->of & OF_EXT)) return THROW_TYPE("Cannot define property, object is not extensible");
  uint32_t at = 0;
  if (has[0] ? to_bool(vals[0]) : (found && (cat & P_E))) at |= P_E;
  if (has[1] ? to_bool(vals[1]) : (found && (cat & P_C))) at |= P_C;
  jatom a;
  if (o->cls == JC_ARRAY && V_ISSTR(key) && str_eq_ascii(rt, S(key), "length")) {
    if (has[2]) {
      double d;
      if (to_number(rt, vals[2], &d) < 0) return -1;
      uint32_t n;
      if (!d_u32(d, &n)) return THROW_RANGE("Invalid array length");
      if (arr_set_len(rt, o, n) < 0) return -1;
    }
    if (has[3] && !to_bool(vals[3])) o->of |= OF_FROZENARR | OF_SEALARR;
    return 0;
  }
  if (is_acc) {
    if (key_atom(rt, key, &a) < 0) return -1;
    jsval g = has[4] ? vals[4] : V_HOLE, s = has[5] ? vals[5] : V_HOLE;
    if (found && !(cat & P_ACC)) { obj_del_own(rt, o, a); found = 0; }
    if (o->cls == JC_ARRAY) {
      uint32_t idx;
      if (to_key(rt, key, &a, &idx) == 1) { arr_spill(rt, o, idx); a = atom_index(rt, idx); if (!found) obj_del_own(rt, o, a); }
    }
    return obj_def_acc(rt, o, a, g, s, at);
  }
  if (has[3] ? to_bool(vals[3]) : (found && !(cat & P_ACC) && (cat & P_W))) at |= P_W;
  jsval val = has[2] ? vals[2] : (found && !(cat & P_ACC) ? cur : V_UNDEF);
  if (found && (cat & P_ACC)) { if (key_atom(rt, key, &a) < 0) return -1; obj_del_own(rt, o, a); }
  return def_elem(rt, o, key, val, at);
}

NATIVE(object_define_property) {
  if (!V_ISOBJ(A(0))) return THROW_TYPE("Object.defineProperty called on non-object");
  jsval k = A(1);
  if (V_ISOBJ(k)) { if (to_primitive(rt, k, 2, &k) < 0) return -1; }
  if (!V_ISSTR(k) && !V_ISSYM(k) && !V_ISNUM(k)) { jstr *s = to_string(rt, k); if (!s) return -1; k = V_STR(s); }
  if (define_from_desc(rt, O(A(0)), k, A(2)) < 0) return -1;
  *ret = A(0);
  return 0;
}

NATIVE(object_define_properties) {
  if (!V_ISOBJ(A(0))) return THROW_TYPE("Object.defineProperties called on non-object");
  jobj *props = to_object(rt, A(1));
  if (!props) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(props));
  jobj *keys;
  if (get_own_keys(rt, props, 3 | 4, &keys) < 0) { TMP_RESET(rt, m); return -1; }
  tmp_push(rt, V_OBJ(keys));
  for (uint32_t i = 0; i < keys->u.arr.len; i++) {
    jsval d;
    if (get_elem(rt, V_OBJ(props), keys->u.arr.v[i], &d) < 0 || define_from_desc(rt, O(A(0)), keys->u.arr.v[i], d) < 0) { TMP_RESET(rt, m); return -1; }
  }
  TMP_RESET(rt, m);
  *ret = A(0);
  return 0;
}

NATIVE(object_create) {
  jsval p = A(0);
  if (!V_ISOBJ(p) && p != V_NULL) return THROW_TYPE("Object prototype may only be an Object or null");
  jobj *o = obj_alloc(rt, JC_OBJECT, V_ISOBJ(p) ? O(p) : NULL);
  *ret = V_OBJ(o);
  if (argc > 1 && A(1) != V_UNDEF) {
    tmp_push(rt, *ret);
    jsval a2[2] = { *ret, A(1) }, r2;
    int e = object_define_properties(rt, V_UNDEF, 2, a2, &r2, NULL);
    tmp_pop(rt, 1);
    return e;
  }
  return 0;
}

NATIVE(object_get_proto) {
  jobj *o = to_object(rt, A(0));
  if (!o) return -1;
  jobj *p = obj_proto(o);
  *ret = p ? V_OBJ(p) : V_NULL;
  return 0;
}

NATIVE(object_set_proto) {
  jsval o = A(0), p = A(1);
  if (V_ISNULLISH(o)) return THROW_TYPE("Object.setPrototypeOf called on null or undefined");
  if (!V_ISOBJ(p) && p != V_NULL) return THROW_TYPE("Object prototype may only be an Object or null");
  if (V_ISOBJ(o)) {
    for (jobj *q = V_ISOBJ(p) ? O(p) : NULL; q; q = obj_proto(q)) if (q == O(o)) return THROW_TYPE("Cyclic __proto__ value");
    obj_set_proto(rt, O(o), V_ISOBJ(p) ? O(p) : NULL);
  }
  *ret = o;
  return 0;
}

static int keys_with(js_rt *rt, jsval v, int flags, jsval *ret) {
  jobj *o = to_object(rt, v);
  if (!o) return -1;
  jobj *k;
  if (get_own_keys(rt, o, flags, &k) < 0) return -1;
  *ret = V_OBJ(k);
  return 0;
}
NATIVE(object_names) { return keys_with(rt, A(0), 1, ret); }
NATIVE(object_symbols) { return keys_with(rt, A(0), 2, ret); }

static int make_desc(js_rt *rt, jobj *o, jsval key, jsval *ret) {
  jsval v; uint32_t at; int found;
  if (get_own_prop(rt, o, key, &v, &at, &found) < 0) return -1;
  if (!found) { *ret = V_UNDEF; return 0; }
  jobj *d = obj_new(rt);
  if (at & P_ACC) {
    jacc *a = V_PTR(v);
    obj_add(rt, d, rt->a_get, a->get, P_DEFAULT);
    obj_add(rt, d, rt->a_set, a->set, P_DEFAULT);
  } else {
    obj_add(rt, d, rt->a_value, v, P_DEFAULT);
    obj_add(rt, d, rt->a_writable, V_BOOL(at & P_W), P_DEFAULT);
  }
  obj_add(rt, d, rt->a_enumerable, V_BOOL(at & P_E), P_DEFAULT);
  obj_add(rt, d, rt->a_configurable, V_BOOL(at & P_C), P_DEFAULT);
  *ret = V_OBJ(d);
  return 0;
}

NATIVE(object_gopd) {
  jobj *o = to_object(rt, A(0));
  if (!o) return -1;
  jsval k = A(1);
  if (V_ISOBJ(k) && to_primitive(rt, k, 2, &k) < 0) return -1;
  return make_desc(rt, o, k, ret);
}

NATIVE(object_gopds) {
  jobj *o = to_object(rt, A(0));
  if (!o) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  jobj *keys, *res = obj_new(rt);
  tmp_push(rt, V_OBJ(res));
  if (get_own_keys(rt, o, 3, &keys) < 0) { TMP_RESET(rt, m); return -1; }
  tmp_push(rt, V_OBJ(keys));
  for (uint32_t i = 0; i < keys->u.arr.len; i++) {
    jsval d;
    if (make_desc(rt, o, keys->u.arr.v[i], &d) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, d);
    def_elem(rt, res, keys->u.arr.v[i], d, P_DEFAULT);
    tmp_pop(rt, 1);
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(res);
  return 0;
}

static void set_integrity(js_rt *rt, jobj *o, int freeze) {
  obj_make_dict(rt, o);
  for (uint32_t i = 0; i < o->sh->n; i++) {
    uint32_t at = o->sh->props[i].attrs & ~P_C;
    if (freeze && !(at & P_ACC)) at &= ~P_W;
    o->sh->props[i].attrs = at;
  }
  if (o->cls == JC_ARRAY || o->cls == JC_ARGUMENTS) o->of |= OF_SEALARR | (freeze ? OF_FROZENARR : 0);
  o->of &= ~OF_EXT;
  rt->ic_epoch++;
}

static int test_integrity(js_rt *rt, jobj *o, int frozen) {
  (void)rt;
  if (o->of & OF_EXT) return 0;
  for (uint32_t i = 0; i < o->sh->n; i++) {
    uint32_t at = o->sh->props[i].attrs;
    if (at & P_C) return 0;
    if (frozen && !(at & P_ACC) && (at & P_W)) return 0;
  }
  if ((o->cls == JC_ARRAY || o->cls == JC_ARGUMENTS) && o->u.arr.dlen) {
    if (!(o->of & OF_SEALARR)) return 0;
    if (frozen && !(o->of & OF_FROZENARR)) return 0;
  }
  return 1;
}

NATIVE(object_freeze) { if (V_ISOBJ(A(0))) set_integrity(rt, O(A(0)), 1); *ret = A(0); return 0; }
NATIVE(object_seal) { if (V_ISOBJ(A(0))) set_integrity(rt, O(A(0)), 0); *ret = A(0); return 0; }
NATIVE(object_prevent_ext) { if (V_ISOBJ(A(0))) { O(A(0))->of &= ~OF_EXT; if (O(A(0))->cls == JC_ARRAY) { /* new indices refused */ } } *ret = A(0); return 0; }
NATIVE(object_is_frozen) { *ret = V_BOOL(!V_ISOBJ(A(0)) || test_integrity(rt, O(A(0)), 1)); return 0; }
NATIVE(object_is_sealed) { *ret = V_BOOL(!V_ISOBJ(A(0)) || test_integrity(rt, O(A(0)), 0)); return 0; }
NATIVE(object_is_ext) { *ret = V_BOOL(V_ISOBJ(A(0)) && (O(A(0))->of & OF_EXT)); return 0; }
NATIVE(object_is) { *ret = V_BOOL(same_value(rt, A(0), A(1))); return 0; }

NATIVE(object_from_entries) {
  jobj *o = obj_new(rt);
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  jsval it, nx;
  if (get_iterator(rt, A(0), &it, &nx) < 0) { TMP_RESET(rt, m); return -1; }
  tmp_push(rt, it); tmp_push(rt, nx);
  for (;;) {
    jsval e; int done;
    if (iter_step(rt, it, nx, &e, &done) < 0) { TMP_RESET(rt, m); return -1; }
    if (done) break;
    jsval k, v;
    tmp_push(rt, e);
    if (get_index(rt, e, 0, &k) < 0 || get_index(rt, e, 1, &v) < 0) { TMP_RESET(rt, m); return -1; }
    if (V_ISOBJ(k) && to_primitive(rt, k, 2, &k) < 0) { TMP_RESET(rt, m); return -1; }
    if (def_elem(rt, o, k, v, P_DEFAULT) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_pop(rt, 1);
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(o);
  return 0;
}

NATIVE(object_has_own) {
  jobj *o = to_object(rt, A(0));
  if (!o) return -1;
  jsval v; uint32_t at; int found;
  if (get_own_prop(rt, o, A(1), &v, &at, &found) < 0) return -1;
  *ret = V_BOOL(found);
  return 0;
}

/* ---- Object.prototype ---- */

NATIVE(proto_has_own) {
  jsval k = A(0);
  if (V_ISOBJ(k) && to_primitive(rt, k, 2, &k) < 0) return -1;
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  jsval v; uint32_t at; int found;
  if (get_own_prop(rt, o, k, &v, &at, &found) < 0) return -1;
  *ret = V_BOOL(found);
  return 0;
}

NATIVE(proto_is_proto_of) {
  if (!V_ISOBJ(A(0))) { *ret = V_FALSE; return 0; }
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  for (jobj *p = obj_proto(O(A(0))); p; p = obj_proto(p)) if (p == o) { *ret = V_TRUE; return 0; }
  *ret = V_FALSE;
  return 0;
}

NATIVE(proto_prop_is_enum) {
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  jsval v; uint32_t at; int found;
  if (get_own_prop(rt, o, A(0), &v, &at, &found) < 0) return -1;
  *ret = V_BOOL(found && (at & P_E));
  return 0;
}

static const char *class_tag(jobj *o) {
  switch (o->cls) {
  case JC_ARRAY: return "Array";
  case JC_FUNCTION: case JC_NATIVE: case JC_BOUND: return "Function";
  case JC_ERROR: return "Error";
  case JC_BOOLEAN: return "Boolean";
  case JC_NUMBER: return "Number";
  case JC_STRING: return "String";
  case JC_DATE: return "Date";
  case JC_REGEXP: return "RegExp";
  case JC_ARGUMENTS: return "Arguments";
  default: return "Object";
  }
}

NATIVE(proto_to_string) {
  if (this_ == V_UNDEF) { *ret = V_STR(str_cstr(rt, "[object Undefined]")); return 0; }
  if (this_ == V_NULL) { *ret = V_STR(str_cstr(rt, "[object Null]")); return 0; }
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  jsval tag;
  if (get_prop(rt, V_OBJ(o), &rt->s_toStringTag->h, &tag) < 0) return -1;
  sb b; sb_init(&b);
  sb_ascii(&b, "[object ");
  if (V_ISSTR(tag)) sb_str(rt, &b, S(tag)); else sb_ascii(&b, class_tag(o));
  sb_unit(&b, ']');
  *ret = V_STR(sb_done(rt, &b));
  return 0;
}

NATIVE(proto_to_locale_string) { return call_method(rt, this_, rt->a_toString, 0, NULL, ret); }
NATIVE(proto_value_of) { jobj *o = to_object(rt, this_); if (!o) return -1; *ret = V_OBJ(o); return 0; }

NATIVE(proto_get_proto) {
  jobj *o = to_object(rt, this_);
  if (!o) return -1;
  jobj *p = obj_proto(o);
  *ret = p ? V_OBJ(p) : V_NULL;
  return 0;
}
NATIVE(proto_set_proto) {
  jsval p = A(0);
  if (V_ISNULLISH(this_)) return THROW_TYPE("Object.prototype.__proto__ called on null or undefined");
  if (!V_ISOBJ(this_) || (!V_ISOBJ(p) && p != V_NULL)) return 0;
  for (jobj *q = V_ISOBJ(p) ? O(p) : NULL; q; q = obj_proto(q)) if (q == O(this_)) return THROW_TYPE("Cyclic __proto__ value");
  obj_set_proto(rt, O(this_), V_ISOBJ(p) ? O(p) : NULL);
  return 0;
}

void init_object(js_rt *rt) {
  jobj *op = rt->object_proto;
  jobj *c = ctor_new(rt, "Object", 1, object_ctor, op);
  rt->object_ctor = c;
  define_native(rt, c, "keys", object_keys, 1);
  define_native(rt, c, "values", object_values, 1);
  define_native(rt, c, "entries", object_entries, 1);
  define_native(rt, c, "assign", object_assign, 2);
  define_native(rt, c, "create", object_create, 2);
  define_native(rt, c, "defineProperty", object_define_property, 3);
  define_native(rt, c, "defineProperties", object_define_properties, 2);
  define_native(rt, c, "getPrototypeOf", object_get_proto, 1);
  define_native(rt, c, "setPrototypeOf", object_set_proto, 2);
  define_native(rt, c, "getOwnPropertyNames", object_names, 1);
  define_native(rt, c, "getOwnPropertySymbols", object_symbols, 1);
  define_native(rt, c, "getOwnPropertyDescriptor", object_gopd, 2);
  define_native(rt, c, "getOwnPropertyDescriptors", object_gopds, 1);
  define_native(rt, c, "freeze", object_freeze, 1);
  define_native(rt, c, "seal", object_seal, 1);
  define_native(rt, c, "preventExtensions", object_prevent_ext, 1);
  define_native(rt, c, "isFrozen", object_is_frozen, 1);
  define_native(rt, c, "isSealed", object_is_sealed, 1);
  define_native(rt, c, "isExtensible", object_is_ext, 1);
  define_native(rt, c, "is", object_is, 2);
  define_native(rt, c, "fromEntries", object_from_entries, 1);
  define_native(rt, c, "hasOwn", object_has_own, 2);
  define_native(rt, op, "hasOwnProperty", proto_has_own, 1);
  define_native(rt, op, "isPrototypeOf", proto_is_proto_of, 1);
  define_native(rt, op, "propertyIsEnumerable", proto_prop_is_enum, 1);
  define_native(rt, op, "toString", proto_to_string, 0);
  define_native(rt, op, "toLocaleString", proto_to_locale_string, 0);
  define_native(rt, op, "valueOf", proto_value_of, 0);
  jobj *g = native_new(rt, "get __proto__", 0, proto_get_proto, NULL);
  jobj *s = native_new(rt, "set __proto__", 1, proto_set_proto, NULL);
  obj_def_acc(rt, op, rt->a___proto__, V_OBJ(g), V_OBJ(s), P_C);
  define_val(rt, rt->global, "Object", V_OBJ(c), P_HIDDEN);
}

/* ---- Function ---- */

NATIVE(function_ctor) {
  /* new Function(a, b, body): compiled as a function expression in the global scope */
  sb b; sb_init(&b);
  sb_ascii(&b, "(function anonymous(");
  for (int i = 0; i + 1 < argc; i++) {
    jstr *s = to_string(rt, argv[i]);
    if (!s) { sb_free(&b); return -1; }
    if (i) sb_unit(&b, ',');
    sb_str(rt, &b, s);
  }
  sb_ascii(&b, "\n) {\n");
  if (argc) {
    jstr *s = to_string(rt, argv[argc - 1]);
    if (!s) { sb_free(&b); return -1; }
    sb_str(rt, &b, s);
  }
  sb_ascii(&b, "\n})");
  jstr *src = sb_done(rt, &b);
  size_t n;
  char *u = str_to_utf8(rt, src, &n);
  char err[256]; int line;
  funcbc *fb = js_compile(rt, u, n, "<Function>", 0, err, sizeof err, &line);
  free(u);
  if (!fb) return throw_err(rt, E_SYNTAX, "%s", err);
  tmp_push(rt, V_P(fb));
  int r = vm_run_top(rt, fb, ret);
  tmp_pop(rt, 1);
  return r;
}

static jstr *utf8_slice(js_rt *rt, jstr *bytes, uint32_t a, uint32_t b) {
  if (b > bytes->len) b = bytes->len;
  if (a > b) a = b;
  char *t = malloc(b - a + 1);
  if (!t) return ATOM_STR(rt->a_empty);
  for (uint32_t i = a; i < b; i++) t[i - a] = (char)bytes->p[i];
  jstr *s = str_utf8(rt, t, b - a);
  free(t);
  return s;
}

jstr *func_to_string(js_rt *rt, jobj *f) {
  if (f->cls == JC_FUNCTION && f->u.fn.fb->src) {
    funcbc *fb = f->u.fn.fb;
    return utf8_slice(rt, fb->src, fb->src_start, fb->src_end);
  }
  sb b; sb_init(&b);
  sb_ascii(&b, "function ");
  jsval nm = func_name(rt, f);
  if (V_ISSTR(nm)) sb_str(rt, &b, S(nm));
  sb_ascii(&b, "() { [native code] }");
  return sb_done(rt, &b);
}

NATIVE(function_to_string) {
  if (!obj_is_callable(this_)) return THROW_TYPE("Function.prototype.toString requires that 'this' be a Function");
  *ret = V_STR(func_to_string(rt, O(this_)));
  return 0;
}

NATIVE(function_call) {
  if (!obj_is_callable(this_)) return THROW_TYPE("Function.prototype.call called on a non-function");
  return vm_call(rt, this_, A(0), argc > 1 ? argc - 1 : 0, argv + 1, ret);
}

/* array-like to a malloc'd argument list */
static int list_from_arraylike(js_rt *rt, jsval a, jsval **out, int *n) {
  *out = NULL; *n = 0;
  if (V_ISNULLISH(a)) return 0;
  if (!V_ISOBJ(a)) return THROW_TYPE("CreateListFromArrayLike called on non-object");
  long long len = js_length(rt, a);
  if (len < 0) return -1;
  if (len > 1000000) return THROW_RANGE("Too many arguments in function call");
  jsval *v = malloc((len + 1) * sizeof(jsval));
  for (long long i = 0; i < len; i++) if (get_index(rt, a, (uint32_t)i, &v[i]) < 0) { free(v); return -1; }
  *out = v; *n = (int)len;
  return 0;
}

NATIVE(function_apply) {
  if (!obj_is_callable(this_)) return THROW_TYPE("Function.prototype.apply was called on a non-function");
  jsval *args; int n;
  jsval a1 = A(1);
  if (V_ISOBJ(a1) && O(a1)->cls == JC_ARRAY && O(a1)->u.arr.dlen == O(a1)->u.arr.len) {
    /* the dense array is reachable from the caller */
    jobj *ar = O(a1);
    int hole = 0;
    for (uint32_t i = 0; i < ar->u.arr.dlen; i++) if (ar->u.arr.v[i] == V_HOLE) { hole = 1; break; }
    if (!hole) {
      uint32_t len = ar->u.arr.len;
      jsval *cp = malloc((len + 1) * sizeof(jsval));
      memcpy(cp, ar->u.arr.v, len * sizeof(jsval));
      tmp_push(rt, a1);
      int r = vm_call(rt, this_, A(0), len, cp, ret);
      tmp_pop(rt, 1);
      free(cp);
      return r;
    }
  }
  if (list_from_arraylike(rt, a1, &args, &n) < 0) return -1;
  tmp_push(rt, a1);
  int r = vm_call(rt, this_, A(0), n, args, ret);
  tmp_pop(rt, 1);
  free(args);
  return r;
}

NATIVE(function_bind) {
  if (!obj_is_callable(this_)) return THROW_TYPE("Bind must be called on a function");
  jobj *t = O(this_);
  jobj *b = obj_alloc(rt, JC_BOUND, obj_proto(t));
  b->u.bound.target = this_;
  b->u.bound.thisv = A(0);
  int nb = argc > 1 ? argc - 1 : 0;
  b->u.bound.nargs = nb;
  if (nb) { b->u.bound.args = jm_alloc(rt, nb * sizeof(jsval)); memcpy(b->u.bound.args, argv + 1, nb * sizeof(jsval)); }
  tmp_push(rt, V_OBJ(b));
  jsval len, nm;
  double l = 0;
  if (get_prop(rt, this_, rt->a_length, &len) < 0) { tmp_pop(rt, 1); return -1; }
  if (V_ISNUM(len)) { l = v_num(len) - nb; if (l < 0) l = 0; }
  if (get_prop(rt, this_, rt->a_name, &nm) < 0) { tmp_pop(rt, 1); return -1; }
  obj_add(rt, b, rt->a_length, V_NUM(l), P_C);
  jstr *ns = str_concat(rt, str_cstr(rt, "bound "), V_ISSTR(nm) ? S(nm) : ATOM_STR(rt->a_empty));
  obj_add(rt, b, rt->a_name, V_STR(ns), P_C);
  tmp_pop(rt, 1);
  *ret = V_OBJ(b);
  return 0;
}

NATIVE(function_has_instance) {
  int r;
  if (ordinary_has_instance(rt, this_, A(0), &r) < 0) return -1;
  *ret = V_BOOL(r);
  return 0;
}

NATIVE(throw_type_error) { return THROW_TYPE("'caller', 'callee', and 'arguments' properties may not be accessed"); }

void init_function(js_rt *rt) {
  jobj *fp = rt->function_proto;
  jobj *c = ctor_new(rt, "Function", 1, function_ctor, fp);
  define_native(rt, fp, "toString", function_to_string, 0);
  define_native(rt, fp, "call", function_call, 1);
  define_native(rt, fp, "apply", function_apply, 2);
  define_native(rt, fp, "bind", function_bind, 1);
  jobj *hi = native_new(rt, "[Symbol.hasInstance]", 1, function_has_instance, rt);
  obj_def(rt, fp, &rt->s_hasInstance->h, V_OBJ(hi), 0);
  rt->throw_type_error_fn = V_OBJ(native_new(rt, "", 0, throw_type_error, NULL));
  define_val(rt, rt->global, "Function", V_OBJ(c), P_HIDDEN);
}
