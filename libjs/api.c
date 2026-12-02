// SPDX-License-Identifier: GPL-2.0-or-later
/* The public interface (js.h) and runtime setup. */
#include "jsi.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

void mem_teardown(js_rt *rt);
const char *err_name(int kind);

#define AXI1(n) rt->a_##n = atom_cstr(rt, #n);
#define AXI2(n, s) rt->a_##n = atom_cstr(rt, s);
#define AXI(...) AXSEL(__VA_ARGS__, AXI2, AXI1)(__VA_ARGS__)

NATIVE(fn_proto_call) { (void)rt; (void)this_; (void)argc; (void)argv; (void)ret; (void)data; return 0; }

js_rt *js_new(void) {
  js_rt *rt = calloc(1, sizeof(js_rt));
  if (!rt) return NULL;
  rt->stack = malloc(STACK_SIZE * sizeof(jsval));
  rt->frames = malloc((MAX_FRAMES + 1) * sizeof(frame));
  rt->jcap = 256;
  rt->jobs = malloc(rt->jcap * sizeof(job));
  if (!rt->stack || !rt->frames || !rt->jobs) { free(rt->stack); free(rt->frames); free(rt->jobs); free(rt); return NULL; }
  rt->stack_end = rt->stack + STACK_SIZE;
  rt->sp = rt->stack;
  rt->gc_threshold = 8u * 1024 * 1024;
#ifdef JS_GC_STRESS
  rt->gc_threshold = 16 * 1024;
#endif
  rt->exc = V_UNDEF;
  rt->new_target = V_UNDEF;
  rt->array_values_fn = rt->array_iter_next_fn = rt->promise_then_fn = rt->throw_type_error_fn = rt->async_from_sync_next = V_UNDEF;
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  rt->rng = ((uint64_t)ts.tv_sec * 1000000007ull) ^ (uint64_t)ts.tv_nsec ^ 0x9e3779b97f4a7c15ull;
  if (!rt->rng) rt->rng = 1;
  rt->gc_inhibit++;
  ATOM_LIST(AXI)

  /* the first objects, in dependency order */
  rt->object_proto = obj_alloc(rt, JC_OBJECT, NULL);
  rt->empty_shape = shape_root(rt, rt->object_proto);
  rt->function_proto = obj_alloc(rt, JC_NATIVE, rt->object_proto);
  rt->function_proto->u.nat.f = fn_proto_call;
  {
    jobj *t = obj_alloc(rt, JC_OBJECT, rt->function_proto);
    obj_add(rt, t, rt->a_length, V_NUM(0), P_C);
    obj_add(rt, t, rt->a_name, V_STR(ATOM_STR(rt->a_empty)), P_C);
    rt->func_shape = t->sh;
    obj_add(rt, t, rt->a_prototype, V_UNDEF, P_W);
    rt->func_shape_proto = t->sh;
  }
  obj_add(rt, rt->function_proto, rt->a_length, V_NUM(0), P_C);
  obj_add(rt, rt->function_proto, rt->a_name, V_STR(ATOM_STR(rt->a_empty)), P_C);
  rt->array_proto = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  rt->array_shape = shape_root(rt, rt->array_proto);
  rt->global = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  obj_make_dict(rt, rt->global);
  rt->glex = obj_alloc(rt, JC_OBJECT, NULL);
  obj_make_dict(rt, rt->glex);

  init_symbol(rt);
  {
    jobj *t = obj_alloc(rt, JC_OBJECT, rt->object_proto);
    obj_add(rt, t, rt->a_length, V_NUM(0), P_W | P_C);
    obj_add(rt, t, &rt->s_iterator->h, V_UNDEF, P_W | P_C);
    rt->args_shape = t->sh;
  }
  rt->s_priv = sym_new(rt, str_cstr(rt, "internal"));
  init_object(rt);
  init_function(rt);
  init_symbol_objects(rt);
  init_error(rt);
  init_iter(rt);
  init_array(rt);
  init_string(rt);
  init_number(rt);
  init_math(rt);
  init_json(rt);
  init_map(rt);
  init_promise(rt);
  init_date(rt);
  init_regexp(rt);
  init_reflect(rt);
  init_global(rt);
  rt->gc_inhibit--;
  init_prelude(rt);
  return rt;
}

