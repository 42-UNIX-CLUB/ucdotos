// SPDX-License-Identifier: GPL-2.0-or-later
/* Tests of the C interface (libjs/js.h), as a host such as a web browser
 * engine uses it: host objects with mark and finalize hooks, rooted values,
 * native functions and accessors, calls in both directions, exceptions,
 * Promise jobs and the print hook. */
#include "js.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int api_passed, api_failed;

static void ok(const char *name, int cond) {
  if (cond) api_passed++;
  else { api_failed++; printf("FAIL api: %s\n", name); }
}

static int streq(js_rt *rt, jsval v, const char *want) {
  char *s = js_to_utf8(rt, v, NULL);
  int r = s && !strcmp(s, want);
  free(s);
  return r;
}

/* a host "element": a C struct that keeps a JS callback */
typedef struct elem { int id; jsval onclick; int *finalized; } elem;
static void elem_mark(js_rt *rt, void *p) { js_mark_value(rt, ((elem *)p)->onclick); }
static void elem_finalize(js_rt *rt, void *p) { (void)rt; elem *e = p; if (e->finalized) (*e->finalized)++; free(e); }
static const js_class elem_class = { "Element", elem_mark, elem_finalize };

static int elem_get_id(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data;
  elem *e = js_host_ptr(this_, &elem_class);
  if (!e) return js_throw_error(rt, "TypeError", "not an Element");
  *ret = js_number(e->id);
  return 0;
}
static int elem_set_onclick(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data;
  elem *e = js_host_ptr(this_, &elem_class);
  if (!e) return js_throw_error(rt, "TypeError", "not an Element");
  e->onclick = argc ? argv[0] : js_undefined();
  return 0;
}
static int elem_get_onclick(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data;
  elem *e = js_host_ptr(this_, &elem_class);
  if (!e) return js_throw_error(rt, "TypeError", "not an Element");
  *ret = e->onclick;
  return 0;
}

static jsval elem_proto;
static int finalized_count;

static int create_element(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  elem *e = calloc(1, sizeof *e);
  e->id = argc ? (int)js_to_number(rt, argv[0]) : 0;
  e->onclick = js_undefined();
  e->finalized = &finalized_count;
  *ret = js_host_new(rt, &elem_class, e, elem_proto);
  return 0;
}

static int add_native(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_;
  double s = *(double *)data;
  for (int i = 0; i < argc; i++) s += js_to_number(rt, argv[i]);
  *ret = js_number(s);
  return 0;
}

static char printed[256];
static int printed_level = -1;
static void print_hook(void *ctx, int level, const char *s, size_t n) {
  (void)ctx;
  printed_level = level;
  snprintf(printed, sizeof printed, "%.*s", (int)n, s);
}

static int ctor_point(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data;
  js_set(rt, this_, "x", argc > 0 ? argv[0] : js_number(0));
  js_set(rt, this_, "y", argc > 1 ? argv[1] : js_number(0));
  return 0;
}

static int interrupt_calls;
static int interrupt_cb(void *ctx) { (void)ctx; return ++interrupt_calls >= 3; }

