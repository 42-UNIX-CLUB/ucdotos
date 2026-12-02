// SPDX-License-Identifier: GPL-2.0-or-later
/* Map, Set, WeakMap, WeakSet. Entries keep insertion order; a deleted
 * entry stays as a dead slot until the table is rebuilt, so iterators that
 * hold a position keep working. WeakMap and WeakSet hold their keys
 * strongly (they are Maps that refuse primitive keys). */
#include "jsi.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>

static uint32_t val_hash(js_rt *rt, jsval k) {
  if (V_ISSTR(k)) return str_hash(rt, S(k));
  if (V_ISNUM(k)) {
    double d = v_num(k);
    if (d == 0) d = 0; /* -0 and +0 are the same key */
    jsval u = V_NUM(d);
    uint64_t x = u;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
    return (uint32_t)x;
  }
  uint64_t x = k;
  x ^= x >> 29; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 32;
  return (uint32_t)x;
}

jmap *map_new(js_rt *rt) {
  jmap *m = jm_alloc(rt, sizeof(jmap));
  memset(m, 0, sizeof *m);
  return m;
}

void map_free(js_rt *rt, jmap *m) {
  if (!m) return;
  free(m->k); free(m->v); free(m->dead); free(m->idx);
  jm_free(rt, m, sizeof *m);
}

static void map_reindex(js_rt *rt, jmap *m) {
  uint32_t sz = 8;
  while (sz < m->cap * 2) sz *= 2;
  free(m->idx);
  m->idx = calloc(sz, sizeof(uint32_t));
  if (!m->idx) { fputs("libjs: out of memory\n", stderr); abort(); }
  m->imask = sz - 1;
  for (uint32_t i = 0; i < m->n; i++) {
    if (m->dead[i]) continue;
    uint32_t h = val_hash(rt, m->k[i]) & m->imask;
    while (m->idx[h]) h = (h + 1) & m->imask;
    m->idx[h] = i + 1;
  }
}

int map_find(js_rt *rt, jmap *m, jsval k) {
  if (!m->idx) return -1;
  uint32_t h = val_hash(rt, k) & m->imask;
  for (;;) {
    uint32_t e = m->idx[h];
    if (!e) return -1;
    if (!m->dead[e - 1] && same_value_zero(rt, m->k[e - 1], k)) return (int)(e - 1);
    h = (h + 1) & m->imask;
  }
}

void map_set(js_rt *rt, jmap *m, jsval k, jsval v) {
  if (V_ISNUM(k) && v_num(k) == 0) k = V_NUM(0);
  int i = map_find(rt, m, k);
  if (i >= 0) { if (m->v) m->v[i] = v; return; }
  if (m->n == m->cap) {
    if (m->live < m->n / 2 && m->n > 16) {
      /* drop dead entries */
      uint32_t j = 0;
      for (uint32_t a = 0; a < m->n; a++) if (!m->dead[a]) { m->k[j] = m->k[a]; if (m->v) m->v[j] = m->v[a]; m->dead[j] = 0; j++; }
      m->n = j;
    } else {
      uint32_t nc = m->cap ? m->cap * 2 : 8;
      m->k = realloc(m->k, nc * sizeof(jsval));
      if (m->v) m->v = realloc(m->v, nc * sizeof(jsval));
      m->dead = realloc(m->dead, nc);
      if (!m->k || !m->dead) { fputs("libjs: out of memory\n", stderr); abort(); }
      m->cap = nc;
    }
    map_reindex(rt, m);
  }
  m->k[m->n] = k;
  if (m->v) m->v[m->n] = v;
  m->dead[m->n] = 0;
  uint32_t h = val_hash(rt, k) & m->imask;
  while (m->idx[h]) h = (h + 1) & m->imask;
  m->idx[h] = m->n + 1;
  m->n++;
  m->live++;
}

