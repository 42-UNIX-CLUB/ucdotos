// SPDX-License-Identifier: GPL-2.0-or-later
/* Reflect. Most functions forward to the Object built-ins of the same meaning. */
#include "jsi.h"
#include <stdlib.h>

static int need_obj(js_rt *rt, jsval v) { if (!V_ISOBJ(v)) return THROW_TYPE("Reflect method called on non-object"); return 0; }

static int list_args(js_rt *rt, jsval a, jsval **out, int *n) {
  *out = NULL; *n = 0;
  if (!V_ISOBJ(a)) return THROW_TYPE("CreateListFromArrayLike called on non-object");
  long long len = js_length(rt, a);
  if (len < 0) return -1;
  jsval *v = malloc((len + 1) * sizeof(jsval));
  for (long long i = 0; i < len; i++) if (get_index(rt, a, (uint32_t)i, &v[i]) < 0) { free(v); return -1; }
  *out = v; *n = (int)len;
  return 0;
}

NATIVE(reflect_apply) {
  if (!obj_is_callable(A(0))) return THROW_TYPE("Reflect.apply target is not callable");
  jsval *args; int n;
  if (list_args(rt, A(2), &args, &n) < 0) return -1;
  int r = vm_call(rt, A(0), A(1), n, args, ret);
  free(args);
  return r;
}

NATIVE(reflect_construct) {
  if (!obj_is_ctor(A(0))) return THROW_TYPE("Reflect.construct target is not a constructor");
  jsval nt = argc > 2 ? A(2) : A(0);
  if (!obj_is_ctor(nt)) return THROW_TYPE("Reflect.construct newTarget is not a constructor");
  jsval *args; int n;
  if (list_args(rt, A(1), &args, &n) < 0) return -1;
  int r = vm_construct(rt, A(0), n, args, nt, ret);
  free(args);
  return r;
}

static int call_object(js_rt *rt, const char *name, int argc, const jsval *argv, jsval *ret) {
  jsval o;
  if (get_prop(rt, V_OBJ(rt->global), atom_cstr(rt, "Object"), &o) < 0) return -1;
  return call_method(rt, o, atom_cstr(rt, name), argc, argv, ret);
}

NATIVE(reflect_define_property) {
  if (need_obj(rt, A(0)) < 0) return -1;
  jsval r;
  jsval args[3] = { A(0), A(1), A(2) };
  if (call_object(rt, "defineProperty", 3, args, &r) < 0) {
    jsval e = js_exception(rt);
    if (V_ISOBJ(e) && obj_proto(O(e)) == rt->err_protos[E_TYPE]) { *ret = V_FALSE; return 0; }
    return throw_val(rt, e);
  }
  *ret = V_TRUE;
  return 0;
}

NATIVE(reflect_delete_property) {
  if (need_obj(rt, A(0)) < 0) return -1;
  int r;
  if (del_elem(rt, A(0), A(1), &r) < 0) { js_exception(rt); *ret = V_FALSE; return 0; }
  *ret = V_BOOL(r);
  return 0;
}

NATIVE(reflect_get) {
  if (need_obj(rt, A(0)) < 0) return -1;
  jatom a; uint32_t idx;
  int r = to_key(rt, A(1), &a, &idx);
  if (r < 0) return -1;
  if (r == 1) a = atom_index(rt, idx);
  return get_prop_recv(rt, A(0), a, argc > 2 ? A(2) : A(0), ret);
}

NATIVE(reflect_set) {
  if (need_obj(rt, A(0)) < 0) return -1;
  jatom a; uint32_t idx;
  int r = to_key(rt, A(1), &a, &idx);
  if (r < 0) return -1;
  if (r == 1) a = atom_index(rt, idx);
  if (set_prop_with_receiver(rt, A(0), a, A(2), argc > 3 ? A(3) : A(0)) < 0) {
    jsval e = js_exception(rt);
    if (V_ISOBJ(e) && obj_proto(O(e)) == rt->err_protos[E_TYPE]) { *ret = V_FALSE; return 0; }
    return throw_val(rt, e);
  }
  *ret = V_TRUE;
  return 0;
}

NATIVE(reflect_gopd) { if (need_obj(rt, A(0)) < 0) return -1; return call_object(rt, "getOwnPropertyDescriptor", argc, argv, ret); }
NATIVE(reflect_get_proto) { if (need_obj(rt, A(0)) < 0) return -1; jobj *p = obj_proto(O(A(0))); *ret = p ? V_OBJ(p) : V_NULL; return 0; }
NATIVE(reflect_set_proto) {
  if (need_obj(rt, A(0)) < 0) return -1;
  jsval p = A(1);
  if (!V_ISOBJ(p) && p != V_NULL) return THROW_TYPE("Object prototype may only be an Object or null");
  for (jobj *q = V_ISOBJ(p) ? O(p) : NULL; q; q = obj_proto(q)) if (q == O(A(0))) { *ret = V_FALSE; return 0; }
  if (!(O(A(0))->of & OF_EXT) && obj_proto(O(A(0))) != (V_ISOBJ(p) ? O(p) : NULL)) { *ret = V_FALSE; return 0; }
  obj_set_proto(rt, O(A(0)), V_ISOBJ(p) ? O(p) : NULL);
  *ret = V_TRUE;
  return 0;
}
NATIVE(reflect_has) {
  if (need_obj(rt, A(0)) < 0) return -1;
  int r = has_elem(rt, O(A(0)), A(1));
  if (r < 0) return -1;
  *ret = V_BOOL(r);
  return 0;
}
NATIVE(reflect_is_ext) { if (need_obj(rt, A(0)) < 0) return -1; *ret = V_BOOL(O(A(0))->of & OF_EXT); return 0; }
NATIVE(reflect_prevent_ext) { if (need_obj(rt, A(0)) < 0) return -1; O(A(0))->of &= ~OF_EXT; *ret = V_TRUE; return 0; }
NATIVE(reflect_own_keys) {
  if (need_obj(rt, A(0)) < 0) return -1;
  jobj *k;
  if (get_own_keys(rt, O(A(0)), 3, &k) < 0) return -1;
  *ret = V_OBJ(k);
  return 0;
}

void init_reflect(js_rt *rt) {
  jobj *r = obj_new(rt);
  define_native(rt, r, "apply", reflect_apply, 3);
  define_native(rt, r, "construct", reflect_construct, 2);
  define_native(rt, r, "defineProperty", reflect_define_property, 3);
  define_native(rt, r, "deleteProperty", reflect_delete_property, 2);
  define_native(rt, r, "get", reflect_get, 2);
  define_native(rt, r, "set", reflect_set, 3);
  define_native(rt, r, "getOwnPropertyDescriptor", reflect_gopd, 2);
  define_native(rt, r, "getPrototypeOf", reflect_get_proto, 1);
  define_native(rt, r, "setPrototypeOf", reflect_set_proto, 2);
  define_native(rt, r, "has", reflect_has, 2);
  define_native(rt, r, "isExtensible", reflect_is_ext, 1);
  define_native(rt, r, "preventExtensions", reflect_prevent_ext, 1);
  define_native(rt, r, "ownKeys", reflect_own_keys, 1);
  obj_def(rt, r, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Reflect")), P_C);
  define_val(rt, rt->global, "Reflect", V_OBJ(r), P_HIDDEN);
}
