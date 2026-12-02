// SPDX-License-Identifier: GPL-2.0-or-later
/* Objects and their shapes.
 *
 * A shape lists the own properties of an object (key and attributes, in
 * insertion order; property i lives in slot i) and holds the prototype.
 * Objects built the same way share shapes through a transition tree, which
 * is what the VM's inline caches key on. An object with many properties, or
 * one whose properties were deleted or reconfigured, gets a dictionary shape
 * of its own that changes in place.
 *
 * Arrays keep elements in a dense vector (holes are V_HOLE). An index far
 * beyond the end becomes a named property and the array is marked sparse. */
#include "jsi.h"
#include <stdlib.h>
#include <math.h>
#include <stdio.h>

#define DICT_AFTER 64   /* properties before an object switches to a dictionary */
#define LINEAR_MAX 8    /* shapes this small are searched without an index */
#define SPARSE_GAP 4096 /* an index this far past the end makes the array sparse */

static inline uint32_t key_hash(jatom k) {
  uint32_t x = (uint32_t)(uintptr_t)k;
  x ^= x >> 16; x *= 0x45d9f3b; x ^= x >> 16;
  return x;
}

static void shape_index(js_rt *rt, shape *s) {
  if (s->n <= LINEAR_MAX) {
    if (s->hidx) { jm_free(rt, s->hidx, (s->hmask + 1) * sizeof(uint32_t)); s->hidx = NULL; s->hmask = 0; }
    return;
  }
  uint32_t sz = 16;
  while (sz < s->n * 2) sz *= 2;
  if (!s->hidx || s->hmask + 1 != sz) {
    if (s->hidx) jm_free(rt, s->hidx, (s->hmask + 1) * sizeof(uint32_t));
    s->hidx = jm_alloc(rt, sz * sizeof(uint32_t));
    s->hmask = sz - 1;
  }
  memset(s->hidx, 0, sz * sizeof(uint32_t));
  for (uint32_t i = 0; i < s->n; i++) {
    uint32_t h = key_hash(s->props[i].key) & s->hmask;
    while (s->hidx[h]) h = (h + 1) & s->hmask;
    s->hidx[h] = i + 1;
  }
}

int shape_find(shape *s, jatom key) {
  if (!s->hidx) {
    for (uint32_t i = 0; i < s->n; i++) if (s->props[i].key == key) return (int)i;
    return -1;
  }
  uint32_t h = key_hash(key) & s->hmask;
  for (;;) {
    uint32_t e = s->hidx[h];
    if (!e) return -1;
    if (s->props[e - 1].key == key) return (int)(e - 1);
    h = (h + 1) & s->hmask;
  }
}

static shape *shape_alloc(js_rt *rt, jobj *proto, uint32_t cap) {
  shape *s = gc_new(rt, sizeof(shape), GT_SHAPE);
  s->proto = proto;
  s->cap = cap;
  s->props = cap ? jm_alloc(rt, cap * sizeof(jprop)) : NULL;
  return s;
}

shape *shape_root(js_rt *rt, jobj *proto) {
  if (!proto) {
    if (!rt->null_shape) rt->null_shape = shape_alloc(rt, NULL, 0);
    return rt->null_shape;
  }
  if (!proto->rootsh) proto->rootsh = shape_alloc(rt, proto, 0);
  return proto->rootsh;
}

static shape *shape_add(js_rt *rt, shape *s, jatom key, uint32_t attrs) {
  for (uint32_t i = 0; i < s->ntr; i++)
    if (s->tr[i].key == key && s->tr[i].attrs == attrs) return s->tr[i].to;
  shape *t = shape_alloc(rt, s->proto, s->n + 1);
  if (s->n) memcpy(t->props, s->props, s->n * sizeof(jprop));
  t->props[s->n].key = key;
  t->props[s->n].attrs = attrs;
  t->n = s->n + 1;
  shape_index(rt, t);
  if (s->ntr == s->trcap) {
    uint32_t nc = s->trcap ? s->trcap * 2 : 2;
    s->tr = jm_realloc(rt, s->tr, s->trcap * sizeof(struct strans), nc * sizeof(struct strans));
    s->trcap = nc;
  }
  s->tr[s->ntr].key = key; s->tr[s->ntr].attrs = attrs; s->tr[s->ntr].to = t;
  s->ntr++;
  return t;
}

void obj_make_dict(js_rt *rt, jobj *o) {
  if (o->sh->h.flags & SH_DICT) return;
  shape *s = o->sh;
  shape *d = shape_alloc(rt, s->proto, s->n < 8 ? 8 : s->n);
  d->h.flags = SH_DICT;
  if (s->n) memcpy(d->props, s->props, s->n * sizeof(jprop));
  d->n = s->n;
  shape_index(rt, d);
  o->sh = d;
}

jobj *obj_with_shape(js_rt *rt, int cls, shape *sh) {
  jobj *o = gc_new(rt, sizeof(jobj), GT_OBJ);
  o->cls = cls;
  o->of = OF_EXT;
  o->sh = sh;
  if (sh->n) {
    o->slotcap = sh->n;
    o->slots = jm_alloc(rt, sh->n * sizeof(jsval));
    for (uint32_t i = 0; i < sh->n; i++) o->slots[i] = V_UNDEF;
  }
  return o;
}

