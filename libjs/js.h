// SPDX-License-Identifier: GPL-2.0-or-later
/* libjs: a JavaScript engine for UC.OS.
 *
 * One js_rt is one JavaScript world: a global object, a heap, a job queue.
 * Everything runs on the caller's thread. Nothing here is thread safe.
 *
 * Values are 64-bit NaN-boxed words (jsval). Numbers are IEEE doubles.
 * Objects, strings and symbols live in the engine's heap and are freed by
 * a precise mark-and-sweep collector. The collector only runs while
 * JavaScript code runs (inside js_eval, js_call, js_run_jobs and the
 * functions that call into JavaScript, such as js_get on a getter).
 * A value kept only in a C variable across such a call can be freed:
 * keep it in a slot passed to js_root, or reachable from a rooted value.
 *
 * Functions that can fail return 0 on success and -1 when an exception
 * was thrown. The exception stays pending in the runtime: a native function
 * returns -1 to pass it on to its JavaScript caller; at the top level,
 * js_exception_message describes it and js_exception takes it. */
#ifndef LIBJS_JS_H
#define LIBJS_JS_H
#include <stddef.h>

typedef unsigned long long jsval;
typedef struct js_rt js_rt;

/* ---- runtime ---- */

/* A new runtime with all the standard built-ins. NULL if memory runs out. */
js_rt *js_new(void);
/* Free the runtime and everything in its heap. Host finalizers run. */
void js_free(js_rt *rt);

/* Run a classic script in the global scope. The value of the last
 * expression statement goes to *result (when result is not NULL).
 * Returns 0, or -1 on an uncaught exception or a syntax error.
 * Promise jobs are not run: call js_run_jobs afterwards. */
int js_eval(js_rt *rt, const char *src, size_t len, const char *filename, jsval *result);
/* The pending exception (or the last uncaught one) as text:
 * "file:line: TypeError: message". Valid until the next call into the
 * runtime. Empty string when there is none. */
const char *js_exception_message(js_rt *rt);
/* Take the pending exception value and clear it. undefined if none. */
jsval js_exception(js_rt *rt);
/* Throw v (any value) as an exception. Returns -1. */
int js_throw(js_rt *rt, jsval v);
/* Throw a new error object: ctor is "Error", "TypeError", "RangeError",
 * "SyntaxError", "ReferenceError", "URIError" or "EvalError". The message
 * is printf-formatted. Returns -1, so a native can `return js_throw_error(...)`. */
