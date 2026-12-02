// SPDX-License-Identifier: GPL-2.0-or-later
/* js: run JavaScript with libjs.
 *   js FILE [ARGS...]   run a file; ARGS are in the global array scriptArgs
 *   js -e CODE          evaluate CODE and print the result
 *   js                  read lines from standard input and evaluate each one
 *                       (a line that ends inside an expression continues on the next) */
#include "js.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void show(js_rt *rt, jsval v) {
  jsval con, log;
  if (js_is_undefined(v)) return;
  if (js_get(rt, js_global(rt), "console", &con) == 0 && js_get(rt, con, "log", &log) == 0 && js_is_function(log)) {
    jsval r;
    if (js_call(rt, log, con, 1, &v, &r) < 0) js_exception(rt);
  }
}

static int report(js_rt *rt) {
  fprintf(stderr, "%s\n", js_exception_message(rt));
  js_exception(rt);
  return 1;
}

static char *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  size_t cap = 65536, n = 0, r;
  char *b = malloc(cap);
  while ((r = fread(b + n, 1, cap - n, f)) > 0) {
    n += r;
    if (n == cap) { cap *= 2; b = realloc(b, cap); }
  }
  fclose(f);
  *len = n;
  return b;
}

int main(int argc, char **argv) {
  js_rt *rt = js_new();
  if (!rt) { fprintf(stderr, "js: out of memory\n"); return 1; }
  int status = 0;
  if (argc > 2 && !strcmp(argv[1], "-e")) {
    jsval r;
    if (js_eval(rt, argv[2], strlen(argv[2]), "<cmdline>", &r) < 0) status = report(rt);
    else show(rt, r);
    js_run_jobs(rt);
  } else if (argc > 1) {
    jsval args = js_array_new(rt);
    js_root(rt, &args);
    for (int i = 2; i < argc; i++) js_set_index(rt, args, i - 2, js_cstring(rt, argv[i]));
    js_set(rt, js_global(rt), "scriptArgs", args);
    js_unroot(rt, &args);
    size_t len;
    char *src = read_file(argv[1], &len);
    if (!src) { fprintf(stderr, "js: cannot read %s\n", argv[1]); js_free(rt); return 1; }
    if (js_eval(rt, src, len, argv[1], NULL) < 0) status = report(rt);
    js_run_jobs(rt);
    free(src);
  } else {
    char line[4096];
    char *acc = NULL;
    size_t accn = 0;
    for (;;) {
      if (!acc) { fputs("> ", stdout); fflush(stdout); }
      if (!fgets(line, sizeof line, stdin)) break;
      size_t l = strlen(line);
      acc = realloc(acc, accn + l + 1);
      memcpy(acc + accn, line, l + 1);
      accn += l;
      jsval r;
      if (js_eval(rt, acc, accn, "<stdin>", &r) < 0) {
        const char *m = js_exception_message(rt);
        if (strstr(m, "end of input") || strstr(m, "unterminated")) { js_exception(rt); continue; }
        report(rt);
      } else show(rt, r);
      js_run_jobs(rt);
      free(acc); acc = NULL; accn = 0;
    }
    free(acc);
  }
  js_free(rt);
  return status;
}