jobj *obj_alloc(js_rt *rt, int cls, jobj *proto) { return obj_with_shape(rt, cls, shape_root(rt, proto)); }
jobj *obj_new(js_rt *rt) { return obj_with_shape(rt, JC_OBJECT, rt->empty_shape); }

void obj_set_proto(js_rt *rt, jobj *o, jobj *proto) {
  if (o->sh->proto == proto) return;
  obj_make_dict(rt, o);
  o->sh->proto = proto;
  rt->ic_epoch++;
}

void obj_slots_room(js_rt *rt, jobj *o, uint32_t n) {
  if (n <= o->slotcap) return;
  uint32_t nc = o->slotcap ? o->slotcap * 2 : 4;
  while (nc < n) nc *= 2;
  o->slots = jm_realloc(rt, o->slots, o->slotcap * sizeof(jsval), nc * sizeof(jsval));
  o->slotcap = nc;
}

int obj_add(js_rt *rt, jobj *o, jatom key, jsval v, uint32_t attrs) {
  shape *s = o->sh;
  if (o->rootsh) rt->ic_epoch++; /* a prototype gained a property: cached lookups through it may be stale */
  if (s->h.flags & SH_DICT) {
    if (s->n == s->cap) {
      uint32_t nc = s->cap * 2;
      s->props = jm_realloc(rt, s->props, s->cap * sizeof(jprop), nc * sizeof(jprop));
      s->cap = nc;
    }
    s->props[s->n].key = key; s->props[s->n].attrs = attrs;
    s->n++;
    if (s->n > LINEAR_MAX) {
      if (!s->hidx || s->n * 2 > s->hmask + 1) shape_index(rt, s);
      else {
        uint32_t h = key_hash(key) & s->hmask;
        while (s->hidx[h]) h = (h + 1) & s->hmask;
        s->hidx[h] = s->n;
      }
    }
  } else if (s->n >= DICT_AFTER) {
    obj_make_dict(rt, o);
    return obj_add(rt, o, key, v, attrs);
  } else {
    o->sh = shape_add(rt, s, key, attrs);
  }
  obj_slots_room(rt, o, o->sh->n);
  o->slots[o->sh->n - 1] = v;
  return 0;
}

int obj_find_own(jobj *o, jatom key) { return shape_find(o->sh, key); }

int obj_def(js_rt *rt, jobj *o, jatom key, jsval v, uint32_t attrs) {
  int i = shape_find(o->sh, key);
  if (i < 0) return obj_add(rt, o, key, v, attrs);
  if (o->sh->props[i].attrs != attrs) {
    obj_make_dict(rt, o);
    o->sh->props[i].attrs = attrs;
    rt->ic_epoch++;
  }
  o->slots[i] = v;
  return 0;
}

int obj_def_acc(js_rt *rt, jobj *o, jatom key, jsval get, jsval set, uint32_t attrs) {
  int i = shape_find(o->sh, key);
  jacc *a;
  if (i >= 0 && (o->sh->props[i].attrs & P_ACC)) {
    a = V_PTR(o->slots[i]);
    if (get != V_HOLE) a->get = get;
    if (set != V_HOLE) a->set = set;
    if ((o->sh->props[i].attrs & ~P_ACC) != (attrs & ~P_ACC)) { obj_make_dict(rt, o); o->sh->props[i].attrs = attrs | P_ACC; }
    return 0;
  }
  a = gc_new(rt, sizeof(jacc), GT_ACC);
  a->get = get == V_HOLE ? V_UNDEF : get;
  a->set = set == V_HOLE ? V_UNDEF : set;
  return obj_def(rt, o, key, V_P(a), (attrs & ~P_W) | P_ACC);
}

int obj_del_own(js_rt *rt, jobj *o, jatom key) {
  int i = shape_find(o->sh, key);
  if (i < 0) return 1;
  if (!(o->sh->props[i].attrs & P_C)) return 0;
  /* deleting the last property added keeps the object on the shared path */
  obj_make_dict(rt, o);
  shape *s = o->sh;
  memmove(s->props + i, s->props + i + 1, (s->n - i - 1) * sizeof(jprop));
  memmove(o->slots + i, o->slots + i + 1, (s->n - i - 1) * sizeof(jsval));
  s->n--;
  shape_index(rt, s);
  rt->ic_epoch++;
  return 1;
}

/* ---- arrays ---- */

jobj *arr_new(js_rt *rt, uint32_t cap) {
  jobj *a = obj_with_shape(rt, JC_ARRAY, rt->array_shape);
  if (cap > ARR_DENSE_MAX) cap = 0;   /* only a hint: a huge one is not reserved, arr_reserve refuses later */
  if (cap) { a->u.arr.v = jm_alloc(rt, cap * sizeof(jsval)); a->u.arr.cap = cap; }
  return a;
}

int arr_reserve(js_rt *rt, jobj *a, uint32_t n) {
  if (n <= a->u.arr.cap) return 0;
  if (n > ARR_DENSE_MAX) return throw_err(rt, E_RANGE, "Invalid array length");
  uint32_t nc = a->u.arr.cap ? a->u.arr.cap + a->u.arr.cap / 2 : 8;
  if (nc < n || nc > ARR_DENSE_MAX) nc = n;
  a->u.arr.v = jm_realloc(rt, a->u.arr.v, a->u.arr.cap * sizeof(jsval), (size_t)nc * sizeof(jsval));
  a->u.arr.cap = nc;
  return 0;
}

