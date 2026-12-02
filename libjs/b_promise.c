// SPDX-License-Identifier: GPL-2.0-or-later
/* Promises and the job queue. The combinators (all, allSettled, race, any)
 * and finally are written in JavaScript, in the prelude at the end. */
#include "jsi.h"
#include <stdio.h>
#include <stdlib.h>

void enqueue_job(js_rt *rt, int kind, jsval a, jsval b, jsval c, jsval d) {
  uint32_t next = (rt->jtail + 1) & (rt->jcap - 1);
  if (next == rt->jhead) {
    uint32_t nc = rt->jcap * 2;
    job *nj = malloc(nc * sizeof(job));
    if (!nj) { fputs("libjs: out of memory\n", stderr); abort(); }
    uint32_t n = 0;
    for (uint32_t i = rt->jhead; i != rt->jtail; i = (i + 1) & (rt->jcap - 1)) nj[n++] = rt->jobs[i];
    free(rt->jobs);
    rt->jobs = nj; rt->jcap = nc; rt->jhead = 0; rt->jtail = n;
    next = n + 1;
  }
  job *j = &rt->jobs[rt->jtail];
  j->kind = kind; j->a = a; j->b = b; j->c = c; j->d = d;
  rt->jtail = next;
}

int js_jobs_pending(js_rt *rt) { return rt->jhead != rt->jtail; }

jobj *promise_new(js_rt *rt) {
  jobj *p = obj_alloc(rt, JC_PROMISE, rt->promise_proto);
  p->u.pr.value = V_UNDEF;
  return p;
}

static void unhandled_add(js_rt *rt, jobj *p) {
  if (rt->nunhandled == rt->unhcap) {
    rt->unhcap = rt->unhcap ? rt->unhcap * 2 : 16;
    rt->unhandled = realloc(rt->unhandled, rt->unhcap * sizeof(jsval));
  }
  rt->unhandled[rt->nunhandled++] = V_OBJ(p);
}
static void unhandled_remove(js_rt *rt, jobj *p) {
  for (uint32_t i = 0; i < rt->nunhandled; i++)
    if (rt->unhandled[i] == V_OBJ(p)) { rt->unhandled[i] = rt->unhandled[--rt->nunhandled]; return; }
}

void promise_settle(js_rt *rt, jobj *p, int rejected, jsval v) {
  if (p->u.pr.state) return;
  p->u.pr.state = rejected ? 2 : 1;
  p->u.pr.value = v;
  preact *r = p->u.pr.reacts;
  p->u.pr.reacts = NULL;
  /* reactions were added in order at the head: reverse */
  preact *rev = NULL;
  while (r) { preact *n = r->next; r->next = rev; rev = r; r = n; }
  for (r = rev; r; ) {
    enqueue_job(rt, JOB_REACTION, rejected ? r->onrej : r->onful, r->cap, v, V_BOOL(rejected));
    preact *n = r->next;
    jm_free(rt, r, sizeof *r);
    r = n;
  }
  if (rejected && !p->u.pr.handled) unhandled_add(rt, p);
}

/* resolving functions share a record: [promise, already resolved] */
static jobj *resolving_record(js_rt *rt, jobj *p) {
  jsval pair[2] = { V_OBJ(p), V_FALSE };
  return arr_from(rt, pair, 2);
}

static int resolving_fn(js_rt *rt, int argc, const jsval *argv, void *data, int rejected) {
  /* data is the function object itself; the record hangs off it */
  jobj *self = data;
  int i = shape_find(self->sh, &rt->s_priv->h);
  if (i < 0) return 0;
  jobj *rec = O(self->slots[i]);
  if (rec->u.arr.v[1] == V_TRUE) return 0;
  rec->u.arr.v[1] = V_TRUE;
  jobj *p = O(rec->u.arr.v[0]);
  if (rejected) promise_settle(rt, p, 1, A(0));
  else return promise_resolve_fn(rt, p, A(0));
  return 0;
}
NATIVE(promise_resolve_cb) { (void)this_; (void)ret; return resolving_fn(rt, argc, argv, data, 0); }
NATIVE(promise_reject_cb) { (void)this_; (void)ret; return resolving_fn(rt, argc, argv, data, 1); }

static void make_resolvers(js_rt *rt, jobj *p, jsval *res, jsval *rej) {
  uint32_t m = TMP_MARK(rt);
  jobj *rec = resolving_record(rt, p);
  tmp_push(rt, V_OBJ(rec));
  jobj *a = native_new(rt, "", 1, promise_resolve_cb, NULL);
  a->u.nat.data = a;
  obj_add(rt, a, &rt->s_priv->h, V_OBJ(rec), 0);
  tmp_push(rt, V_OBJ(a));
  jobj *b = native_new(rt, "", 1, promise_reject_cb, NULL);
  b->u.nat.data = b;
  obj_add(rt, b, &rt->s_priv->h, V_OBJ(rec), 0);
  TMP_RESET(rt, m);
  *res = V_OBJ(a); *rej = V_OBJ(b);
}