void js_free(js_rt *rt) {
  if (!rt) return;
  mem_teardown(rt);
  free(rt->atoms);
  free(rt->symreg);
  free(rt->hs);
  free(rt->stack);
  free(rt->frames);
  free(rt->jobs);
  free(rt->exc_text);
  free(rt);
}

void js_set_interrupt(js_rt *rt, int (*cb)(void *), void *ctx) { rt->interrupt = cb; rt->interrupt_ctx = ctx; }
void js_charge(js_rt *rt, size_t steps) { rt->charge += steps; }

void js_set_print(js_rt *rt, void (*print)(void *, int, const char *, size_t), void *ctx) { rt->print = print; rt->print_ctx = ctx; }

void js_print(js_rt *rt, int level, const char *s, size_t n) {
  if (rt->print) { rt->print(rt->print_ctx, level, s, n); return; }
  FILE *o = level ? stderr : stdout;
  fwrite(s, 1, n, o);
  fputc('\n', o);
  fflush(o);
}

int js_eval(js_rt *rt, const char *src, size_t len, const char *filename, jsval *result) {
  rt->has_exc = 0;
  rt->exc = V_UNDEF;
  rt->terminating = 0;   /* a stop belongs to the task that tripped it */
  char err[256]; int errline = 0;
  if (result) *result = V_UNDEF;
  funcbc *fb = js_compile(rt, src, len, filename ? filename : "<eval>", 0, err, sizeof err, &errline);
  if (!fb) {
    jobj *e = make_error(rt, E_SYNTAX, str_cstr(rt, err));
    rt->exc = V_OBJ(e);
    rt->has_exc = 1;
    rt->exc_file = str_cstr(rt, filename ? filename : "<eval>");
    rt->exc_line = errline;
    return -1;
  }
  jsval r = V_UNDEF;
  tmp_push(rt, V_P(fb));
  int st = vm_run_top(rt, fb, &r);
  tmp_pop(rt, 1);
  if (result) *result = r;
  return st;
}

const char *js_exception_message(js_rt *rt) {
  free(rt->exc_text);
  rt->exc_text = NULL;
  if (!rt->has_exc) return "";
  jsval e = rt->exc;
  int saved = rt->has_exc;
  rt->has_exc = 0;
  sb b; sb_init(&b);
  if (rt->exc_file && rt->exc_file->len) { sb_str(rt, &b, rt->exc_file); char buf[16]; snprintf(buf, sizeof buf, ":%d: ", rt->exc_line); sb_ascii(&b, buf); }
  if (V_ISOBJ(e) && O(e)->cls == JC_ERROR) {
    jsval nm = V_UNDEF, msg = V_UNDEF;
    get_prop(rt, e, rt->a_name, &nm);
    rt->has_exc = 0;
    get_prop(rt, e, rt->a_message, &msg);
    rt->has_exc = 0;
    jstr *ns = V_ISSTR(nm) ? S(nm) : NULL;
    if (ns) sb_str(rt, &b, ns); else sb_ascii(&b, "Error");
    if (V_ISSTR(msg) && S(msg)->len) { sb_ascii(&b, ": "); sb_str(rt, &b, S(msg)); }
  } else {
    sb_ascii(&b, "Uncaught ");
    jstr *s = V_ISSYM(e) ? str_cstr(rt, "Symbol()") : to_string(rt, e);
    rt->has_exc = 0;
    if (s) sb_str(rt, &b, s); else sb_ascii(&b, "exception");
  }
  jstr *s = sb_done(rt, &b);
  rt->exc_text = str_to_utf8(rt, s, NULL);
  rt->has_exc = saved;
  rt->exc = e;
  return rt->exc_text ? rt->exc_text : "";
}