int arr_push(js_rt *rt, jobj *a, jsval v) {
  if (a->u.arr.dlen == a->u.arr.len) {
    if (a->u.arr.dlen == a->u.arr.cap && arr_reserve(rt, a, a->u.arr.dlen + 1) < 0) return -1;
    a->u.arr.v[a->u.arr.dlen++] = v;
    a->u.arr.len++;
    return 0;
  }
  return set_index(rt, V_OBJ(a), a->u.arr.len, v);
}

jobj *arr_from(js_rt *rt, const jsval *v, uint32_t n) {
  jobj *a = arr_new(rt, n);
  if (n) memcpy(a->u.arr.v, v, n * sizeof(jsval));
  a->u.arr.len = a->u.arr.dlen = n;
  return a;
}

uint32_t arr_len(jobj *a) { return a->u.arr.len; }

int arr_set_len(js_rt *rt, jobj *a, uint32_t len) {
  if (len < a->u.arr.dlen) {
    if (a->of & OF_SEALARR) return THROW_TYPE("Cannot delete array elements of a sealed array");
    a->u.arr.dlen = len;
  }
  if ((a->of & OF_SPARSE) && len < a->u.arr.len) {
    /* drop named index properties at or beyond the new length */
    shape *s = a->sh;
    for (int i = (int)s->n - 1; i >= 0; i--) {
      jatom k = s->props[i].key; uint32_t idx;
      if (!ATOM_ISSYM(k) && str_is_index(rt, ATOM_STR(k), &idx) && idx >= len) obj_del_own(rt, a, k);
    }
  }
  if (len > a->u.arr.len && (a->of & OF_SEALARR)) { /* growing a frozen array's length is refused too */
    if (a->of & OF_FROZENARR) return THROW_TYPE("Cannot add property, object is not extensible");
  }
  a->u.arr.len = len;
  /* shrink storage if a lot is unused */
  if (a->u.arr.cap > 64 && a->u.arr.dlen < a->u.arr.cap / 4) {
    uint32_t nc = a->u.arr.dlen < 8 ? 8 : a->u.arr.dlen;
    a->u.arr.v = jm_realloc(rt, a->u.arr.v, a->u.arr.cap * sizeof(jsval), nc * sizeof(jsval));
    a->u.arr.cap = nc;
  }
  return 0;
}

/* ---- keys ---- */

int to_key(js_rt *rt, jsval k, jatom *out, uint32_t *idx) {
  if (V_ISNUM(k)) {
    double d = v_num(k);
    uint32_t u; if (d_u32(d, &u) && u != 0xffffffffu) { *idx = u; return 1; }
    jstr *s = num_to_str(rt, d);
    *out = atom_str(rt, s);
    return 0;
  }
  if (V_ISSTR(k)) {
    jstr *s = S(k);
    if (str_is_index(rt, s, idx)) return 1;
    *out = atom_str(rt, s);
    return 0;
  }
  if (V_ISSYM(k)) { *out = V_PTR(k); return 0; }
  jsval p;
  if (V_ISOBJ(k)) { if (to_primitive(rt, k, 2, &p) < 0) return -1; return to_key(rt, p, out, idx); }
  jstr *s = to_string(rt, k);
  if (!s) return -1;
  if (str_is_index(rt, s, idx)) return 1;
  *out = atom_str(rt, s);
  return 0;
}

static int is_arraylike(jobj *o) { return o->cls == JC_ARRAY || o->cls == JC_ARGUMENTS; }

/* ---- get ---- */

static int call_getter(js_rt *rt, jsval acc, jsval recv, jsval *out) {
  jacc *a = V_PTR(acc);
  if (a->get == V_UNDEF) { *out = V_UNDEF; return 0; }
  return vm_call(rt, a->get, recv, 0, NULL, out);
}

static jobj *proto_of_prim(js_rt *rt, jsval v) {
  if (V_ISNUM(v)) return rt->number_proto;
  if (V_ISSTR(v)) return rt->string_proto;
  if (V_ISBOOL(v)) return rt->boolean_proto;
  if (V_ISSYM(v)) return rt->symbol_proto;
  return NULL;
}

static int throw_nullish_read(js_rt *rt, jsval obj, jatom key) {
  if (ATOM_ISSYM(key)) return THROW_TYPE("Cannot read properties of %s", obj == V_NULL ? "null" : "undefined");
  char *k = str_to_utf8(rt, ATOM_STR(key), NULL);
  int r = THROW_TYPE("Cannot read properties of %s (reading '%s')", obj == V_NULL ? "null" : "undefined", k ? k : "");
  free(k);
  return r;
}

static int get_index_from(js_rt *rt, jobj *o, uint32_t i, jsval recv, jsval *out);

