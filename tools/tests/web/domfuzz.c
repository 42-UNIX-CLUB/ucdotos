// SPDX-License-Identifier: GPL-2.0-or-later
/* DOM fuzzing: a seeded JavaScript program does random DOM work (create,
 * move, remove, innerHTML, outerHTML, textContent, attributes, classList and
 * style objects kept after their element is gone, listeners that capture
 * elements, timers, events), while the C side dispatches events at random
 * nodes, runs timers, and restyles, lays out, paints and hit-tests between
 * rounds. Build with the sanitizers, and with -DJS_GC_STRESS to collect
 * every 16 KiB (missing roots then show up at once). Leak checking stays on.
 *   domfuzz [SEEDS] [ROUNDS] */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

static const char fuzzer_js[] =
  "var seed = SEED, kept = [], parts = [], fired = 0;\n"
  "function rnd(n) { seed = (seed * 1103515245 + 12345) & 0x7fffffff; return seed % n; }\n"
  "function pick(a) { return a.length ? a[rnd(a.length)] : null; }\n"
  "var tags = ['div', 'span', 'p', 'ul', 'li', 'b', 'table', 'tr', 'td', 'a', 'img', 'input', 'select', 'option', 'section', 'pre', 'svg'];\n"
  "function all() { return Array.from(document.querySelectorAll('*')); }\n"
  "function anyNode() { var a = all().concat(kept); return pick(a); }\n"
  "function step() {\n"
  "  var r = rnd(24), n = anyNode(), m = anyNode();\n"
  "  try {\n"
  "  switch (r) {\n"
  "  case 0: var e = document.createElement(pick(tags)); e.textContent = 'x' + rnd(100); kept.push(e); if (n) n.appendChild(e); break;\n"
  "  case 1: if (n && n.parentNode) n.remove(); if (n && rnd(2)) kept.push(n); break;\n"
  "  case 2: if (n && m && n !== m && !n.contains(m) && !m.contains(n)) n.appendChild(m); break;\n"
  "  case 3: if (n) n.innerHTML = '<b>a</b><i>b<span>c</span></i><p>d'; break;\n"
  "  case 4: if (n && n.parentNode && n !== document.body && n !== document.documentElement) n.outerHTML = '<div class=o>e</div>'; break;\n"
  "  case 5: if (n) n.textContent = 'text ' + rnd(1000); break;\n"
  "  case 6: if (n && n.setAttribute) { n.setAttribute('class', 'c' + rnd(5)); n.setAttribute('style', 'color:red;width:' + rnd(500) + 'px'); } break;\n"
  "  case 7: if (n && n.classList) { parts.push(n.classList); n.classList.toggle('t'); } break;\n"
  "  case 8: if (n && n.style) { parts.push(n.style); n.style.marginLeft = rnd(50) + 'px'; } break;\n"
  "  case 9: var p = pick(parts); if (p) { if (p.add) p.add('k' + rnd(3)); else p.color = 'blue'; } break;\n"
  "  case 10: if (n && n.addEventListener) { var self = n; n.addEventListener('click', function (ev) { fired++; self.classList && self.classList.add('clicked'); if (rnd(3) == 0) self.remove(); if (rnd(4) == 0) ev.stopPropagation(); }); } break;\n"
  "  case 11: if (n && n.dispatchEvent) n.dispatchEvent(new Event('click', { bubbles: true })); break;\n"
  "  case 12: setTimeout(function () { var x = anyNode(); if (x && x.parentNode) x.parentNode.removeChild(x); }, rnd(3)); break;\n"
  "  case 13: kept = kept.slice(rnd(Math.max(1, kept.length))); parts = parts.slice(rnd(Math.max(1, parts.length))); break;\n"
  "  case 14: if (n && n.cloneNode) { var c = n.cloneNode(true); kept.push(c); if (m && m.appendChild && !c.contains(m)) m.appendChild(c); } break;\n"
  "  case 15: if (n && n.insertAdjacentHTML && n.parentNode) n.insertAdjacentHTML(['beforebegin', 'afterbegin', 'beforeend', 'afterend'][rnd(4)], '<em>z</em>'); break;\n"
  "  case 16: if (n && n.getBoundingClientRect) n.getBoundingClientRect(); break;\n"
  "  case 17: document.querySelectorAll('.c1, div > b, :not(span)').forEach(function (x) { x.dataset; }); break;\n"
  "  case 18: if (n && n.replaceWith && n.parentNode && n !== document.body && n !== document.documentElement) n.replaceWith(document.createElement('hr'), 'loose text'); break;\n"
  "  case 19: var f = document.createDocumentFragment(); f.append(document.createElement('div'), 'frag'); if (n && n.appendChild) n.appendChild(f); break;\n"
  "  case 20: if (n && n.focus) n.focus(); break;\n"
  "  case 21: if (n) { n.onclick = function () { fired++; }; n.expando = { big: new Array(100).fill(rnd(9)) }; } break;\n"
  "  case 22: requestAnimationFrame(function () { if (document.body) document.body.append(document.createElement('div')); }); break;\n"
  "  case 23: if (n && n.innerHTML !== undefined) { var h = n.innerHTML; if (h.length < 2000) n.innerHTML = h + '<u>u</u>'; } break;\n"
  "  }\n"
  "  } catch (e) { if (!(e instanceof Error)) throw e; }\n"
  "}\n"
  "function burst(k) { for (var i = 0; i < k; i++) step(); }\n"
  "burst(OPS);\n";

