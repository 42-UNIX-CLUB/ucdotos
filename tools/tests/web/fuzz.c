// SPDX-License-Identifier: GPL-2.0-or-later
/* Mutation fuzzing of libweb: the HTML parser, serialization, the CSS
 * parser, selectors, the cascade, layout, paint and hit testing, on
 * documents mutated from one seed. Build with AddressSanitizer and
 * UndefinedBehaviorSanitizer; a finding stops the run.
 *   fuzz [ITERATIONS] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"
static unsigned rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245 + 12345; return rng >> 8; }
static const char *frags[] = { "<", ">", "</", "<table>", "<tr>", "<td>", "<b>", "</b>", "<i>", "<a href=x>", "</a>", "<p>", "<svg>",
  "<math>", "<select>", "<option>", "<template>", "<script>", "</script>", "<!--", "-->", "&amp", "&#x", ";", "\"", "'", "=",
  "<style>", "{", "}", "@media", ":hover", "::before", "var(--", "calc(", "(", ")", "#", ".", "*", "!important", "\0", "\xff" };
int main(int argc, char **argv) {
  int iters = argc > 1 ? atoi(argv[1]) : 1000;
  const char *seed_css = "a:hover > b + c ~ d[x^=\"y\" i]:nth-child(2n+1):not(.q, #r) { color: rgb(1 2 3 / 50%); width: calc(100% - 2em); --x: 3px; margin: var(--x, 4px) auto; font: italic bold 12px/1.5 Arial; }"
                         "@media (max-width: 600px) and (orientation: portrait) { p { display: inline-flex } } @supports (display: grid) { q { grid-template-columns: repeat(auto-fill, minmax(100px, 1fr)); } }";
  const char *seed_html = "<!DOCTYPE html><html><head><style>%s</style></head><body><table><tr><td><b><i>x</b>y</i><p>z<a href=\"#\">q</a><svg><foreignObject><p>w</svg><select><option>1<option>2</select><template><td>t</template><ul><li>a<li>b</ul></body></html>";
  char *base = malloc(strlen(seed_html) + strlen(seed_css) + 1);
  sprintf(base, seed_html, seed_css);
  int blen = (int)strlen(base);
  for (int it = 0; it < iters; it++) {
    char buf[8192]; int n = blen;
    memcpy(buf, base, (size_t)n);
    int muts = 1 + (int)(rnd() % 12);
    for (int m = 0; m < muts; m++) {
      int op = (int)(rnd() % 4), pos = n ? (int)(rnd() % (unsigned)n) : 0;
      if (op == 0 && n > 1) { memmove(buf + pos, buf + pos + 1, (size_t)(n - pos - 1)); n--; }
      else if (op == 1 && n < 8000) { buf[pos] = (char)(rnd() & 255); }
      else if (op == 2 && n < 7900) { const char *f = frags[rnd() % (sizeof frags / sizeof *frags)]; int fl = (int)strlen(f); if (!fl) fl = 1; memmove(buf + pos + fl, buf + pos, (size_t)(n - pos)); memcpy(buf + pos, f, (size_t)fl); n += fl; }
      else if (op == 3 && n > 10) { int len = (int)(rnd() % 40); if (pos + len > n) len = n - pos; int to = (int)(rnd() % (unsigned)n); if (n + len < 8000) { char tmp[64]; memcpy(tmp, buf + pos, (size_t)len); memmove(buf + to + len, buf + to, (size_t)(n - to)); memcpy(buf + to, tmp, (size_t)len); n += len; } }
    }
    wdoc *d = html_parse(buf, n, "http://x/", NULL);
    wbuf o = {0}; dom_dump(d->root, &o); dom_serialize(d->root, &o, 0); wbuf_free(&o);
    /* the CSS of every <style>, and a cascade over the tree */
    for (wnode *s = dom_find_tag(d->root, A_style); s; s = NULL) {
      wbuf t = {0}; dom_text_content(s, &t);
      wsheet *sh = css_parse(t.p ? t.p : "", t.len, NULL);
      d->sheets = realloc(d->sheets, sizeof *d->sheets * (size_t)(d->nsheets + 1)); d->sheets[d->nsheets++] = sh;
      wbuf_free(&t);
    }
    wsheet *raw = css_parse(buf, n, NULL); css_free(raw);   /* the whole input as CSS too */
    style_document(d, 800, 600);
    { static unsigned px[400 * 300]; gfx_surface g; gfx_init(&g, px, 400, 300, 400);
      wlayout *l = layout_document(d, 400, 300);
      paint_document(l, &g, 0, (float)(rnd() % 400));
      wbuf ld = {0}; layout_dump(l, &ld); wbuf_free(&ld);
      layout_hit_node(l, (float)(rnd() % 400), (float)(rnd() % 600));
      layout_free(l); }
    csel *sel; int ns = css_parse_selectors(buf + (n > 40 ? n - 40 : 0), n > 40 ? 40 : n, &sel); if (ns > 0) css_free_selectors(sel, ns);
    style_forget(d);
    doc_free(d);
  }
  free(base);
  printf("fuzz: %d documents, no crash\n", iters);
  return 0;
}