jsval js_exception(js_rt *rt) {
  jsval e = rt->has_exc ? rt->exc : V_UNDEF;
  rt->has_exc = 0;
  rt->terminating = 0;
  rt->exc = V_UNDEF;
  return e;
}
int js_has_exception(js_rt *rt) { return rt->has_exc; }
int js_throw(js_rt *rt, jsval v) { return throw_val(rt, v); }

int js_throw_error(js_rt *rt, const char *ctor, const char *fmt, ...) {
  static const char *names[] = { "Error", "TypeError", "RangeError", "SyntaxError", "ReferenceError", "URIError", "EvalError", "AggregateError" };
  int kind = 0;
  for (int i = 0; i < 8; i++) if (ctor && !strcmp(ctor, names[i])) kind = i;
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  jobj *e = make_error(rt, kind, str_utf8(rt, buf, strlen(buf)));
  return throw_val(rt, V_OBJ(e));
}

jsval js_undefined(void) { return V_UNDEF; }
jsval js_null(void) { return V_NULL; }
jsval js_bool(int b) { return V_BOOL(b); }
jsval js_number(double d) { return V_NUM(d); }
jsval js_string(js_rt *rt, const char *s, size_t n) { return V_STR(str_utf8(rt, s, n)); }
jsval js_cstring(js_rt *rt, const char *s) { return V_STR(str_utf8(rt, s, strlen(s))); }
int js_is_undefined(jsval v) { return v == V_UNDEF; }
int js_is_null(jsval v) { return v == V_NULL; }
int js_is_bool(jsval v) { return V_ISBOOL(v); }
int js_is_number(jsval v) { return V_ISNUM(v); }
int js_is_string(jsval v) { return V_ISSTR(v); }
int js_is_symbol(jsval v) { return V_ISSYM(v); }
int js_is_object(jsval v) { return V_ISOBJ(v); }
int js_is_function(jsval v) { return obj_is_callable(v); }
int js_is_array(jsval v) { return V_ISOBJ(v) && O(v)->cls == JC_ARRAY; }

double js_to_number(js_rt *rt, jsval v) { double d; if (to_number(rt, v, &d) < 0) return 0.0 / 0.0; return d; }
int js_to_bool(js_rt *rt, jsval v) { (void)rt; return to_bool(v); }
char *js_to_utf8(js_rt *rt, jsval v, size_t *len) {
  jstr *s = to_string(rt, v);
  if (!s) return NULL;
  return str_to_utf8(rt, s, len);
}
const char *js_typeof(js_rt *rt, jsval v) { (void)rt; return typeof_str(v); }
int js_strict_equals(js_rt *rt, jsval a, jsval b) { return strict_eq(rt, a, b); }

jsval js_global(js_rt *rt) { return V_OBJ(rt->global); }
jsval js_object_new(js_rt *rt) { return V_OBJ(obj_new(rt)); }
jsval js_array_new(js_rt *rt) { return V_OBJ(arr_new(rt, 0)); }