int js_throw_error(js_rt *rt, const char *ctor, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* ---- values ---- */

jsval js_undefined(void);
jsval js_null(void);
jsval js_bool(int b);
jsval js_number(double d);
/* A string from UTF-8 bytes (invalid bytes become U+FFFD). */
jsval js_string(js_rt *rt, const char *utf8, size_t len);
/* Same, from a NUL-terminated C string. */
jsval js_cstring(js_rt *rt, const char *utf8);

int js_is_undefined(jsval v);
int js_is_null(jsval v);
int js_is_bool(jsval v);
int js_is_number(jsval v);
int js_is_string(jsval v);
int js_is_symbol(jsval v);
int js_is_object(jsval v);   /* functions and arrays are objects too */
int js_is_function(jsval v); /* callable */
int js_is_array(jsval v);

/* Conversions follow the language: ToNumber, ToBoolean, ToString.
 * js_to_number returns NaN if a valueOf/toString threw (the exception is
 * then pending); check with js_has_exception when it matters. */
double js_to_number(js_rt *rt, jsval v);
int js_to_bool(js_rt *rt, jsval v);
/* ToString as UTF-8, NUL-terminated, malloc'd: the caller frees it.
 * *len (when not NULL) gets the byte length. NULL if toString threw. */
char *js_to_utf8(js_rt *rt, jsval v, size_t *len);
/* 1 when an exception is pending. */
int js_has_exception(js_rt *rt);
/* typeof v, as a static string. */
const char *js_typeof(js_rt *rt, jsval v);
/* a === b */
int js_strict_equals(js_rt *rt, jsval a, jsval b);

/* ---- objects ---- */

jsval js_global(js_rt *rt);
jsval js_object_new(js_rt *rt);
jsval js_array_new(js_rt *rt);
/* obj[name]. Runs getters. 0 or -1. */
int js_get(js_rt *rt, jsval obj, const char *name, jsval *out);
/* obj[name] = v. Runs setters. 0 or -1. */
int js_set(js_rt *rt, jsval obj, const char *name, jsval v);
int js_get_index(js_rt *rt, jsval obj, unsigned i, jsval *out);
int js_set_index(js_rt *rt, jsval obj, unsigned i, jsval v);
/* The same with any value as key (string, number or symbol). */
int js_get_value(js_rt *rt, jsval obj, jsval key, jsval *out);
int js_set_value(js_rt *rt, jsval obj, jsval key, jsval v);
/* Define an own data property that is not enumerable (as built-in methods are). */
int js_define(js_rt *rt, jsval obj, const char *name, jsval v);
/* delete obj[name]. 0 or -1. */
int js_delete(js_rt *rt, jsval obj, const char *name);
/* name in obj (own or inherited). 1, 0, or -1 on exception. */
int js_has(js_rt *rt, jsval obj, const char *name);
/* The length property as an unsigned (0 if missing). -1 on exception. */
long long js_length(js_rt *rt, jsval obj);

/* ---- native functions ---- */

/* A native function receives this, the arguments, and its data pointer.
 * It stores its result in *ret (undefined when untouched) and returns 0,
 * or returns -1 after throwing. argv[i] for i >= argc must not be read. */
typedef int (*js_native)(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data);
/* A function object for a native. nargs becomes its length property. */
jsval js_function_new(js_rt *rt, const char *name, int nargs, js_native fn, void *data);
/* Same, but `new F()` also works: then this_ is a fresh object whose
 * prototype is F.prototype, and *ret replaces it when it is an object. */
jsval js_constructor_new(js_rt *rt, const char *name, int nargs, js_native fn, void *data, jsval proto);
/* Define an accessor property on obj. getter or setter may be NULL. */
int js_define_accessor(js_rt *rt, jsval obj, const char *name, js_native getter, js_native setter, void *data);

/* ---- host objects (DOM wrappers) ---- */

/* A class for host objects. mark is called during collection and should
 * call js_mark_value on every jsval the host object keeps; finalize is
 * called when the object is freed. Either may be NULL. */
typedef struct js_class {
  const char *name;
  void (*mark)(js_rt *rt, void *ptr);
  void (*finalize)(js_rt *rt, void *ptr);
} js_class;
/* A new object carrying ptr, of class cls, with the given prototype
 * (an object, or null; undefined means Object.prototype). */
jsval js_host_new(js_rt *rt, const js_class *cls, void *ptr, jsval proto);
/* The pointer of a host object of class cls. NULL if v is anything else. */
void *js_host_ptr(jsval v, const js_class *cls);
/* Keep v alive. Only valid inside a mark hook. */
void js_mark_value(js_rt *rt, jsval v);

/* ---- calls ---- */

/* fn.call(this_, ...argv). The result goes to *ret. 0 or -1. */
int js_call(js_rt *rt, jsval fn, jsval this_, int argc, const jsval *argv, jsval *ret);
/* new fn(...argv). 0 or -1. */
int js_construct(js_rt *rt, jsval fn, int argc, const jsval *argv, jsval *ret);

/* ---- roots and collection ---- */

/* The value in *slot is kept alive (and updated if it changes) until
 * js_unroot. The slot's address must stay valid until then. */
void js_root(js_rt *rt, jsval *slot);
void js_unroot(js_rt *rt, jsval *slot);
/* Collect now. Only call it when no unrooted value is held in C. */
void js_gc(js_rt *rt);
/* Bytes held by the heap (approximate). */
size_t js_heap_size(js_rt *rt);
/* Watch for a heap above bytes (0: no limit). The engine does not refuse
 * memory itself: it collects when the heap reaches the limit and, if more
 * than bytes is still alive, calls the interrupt hook (below) at the next
 * loop iteration or call, where the host can stop the script. A native call
 * that allocates a lot in one go (a huge array or string) is not cut short. */
void js_set_heap_limit(js_rt *rt, size_t bytes);
/* cb runs at the end of every collection, after all its finalizers (not at
 * js_free). It must not allocate JavaScript values or run JavaScript. A host
 * uses it to act once on what many finalizers noted. */
void js_set_gc_hook(js_rt *rt, void (*cb)(void *ctx), void *ctx);

/* ---- jobs ---- */

/* Run queued Promise jobs until the queue is empty. The host calls this
 * after each task (after a script, after an event handler). An exception
 * in a job is reported through the print hook at level 2. */
void js_run_jobs(js_rt *rt);
/* 1 when Promise jobs are waiting. */
int js_jobs_pending(js_rt *rt);

/* ---- long-running scripts ---- */

/* cb is called about every 65,536 loop iterations or calls of running
 * JavaScript, and soon after the heap passes js_set_heap_limit's size. It
 * can make a cheap system call so that UC.OS can switch to other
 * processes, or return nonzero to stop the script: the VM then throws an
 * Error with the message "interrupted". Returning 1, a try/catch in the
 * script can catch it; returning 2, it cannot: the exception unwinds past
 * every catch and finally to the host (until js_exception takes it), for a
 * host that must end a runaway script. NULL removes the hook. */
void js_set_interrupt(js_rt *rt, int (*cb)(void *ctx), void *ctx);
/* A host function that did a lot of work (walked many nodes, laid out a
 * page) says how much, in rough VM steps (one step is a few nanoseconds),
 * so that a loop calling it reaches the interrupt hook sooner. */
void js_charge(js_rt *rt, size_t steps);

/* ---- output ---- */

/* console.log and friends call print with level 0 (log, info, debug),
 * 1 (warn) or 2 (error). The text has no trailing newline. Without a hook,
 * level 0 goes to stdout and the others to stderr. */
void js_set_print(js_rt *rt, void (*print)(void *ctx, int level, const char *utf8, size_t len), void *ctx);

#endif