static void quiet(void *ctx, int level, const char *s, int n) { (void)ctx; if (level >= 2 && getenv("V")) fprintf(stderr, "js: %.*s\n", n, s); }
static wlayout *cur_layout;
static wdoc *cur_doc;
static wlayout *layout_cb(void *ctx) {
  (void)ctx;
  if (cur_doc->style_dirty || cur_doc->layout_dirty || !cur_layout) {
    style_document(cur_doc, 800, 600);
    layout_free(cur_layout);
    style_sweep(cur_doc);
    cur_layout = layout_document(cur_doc, 800, 600);
    cur_doc->layout_dirty = 0;
  }
  return cur_layout;
}
static unsigned rng = 1;
static unsigned rnd(unsigned n) { rng = rng * 1103515245 + 12345; return (rng >> 8) % n; }
static wnode *random_node(wdoc *d) {
  wnode *all[4096]; int n = 0;
  wnode *x = d->root;
  while (x && n < 4096) {
    if (x->type == N_ELEM) all[n++] = x;
    if (x->first) { x = x->first; continue; }
    while (x && !x->next) x = x->parent;
    if (x) x = x->next;
  }
  return n ? all[rnd((unsigned)n)] : NULL;
}

int main(int argc, char **argv) {
  int seeds = argc > 1 ? atoi(argv[1]) : 20, rounds = argc > 2 ? atoi(argv[2]) : 20;
  static unsigned px[400 * 300];
  gfx_surface g;
  gfx_init(&g, px, 400, 300, 400);
  for (int sd = 1; sd <= seeds; sd++) {
    rng = (unsigned)sd;
    const char *page = "<!DOCTYPE html><style>.c1{color:red} div>b{font-weight:bold} .clicked{outline:1px solid}</style>"
                       "<body><div id=a><p>one <b>two</b></p><ul><li>a<li>b</ul></div><table><tr><td>x</table><select><option>1<option>2</select></body>";
    wdoc *d = html_parse(page, (int)strlen(page), "file:///fuzz.html", "utf-8");
    d->sheets = malloc(sizeof *d->sheets);
    d->sheets[0] = css_parse(".c1{color:red} div>b{font-weight:bold} .clicked{outline:1px solid}", 66, NULL);
    d->nsheets = 1;
    cur_doc = d; cur_layout = NULL;
    script_init(d, quiet, NULL, 800, 600);
    script_set_layout_hook(d, layout_cb, NULL);
    for (int r = 0; r < rounds; r++) {
      /* a script element with the fuzzer, run as the page would run it */
      wbuf src = {0};
      const char *p = fuzzer_js;
      const char *s1 = strstr(p, "SEED"), *s2 = strstr(p, "OPS");
      wbuf_put(&src, p, (int)(s1 - p)); wbuf_printf(&src, "%d", sd * 1000 + r); p = s1 + 4;
      wbuf_put(&src, p, (int)(s2 - p)); wbuf_printf(&src, "%d", 40); p = s2 + 3;
      wbuf_puts(&src, p);
      wnode *body = dom_find_tag(d->root, A_body);
      if (!body) {   /* the script may have removed body, or html itself */
        wnode *h = dom_find_tag(d->root, A_html);
        if (!h) { wbuf_free(&src); break; }
        body = dom_element(d, A_body, NS_HTML);
        dom_append(h, body);
      }
      wnode *sc = dom_element(d, A_script, NS_HTML);
      dom_append(sc, dom_text(d, src.p, src.len));
      dom_append(body, sc);
      wbuf_free(&src);
      script_run_pending(d);
      /* events from the "user" at random nodes */
      for (int k = 0; k < 5; k++) {
        wnode *t = random_node(d);
        if (t) script_dispatch(d, t, k & 1 ? "click" : "mouseover", 5, 5, 0, 0, 0, 0);
      }
      script_timers(d, web_now_ms() + 100);
      /* a frame */
      layout_cb(NULL);
      paint_document(cur_layout, &g, 0, (float)rnd(200));
      layout_hit_node(cur_layout, (float)rnd(400), (float)rnd(600));
    }
    layout_free(cur_layout);
    cur_layout = NULL;
    style_forget(d);
    doc_free(d);
    if (sd % 5 == 0) fprintf(stderr, "domfuzz: seed %d done\n", sd);
  }
  printf("domfuzz: %d seeds x %d rounds, no crash\n", seeds, rounds);
  return 0;
}
