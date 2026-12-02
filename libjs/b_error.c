// SPDX-License-Identifier: GPL-2.0-or-later
/* Error types and Symbol. */
#include "jsi.h"
#include <stdlib.h>

static const char *names[] = { "Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "URIError", "EvalError", "AggregateError" };

static int install_cause(js_rt *rt, jobj *e, jsval opts) {
  if (V_ISOBJ(opts) && has_prop(rt, O(opts), rt->a_cause)) {
    jsval c;
    if (get_prop(rt, opts, rt->a_cause, &c) < 0) return -1;
    obj_def(rt, e, rt->a_cause, c, P_HIDDEN);
  }
  return 0;
}

NATIVE(error_ctor) {
  int kind = (int)(intptr_t)data;
  jsval nt = rt->new_target;
  jobj *e = obj_create_from_ctor(rt, nt, rt->err_protos[kind], JC_ERROR);
  if (!e) return -1;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(e));
  int mi = kind == E_AGGREGATE ? 1 : 0;
  jsval msg = A(mi);
  if (msg != V_UNDEF) {
    jstr *s = to_string(rt, msg);
    if (!s) { TMP_RESET(rt, m); return -1; }
    obj_def(rt, e, rt->a_message, V_STR(s), P_HIDDEN);
  }
  if (install_cause(rt, e, A(mi + 1)) < 0) { TMP_RESET(rt, m); return -1; }
  if (kind == E_AGGREGATE) {
    jobj *list;
    if (iterate_to_array(rt, A(0), &list) < 0) { TMP_RESET(rt, m); return -1; }
    obj_def(rt, e, rt->a_errors, V_OBJ(list), P_HIDDEN);
  }
  error_set_stack(rt, e);
  TMP_RESET(rt, m);
  *ret = V_OBJ(e);
  return 0;
}

NATIVE(error_to_string) {
  if (!V_ISOBJ(this_)) return THROW_TYPE("Error.prototype.toString called on non-object");
  jsval nm, msg;
  if (get_prop(rt, this_, rt->a_name, &nm) < 0 || get_prop(rt, this_, rt->a_message, &msg) < 0) return -1;
  jstr *n = nm == V_UNDEF ? str_cstr(rt, "Error") : to_string(rt, nm);
  if (!n) return -1;
  tmp_push(rt, V_STR(n));
  jstr *ms = msg == V_UNDEF ? ATOM_STR(rt->a_empty) : to_string(rt, msg);
  tmp_pop(rt, 1);
  if (!ms) return -1;
  if (!n->len) { *ret = V_STR(ms); return 0; }
  if (!ms->len) { *ret = V_STR(n); return 0; }
  jstr *r = str_concat(rt, n, str_cstr(rt, ": "));
  *ret = V_STR(str_concat(rt, r, ms));
  return 0;
}

NATIVE(error_capture) {
  if (V_ISOBJ(A(0))) error_set_stack(rt, O(A(0)));
  return 0;
}

void init_error(js_rt *rt) {
  jobj *base_ctor = NULL;
  for (int k = 0; k < 8; k++) {
    jobj *p = obj_alloc(rt, JC_OBJECT, k == 0 ? rt->object_proto : rt->err_protos[0]);
    rt->err_protos[k] = p;
    jobj *c = native_new(rt, names[k], k == E_AGGREGATE ? 2 : 1, error_ctor, (void *)(intptr_t)k);
    c->of |= OF_CTOR;
    obj_add(rt, c, rt->a_prototype, V_OBJ(p), 0);
    obj_def(rt, p, rt->a_constructor, V_OBJ(c), P_HIDDEN);
    define_val(rt, p, "name", V_STR(str_cstr(rt, names[k])), P_HIDDEN);
    define_val(rt, p, "message", V_STR(ATOM_STR(rt->a_empty)), P_HIDDEN);
    if (k == 0) {
      define_native(rt, p, "toString", error_to_string, 0);
      define_native(rt, c, "captureStackTrace", error_capture, 1);
      base_ctor = c;
    } else obj_set_proto(rt, c, base_ctor);
    define_val(rt, rt->global, names[k], V_OBJ(c), P_HIDDEN);
  }
}

/* ---- Symbol ---- */

NATIVE(symbol_ctor) {
  if (rt->new_target != V_UNDEF) return THROW_TYPE("Symbol is not a constructor");
  jstr *d = NULL;
  if (A(0) != V_UNDEF) { d = to_string(rt, A(0)); if (!d) return -1; }
  *ret = V_SYM(sym_new(rt, d));
  return 0;
}