int get_prop_recv(js_rt *rt, jsval objv, jatom key, jsval recv, jsval *out) {
  jobj *o;
  if (LIKELY(V_ISOBJ(objv))) o = O(objv);
  else {
    if (V_ISNULLISH(objv)) return throw_nullish_read(rt, objv, key);
    if (V_ISSTR(objv)) {
      if (key == rt->a_length) { *out = V_NUM(S(objv)->len); return 0; }
      uint32_t idx;
      if (!ATOM_ISSYM(key) && str_is_index(rt, ATOM_STR(key), &idx)) return get_index(rt, objv, idx, out);
    }
    o = proto_of_prim(rt, objv);
  }
  while (o) {
    if (UNLIKELY(o->cls == JC_ARRAY || o->cls == JC_STRING || o->cls == JC_ARGUMENTS)) {
      if (key == rt->a_length && o->cls == JC_ARRAY) { *out = V_NUM(o->u.arr.len); return 0; }
      if (key == rt->a_length && o->cls == JC_STRING) { *out = V_NUM(S(o->u.prim.v)->len); return 0; }
      uint32_t idx;
      if (!ATOM_ISSYM(key) && str_is_index(rt, ATOM_STR(key), &idx)) return get_index_from(rt, o, idx, recv, out);
    }
    int i = shape_find(o->sh, key);
    if (i >= 0) {
      if (UNLIKELY(o->sh->props[i].attrs & P_ACC)) return call_getter(rt, o->slots[i], recv, out);
      *out = o->slots[i];
      return 0;
    }
    o = o->sh->proto;
  }
  *out = V_UNDEF;
  return 0;
}

int get_prop(js_rt *rt, jsval obj, jatom key, jsval *out) { return get_prop_recv(rt, obj, key, obj, out); }

static int get_index_from(js_rt *rt, jobj *o, uint32_t i, jsval recv, jsval *out) {
  jatom key = NULL;
  while (o) {
    if (is_arraylike(o)) {
      if (i < o->u.arr.dlen && o->u.arr.v[i] != V_HOLE) { *out = o->u.arr.v[i]; return 0; }
      if (o->cls == JC_ARRAY && !(o->of & OF_SPARSE)) { o = o->sh->proto; continue; }
    } else if (o->cls == JC_STRING) {
      jstr *s = str_flat(rt, S(o->u.prim.v));
      if (i < s->len) { *out = V_STR(str_char(rt, s->p[i])); return 0; }
    }
    if (o->sh->n) {
      if (!key) key = atom_index(rt, i);
      int k = shape_find(o->sh, key);
      if (k >= 0) {
        if (o->sh->props[k].attrs & P_ACC) return call_getter(rt, o->slots[k], recv, out);
        *out = o->slots[k];
        return 0;
      }
    }
    o = o->sh->proto;
  }
  *out = V_UNDEF;
  return 0;
}

int get_index(js_rt *rt, jsval objv, uint32_t i, jsval *out) {
  if (LIKELY(V_ISOBJ(objv))) {
    jobj *o = O(objv);
    if (LIKELY(o->cls == JC_ARRAY) && i < o->u.arr.dlen && o->u.arr.v[i] != V_HOLE) { *out = o->u.arr.v[i]; return 0; }
    return get_index_from(rt, o, i, objv, out);
  }
  if (V_ISSTR(objv)) {
    jstr *s = str_flat(rt, S(objv));
    if (i < s->len) { *out = V_STR(str_char(rt, s->p[i])); return 0; }
    return get_index_from(rt, rt->string_proto, i, objv, out);
  }
  if (V_ISNULLISH(objv)) return THROW_TYPE("Cannot read properties of %s (reading '%u')", objv == V_NULL ? "null" : "undefined", i);
  return get_index_from(rt, proto_of_prim(rt, objv), i, objv, out);
}

int get_elem(js_rt *rt, jsval obj, jsval key, jsval *out) {
  if (V_ISNUM(key)) {
    double d = v_num(key);
    uint32_t u;
    if (d_u32(d, &u) && u != 0xffffffffu) return get_index(rt, obj, u, out);
  }
  if (V_ISNULLISH(obj)) {
    jstr *ks = V_ISSYM(key) ? NULL : to_string(rt, key);
    char *k = ks ? str_to_utf8(rt, ks, NULL) : NULL;
    int r = THROW_TYPE("Cannot read properties of %s (reading '%s')", obj == V_NULL ? "null" : "undefined", k ? k : "");
    free(k);
    return r;
  }
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  if (r < 0) return -1;
  if (r == 1) return get_index(rt, obj, idx, out);
  return get_prop(rt, obj, a, out);
}

/* ---- set ---- */

static int call_setter(js_rt *rt, jsval acc, jsval recv, jsval v) {
  jacc *a = V_PTR(acc);
  if (a->set == V_UNDEF) return THROW_TYPE("Cannot set property which has only a getter");
  jsval r;
  return vm_call(rt, a->set, recv, 1, &v, &r);
}

static int throw_readonly(js_rt *rt, jatom key) {
  if (ATOM_ISSYM(key)) return THROW_TYPE("Cannot assign to read only property");
  char *k = str_to_utf8(rt, ATOM_STR(key), NULL);
  int r = THROW_TYPE("Cannot assign to read only property '%s' of object", k ? k : "");
  free(k);
  return r;
}

int set_index(js_rt *rt, jsval objv, uint32_t i, jsval v);