int map_delete(js_rt *rt, jmap *m, jsval k) {
  int i = map_find(rt, m, k);
  if (i < 0) return 0;
  m->dead[i] = 1;
  m->k[i] = V_UNDEF;
  if (m->v) m->v[i] = V_UNDEF;
  m->live--;
  return 1;
}

void map_clear(js_rt *rt, jmap *m) {
  (void)rt;
  for (uint32_t i = 0; i < m->n; i++) { m->dead[i] = 1; m->k[i] = V_UNDEF; if (m->v) m->v[i] = V_UNDEF; }
  m->live = 0;
}

static jmap *this_map(js_rt *rt, jsval t, int cls) {
  if (!V_ISOBJ(t) || O(t)->cls != cls) {
    static const char *n[] = { "Map", "Set", "WeakMap", "WeakSet" };
    THROW_TYPE("Method %s.prototype function called on incompatible receiver", n[cls - JC_MAP]);
    return NULL;
  }
  return O(t)->u.map;
}

static int ctor_common(js_rt *rt, int cls, jobj *proto, jsval iterable, jsval *ret) {
  if (rt->new_target == V_UNDEF) return THROW_TYPE("Constructor requires 'new'");
  jobj *o = obj_create_from_ctor(rt, rt->new_target, proto, cls);
  if (!o) return -1;
  o->u.map = map_new(rt);
  if (cls == JC_MAP || cls == JC_WEAKMAP) {
    o->u.map->v = malloc(sizeof(jsval));
  }
  *ret = V_OBJ(o);
  if (V_ISNULLISH(iterable)) return 0;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(o));
  jsval adder;
  if (get_prop(rt, V_OBJ(o), (cls == JC_MAP || cls == JC_WEAKMAP) ? rt->a_set : rt->a_add, &adder) < 0) { TMP_RESET(rt, m); return -1; }
  if (!obj_is_callable(adder)) { TMP_RESET(rt, m); return THROW_TYPE("adder is not a function"); }
  tmp_push(rt, adder);
  jsval it, nx;
  if (get_iterator(rt, iterable, &it, &nx) < 0) { TMP_RESET(rt, m); return -1; }
  tmp_push(rt, it); tmp_push(rt, nx);
  for (;;) {
    jsval e, r; int done;
    if (iter_step(rt, it, nx, &e, &done) < 0) { TMP_RESET(rt, m); return -1; }
    if (done) break;
    tmp_push(rt, e);
    if (cls == JC_MAP || cls == JC_WEAKMAP) {
      if (!V_ISOBJ(e)) { iter_close(rt, it); TMP_RESET(rt, m); return THROW_TYPE("Iterator value is not an entry object"); }
      jsval kv[2];
      if (get_index(rt, e, 0, &kv[0]) < 0 || get_index(rt, e, 1, &kv[1]) < 0) { TMP_RESET(rt, m); return -1; }
      if (vm_call(rt, adder, V_OBJ(o), 2, kv, &r) < 0) { iter_close(rt, it); TMP_RESET(rt, m); return -1; }
    } else if (vm_call(rt, adder, V_OBJ(o), 1, &e, &r) < 0) { iter_close(rt, it); TMP_RESET(rt, m); return -1; }
    tmp_pop(rt, 1);
  }
  TMP_RESET(rt, m);
  return 0;
}

NATIVE(map_ctor) { return ctor_common(rt, JC_MAP, rt->map_proto, A(0), ret); }
NATIVE(set_ctor) { return ctor_common(rt, JC_SET, rt->set_proto, A(0), ret); }
NATIVE(weakmap_ctor) { return ctor_common(rt, JC_WEAKMAP, rt->weakmap_proto, A(0), ret); }
NATIVE(weakset_ctor) { return ctor_common(rt, JC_WEAKSET, rt->weakset_proto, A(0), ret); }

#define CLS ((int)(intptr_t)data)

