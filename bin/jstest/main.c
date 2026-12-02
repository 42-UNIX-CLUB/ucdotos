// SPDX-License-Identifier: GPL-2.0-or-later
/* jstest: runs JavaScript test files and reports "N passed, M failed".
 *   jstest DIR|FILE...     every *.js file in a directory, in name order
 * Each file runs in a fresh runtime with a small harness:
 *   check(name, cond)            passes when cond is truthy
 *   eq(name, actual, expected)   Object.is, or equal JSON for objects
 *   throws(name, fn, Ctor)       fn() must throw (an instance of Ctor)
 *   asyncTest(name, fn)          fn returns a promise that must fulfill
 * A failing check prints its file and name. An uncaught exception in a
 * file counts as one failure.
 *   jstest --api           also run the tests of the C interface (api.c) */
#include "js.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passed, failed;
extern int api_passed, api_failed;
void api_tests(void);
static const char *cur_file;
static int verbose;

static int rec(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret; (void)data;
  char *name = argc > 0 ? js_to_utf8(rt, argv[0], NULL) : NULL;
  int ok = argc > 1 && js_to_bool(rt, argv[1]);
  if (ok) { passed++; if (verbose) printf("ok   %s: %s\n", cur_file, name ? name : "?"); }
  else {
    failed++;
    char *detail = argc > 2 && !js_is_undefined(argv[2]) ? js_to_utf8(rt, argv[2], NULL) : NULL;
    printf("FAIL %s: %s%s%s\n", cur_file, name ? name : "?", detail ? " -- " : "", detail ? detail : "");
    free(detail);
  }
  free(name);
  return 0;
}

static const char harness[] =
  "var check = function(name, cond, detail) { __record(name, cond, detail); };\n"
  "var __show = function(v) { try { if (typeof v === 'string') return JSON.stringify(v); if (typeof v === 'number' && v === 0 && 1/v < 0) return '-0';"
  " if (typeof v === 'object' && v !== null) return JSON.stringify(v); return String(v); } catch (e) { return '<unprintable>'; } };\n"
  "var eq = function(name, a, b) {\n"
  "  var ok = Object.is(a, b);\n"
  "  if (!ok && typeof a === 'object' && typeof b === 'object' && a !== null && b !== null) { try { ok = JSON.stringify(a) === JSON.stringify(b); } catch (e) {} }\n"
  "  __record(name, ok, ok ? undefined : 'got ' + __show(a) + ', expected ' + __show(b));\n"
  "};\n"
  "var throws = function(name, fn, ctor) {\n"
  "  try { fn(); } catch (e) { __record(name, !ctor || e instanceof ctor, 'threw ' + __show(e && e.name) + ': ' + __show(e && e.message)); return; }\n"
  "  __record(name, false, 'did not throw');\n"
  "};\n"
  "var __pending = 0;\n"
  "var asyncTest = function(name, fn) {\n"
  "  __pending++;\n"
  "  var p; try { p = fn(); } catch (e) { __pending--; __record(name, false, 'threw ' + e); return; }\n"
  "  Promise.resolve(p).then(function() { __pending--; __record(name, true); }, function(e) { __pending--; __record(name, false, 'rejected: ' + (e && e.stack || e)); });\n"
  "};\n";

static void print_hook(void *ctx, int level, const char *s, size_t n) {
  (void)ctx; (void)level;
  fwrite(s, 1, n, stdout);
  fputc('\n', stdout);
}

static char *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  size_t cap = 4096, n = 0;
  char *b = malloc(cap);
  size_t r;
  while ((r = fread(b + n, 1, cap - n, f)) > 0) {
    n += r;
    if (n == cap) { cap *= 2; b = realloc(b, cap); }
  }
  fclose(f);
  *len = n;
  return b;
}

static void run_file(const char *path) {
  size_t len;
  char *src = read_file(path, &len);
  cur_file = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
  if (!src) { printf("FAIL %s: cannot read the file\n", cur_file); failed++; return; }
  js_rt *rt = js_new();
  js_set_print(rt, print_hook, NULL);
  js_set(rt, js_global(rt), "__record", js_function_new(rt, "__record", 3, rec, NULL));
  if (js_eval(rt, harness, sizeof harness - 1, "<harness>", NULL) < 0) { printf("FAIL harness: %s\n", js_exception_message(rt)); failed++; }
  if (js_eval(rt, src, len, cur_file, NULL) < 0) {
    printf("FAIL %s: uncaught %s\n", cur_file, js_exception_message(rt));
    js_exception(rt);
    failed++;
  }
  js_run_jobs(rt);
  jsval pend;
  if (js_get(rt, js_global(rt), "__pending", &pend) == 0 && js_to_number(rt, pend) > 0) {
    printf("FAIL %s: %g async test(s) never finished\n", cur_file, js_to_number(rt, pend));
    failed++;
  }
  js_free(rt);
  free(src);
}

static int cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void run_path(const char *arg) {
  DIR *d = opendir(arg);
  if (!d) { run_file(arg); return; }
  char **names = NULL; int n = 0;
  struct dirent *e;
  while ((e = readdir(d))) {
    size_t l = strlen(e->d_name);
    if (l > 3 && !strcmp(e->d_name + l - 3, ".js")) { names = realloc(names, (n + 1) * sizeof(char *)); names[n++] = strdup(e->d_name); }
  }
  closedir(d);
  qsort(names, n, sizeof(char *), cmp);
  for (int k = 0; k < n; k++) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", arg, names[k]);
    run_file(path);
    free(names[k]);
  }
  free(names);
}

int main(int argc, char **argv) {
  int nargs = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-v")) { verbose = 1; continue; }
    if (!strcmp(argv[i], "--api")) { api_tests(); passed += api_passed; failed += api_failed; nargs++; continue; }
    nargs++;
    run_path(argv[i]);
  }
  if (!nargs) run_path("/usr/share/tests/js");
  printf("jstest: %d passed, %d failed\n", passed, failed);
  return failed ? 1 : 0;
}