static int set_prop_recv(js_rt *rt, jsval objv, jatom key, jsval v, jsval recv) {
  jobj *o;
  if (LIKELY(V_ISOBJ(objv))) o = O(objv);
  else {
    if (V_ISNULLISH(objv)) {
      char *k = ATOM_ISSYM(key) ? NULL : str_to_utf8(rt, ATOM_STR(key), NULL);
      int r = THROW_TYPE("Cannot set properties of %s (setting '%s')", objv == V_NULL ? "null" : "undefined", k ? k : "");
      free(k);
      return r;
    }
    o = proto_of_prim(rt, objv);
  }
  jobj *start = o;
  if (UNLIKELY(is_arraylike(o) || o->cls == JC_STRING)) {
    uint32_t idx;
    if (!ATOM_ISSYM(key) && str_is_index(rt, ATOM_STR(key), &idx)) return set_index(rt, objv, idx, v);
    if (key == rt->a_length && o->cls == JC_ARRAY && V_ISOBJ(recv) && O(recv) == o) {
      double d;
      if (to_number(rt, v, &d) < 0) return -1;
      uint32_t n;
      if (!d_u32(d, &n)) return THROW_RANGE("Invalid array length");
      if (o->of & OF_FROZENARR) return throw_readonly(rt, key);
      return arr_set_len(rt, o, n);
    }
  }
  /* own property */
  int i = shape_find(o->sh, key);
  if (i >= 0 && o == start && V_ISOBJ(recv) && O(recv) == o) {
    uint32_t at = o->sh->props[i].attrs;
    if (LIKELY((at & (P_W | P_ACC)) == P_W)) { o->slots[i] = v; return 0; }
    if (at & P_ACC) return call_setter(rt, o->slots[i], recv, v);
    return throw_readonly(rt, key);
  }
  /* walk the prototype chain for setters and read-only properties */
  for (jobj *p = (i >= 0 ? o : o->sh->proto); p; p = p->sh->proto) {
    int k = p == o ? i : shape_find(p->sh, key);
    if (k >= 0) {
      uint32_t at = p->sh->props[k].attrs;
      if (at & P_ACC) return call_setter(rt, p->slots[k], recv, v);
      if (!(at & P_W)) return throw_readonly(rt, key);
      break;
    }
  }
  if (!V_ISOBJ(recv)) return 0; /* assigning to a primitive's property does nothing */
  jobj *r = O(recv);
  int k = shape_find(r->sh, key);
  if (k >= 0) {
    if (r->sh->props[k].attrs & P_ACC) return THROW_TYPE("Cannot redefine accessor through assignment");
    if (!(r->sh->props[k].attrs & P_W)) return throw_readonly(rt, key);
    r->slots[k] = v;
    return 0;
  }
  if (!(r->of & OF_EXT)) {
    char *ks = ATOM_ISSYM(key) ? NULL : str_to_utf8(rt, ATOM_STR(key), NULL);
    int e = THROW_TYPE("Cannot add property %s, object is not extensible", ks ? ks : "");
    free(ks);
    return e;
  }
  return obj_add(rt, r, key, v, P_DEFAULT);
}

int set_prop(js_rt *rt, jsval obj, jatom key, jsval v) { return set_prop_recv(rt, obj, key, v, obj); }

int set_prop_with_receiver(js_rt *rt, jsval obj, jatom key, jsval v, jsval recv) { return set_prop_recv(rt, obj, key, v, recv); }