static int weak_key_ok(js_rt *rt, int cls, jsval k) {
  if ((cls == JC_WEAKMAP || cls == JC_WEAKSET) && !V_ISOBJ(k) && !(V_ISSYM(k) && !((jsym *)V_PTR(k))->registered))
    return THROW_TYPE("Invalid value used as weak %s key", cls == JC_WEAKMAP ? "map" : "set");
  return 0;
}

NATIVE(mm_get) {
  jmap *m = this_map(rt, this_, CLS);
  if (!m) return -1;
  int i = map_find(rt, m, A(0));
  *ret = i >= 0 ? m->v[i] : V_UNDEF;
  return 0;
}
NATIVE(mm_set) {
  jmap *m = this_map(rt, this_, CLS);
  if (!m) return -1;
  if (weak_key_ok(rt, CLS, A(0)) < 0) return -1;
  map_set(rt, m, A(0), A(1));
  *ret = this_;
  return 0;
}
NATIVE(mm_add) {
  jmap *m = this_map(rt, this_, CLS);
  if (!m) return -1;
  if (weak_key_ok(rt, CLS, A(0)) < 0) return -1;
  map_set(rt, m, A(0), V_UNDEF);
  *ret = this_;
  return 0;
}
NATIVE(mm_has) { jmap *m = this_map(rt, this_, CLS); if (!m) return -1; *ret = V_BOOL(map_find(rt, m, A(0)) >= 0); return 0; }
NATIVE(mm_delete) { jmap *m = this_map(rt, this_, CLS); if (!m) return -1; *ret = V_BOOL(map_delete(rt, m, A(0))); return 0; }
NATIVE(mm_clear) { jmap *m = this_map(rt, this_, CLS); if (!m) return -1; map_clear(rt, m); return 0; }
NATIVE(mm_size) { jmap *m = this_map(rt, this_, CLS); if (!m) return -1; *ret = V_NUM(m->live); return 0; }

NATIVE(mm_for_each) {
  jmap *m = this_map(rt, this_, CLS);
  if (!m) return -1;
  if (!obj_is_callable(A(0))) return THROW_TYPE("%s is not a function", typeof_str(A(0)));
  for (uint32_t i = 0; i < m->n; i++) {
    if (m->dead[i]) continue;
    jsval k = m->k[i], v = m->v ? m->v[i] : k, r;
    jsval args[3] = { v, k, this_ };
    if (vm_call(rt, A(0), A(1), 3, args, &r) < 0) return -1;
  }
  return 0;
}

static int make_iter(js_rt *rt, jsval this_, int cls, int kind, jsval *ret) {
  if (!this_map(rt, this_, cls)) return -1;
  jobj *it = obj_alloc(rt, cls == JC_MAP ? JC_MAPITER : JC_SETITER, cls == JC_MAP ? rt->map_iter_proto : rt->set_iter_proto);
  it->u.it.obj = this_; it->u.it.i = 0; it->u.it.kind = kind;
  *ret = V_OBJ(it);
  return 0;
}
NATIVE(map_keys) { return make_iter(rt, this_, JC_MAP, 0, ret); }
NATIVE(map_values) { return make_iter(rt, this_, JC_MAP, 1, ret); }
NATIVE(map_entries) { return make_iter(rt, this_, JC_MAP, 2, ret); }
NATIVE(set_values) { return make_iter(rt, this_, JC_SET, 1, ret); }
NATIVE(set_entries) { return make_iter(rt, this_, JC_SET, 2, ret); }