int promise_resolve_fn(js_rt *rt, jobj *p, jsval v) {
  if (v == V_OBJ(p)) { promise_settle(rt, p, 1, V_OBJ(make_error(rt, E_TYPE, str_cstr(rt, "Chaining cycle detected for promise")))); return 0; }
  if (!V_ISOBJ(v)) { promise_settle(rt, p, 0, v); return 0; }
  jsval then;
  tmp_push(rt, V_OBJ(p));
  int e = get_prop(rt, v, rt->a_then, &then);
  tmp_pop(rt, 1);
  if (e < 0) { promise_settle(rt, p, 1, js_exception(rt)); return 0; }
  if (!obj_is_callable(then)) { promise_settle(rt, p, 0, v); return 0; }
  enqueue_job(rt, JOB_THENABLE, V_OBJ(p), v, then, V_UNDEF);
  return 0;
}

int promise_then_internal(js_rt *rt, jobj *p, jsval onful, jsval onrej, jobj *cap) {
  jsval capv = cap ? V_OBJ(cap) : V_UNDEF;
  if (p->u.pr.state == 2 && !p->u.pr.handled) unhandled_remove(rt, p);
  p->u.pr.handled = 1;
  if (p->u.pr.state == 0) {
    preact *r = jm_alloc(rt, sizeof *r);
    r->onful = onful; r->onrej = onrej; r->cap = capv; r->kind = 0;
    r->next = p->u.pr.reacts;
    p->u.pr.reacts = r;
    return 0;
  }
  int rejected = p->u.pr.state == 2;
  enqueue_job(rt, JOB_REACTION, rejected ? onrej : onful, capv, p->u.pr.value, V_BOOL(rejected));
  return 0;
}

int promise_resolve_value(js_rt *rt, jsval v, jobj **out) {
  if (V_ISOBJ(v) && O(v)->cls == JC_PROMISE) {
    jsval c;
    if (get_prop(rt, v, rt->a_constructor, &c) < 0) return -1;
    if (c == V_OBJ(rt->promise_ctor)) { *out = O(v); return 0; }
  }
  jobj *p = promise_new(rt);
  tmp_push(rt, V_OBJ(p));
  promise_resolve_fn(rt, p, v);
  tmp_pop(rt, 1);
  *out = p;
  return 0;
}

void async_await(js_rt *rt, gen *g, jobj *genobj, jsval v) {
  (void)genobj;
  jobj *p;
  tmp_push(rt, V_P(g));
  if (promise_resolve_value(rt, v, &p) < 0) {
    jsval e = js_exception(rt);
    tmp_pop(rt, 1);
    enqueue_job(rt, JOB_ASYNC_RESUME, V_P(g), e, V_TRUE, V_UNDEF);
    return;
  }
  promise_then_internal(rt, p, V_P(g), V_P(g), NULL);
  tmp_pop(rt, 1);
}

static void report(js_rt *rt, const char *prefix, jsval e) {
  rt->exc = e; rt->has_exc = 1;
  rt->exc_file = NULL;
  const char *m = js_exception_message(rt);
  char *buf = malloc(strlen(m) + strlen(prefix) + 1);
  if (buf) { strcpy(buf, prefix); strcat(buf, m); js_print(rt, 2, buf, strlen(buf)); free(buf); }
  rt->has_exc = 0; rt->exc = V_UNDEF;
}

static void run_job(js_rt *rt, job *j) {
  switch (j->kind) {
  case JOB_REACTION: {
    jsval h = j->a, cap = j->b, v = j->c;
    int rejected = j->d == V_TRUE;
    if (V_ISPTR(h)) { async_resume(rt, (gen *)V_PTR(h), rejected, v); return; }
    if (obj_is_callable(h)) {
      jsval r;
      if (vm_call(rt, h, V_UNDEF, 1, &v, &r) < 0) {
        jsval e = js_exception(rt);
        if (V_ISOBJ(cap)) promise_settle(rt, O(cap), 1, e);
        else report(rt, "Uncaught (in promise) ", e);
        return;
      }
      if (V_ISOBJ(cap)) promise_resolve_fn(rt, O(cap), r);
      return;
    }
    if (V_ISOBJ(cap)) {
      if (rejected) promise_settle(rt, O(cap), 1, v);
      else promise_resolve_fn(rt, O(cap), v);
    }
    return;
  }
  case JOB_THENABLE: {
    jobj *p = O(j->a);
    jsval res, rej, r;
    make_resolvers(rt, p, &res, &rej);
    tmp_push(rt, res); tmp_push(rt, rej);
    jsval args[2] = { res, rej };
    if (vm_call(rt, j->c, j->b, 2, args, &r) < 0) {
      jsval e = js_exception(rt);
      jsval rr;
      vm_call(rt, rej, V_UNDEF, 1, &e, &rr);
    }
    tmp_pop(rt, 2);
    return;
  }
  case JOB_ASYNC_RESUME:
    async_resume(rt, (gen *)V_PTR(j->a), j->c == V_TRUE, j->b);
    return;
  case JOB_CALL: {
    jsval r;
    if (vm_call(rt, j->a, V_UNDEF, 0, NULL, &r) < 0) report(rt, "Uncaught ", js_exception(rt));
    return;
  }
  }
}