int set_index(js_rt *rt, jsval objv, uint32_t i, jsval v) {
  if (LIKELY(V_ISOBJ(objv))) {
    jobj *o = O(objv);
    if (LIKELY(o->cls == JC_ARRAY && !(o->of & (OF_FROZENARR | OF_SEALARR)))) {
      if (i < o->u.arr.dlen) {
        /* a hole might be backed by a setter on the prototype chain; ignore that rare case */
        o->u.arr.v[i] = v;
        return 0;
      }
      if (i < o->u.arr.dlen + SPARSE_GAP && (!(o->of & OF_SPARSE) || i < o->u.arr.dlen + 1) && (o->of & OF_EXT)) {
        if (i >= o->u.arr.cap && arr_reserve(rt, o, i + 1) < 0) return -1;
        for (uint32_t k = o->u.arr.dlen; k < i; k++) o->u.arr.v[k] = V_HOLE;
        o->u.arr.v[i] = v;
        o->u.arr.dlen = i + 1;
        if (o->u.arr.len < i + 1) o->u.arr.len = i + 1;
        /* absorb named index properties that now fall inside the dense part */
        if (o->of & OF_SPARSE) {
          for (;;) {
            uint32_t n = o->u.arr.dlen;
            jatom k = atom_index(rt, n);
            int s = shape_find(o->sh, k);
            if (s < 0 || (o->sh->props[s].attrs & P_ACC)) break;
            if (n >= o->u.arr.cap && arr_reserve(rt, o, n + 1) < 0) return -1;
            o->u.arr.v[n] = o->slots[s];
            o->u.arr.dlen++;
            obj_del_own(rt, o, k);
          }
        }
        return 0;
      }
      if (!(o->of & OF_EXT)) return THROW_TYPE("Cannot add property %u, object is not extensible", i);
      o->of |= OF_SPARSE;
      goto generic;
    }
    if (o->cls == JC_ARRAY || o->cls == JC_ARGUMENTS) {
      if (o->of & OF_FROZENARR) return THROW_TYPE("Cannot assign to read only property '%u' of object", i);
      if (i < o->u.arr.dlen && (o->u.arr.v[i] != V_HOLE || !(o->of & OF_SEALARR))) { o->u.arr.v[i] = v; return 0; }
      if (o->of & OF_SEALARR) return THROW_TYPE("Cannot add property %u, object is not extensible", i);
      if (o->cls == JC_ARGUMENTS) {
        if (i < o->u.arr.dlen) { o->u.arr.v[i] = v; return 0; }
      }
    }
    if (o->cls == JC_STRING) {
      jstr *s = S(o->u.prim.v);
      if (i < s->len) return THROW_TYPE("Cannot assign to read only property '%u' of string", i);
    }
  } else if (V_ISNULLISH(objv)) {
    return THROW_TYPE("Cannot set properties of %s (setting '%u')", objv == V_NULL ? "null" : "undefined", i);
  } else if (V_ISSTR(objv)) {
    return 0;
  }
generic:;
  /* generic: named property with the index as key */
  jatom k = atom_index(rt, i);
  if (V_ISOBJ(objv)) {
    jobj *o = O(objv);
    if (o->cls == JC_ARRAY && (o->of & OF_SPARSE)) {
      int s = shape_find(o->sh, k);
      if (s >= 0) {
        if (o->sh->props[s].attrs & P_ACC) return call_setter(rt, o->slots[s], objv, v);
        if (!(o->sh->props[s].attrs & P_W)) return throw_readonly(rt, k);
        o->slots[s] = v;
      } else {
        obj_add(rt, o, k, v, P_DEFAULT);
      }
      if (o->u.arr.len <= i) o->u.arr.len = i + 1;
      return 0;
    }
    if (is_arraylike(o)) {
      /* ordinary property path for arguments objects beyond their length */
      int s = shape_find(o->sh, k);
      if (s >= 0) { o->slots[s] = v; return 0; }
      return obj_add(rt, o, k, v, P_DEFAULT);
    }
  }
  /* avoid the index check in set_prop_recv: go through the generic path for non-array objects */
  return set_prop_recv(rt, objv, k, v, objv);
}

int set_elem(js_rt *rt, jsval obj, jsval key, jsval v) {
  if (V_ISNUM(key)) {
    double d = v_num(key);
    uint32_t u;
    if (d_u32(d, &u) && u != 0xffffffffu) return set_index(rt, obj, u, v);
  }
  if (V_ISNULLISH(obj)) {
    jstr *ks = V_ISSYM(key) ? NULL : to_string(rt, key);
    char *k = ks ? str_to_utf8(rt, ks, NULL) : NULL;
    int r = THROW_TYPE("Cannot set properties of %s (setting '%s')", obj == V_NULL ? "null" : "undefined", k ? k : "");
    free(k);
    return r;
  }
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  if (r < 0) return -1;
  if (r == 1) return set_index(rt, obj, idx, v);
  return set_prop(rt, obj, a, v);
}

/* ---- define (own, no setters) ---- */

/* An element at idx needs attributes or an accessor: elements from idx on
 * leave the dense vector and become named properties. */
void arr_spill(js_rt *rt, jobj *o, uint32_t idx) {
  if (idx < o->u.arr.dlen) {
    for (uint32_t k = idx; k < o->u.arr.dlen; k++)
      if (o->u.arr.v[k] != V_HOLE) obj_def(rt, o, atom_index(rt, k), o->u.arr.v[k], P_DEFAULT);
    o->u.arr.dlen = idx;
  }
  o->of |= OF_SPARSE;
  if (o->u.arr.len <= idx) o->u.arr.len = idx + 1;
}

int def_elem(js_rt *rt, jobj *o, jsval key, jsval v, uint32_t attrs) {
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  if (r < 0) return -1;
  if (r == 1) {
    if (o->cls == JC_ARRAY && attrs == P_DEFAULT) {
      if (idx < o->u.arr.dlen) { o->u.arr.v[idx] = v; return 0; }
      return set_index(rt, V_OBJ(o), idx, v);
    }
    a = atom_index(rt, idx);
    if (o->cls == JC_ARRAY) arr_spill(rt, o, idx);
  }
  return obj_def(rt, o, a, v, attrs);
}

/* ---- has / delete ---- */

int has_own(js_rt *rt, jobj *o, jatom key) {
  uint32_t idx;
  if ((is_arraylike(o) || o->cls == JC_STRING) && !ATOM_ISSYM(key)) {
    if (key == rt->a_length && (o->cls == JC_ARRAY || o->cls == JC_STRING)) return 1;
    if (str_is_index(rt, ATOM_STR(key), &idx)) {
      if (o->cls == JC_STRING) { if (idx < S(o->u.prim.v)->len) return 1; }
      else if (idx < o->u.arr.dlen && o->u.arr.v[idx] != V_HOLE) return 1;
    }
  }
  return shape_find(o->sh, key) >= 0;
}