NATIVE(symbol_for) {
  jstr *k = to_string(rt, A(0));
  if (!k) return -1;
  for (uint32_t i = 0; i < rt->nsymreg; i++) if (str_eq(rt, rt->symreg[i]->desc, k)) { *ret = V_SYM(rt->symreg[i]); return 0; }
  jsym *s = sym_new(rt, k);
  s->registered = 1;
  if (rt->nsymreg == rt->symregcap) {
    rt->symregcap = rt->symregcap ? rt->symregcap * 2 : 16;
    rt->symreg = realloc(rt->symreg, rt->symregcap * sizeof(jsym *));
  }
  rt->symreg[rt->nsymreg++] = s;
  *ret = V_SYM(s);
  return 0;
}

NATIVE(symbol_key_for) {
  if (!V_ISSYM(A(0))) return THROW_TYPE("not a symbol");
  jsym *s = V_PTR(A(0));
  *ret = s->registered ? V_STR(s->desc) : V_UNDEF;
  return 0;
}

static int this_sym(js_rt *rt, jsval t, jsym **out) {
  if (V_ISSYM(t)) { *out = V_PTR(t); return 0; }
  if (V_ISOBJ(t) && O(t)->cls == JC_SYMBOL) { *out = V_PTR(O(t)->u.prim.v); return 0; }
  return THROW_TYPE("not a symbol");
}

NATIVE(symbol_to_string) {
  jsym *s;
  if (this_sym(rt, this_, &s) < 0) return -1;
  jstr *r = str_concat(rt, str_cstr(rt, "Symbol("), s->desc ? s->desc : ATOM_STR(rt->a_empty));
  *ret = V_STR(str_concat(rt, r, str_cstr(rt, ")")));
  return 0;
}
NATIVE(symbol_value_of) { jsym *s; if (this_sym(rt, this_, &s) < 0) return -1; *ret = V_SYM(s); return 0; }
NATIVE(symbol_description) { jsym *s; if (this_sym(rt, this_, &s) < 0) return -1; *ret = s->desc ? V_STR(s->desc) : V_UNDEF; return 0; }

void init_symbol(js_rt *rt) {
  struct { jsym **slot; const char *name; } wk[] = {
    { &rt->s_iterator, "Symbol.iterator" }, { &rt->s_asyncIterator, "Symbol.asyncIterator" },
    { &rt->s_hasInstance, "Symbol.hasInstance" }, { &rt->s_toPrimitive, "Symbol.toPrimitive" },
    { &rt->s_toStringTag, "Symbol.toStringTag" }, { &rt->s_species, "Symbol.species" },
    { &rt->s_isConcatSpreadable, "Symbol.isConcatSpreadable" }, { &rt->s_match, "Symbol.match" },
    { &rt->s_unscopables, "Symbol.unscopables" },
  };
  for (size_t i = 0; i < sizeof wk / sizeof *wk; i++) *wk[i].slot = sym_new(rt, str_cstr(rt, wk[i].name));
}

void init_symbol_objects(js_rt *rt) {
  jobj *p = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  rt->symbol_proto = p;
  jobj *c = ctor_new(rt, "Symbol", 0, symbol_ctor, p);
  c->of &= ~OF_CTOR;
  const char *short_names[] = { "iterator", "asyncIterator", "hasInstance", "toPrimitive", "toStringTag", "species", "isConcatSpreadable", "match", "unscopables" };
  jsym *syms[] = { rt->s_iterator, rt->s_asyncIterator, rt->s_hasInstance, rt->s_toPrimitive, rt->s_toStringTag, rt->s_species, rt->s_isConcatSpreadable, rt->s_match, rt->s_unscopables };
  for (int i = 0; i < 9; i++) define_val(rt, c, short_names[i], V_SYM(syms[i]), 0);
  define_native(rt, c, "for", symbol_for, 1);
  define_native(rt, c, "keyFor", symbol_key_for, 1);
  define_native(rt, p, "toString", symbol_to_string, 0);
  define_native(rt, p, "valueOf", symbol_value_of, 0);
  define_getter(rt, p, "description", symbol_description);
  define_native_sym(rt, p, rt->s_toPrimitive, "[Symbol.toPrimitive]", symbol_value_of, 1);
  obj_def(rt, p, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Symbol")), P_C);
  define_val(rt, rt->global, "Symbol", V_OBJ(c), P_HIDDEN);
}
