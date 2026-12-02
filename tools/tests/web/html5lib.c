// SPDX-License-Identifier: GPL-2.0-or-later
/* The html5lib tree-construction tests (.dat files, now kept in
 * web-platform-tests: html/syntax/parsing/resources) against libweb's parser.
 *   html5lib FILE.dat...       one line per file, then the total
 *   V=1 html5lib FILE.dat      every failure with input, expected and got
 * Tests marked #script-off are skipped (the engine runs scripts). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

static char *slurp(const char *path, long *n) {
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
  char *p = malloc(*n + 1);
  fread(p, 1, *n, f); p[*n] = 0;
  fclose(f);
  return p;
}

int main(int argc, char **argv) {
  int pass = 0, fail = 0, skip = 0, verbose = getenv("V") != NULL;
  for (int a = 1; a < argc; a++) {
    long n;
    char *s = slurp(argv[a], &n);
    if (!s) continue;
    char *p = s;
    int fpass = 0, ffail = 0;
    while ((p = strstr(p, "#data\n"))) {
      p += 6;
      char *data_end = strstr(p, "\n#errors");
      if (!data_end) break;
      char *data = p; int dlen = (int)(data_end - p);
      char *doc = strstr(data_end, "\n#document\n");
      char *frag = strstr(data_end, "\n#document-fragment\n");
      char *next = strstr(data_end, "\n#data\n");
      int script_off = 0;
      char *so = strstr(data_end, "\n#script-off");
      if (so && (!next || so < next)) script_off = 1;
      if (!doc || (next && doc > next)) { p = data_end; skip++; continue; }
      char *exp = doc + 11;
      char *exp_end = next ? next + 1 : s + n;
      /* the expected tree ends at the blank line before the next test */
      char *desc = strstr(exp, "\n#");
      if (desc && desc < exp_end) exp_end = desc + 1;
      int elen = (int)(exp_end - exp);
      while (elen > 0 && exp[elen - 1] == '\n') elen--;
      char *ctx = NULL;
      if (frag && frag < doc) { char *ce = strchr(frag + 20, '\n'); ctx = strndup(frag + 20, ce - (frag + 20)); }
      p = exp_end;
      if (script_off) { skip++; free(ctx); continue; }
      wbuf out = {0};
      if (ctx) {
        wdoc *d = calloc(1, sizeof *d);
        d->root = dom_new(d, N_DOC);
        int ns = NS_HTML; const char *name = ctx;
        if (!strncmp(ctx, "svg ", 4)) { ns = NS_SVG; name = ctx + 4; }
        else if (!strncmp(ctx, "math ", 5)) { ns = NS_MATHML; name = ctx + 5; }
        wnode *c = dom_element(d, atom(name, strlen(name)), ns);
        dom_append(d->root, c);
        html_parse_fragment(c, data, dlen);
        dom_dump(c, &out);
        doc_free(d);
      } else {
        wdoc *d = html_parse(data, dlen, NULL, "utf-8");
        dom_dump(d->root, &out);
        doc_free(d);
      }
      int olen = out.len;
      while (olen > 0 && out.p[olen - 1] == '\n') olen--;
      if (olen == elen && !memcmp(out.p, exp, elen)) { pass++; fpass++; }
      else {
        fail++; ffail++;
        if (verbose) printf("FAIL %s%s%s\n--- input\n%.*s\n--- expected\n%.*s\n--- got\n%.*s\n\n", argv[a], ctx ? " fragment " : "", ctx ? ctx : "", dlen, data, elen, exp, olen, out.p ? out.p : "");
      }
      wbuf_free(&out);
      free(ctx);
    }
    if (!verbose || getenv("F")) printf("%-40s %4d pass %4d fail\n", strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a], fpass, ffail);
    free(s);
  }
  printf("total: %d passed, %d failed, %d skipped\n", pass, fail, skip);
  return fail != 0;
}