int has_prop(js_rt *rt, jobj *o, jatom key) {
  for (; o; o = o->sh->proto) if (has_own(rt, o, key)) return 1;
  return 0;
}

int has_elem(js_rt *rt, jobj *o, jsval key) {
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  if (r < 0) return -1;
  if (r == 1) {
    for (jobj *p = o; p; p = p->sh->proto) {
      if (is_arraylike(p) && idx < p->u.arr.dlen && p->u.arr.v[idx] != V_HOLE) return 1;
      if (p->cls == JC_STRING && idx < S(p->u.prim.v)->len) return 1;
      if (p->sh->n && shape_find(p->sh, atom_index(rt, idx)) >= 0) return 1;
    }
    return 0;
  }
  return has_prop(rt, o, a);
}

int del_elem(js_rt *rt, jsval objv, jsval key, int *res) {
  if (!V_ISOBJ(objv)) {
    if (V_ISNULLISH(objv)) return THROW_TYPE("Cannot convert undefined or null to object");
    *res = 1;
    return 0;
  }
  jobj *o = O(objv);
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  if (r < 0) return -1;
  if (r == 1) {
    if (is_arraylike(o) && idx < o->u.arr.dlen) {
      if (o->of & OF_SEALARR) return THROW_TYPE("Cannot delete property '%u'", idx);
      if (idx == o->u.arr.dlen - 1 && o->cls == JC_ARRAY && o->u.arr.dlen == o->u.arr.len) {
        o->u.arr.v[idx] = V_HOLE;
      } else o->u.arr.v[idx] = V_HOLE;
      *res = 1;
      return 0;
    }
    if (o->cls == JC_STRING && idx < S(o->u.prim.v)->len) { *res = 0; return THROW_TYPE("Cannot delete property '%u' of string", idx); }
    a = atom_index(rt, idx);
  } else if (a == rt->a_length && (o->cls == JC_ARRAY || o->cls == JC_STRING)) {
    return THROW_TYPE("Cannot delete property 'length'");
  }
  *res = obj_del_own(rt, o, a);
  if (!*res) {
    char *k = ATOM_ISSYM(a) ? NULL : str_to_utf8(rt, ATOM_STR(a), NULL);
    int e = THROW_TYPE("Cannot delete property '%s'", k ? k : "");
    free(k);
    return e;
  }
  return 0;
}

/* ---- own property listing ---- */

static int idx_cmp(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
  return x < y ? -1 : x > y;
}

/* flags: 1 string keys, 2 symbol keys, 4 only enumerable */
int get_own_keys(js_rt *rt, jobj *o, int flags, jobj **out) {
  jobj *res = arr_new(rt, 0);
  tmp_push(rt, V_OBJ(res));
  if (flags & 1) {
    uint32_t nidx = 0, cap = 0;
    uint32_t *idx = NULL;
    if (is_arraylike(o)) {
      for (uint32_t i = 0; i < o->u.arr.dlen; i++) if (o->u.arr.v[i] != V_HOLE) {
        if (nidx == cap) { cap = cap ? cap * 2 : 16; idx = realloc(idx, cap * sizeof(uint32_t)); }
        idx[nidx++] = i;
      }
    } else if (o->cls == JC_STRING) {
      uint32_t n = S(o->u.prim.v)->len;
      for (uint32_t i = 0; i < n; i++) {
        if (nidx == cap) { cap = cap ? cap * 2 : 16; idx = realloc(idx, cap * sizeof(uint32_t)); }
        idx[nidx++] = i;
      }
    }
    uint32_t dense = nidx;
    shape *s = o->sh;
    for (uint32_t i = 0; i < s->n; i++) {
      jatom k = s->props[i].key; uint32_t ix;
      if (ATOM_ISSYM(k)) continue;
      if ((flags & 4) && !(s->props[i].attrs & P_E)) continue;
      if (str_is_index(rt, ATOM_STR(k), &ix)) {
        if (nidx == cap) { cap = cap ? cap * 2 : 16; idx = realloc(idx, cap * sizeof(uint32_t)); }
        idx[nidx++] = ix;
      }
    }
    if (nidx > dense) qsort(idx, nidx, sizeof(uint32_t), idx_cmp);
    arr_reserve(rt, res, nidx + s->n);
    for (uint32_t i = 0; i < nidx; i++) arr_push(rt, res, V_STR(atom_index(rt, idx[i])));
    free(idx);
    if (o->cls == JC_ARRAY && !(flags & 4)) arr_push(rt, res, V_STR(rt->a_length));
    if (o->cls == JC_STRING && !(flags & 4)) arr_push(rt, res, V_STR(rt->a_length));
    for (uint32_t i = 0; i < s->n; i++) {
      jatom k = s->props[i].key; uint32_t ix;
      if (ATOM_ISSYM(k)) continue;
      if ((flags & 4) && !(s->props[i].attrs & P_E)) continue;
      if (str_is_index(rt, ATOM_STR(k), &ix)) continue;
      arr_push(rt, res, V_STR(k));
    }
  }
  if (flags & 2) {
    shape *s = o->sh;
    for (uint32_t i = 0; i < s->n; i++) {
      jatom k = s->props[i].key;
      if (!ATOM_ISSYM(k)) continue;
      if ((flags & 4) && !(s->props[i].attrs & P_E)) continue;
      arr_push(rt, res, V_SYM(k));
    }
  }
  tmp_pop(rt, 1);
  *out = res;
  return 0;
}

