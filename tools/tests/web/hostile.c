// SPDX-License-Identifier: GPL-2.0-or-later
/* Hostile pages: each must end within the engine's limits without a crash,
 * and the document must still work afterwards (a later script runs).
 *   hostile            every case
 *   hostile N          only case N */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

static const struct { const char *name, *html; } cases[] = {
  { "endless loop", "<script>while (true) {}</script>" },
  { "endless loop that catches the stop", "<script>while (true) { try { while (true) {} } catch (e) {} }</script>" },
  { "endless loop with finally", "<script>for (;;) { try { for (;;) {} } finally { continue; } }</script>" },
  { "unbounded memory", "<script>var a = []; for (;;) a.push(new Array(100000).fill(1));</script>" },
  { "deep recursion", "<script>function f(n) { return f(n + 1) + 1; } try { f(0); } catch (e) { console.log('caught', e.name); }</script>" },
  { "recursion through click()", "<div id=d>x</div><script>var d = document.getElementById('d'); d.addEventListener('click', function () { d.click(); }); d.click();</script>" },
  { "recursion through dispatchEvent", "<div id=d>x</div><script>var d = document.getElementById('d'); d.onclick = function () { d.dispatchEvent(new Event('click')); }; d.click();</script>" },
  { "deep JSON", "<script>var s = ''; for (var i = 0; i < 200000; i++) s += '['; try { JSON.parse(s); } catch (e) {}</script>" },
  { "endless timer work", "<script>setInterval(function () { for (;;) {} }, 0);</script>" },
  { "unbounded DOM", "<script>for (;;) document.body.appendChild(document.createElement('div'));</script>" },
  { "deep DOM from script", "<script>var e = document.body; for (var i = 0; i < 100000; i++) { var c = document.createElement('div'); e.appendChild(c); e = c; }</script>" },
  { "innerHTML bomb", "<div id=d></div><script>var h = ''; for (var i = 0; i < 20; i++) h += '<div>' + h.slice(0, 50000) + '</div>'; document.getElementById('d').innerHTML = h;</script>" },
  { "DOM calls on a deep tree", "<script>var e = document.body; for (var i = 0; i < 100000; i++) { var c = document.createElement('i'); e.appendChild(c); e = c; } e.appendChild(document.createTextNode('x')); var b = document.body; var n = b.innerHTML.length + b.textContent.length + b.querySelectorAll('i').length + b.getElementsByTagName('i').length; var k = b.cloneNode(true); k.firstChild.remove(); b.firstChild.remove(); console.log(n);</script>" },
  { "parsed deep div", NULL },
  { "parsed deep formatting", NULL },
  { "parsed deep table", NULL },
  { "huge array in one call", "<script>try { new Array(1e9).fill(0); } catch (e) {}</script>" },
  { "huge string in one call", "<script>try { 'x'.repeat(1 << 29); } catch (e) {}</script>" },
  { "doubling string", "<script>var s = 'x'; try { for (;;) s += s; } catch (e) {}</script>" },
  { "huge join", "<script>try { new Array(1e8).join('abcdefgh'); } catch (e) {}</script>" },
  { "endless forced layout", "<div id=d>x</div><script>var b = document.body; for (var i = 0; i < 3000; i++) b.appendChild(document.createElement('p')).textContent = 'line ' + i; var d = document.getElementById('d'); for (var k = 0; ; k++) { d.style.width = (k % 500) + 'px'; d.offsetWidth; }</script>" },
  { "endless forEach", "<script>var a = new Array(1000000).fill(1); for (;;) a.forEach(function (x) {});</script>" },
  { "endless querySelectorAll", "<script>for (var i = 0; i < 20000; i++) document.body.appendChild(document.createElement('p')); for (;;) document.querySelectorAll('p');</script>" },
  { "endless sort", "<script>var a = []; for (var i = 0; i < 200000; i++) a.push((i * 7919) % 200000); for (;;) a.slice().sort(function (x, y) { return x - y; });</script>" },
  { "empty string repeated", "<script>''.repeat(1e15);</script>" },
  { "huge padStart", "<script>try { 'x'.padStart(Math.pow(2, 30)); } catch (e) {}</script>" },
  { "map over a sparse giant", "<script>try { new Array(4e9).map(function (x) { return x; }); } catch (e) {}</script>" },
  { "slice of a sparse giant", "<script>try { new Array(4e9).slice(); } catch (e) {}</script>" },
  { "indexOf in a sparse giant", "<script>var a = []; a[4e9] = 1; try { a.indexOf(2); a.lastIndexOf(2); a.includes(2); a.join(); a.reverse(); } catch (e) {}</script>" },
  { "huge split and replace", "<script>var s = 'ab'.repeat(1 << 22); try { s.split(''); s.replace(/a/g, 'xyz'); s.replaceAll('b', 'cd'); } catch (e) {}</script>" },
  { "querySelectorAll on many nodes", "<script>for (var i = 0; i < 20000; i++) document.body.appendChild(document.createElement('p')); for (var k = 0; k < 50; k++) document.querySelectorAll('p:nth-child(2n+1), div p, body > p ~ p');</script>" },
};