NATIVE(mapiter_next) {
  if (!V_ISOBJ(this_) || (O(this_)->cls != JC_MAPITER && O(this_)->cls != JC_SETITER)) return THROW_TYPE("next method called on incompatible receiver");
  jobj *it = O(this_);
  if (it->u.it.obj == V_UNDEF) { *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  jmap *m = O(it->u.it.obj)->u.map;
  while (it->u.it.i < m->n && m->dead[it->u.it.i]) it->u.it.i++;
  if (it->u.it.i >= m->n) { it->u.it.obj = V_UNDEF; *ret = V_OBJ(iter_result(rt, V_UNDEF, 1)); return 0; }
  uint32_t i = it->u.it.i++;
  jsval k = m->k[i], v = m->v ? m->v[i] : k, r;
  if (it->u.it.kind == 0) r = k;
  else if (it->u.it.kind == 1) r = v;
  else { jsval pair[2] = { k, v }; r = V_OBJ(arr_from(rt, pair, 2)); }
  *ret = V_OBJ(iter_result(rt, r, 0));
  return 0;
}

void init_map(js_rt *rt) {
  struct { const char *name; int cls; jobj **proto; js_native ctor; } kinds[] = {
    { "Map", JC_MAP, &rt->map_proto, map_ctor }, { "Set", JC_SET, &rt->set_proto, set_ctor },
    { "WeakMap", JC_WEAKMAP, &rt->weakmap_proto, weakmap_ctor }, { "WeakSet", JC_WEAKSET, &rt->weakset_proto, weakset_ctor },
  };
  for (int k = 0; k < 4; k++) {
    jobj *p = obj_alloc(rt, JC_OBJECT, rt->object_proto);
    *kinds[k].proto = p;
    jobj *c = ctor_new(rt, kinds[k].name, 0, kinds[k].ctor, p);
    void *d = (void *)(intptr_t)kinds[k].cls;
    int is_map = kinds[k].cls == JC_MAP || kinds[k].cls == JC_WEAKMAP;
    int weak = kinds[k].cls >= JC_WEAKMAP;
    #define DEF(n, f, a) obj_def(rt, p, atom_cstr(rt, n), V_OBJ(native_new(rt, n, a, f, d)), P_HIDDEN)
    if (is_map) { DEF("get", mm_get, 1); DEF("set", mm_set, 2); }
    else DEF("add", mm_add, 1);
    DEF("has", mm_has, 1);
    DEF("delete", mm_delete, 1);
    if (!weak) {
      DEF("clear", mm_clear, 0);
      DEF("forEach", mm_for_each, 1);
      jobj *g = native_new(rt, "get size", 0, mm_size, d);
      obj_def_acc(rt, p, rt->a_size, V_OBJ(g), V_UNDEF, P_C);
    }
    #undef DEF
    obj_def(rt, p, &rt->s_toStringTag->h, V_STR(str_cstr(rt, kinds[k].name)), P_C);
    define_val(rt, rt->global, kinds[k].name, V_OBJ(c), P_HIDDEN);
  }
  jobj *mp = rt->map_proto, *sp = rt->set_proto;
  define_native(rt, mp, "keys", map_keys, 0);
  define_native(rt, mp, "values", map_values, 0);
  jobj *me = native_new(rt, "entries", 0, map_entries, NULL);
  obj_def(rt, mp, atom_cstr(rt, "entries"), V_OBJ(me), P_HIDDEN);
  obj_def(rt, mp, &rt->s_iterator->h, V_OBJ(me), P_HIDDEN);
  jobj *sv = native_new(rt, "values", 0, set_values, NULL);
  obj_def(rt, sp, atom_cstr(rt, "values"), V_OBJ(sv), P_HIDDEN);
  obj_def(rt, sp, atom_cstr(rt, "keys"), V_OBJ(sv), P_HIDDEN);
  obj_def(rt, sp, &rt->s_iterator->h, V_OBJ(sv), P_HIDDEN);
  define_native(rt, sp, "entries", set_entries, 0);
  rt->map_iter_proto = obj_alloc(rt, JC_OBJECT, rt->iterator_proto);
  define_native(rt, rt->map_iter_proto, "next", mapiter_next, 0);
  obj_def(rt, rt->map_iter_proto, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Map Iterator")), P_C);
  rt->set_iter_proto = obj_alloc(rt, JC_OBJECT, rt->iterator_proto);
  define_native(rt, rt->set_iter_proto, "next", mapiter_next, 0);
  obj_def(rt, rt->set_iter_proto, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Set Iterator")), P_C);
}