/* The own property for key: *val is the value, or V_P(jacc) for an accessor. */
int get_own_prop(js_rt *rt, jobj *o, jsval key, jsval *val, uint32_t *attrs, int *found) {
  jatom a; uint32_t idx;
  int r = to_key(rt, key, &a, &idx);
  *found = 0;
  if (r < 0) return -1;
  if (r == 1) {
    if (is_arraylike(o) && idx < o->u.arr.dlen && o->u.arr.v[idx] != V_HOLE) {
      *val = o->u.arr.v[idx];
      *attrs = (o->of & OF_FROZENARR) ? P_E : (o->of & OF_SEALARR) ? (P_E | P_W) : P_DEFAULT;
      *found = 1;
      return 0;
    }
    if (o->cls == JC_STRING) {
      jstr *s = str_flat(rt, S(o->u.prim.v));
      if (idx < s->len) { *val = V_STR(str_char(rt, s->p[idx])); *attrs = P_E; *found = 1; return 0; }
    }
    a = atom_index(rt, idx);
  } else if (a == rt->a_length) {
    if (o->cls == JC_ARRAY) { *val = V_NUM(o->u.arr.len); *attrs = (o->of & OF_FROZENARR) ? 0 : P_W; *found = 1; return 0; }
    if (o->cls == JC_STRING) { *val = V_NUM(S(o->u.prim.v)->len); *attrs = 0; *found = 1; return 0; }
  }
  int i = shape_find(o->sh, a);
  if (i < 0) return 0;
  *val = o->slots[i];
  *attrs = o->sh->props[i].attrs;
  *found = 1;
  return 0;
}

/* ---- helpers for building built-ins ---- */

jobj *native_new(js_rt *rt, const char *name, int nargs, js_native f, void *data) {
  jobj *o = obj_with_shape(rt, JC_NATIVE, rt->func_shape);
  o->u.nat.f = f;
  o->u.nat.data = data;
  o->u.nat.nargs = nargs;
  o->slots[0] = V_NUM(nargs);
  o->slots[1] = V_STR(name ? ATOM_STR(atom_cstr(rt, name)) : ATOM_STR(rt->a_empty));
  return o;
}

jobj *ctor_new(js_rt *rt, const char *name, int nargs, js_native f, jobj *proto) {
  jobj *c = native_new(rt, name, nargs, f, NULL);
  c->of |= OF_CTOR;
  if (proto) {
    obj_add(rt, c, rt->a_prototype, V_OBJ(proto), 0);
    obj_def(rt, proto, rt->a_constructor, V_OBJ(c), P_HIDDEN);
  }
  return c;
}

void define_native(js_rt *rt, jobj *o, const char *name, js_native f, int nargs) {
  jobj *fn = native_new(rt, name, nargs, f, NULL);
  obj_def(rt, o, atom_cstr(rt, name), V_OBJ(fn), P_HIDDEN);
}

void define_native_sym(js_rt *rt, jobj *o, jsym *s, const char *name, js_native f, int nargs) {
  jobj *fn = native_new(rt, name, nargs, f, NULL);
  obj_def(rt, o, &s->h, V_OBJ(fn), P_HIDDEN);
}

void define_val(js_rt *rt, jobj *o, const char *name, jsval v, uint32_t attrs) {
  obj_def(rt, o, atom_cstr(rt, name), v, attrs);
}

void define_getter(js_rt *rt, jobj *o, const char *name, js_native f) {
  char buf[80];
  snprintf(buf, sizeof buf, "get %s", name);
  jobj *fn = native_new(rt, buf, 0, f, NULL);
  obj_def_acc(rt, o, atom_cstr(rt, name), V_OBJ(fn), V_UNDEF, P_C);
}

int obj_is_callable(jsval v) {
  if (!V_ISOBJ(v)) return 0;
  int c = O(v)->cls;
  return c == JC_FUNCTION || c == JC_NATIVE || c == JC_BOUND;
}

int obj_is_ctor(jsval v) {
  if (!V_ISOBJ(v)) return 0;
  jobj *o = O(v);
  if (o->cls == JC_FUNCTION) return !(o->u.fn.fb->flags & (FB_ARROW | FB_METHOD | FB_NOCTOR | FB_GEN | FB_ASYNC));
  if (o->cls == JC_NATIVE) return (o->of & OF_CTOR) != 0;
  if (o->cls == JC_BOUND) return obj_is_ctor(o->u.bound.target);
  return 0;
}

/* The object a constructor called with new makes: its prototype comes from
 * newtarget.prototype when that is an object, else the fallback. */
jobj *obj_create_from_ctor(js_rt *rt, jsval newtarget, jobj *fallback, int cls) {
  jobj *proto = fallback;
  if (V_ISOBJ(newtarget)) {
    jsval p;
    if (get_prop(rt, newtarget, rt->a_prototype, &p) < 0) return NULL;
    if (V_ISOBJ(p)) proto = O(p);
  }
  jobj *o = obj_alloc(rt, cls, proto);
  return o;
}