void js_run_jobs(js_rt *rt) {
  if (rt->native_depth) return; /* jobs run only from the top level */
  while (rt->jhead != rt->jtail) {
    job j = rt->jobs[rt->jhead];
    /* keep the job's values reachable while it runs */
    tmp_push(rt, j.a); tmp_push(rt, j.b); tmp_push(rt, j.c); tmp_push(rt, j.d);
    rt->jhead = (rt->jhead + 1) & (rt->jcap - 1);
    run_job(rt, &j);
    rt->terminating = 0;   /* a stop ends this job, not the jobs after it (the host's limit trips again if needed) */
    tmp_pop(rt, 4);
    gc_maybe(rt);
  }
  while (rt->nunhandled) {
    jsval p = rt->unhandled[--rt->nunhandled];
    report(rt, "Uncaught (in promise) ", O(p)->u.pr.value);
  }
}

/* ---- Promise constructor and methods ---- */

NATIVE(promise_ctor) {
  jsval nt = rt->new_target;
  if (nt == V_UNDEF) return THROW_TYPE("Promise constructor cannot be invoked without 'new'");
  if (!obj_is_callable(A(0))) return THROW_TYPE("Promise resolver is not a function");
  jobj *p = obj_create_from_ctor(rt, nt, rt->promise_proto, JC_PROMISE);
  if (!p) return -1;
  p->u.pr.value = V_UNDEF;
  uint32_t m = TMP_MARK(rt);
  tmp_push(rt, V_OBJ(p));
  jsval res, rej, r;
  make_resolvers(rt, p, &res, &rej);
  tmp_push(rt, res); tmp_push(rt, rej);
  jsval args[2] = { res, rej };
  if (vm_call(rt, A(0), V_UNDEF, 2, args, &r) < 0) {
    jsval e = js_exception(rt);
    vm_call(rt, rej, V_UNDEF, 1, &e, &r);
  }
  TMP_RESET(rt, m);
  *ret = V_OBJ(p);
  return 0;
}

NATIVE(promise_then) {
  if (!V_ISOBJ(this_) || O(this_)->cls != JC_PROMISE) return THROW_TYPE("Promise.prototype.then called on incompatible receiver");
  jobj *p = O(this_);
  jobj *cap = obj_alloc(rt, JC_PROMISE, obj_proto(p));
  cap->u.pr.value = V_UNDEF;
  jsval f = obj_is_callable(A(0)) ? A(0) : V_UNDEF, r = obj_is_callable(A(1)) ? A(1) : V_UNDEF;
  promise_then_internal(rt, p, f, r, cap);
  *ret = V_OBJ(cap);
  return 0;
}

NATIVE(promise_catch) {
  jsval args[2] = { V_UNDEF, A(0) };
  return call_method(rt, this_, rt->a_then, 2, args, ret);
}

NATIVE(promise_resolve_static) {
  jobj *p;
  if (V_ISOBJ(A(0)) && O(A(0))->cls == JC_PROMISE) {
    jsval c;
    if (get_prop(rt, A(0), rt->a_constructor, &c) < 0) return -1;
    if (c == this_) { *ret = A(0); return 0; }
  }
  p = promise_new(rt);
  if (V_ISOBJ(this_) && this_ != V_OBJ(rt->promise_ctor)) {
    jsval pp;
    if (get_prop(rt, this_, rt->a_prototype, &pp) == 0 && V_ISOBJ(pp)) obj_set_proto(rt, p, O(pp));
  }
  tmp_push(rt, V_OBJ(p));
  promise_resolve_fn(rt, p, A(0));
  tmp_pop(rt, 1);
  *ret = V_OBJ(p);
  return 0;
}

NATIVE(promise_reject_static) {
  jobj *p = promise_new(rt);
  tmp_push(rt, V_OBJ(p));
  promise_settle(rt, p, 1, A(0));
  tmp_pop(rt, 1);
  *ret = V_OBJ(p);
  return 0;
}