static int errors;
static void print(void *ctx, int level, const char *s, int n) { (void)ctx; if (level >= 2) { errors++; if (getenv("V")) fprintf(stderr, "    js: %.*s\n", n, s); } }
static wlayout *lay; static wdoc *cur_doc;
static wlayout *layout_cb(void *ctx) {
  (void)ctx;
  if (cur_doc->style_dirty || cur_doc->layout_dirty || !lay) { style_document(cur_doc, 800, 600); layout_free(lay); style_sweep(cur_doc); lay = layout_document(cur_doc, 800, 600); cur_doc->layout_dirty = 0; }
  return lay;
}

int main(int argc, char **argv) {
  int only = argc > 1 ? atoi(argv[1]) : -1, fails = 0;
  for (int i = 0; i < (int)(sizeof cases / sizeof *cases); i++) {
    if (only >= 0 && i != only) continue;
    double t0 = web_now_ms();
    errors = 0;
    const char *html = cases[i].html;
    char *gen = NULL;
    if (!html) {   /* a generated page: 100,000 nested start tags */
      const char *tag = strstr(cases[i].name, "div") ? "<div>" : strstr(cases[i].name, "formatting") ? "<b><i>" : "<table><tr><td>";
      size_t tl = strlen(tag), n = 100000;
      gen = malloc(tl * n + 1);
      for (size_t k = 0; k < n; k++) memcpy(gen + k * tl, tag, tl);
      gen[tl * n] = 0;
      html = gen;
    }
    wdoc *d = html_parse(html, (int)strlen(html), "file:///hostile.html", "utf-8");
    free(gen);
    cur_doc = d; lay = NULL;
    script_init(d, print, NULL, 800, 600);
    script_set_layout_hook(d, layout_cb, NULL);
    script_run_pending(d);
    for (int k = 0; k < 3; k++) script_timers(d, web_now_ms() + 50);
    /* the page still works: a new script runs and changes the title */
    wnode *body = dom_find_tag(d->root, A_body);
    if (body) {
      wnode *sc = dom_element(d, A_script, NS_HTML);
      const char *js = "document.title = 'alive';";
      dom_append(sc, dom_text(d, js, (int)strlen(js)));
      dom_append(body, sc);
      script_run_pending(d);
    }
    int alive = d->title && !strcmp(d->title, "alive");
    layout_cb(NULL);
    double ms = web_now_ms() - t0;
    printf("%-36s %7.0f ms  %s%s\n", cases[i].name, ms, alive ? "ok" : "FAIL (the page does not work after it)", errors ? "" : "");
    if (!alive) fails++;
    layout_free(lay); lay = NULL;
    style_forget(d);
    doc_free(d);
  }
  printf("hostile: %d failed\n", fails);
  return fails != 0;
}