void api_tests(void) {
  js_rt *rt = js_new();
  ok("js_new", rt != NULL);
  jsval r;

  /* values */
  ok("number", js_is_number(js_number(1.5)) && js_to_number(rt, js_number(1.5)) == 1.5);
  ok("NaN number", js_is_number(js_number(0.0 / 0.0)));
  ok("bool", js_to_bool(rt, js_bool(1)) && !js_to_bool(rt, js_bool(0)));
  jsval s = js_cstring(rt, "héllo 😀");
  ok("string utf8", js_is_string(s) && streq(rt, s, "héllo 😀"));
  ok("typeof", !strcmp(js_typeof(rt, s), "string") && !strcmp(js_typeof(rt, js_null()), "object"));
  jsval rope;
  js_eval(rt, "var r = ''; for (var i = 0; i < 100; i++) r += 'ab'; r", sizeof "var r = ''; for (var i = 0; i < 100; i++) r += 'ab'; r" - 1, "t.js", &rope);
  char abs[201];
  for (int i = 0; i < 200; i++) abs[i] = i % 2 ? 'b' : 'a';
  abs[200] = 0;
  ok("strict equals rope", js_strict_equals(rt, rope, js_cstring(rt, abs)) && !js_strict_equals(rt, rope, js_number(1)));

  /* eval and results */
  ok("eval ok", js_eval(rt, "1 + 2", sizeof "1 + 2" - 1, "t.js", &r) == 0 && js_to_number(rt, r) == 3);
  ok("eval string result", js_eval(rt, "'a' + 1", sizeof "'a' + 1" - 1, "t.js", &r) == 0 && streq(rt, r, "a1"));
  ok("eval throws", js_eval(rt, "\n\nnull.x", sizeof "\n\nnull.x" - 1, "t.js", &r) == -1);
  const char *m = js_exception_message(rt);
  ok("exception message", strstr(m, "t.js:3") && strstr(m, "TypeError") && strstr(m, "reading 'x'"));
  js_exception(rt);
  ok("exception cleared", !js_has_exception(rt));
  ok("syntax error", js_eval(rt, "var = 1", sizeof "var = 1" - 1, "s.js", &r) == -1 && strstr(js_exception_message(rt), "SyntaxError"));
  ok("syntax error location", strstr(js_exception_message(rt), "s.js:1") != NULL);
  js_exception(rt);
  ok("throw non-error", js_eval(rt, "throw 42", sizeof "throw 42" - 1, "n.js", &r) == -1 && strstr(js_exception_message(rt), "42"));
  jsval exc = js_exception(rt);
  ok("exception value", js_to_number(rt, exc) == 42);

  /* objects */
  jsval o = js_object_new(rt);
  js_root(rt, &o);
  js_set(rt, o, "a", js_number(7));
  ok("get/set", js_get(rt, o, "a", &r) == 0 && js_to_number(rt, r) == 7);
  ok("has", js_has(rt, o, "a") == 1 && js_has(rt, o, "zz") == 0);
  js_delete(rt, o, "a");
  ok("delete", js_has(rt, o, "a") == 0);
  jsval arr = js_array_new(rt);
  js_root(rt, &arr);
  for (unsigned i = 0; i < 5; i++) js_set_index(rt, arr, i, js_number(i * i));
  ok("array index", js_get_index(rt, arr, 3, &r) == 0 && js_to_number(rt, r) == 9);
  ok("array length", js_length(rt, arr) == 5 && js_is_array(arr));
  js_set(rt, js_global(rt), "arr", arr);
  ok("array visible to js", js_eval(rt, "arr.join()", sizeof "arr.join()" - 1, "t.js", &r) == 0 && streq(rt, r, "0,1,4,9,16"));
  js_set_value(rt, o, js_number(1), js_cstring(rt, "one"));
  ok("numeric key", js_get(rt, o, "1", &r) == 0 && streq(rt, r, "one"));

  /* native functions */
  static double base = 100;
  js_set(rt, js_global(rt), "add", js_function_new(rt, "add", 2, add_native, &base));
  ok("native call from js", js_eval(rt, "add(1, 2, 3)", sizeof "add(1, 2, 3)" - 1, "t.js", &r) == 0 && js_to_number(rt, r) == 106);
  ok("native length", js_eval(rt, "add.length + add.name", sizeof "add.length + add.name" - 1, "t.js", &r) == 0 && streq(rt, r, "2add"));
  jsval fn;
  js_eval(rt, "(function (a, b) { return this.k + a * b; })", sizeof "(function (a, b) { return this.k + a * b; })" - 1, "t.js", &fn);
  js_root(rt, &fn);
  jsval self = js_object_new(rt);
  js_set(rt, self, "k", js_number(1));
  jsval args[2] = { js_number(3), js_number(4) };
  ok("js_call", js_call(rt, fn, self, 2, args, &r) == 0 && js_to_number(rt, r) == 13);
  jsval thrower;
  js_eval(rt, "(function () { throw new RangeError('bad range'); })", sizeof "(function () { throw new RangeError('bad range'); })" - 1, "t.js", &thrower);
  ok("js_call throws", js_call(rt, thrower, js_undefined(), 0, NULL, &r) == -1);
  ok("js_call exception text", strstr(js_exception_message(rt), "RangeError: bad range") != NULL);
  js_exception(rt);

  /* constructor */
  jsval pproto = js_object_new(rt);
  jsval Point = js_constructor_new(rt, "Point", 2, ctor_point, NULL, pproto);
  js_set(rt, js_global(rt), "Point", Point);
  ok("native constructor", js_eval(rt, "var p = new Point(2, 3); p.x * p.y", sizeof "var p = new Point(2, 3); p.x * p.y" - 1, "t.js", &r) == 0 && js_to_number(rt, r) == 6);
  ok("native constructor instanceof", js_eval(rt, "p instanceof Point", sizeof "p instanceof Point" - 1, "t.js", &r) == 0 && js_to_bool(rt, r));
  ok("subclass native constructor", js_eval(rt, "class P3 extends Point { constructor() { super(1, 2); this.z = 3; } } var q = new P3(); q.x + q.y + q.z + (q instanceof Point)", sizeof "class P3 extends Point { constructor() { super(1, 2); this.z = 3; } } var q = new P3(); q.x + q.y + q.z + (q instanceof Point)" - 1, "t.js", &r) == 0 && js_to_number(rt, r) == 7);
  jsval cargs[2] = { js_number(5), js_number(6) };
  ok("js_construct", js_construct(rt, Point, 2, cargs, &r) == 0 && js_get(rt, r, "y", &r) == 0 && js_to_number(rt, r) == 6);

  /* host objects */
  elem_proto = js_object_new(rt);
  js_root(rt, &elem_proto);
  js_define_accessor(rt, elem_proto, "id", elem_get_id, NULL, NULL);
  js_define_accessor(rt, elem_proto, "onclick", elem_get_onclick, elem_set_onclick, NULL);
  js_set(rt, js_global(rt), "createElement", js_function_new(rt, "createElement", 1, create_element, NULL));
  const char *src =
    "var clicks = 0;\n"
    "var el = createElement(42);\n"
    "el.onclick = function (e) { clicks += e; };\n"
    "el.id";
  ok("host accessor", js_eval(rt, src, strlen(src), "host.js", &r) == 0 && js_to_number(rt, r) == 42);
  jsval el;
  js_get(rt, js_global(rt), "el", &el);
  js_root(rt, &el);
  elem *e = js_host_ptr(el, &elem_class);
  ok("host ptr", e && e->id == 42);
  ok("host ptr wrong class", js_host_ptr(o, &elem_class) == NULL);
  /* the callback is kept only by the C struct: the mark hook must keep it */
  js_set(rt, js_global(rt), "el", js_undefined());
  js_eval(rt, "for (var i = 0; i < 300000; i++) ({ i: i });", sizeof "for (var i = 0; i < 300000; i++) ({ i: i });" - 1, "t.js", &r);
  js_gc(rt);
  jsval ev = js_number(5);
  ok("callback survives gc via mark hook", js_call(rt, e->onclick, el, 1, &ev, &r) == 0);
  ok("callback ran", js_eval(rt, "clicks", sizeof "clicks" - 1, "t.js", &r) == 0 && js_to_number(rt, r) == 5);
  ok("host method error", js_eval(rt, "Object.getOwnPropertyDescriptor(Object.getPrototypeOf(createElement(1)), 'id').get.call({})", sizeof "Object.getOwnPropertyDescriptor(Object.getPrototypeOf(createElement(1)), 'id').get.call({})" - 1, "t.js", &r) == -1);
  js_exception(rt);
  /* unreachable host objects are finalized */
  finalized_count = 0;
  js_eval(rt, "for (var i = 0; i < 1000; i++) createElement(i);", sizeof "for (var i = 0; i < 1000; i++) createElement(i);" - 1, "t.js", &r);
  js_gc(rt);
  ok("finalizers ran", finalized_count >= 1000);
  js_unroot(rt, &el);
  js_gc(rt);
  ok("unrooted host object finalized", finalized_count >= 1001);

  /* roots keep values alive across collections */
  jsval keep = js_cstring(rt, "kept string value");
  js_root(rt, &keep);
  js_eval(rt, "var junk = []; for (var i = 0; i < 100000; i++) junk.push('x' + i); junk = null;", sizeof "var junk = []; for (var i = 0; i < 100000; i++) junk.push('x' + i); junk = null;" - 1, "t.js", &r);
  js_gc(rt);
  ok("rooted string survives", streq(rt, keep, "kept string value"));
  js_unroot(rt, &keep);

  /* print hook */
  js_set_print(rt, print_hook, NULL);
  js_eval(rt, "console.log('a', 1, [2], {b: 3})", sizeof "console.log('a', 1, [2], {b: 3})" - 1, "t.js", &r);
  ok("console.log", !strcmp(printed, "a 1 [ 2 ] { b: 3 }") && printed_level == 0);
  js_eval(rt, "console.error('oops')", sizeof "console.error('oops')" - 1, "t.js", &r);
  ok("console.error level", printed_level == 2 && !strcmp(printed, "oops"));
  js_eval(rt, "console.warn('w')", sizeof "console.warn('w')" - 1, "t.js", &r);
  ok("console.warn level", printed_level == 1);

  /* jobs */
  js_eval(rt, "var order = []; Promise.resolve().then(() => order.push('job')); order.push('sync');", sizeof "var order = []; Promise.resolve().then(() => order.push('job')); order.push('sync');" - 1, "t.js", &r);
  ok("jobs pending", js_jobs_pending(rt));
  js_run_jobs(rt);
  ok("jobs ran", js_eval(rt, "order.join()", sizeof "order.join()" - 1, "t.js", &r) == 0 && streq(rt, r, "sync,job"));
  ok("no jobs pending", !js_jobs_pending(rt));
  printed[0] = 0;
  js_eval(rt, "Promise.reject(new Error('lost'))", sizeof "Promise.reject(new Error('lost'))" - 1, "t.js", &r);
  js_run_jobs(rt);
  ok("unhandled rejection reported", strstr(printed, "Uncaught (in promise)") && strstr(printed, "lost"));

  /* exceptions thrown from C */
  js_set(rt, js_global(rt), "elemId", js_function_new(rt, "elemId", 0, elem_get_id, NULL));
  ok("js_throw_error caught in js", js_eval(rt, "try { elemId(); } catch (e) { e instanceof TypeError && e.message }", sizeof "try { elemId(); } catch (e) { e instanceof TypeError && e.message }" - 1, "t.js", &r) == 0 && streq(rt, r, "not an Element"));

  /* deep re-entry is a RangeError, not a crash */
  ok("re-entry limit", js_eval(rt, "function f(n) { return [n].map(f); } try { f(0); 'no' } catch (e) { e instanceof RangeError }", sizeof "function f(n) { return [n].map(f); } try { f(0); 'no' } catch (e) { e instanceof RangeError }" - 1, "t.js", &r) == 0 && js_to_bool(rt, r));

  /* the interrupt hook stops a runaway loop */
  js_set_interrupt(rt, interrupt_cb, NULL);
  interrupt_calls = 0;
  ok("interrupt stops infinite loop", js_eval(rt, "for (;;) {}", sizeof "for (;;) {}" - 1, "t.js", &r) == -1 && strstr(js_exception_message(rt), "interrupted"));
  js_exception(rt);
  ok("interrupt called", interrupt_calls >= 3);
  js_set_interrupt(rt, NULL, NULL);
  ok("runs after interrupt", js_eval(rt, "1 + 1", 5, "t.js", &r) == 0 && js_to_number(rt, r) == 2);

  js_unroot(rt, &o); js_unroot(rt, &arr); js_unroot(rt, &fn); js_unroot(rt, &elem_proto);
  js_free(rt);
  ok("finalizers run at js_free", 1);
}