void init_promise(js_rt *rt) {
  jobj *pp = obj_alloc(rt, JC_OBJECT, rt->object_proto);
  rt->promise_proto = pp;
  jobj *c = ctor_new(rt, "Promise", 1, promise_ctor, pp);
  rt->promise_ctor = c;
  jobj *then = native_new(rt, "then", 2, promise_then, NULL);
  rt->promise_then_fn = V_OBJ(then);
  obj_def(rt, pp, rt->a_then, V_OBJ(then), P_HIDDEN);
  define_native(rt, pp, "catch", promise_catch, 1);
  obj_def(rt, pp, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "Promise")), P_C);
  define_native(rt, c, "resolve", promise_resolve_static, 1);
  define_native(rt, c, "reject", promise_reject_static, 1);
  define_val(rt, rt->global, "Promise", V_OBJ(c), P_HIDDEN);
}

/* Built-ins that are clearer in JavaScript. They run once per runtime. */
static const char prelude[] =
  "(function(){\n"
  "var def = function(o, n, f) { Object.defineProperty(o, n, { value: f, writable: true, configurable: true, enumerable: false }); };\n"
  "var P = Promise;\n"
  "def(P.prototype, 'finally', function(f) {\n"
  "  if (typeof f !== 'function') return this.then(f, f);\n"
  "  var C = this.constructor || P;\n"
  "  return this.then(function(v) { return C.resolve(f()).then(function() { return v; }); },\n"
  "                   function(e) { return C.resolve(f()).then(function() { throw e; }); });\n"
  "});\n"
  "def(P, 'all', function(it) {\n"
  "  var C = this;\n"
  "  return new C(function(res, rej) {\n"
  "    var out = [], n = 0, i = 0;\n"
  "    for (var x of it) { (function(k) { n++; C.resolve(x).then(function(v) { out[k] = v; if (--n === 0) res(out); }, rej); })(i++); }\n"
  "    if (n === 0) res(out);\n"
  "  });\n"
  "});\n"
  "def(P, 'allSettled', function(it) {\n"
  "  var C = this;\n"
  "  return new C(function(res) {\n"
  "    var out = [], n = 0, i = 0;\n"
  "    for (var x of it) { (function(k) { n++; C.resolve(x).then(\n"
  "      function(v) { out[k] = { status: 'fulfilled', value: v }; if (--n === 0) res(out); },\n"
  "      function(e) { out[k] = { status: 'rejected', reason: e }; if (--n === 0) res(out); }); })(i++); }\n"
  "    if (n === 0) res(out);\n"
  "  });\n"
  "});\n"
  "def(P, 'race', function(it) {\n"
  "  var C = this;\n"
  "  return new C(function(res, rej) { for (var x of it) C.resolve(x).then(res, rej); });\n"
  "});\n"
  "def(P, 'any', function(it) {\n"
  "  var C = this;\n"
  "  return new C(function(res, rej) {\n"
  "    var errs = [], n = 0, i = 0;\n"
  "    for (var x of it) { (function(k) { n++; C.resolve(x).then(res, function(e) { errs[k] = e; if (--n === 0) rej(new AggregateError(errs, 'All promises were rejected')); }); })(i++); }\n"
  "    if (n === 0) rej(new AggregateError(errs, 'All promises were rejected'));\n"
  "  });\n"
  "});\n"
  "var AP = Array.prototype, slice = AP.slice;\n"
  "def(AP, 'toSorted', function(cmp) { return slice.call(this).sort(cmp); });\n"
  "def(AP, 'toReversed', function() { return slice.call(this).reverse(); });\n"
  "def(AP, 'toSpliced', function() { var a = slice.call(this); a.splice.apply(a, arguments); return a; });\n"
  "def(AP, 'with', function(i, v) { var a = slice.call(this), n = a.length; i = Math.trunc(i) || 0; if (i < 0) i += n;\n"
  "  if (i < 0 || i >= n) throw new RangeError('Invalid index'); a[i] = v; return a; });\n"
  "def(Object, 'groupBy', function(items, fn) { var out = Object.create(null), i = 0;\n"
  "  for (var x of items) { var k = fn(x, i++); (out[k] || (out[k] = [])).push(x); } return out; });\n"
  "def(Map, 'groupBy', function(items, fn) { var out = new Map(), i = 0;\n"
  "  for (var x of items) { var k = fn(x, i++); if (!out.has(k)) out.set(k, []); out.get(k).push(x); } return out; });\n"
  "def(String.prototype, 'isWellFormed', function() { return !/[\\ud800-\\udbff](?![\\udc00-\\udfff])|(?:[^\\ud800-\\udbff]|^)[\\udc00-\\udfff]/.test(String(this)); });\n"
  "})();\n";

void init_prelude(js_rt *rt) {
  if (js_eval(rt, prelude, sizeof prelude - 1, "<prelude>", NULL) < 0) {
    const char *m = js_exception_message(rt);
    js_print(rt, 2, m, strlen(m));
    js_exception(rt);
  }
}