int js_get(js_rt *rt, jsval obj, const char *name, jsval *out) { return get_elem(rt, obj, V_STR(ATOM_STR(atom_cstr(rt, name))), out); }
int js_set(js_rt *rt, jsval obj, const char *name, jsval v) { return set_elem(rt, obj, V_STR(ATOM_STR(atom_cstr(rt, name))), v); }
int js_get_index(js_rt *rt, jsval obj, unsigned i, jsval *out) { return get_index(rt, obj, i, out); }
int js_set_index(js_rt *rt, jsval obj, unsigned i, jsval v) { return set_index(rt, obj, i, v); }
int js_get_value(js_rt *rt, jsval obj, jsval key, jsval *out) { return get_elem(rt, obj, key, out); }
int js_set_value(js_rt *rt, jsval obj, jsval key, jsval v) { return set_elem(rt, obj, key, v); }
int js_define(js_rt *rt, jsval obj, const char *name, jsval v) {
  if (!V_ISOBJ(obj)) return THROW_TYPE("js_define on a non-object");
  return def_elem(rt, O(obj), V_STR(ATOM_STR(atom_cstr(rt, name))), v, P_HIDDEN);
}
int js_delete(js_rt *rt, jsval obj, const char *name) { int r; return del_elem(rt, obj, V_STR(ATOM_STR(atom_cstr(rt, name))), &r); }
int js_has(js_rt *rt, jsval obj, const char *name) {
  if (!V_ISOBJ(obj)) return 0;
  return has_elem(rt, O(obj), V_STR(ATOM_STR(atom_cstr(rt, name))));
}
long long js_length(js_rt *rt, jsval obj) {
  if (V_ISOBJ(obj) && O(obj)->cls == JC_ARRAY) return O(obj)->u.arr.len;
  jsval v;
  if (get_prop(rt, obj, rt->a_length, &v) < 0) return -1;
  double d;
  if (to_length(rt, v, &d) < 0) return -1;
  return (long long)d;
}

jsval js_function_new(js_rt *rt, const char *name, int nargs, js_native fn, void *data) { return V_OBJ(native_new(rt, name, nargs, fn, data)); }

jsval js_constructor_new(js_rt *rt, const char *name, int nargs, js_native fn, void *data, jsval proto) {
  jobj *c = native_new(rt, name, nargs, fn, data);
  c->of |= OF_CTOR;
  c->extra = 1;
  if (V_ISOBJ(proto)) {
    obj_add(rt, c, rt->a_prototype, proto, 0);
    obj_def(rt, O(proto), rt->a_constructor, V_OBJ(c), P_HIDDEN);
  }
  return V_OBJ(c);
}

int js_define_accessor(js_rt *rt, jsval obj, const char *name, js_native getter, js_native setter, void *data) {
  if (!V_ISOBJ(obj)) return THROW_TYPE("js_define_accessor on a non-object");
  jsval g = getter ? V_OBJ(native_new(rt, name, 0, getter, data)) : V_UNDEF;
  tmp_push(rt, g);
  jsval s = setter ? V_OBJ(native_new(rt, name, 1, setter, data)) : V_UNDEF;
  tmp_pop(rt, 1);
  return obj_def_acc(rt, O(obj), atom_cstr(rt, name), g, s, P_C | P_E);
}

jsval js_host_new(js_rt *rt, const js_class *cls, void *ptr, jsval proto) {
  jobj *p = proto == V_UNDEF ? rt->object_proto : V_ISOBJ(proto) ? O(proto) : NULL;
  jobj *o = obj_alloc(rt, JC_HOST, p);
  o->u.host.c = cls;
  o->u.host.p = ptr;
  return V_OBJ(o);
}
void *js_host_ptr(jsval v, const js_class *cls) {
  if (!V_ISOBJ(v) || O(v)->cls != JC_HOST || O(v)->u.host.c != cls) return NULL;
  return O(v)->u.host.p;
}
void js_mark_value(js_rt *rt, jsval v) { gc_markv(rt, v); }

int js_call(js_rt *rt, jsval fn, jsval this_, int argc, const jsval *argv, jsval *ret) {
  jsval r = V_UNDEF;
  int e = vm_call(rt, fn, this_, argc, argv, &r);
  if (ret) *ret = r;
  return e;
}
int js_construct(js_rt *rt, jsval fn, int argc, const jsval *argv, jsval *ret) {
  jsval r = V_UNDEF;
  int e = vm_construct(rt, fn, argc, argv, fn, &r);
  if (ret) *ret = r;
  return e;
}
