// SPDX-License-Identifier: GPL-2.0-or-later
/* Page scripts: the DOM for JavaScript (libjs).
 *
 * Every node gets at most one wrapper object, rooted while the document
 * lives, so `a === b` holds and expando properties stay. Nodes that have a
 * wrapper are never freed while the script runtime lives (a script may hold
 * a node it removed and put it back); the runtime is freed first when the
 * document goes.
 *
 * Covered: Node and Element properties and methods, classList, style,
 * dataset, querySelector(All), matches, closest, innerHTML, outerHTML,
 * insertAdjacentHTML, events (capture, target, bubble; on* properties and
 * attributes; Event and CustomEvent), timers and requestAnimationFrame,
 * location, navigator, localStorage, matchMedia, getComputedStyle,
 * getBoundingClientRect, fetch (answered with net_fetch), inline, external
 * and inserted scripts, document.write. Not covered: Shadow DOM, MutationObserver
 * callbacks, XMLHttpRequest, workers, canvas drawing, module scripts. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "web.h"
#if !__has_include("js.h")
/* The JavaScript engine (libjs/) is not in this tree yet: pages load, scripts do not run. */
int script_init(wdoc *d, void (*print)(void *ctx, int level, const char *s, int n), void *ctx, float vw, float vh) { (void)d; (void)print; (void)ctx; (void)vw; (void)vh; return 0; }
int script_run_pending(wdoc *d) { (void)d; return 0; }
int script_dispatch(wdoc *d, wnode *t, const char *type, float x, float y, int b, int k, unsigned cp, int m) { (void)d; (void)t; (void)type; (void)x; (void)y; (void)b; (void)k; (void)cp; (void)m; return 0; }
int script_timers(wdoc *d, double now) { (void)d; (void)now; return -1; }
void script_fire(wdoc *d, const char *type) { (void)d; (void)type; }
void script_free(wdoc *d) { (void)d; }
void script_set_layout_hook(wdoc *d, wlayout *(*get)(void *ctx), void *ctx) { (void)d; (void)get; (void)ctx; }
char *script_take_navigation(wdoc *d) { (void)d; return NULL; }
float script_take_scroll(wdoc *d) { (void)d; return -1; }
#else
#include "js.h"

/* ------------------------------------------------------------------ state */
/* Ownership. A node's wrapper is rooted while the node is in the document,
 * so properties a script set on it survive. A node out of the document has
 * an unrooted wrapper: when no script can reach it, the collector finalizes
 * it, and the finalizer frees the detached subtree once no node in it has a
 * wrapper left. Listeners of a node hang off its wrapper record and are
 * marked through the wrapper (not rooted), so a listener whose closure
 * refers to its own element does not keep that element alive forever.
 * Window listeners and timers are rooted. */
typedef struct listener {
  struct listener *next;
  char type[32];
  jsval fn;               /* window listeners: rooted; node listeners: marked by the node's wrapper */
  int capture, once, removed;
} listener;
typedef struct timer {
  struct timer *next;
  int id;
  double due, interval;   /* interval 0: a one-shot timeout; < 0: an animation frame */
  jsval fn;               /* rooted */
  int dead;
} timer;
typedef struct wrap {     /* node->js */
  jsval obj;
  int rooted;
  listener *ls;           /* this node's listeners, in the order they were added */
  struct wrap *prev, *next;   /* every wrapper of the document, for the clean-up passes */
  wnode *node;
} wrap;

typedef struct sstate {
  js_rt *rt;
  wdoc *doc;
  jsval node_proto, elem_proto, text_proto, doc_proto, frag_proto, style_proto, classlist_proto;
  jsval document;
  listener *wlisteners;   /* the window's */
  wrap *wraps;
  timer *timers;
  int next_timer;
  void (*print)(void *, int, const char *, int);
  void *print_ctx;
  float vw, vh;
  wnode *current_script;
  char *nav;              /* a navigation asked for by a script */
  float scroll_to;        /* a scroll asked for by a script, < 0 none */
  wlayout *(*layout)(void *ctx);
  void *layout_ctx;
  jsval temps[64]; int ntemp;   /* rooted scratch slots for natives */
  char **storage_k, **storage_v; int nstorage;
  int running;
  int freeing;            /* script_free is running: finalizers only drop records */
  /* What finalizers noted during a collection, handled once at its end
   * (after_gc): nodes whose wrapper died outside the document, and wrapper
   * records to free. Done per node, a 100,000-deep detached chain was walked
   * to its root once per node; the C library's free is fastest when blocks
   * go back from high addresses to low, so records are freed sorted. */
  wnode **pend; int npend, cpend;
  void **dead; int ndead, cdead;
  double task_start;      /* when the running task began, for the time limit */
  int stop_reported, host_depth;
} sstate;

static void node_mark(js_rt *rt, void *ptr);
static void node_finalize(js_rt *rt, void *ptr);
static void part_mark(js_rt *rt, void *ptr);
static const js_class node_class = { "Node", node_mark, node_finalize };
static const js_class style_class = { "CSSStyleDeclaration", part_mark, NULL };
static const js_class classlist_class = { "DOMTokenList", part_mark, NULL };

static sstate *S_of(wdoc *d) { return d ? (sstate *)d->script : NULL; }
static sstate *cur;   /* the state of the document whose script is running */

/* rooted temporaries: push a value so that it survives a call back into JavaScript */
static jsval *keep(sstate *S, jsval v) {
  if (S->ntemp >= 64) return NULL;
  S->temps[S->ntemp] = v;
  return &S->temps[S->ntemp++];
}
static void release(sstate *S, int n) { while (n-- && S->ntemp) S->temps[--S->ntemp] = js_undefined(); }

/* ---------------------------------------------------------------- wrappers */
static int connected(const wnode *n) { return (n->state & ST_CONNECTED) != 0; }
static int subtree_wrapped(const wnode *n) {
  /* iterative: a subtree can be deep */
  const wnode *x = n;
  while (x) {
    if (x->js) return 1;
    if (x->first) { x = x->first; continue; }
    while (x && x != n && !x->next) x = x->parent;
    if (!x || x == n) break;
    x = x->next;
  }
  return 0;
}
static void set_rooted(sstate *S, wrap *w, int on) {
  if (on && !w->rooted) { js_root(S->rt, &w->obj); w->rooted = 1; }
  else if (!on && w->rooted) { js_unroot(S->rt, &w->obj); w->rooted = 0; }
}
/* After a node moved in or out of the document: root or unroot the wrappers in its subtree. */
static void track(sstate *S, wnode *n) {
  if (!n) return;
  int on = connected(n);
  wnode *x = n;
  while (x) {
    if (x->js) set_rooted(S, x->js, on);
    if (x->first) { x = x->first; continue; }
    while (x && x != n && !x->next) x = x->parent;
    if (!x || x == n) break;
    x = x->next;
  }
}
static jsval wrap_node(sstate *S, wnode *n) {
  if (!n) return js_null();
  if (n->js) return ((wrap *)n->js)->obj;
  jsval proto = n->type == N_ELEM ? S->elem_proto : n->type == N_TEXT || n->type == N_COMMENT ? S->text_proto :
                n->type == N_DOC ? S->doc_proto : n->type == N_FRAG ? S->frag_proto : S->node_proto;
  wrap *w = calloc(1, sizeof *w);
  if (!w) abort();
  w->node = n;
  w->obj = js_host_new(S->rt, &node_class, n, proto);
  n->js = w;
  w->next = S->wraps; if (S->wraps) S->wraps->prev = w; S->wraps = w;
  set_rooted(S, w, connected(n));
  return w->obj;
}
static wnode *node_of(jsval v) { return js_host_ptr(v, &node_class); }
static void free_listeners(listener *l) { while (l) { listener *n = l->next; free(l); l = n; } }
static void node_mark(js_rt *rt, void *ptr) {
  wnode *n = ptr;
  wrap *w = n ? n->js : NULL;
  if (!w) return;
  for (listener *l = w->ls; l; l = l->next) if (!l->removed) js_mark_value(rt, l->fn);
}
/* classList and style objects keep their element's wrapper (and so the element) alive */
static void part_mark(js_rt *rt, void *ptr) {
  wnode *n = ptr;
  if (n && n->js) js_mark_value(rt, ((wrap *)n->js)->obj);
}
static void forget_node_refs(wdoc *d, wnode *top) {
  /* pointers into a subtree about to be freed */
  for (wnode *x = d->focus; x; x = x->parent) if (x == top) { d->focus = NULL; break; }
  for (wnode *x = d->hover; x; x = x->parent) if (x == top) { d->hover = NULL; break; }
  for (wnode *x = d->active; x; x = x->parent) if (x == top) { d->active = NULL; break; }
}
static void node_finalize(js_rt *rt, void *ptr) {
  (void)rt;
  wnode *n = ptr;
  wrap *w = n ? n->js : NULL;
  if (!w) return;
  sstate *S = S_of(n->doc);
  if (S) {
    if (w->prev) w->prev->next = w->next; else S->wraps = w->next;
    if (w->next) w->next->prev = w->prev;
  }
  free_listeners(w->ls);
  n->js = NULL;
  if (!S) { free(w); return; }
  if (S->ndead == S->cdead) { S->cdead = S->cdead ? S->cdead * 2 : 64; S->dead = realloc(S->dead, sizeof *S->dead * (size_t)S->cdead); if (!S->dead) abort(); }
  S->dead[S->ndead++] = w;
  if (S->freeing || connected(n)) return;
  /* maybe the last way to reach a detached subtree: after_gc looks */
  if (S->npend == S->cpend) { S->cpend = S->cpend ? S->cpend * 2 : 64; S->pend = realloc(S->pend, sizeof *S->pend * (size_t)S->cpend); if (!S->pend) abort(); }
  S->pend[S->npend++] = n;
}
static void free_dead(sstate *S) {
  web_free_begin();
  for (int i = 0; i < S->ndead; i++) web_free(S->dead[i]);
  web_free_end();
  S->ndead = 0;
}
/* The end of a collection: free the detached subtrees that no wrapper reaches
 * any more. Each root is found once: nodes on the way up are marked. */
static void after_gc(void *ctx) {
  sstate *S = ctx;
  if (S->freeing || !S->npend) { free_dead(S); return; }
  web_free_begin();   /* records and nodes together, as in doc_free */
  free_dead(S);
  wnode **tops = NULL, **marked = NULL; int nt = 0, ct = 0, nm = 0, cm = 0;
  for (int i = 0; i < S->npend; i++) {
    wnode *x = S->pend[i];
    if (connected(x)) continue;
    while (!(x->state & ST_MARK)) {
      x->state |= ST_MARK;
      if (nm == cm) { cm = cm ? cm * 2 : 64; marked = realloc(marked, sizeof *marked * (size_t)cm); if (!marked) abort(); }
      marked[nm++] = x;
      if (!x->parent) {
        if (x->type != N_DOC) { if (nt == ct) { ct = ct ? ct * 2 : 16; tops = realloc(tops, sizeof *tops * (size_t)ct); if (!tops) abort(); } tops[nt++] = x; }
        break;
      }
      x = x->parent;
    }
  }
  S->npend = 0;
  for (int i = 0; i < nm; i++) marked[i]->state &= (unsigned char)~ST_MARK;
  free(marked);
  for (int i = 0; i < nt; i++)
    if (!subtree_wrapped(tops[i])) { forget_node_refs(S->doc, tops[i]); S->doc->gen++; dom_free(tops[i]); }
  free(tops);
  web_free_end();
}
static jsval str(sstate *S, const char *s) { return js_cstring(S->rt, s ? s : ""); }
/* a long string was built for it (innerHTML, textContent): count the work toward the time slice */
static jsval strn(sstate *S, const char *s, int n) { if (n > 4096) js_charge(S->rt, (size_t)n / 8); return js_string(S->rt, s ? s : "", (size_t)(n > 0 ? n : 0)); }
static char *arg_str(js_rt *rt, int argc, const jsval *argv, int i) {
  if (i >= argc) return NULL;
  return js_to_utf8(rt, argv[i], NULL);
}
#define THIS_NODE(n) wnode *n = node_of(this_); if (!n) return js_throw_error(rt, "TypeError", "not a node"); sstate *S = cur; (void)S
#define ARG(i) ((i) < argc ? argv[i] : js_undefined())

static void dirty(wdoc *d) { d->style_dirty = d->layout_dirty = 1; }
static int lower_tag(const char *s) { return atom_lower(s, (int)strlen(s)); }

/* ------------------------------------------------------------- node props */
static int g_nodeType(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(n);
  static const int t[] = { 0, 9, 1, 3, 8, 10, 11 };
  *ret = js_number(t[n->type]);
  return 0;
}
static void upper(wbuf *b, const char *s) { for (; *s; s++) wbuf_putc(b, *s >= 'a' && *s <= 'z' ? *s - 32 : *s); }
static int g_nodeName(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(n);
  if (n->type == N_ELEM) { wbuf b = {0}; if (n->ns == NS_HTML) upper(&b, web_atom_str(n->tag)); else wbuf_puts(&b, web_atom_str(n->tag)); *ret = strn(S, b.p, b.len); wbuf_free(&b); }
  else *ret = str(S, n->type == N_TEXT ? "#text" : n->type == N_COMMENT ? "#comment" : n->type == N_DOC ? "#document" : n->type == N_FRAG ? "#document-fragment" : "html");
  return 0;
}
static int g_parentNode(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->parent); return 0; }
static int g_parentElement(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->parent && n->parent->type == N_ELEM ? n->parent : NULL); return 0; }
static int g_firstChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->first); return 0; }
static int g_lastChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->last); return 0; }
static int g_nextSibling(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->next); return 0; }
static int g_previousSibling(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, n->prev); return 0; }
static wnode *elem_after(wnode *n) { for (; n; n = n->next) if (n->type == N_ELEM) return n; return NULL; }
static wnode *elem_before(wnode *n) { for (; n; n = n->prev) if (n->type == N_ELEM) return n; return NULL; }
static int g_firstElementChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, elem_after(n->first)); return 0; }
static int g_lastElementChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, elem_before(n->last)); return 0; }
static int g_nextElementSibling(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, elem_after(n->next)); return 0; }
static int g_previousElementSibling(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = wrap_node(S, elem_before(n->prev)); return 0; }
static int g_childElementCount(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(n);
  int k = 0; for (wnode *c = n->first; c; c = c->next) if (c->type == N_ELEM) k++;
  *ret = js_number(k); return 0;
}
static int list_of(sstate *S, wnode *n, int elements_only, jsval *ret) {
  jsval a = js_array_new(S->rt);
  jsval *slot = keep(S, a);
  unsigned i = 0;
  for (wnode *c = n->first; c; c = c->next) if (!elements_only || c->type == N_ELEM) js_set_index(S->rt, a, i++, wrap_node(S, c));
  *ret = a;
  if (slot) release(S, 1);
  return 0;
}
static int g_childNodes(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); return list_of(S, n, 0, ret); }
static int g_children(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); return list_of(S, n, 1, ret); }
static int g_ownerDocument(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = n->type == N_DOC ? js_null() : S->document; return 0; }
static int g_isConnected(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = js_bool(connected(n)); return 0; }

static int g_textContent(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(n);
  if (n->type == N_DOC) { *ret = js_null(); return 0; }
  wbuf b = {0};
  if (n->type == N_TEXT || n->type == N_COMMENT) wbuf_put(&b, n->data, n->len); else dom_text_content(n, &b);
  *ret = strn(S, b.p, b.len);
  wbuf_free(&b);
  return 0;
}
static void remove_children(sstate *S, wnode *n) {
  while (n->first) {
    wnode *c = n->first;
    dom_remove(c);
    if (!subtree_wrapped(c)) { forget_node_refs(S->doc, c); S->doc->gen++; dom_free(c); }   /* no script can reach it: free now */
    else track(S, c);   /* the collector frees it once scripts let go */
  }
}
static void set_text(sstate *S, wnode *n, const char *s) {
  if (n->type == N_TEXT || n->type == N_COMMENT) {
    free(n->data); n->len = (int)strlen(s); n->data = wstrndup(s, n->len);
    dirty(S->doc);
    return;
  }
  remove_children(S, n);
  if (*s) dom_append(n, dom_text(S->doc, s, (int)strlen(s)));
  if (n->form_value && n->tag == A_textarea) { free(n->form_value); n->form_value = NULL; }
  dirty(S->doc);
}
static int s_textContent(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(n);
  char *s = argc && !js_is_null(argv[0]) ? js_to_utf8(rt, argv[0], NULL) : wstrndup("", 0);
  if (!s) return -1;
  set_text(S, n, s);
  free(s);
  return 0;
}
static int g_nodeValue(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(n);
  *ret = n->type == N_TEXT || n->type == N_COMMENT ? strn(S, n->data, n->len) : js_null();
  return 0;
}
static int s_nodeValue(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(n);
  if (n->type != N_TEXT && n->type != N_COMMENT) return 0;
  char *s = arg_str(rt, argc, argv, 0);
  if (!s) return argc ? -1 : 0;
  set_text(S, n, s);
  free(s);
  return 0;
}

/* --------------------------------------------------------- tree methods */
static int run_script_node(sstate *S, wnode *e);
/* Run the not-yet-run scripts of a subtree, in document order. A script may
 * remove anything, and the collector may then free it, so the scripts are
 * gathered first into a rooted array of their wrappers (which keeps them and
 * their subtrees alive); one removed from the document meanwhile is skipped. */
static void run_scripts_list(sstate *S, wnode **roots, int nroots) {
  jsval arr = js_array_new(S->rt);
  jsval *k = keep(S, arr);
  if (!k) return;
  unsigned count = 0;
  for (int r = 0; r < nroots; r++) {
    wnode *n = roots[r];
    if (!n || !connected(n)) continue;
    wnode *x = n;
    while (x) {
      if (x->type == N_ELEM && x->ns == NS_HTML && x->tag == A_script && x->dirty != 2) js_set_index(S->rt, arr, count++, wrap_node(S, x));
      if (x->first) { x = x->first; continue; }
      while (x && x != n && !x->next) x = x->parent;
      if (!x || x == n) break;
      x = x->next;
    }
  }
  for (unsigned i = 0; i < count; i++) {
    jsval v;
    if (js_get_index(S->rt, arr, i, &v) < 0) { js_exception(S->rt); continue; }
    wnode *e = node_of(v);
    if (e && connected(e)) run_script_node(S, e);
  }
  release(S, 1);
}
static void run_scripts_in(sstate *S, wnode *n) { run_scripts_list(S, &n, 1); }
static void after_insert(sstate *S, wnode *n) { run_scripts_in(S, n); }
/* the children of p from first up to (not including) stop, as a list (malloc'd) */
static wnode **child_range(wnode *first, wnode *stop, int *n) {
  int c = 0;
  for (wnode *x = first; x && x != stop; x = x->next) c++;
  wnode **v = malloc(sizeof *v * (size_t)(c ? c : 1));
  if (!v) abort();
  c = 0;
  for (wnode *x = first; x && x != stop; x = x->next) v[c++] = x;
  *n = c;
  return v;
}
static int check_insert(js_rt *rt, wnode *parent, wnode *child) {
  /* only a node with children can be an ancestor of parent */
  if (child == parent || child->first) for (wnode *p = parent; p; p = p->parent) if (p == child) return js_throw_error(rt, "Error", "HierarchyRequestError: a node cannot contain itself");
  if (child->type == N_DOC) return js_throw_error(rt, "Error", "HierarchyRequestError: cannot insert a document");
  return 0;
}
static wnode *node_or_text(sstate *S, jsval v) {
  wnode *n = node_of(v);
  if (n) return n;
  char *s = js_to_utf8(S->rt, v, NULL);
  if (!s) return NULL;
  n = dom_text(S->doc, s, (int)strlen(s));
  free(s);
  return n;
}
static int m_appendChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(p);
  wnode *c = node_of(ARG(0));
  if (!c) return js_throw_error(rt, "TypeError", "appendChild: the argument is not a node");
  if (check_insert(rt, p, c)) return -1;
  int frag = c->type == N_FRAG;
  wnode *first = frag ? c->first : c;
  dom_append(p, c);
  int nn;
  wnode **moved = child_range(first, NULL, &nn);
  for (int i = 0; i < nn; i++) track(S, moved[i]);
  run_scripts_list(S, moved, nn);
  free(moved);
  dirty(S->doc);
  *ret = ARG(0);
  return 0;
}
static int m_insertBefore(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(p);
  wnode *c = node_of(ARG(0)), *ref = node_of(ARG(1));
  if (!c) return js_throw_error(rt, "TypeError", "insertBefore: the argument is not a node");
  if (ref && ref->parent != p) return js_throw_error(rt, "Error", "NotFoundError: the reference node is not a child");
  if (check_insert(rt, p, c)) return -1;
  wnode *ffirst = c->type == N_FRAG ? c->first : NULL;
  wnode *stop = ref == c ? c->next : ref;
  dom_insert_before(p, c, stop);
  int nn;
  wnode **moved = ffirst ? child_range(ffirst, stop, &nn) : child_range(c, c->next, &nn);
  for (int i = 0; i < nn; i++) track(S, moved[i]);
  run_scripts_list(S, moved, nn);
  free(moved);
  dirty(S->doc);
  *ret = ARG(0);
  return 0;
}
static int m_removeChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(p);
  wnode *c = node_of(ARG(0));
  if (!c || c->parent != p) return js_throw_error(rt, "Error", "NotFoundError: the node is not a child of this node");
  dom_remove(c);
  track(S, c);
  dirty(S->doc);
  *ret = ARG(0);
  return 0;
}
static int m_replaceChild(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(p);
  wnode *nw = node_of(ARG(0)), *old = node_of(ARG(1));
  if (!nw || !old || old->parent != p) return js_throw_error(rt, "Error", "NotFoundError: replaceChild");
  if (check_insert(rt, p, nw)) return -1;
  wnode *next = old->next == nw ? nw->next : old->next;
  dom_remove(old);
  track(S, old);
  dom_insert_before(p, nw, next);
  track(S, nw);
  after_insert(S, nw);
  dirty(S->doc);
  *ret = ARG(1);
  return 0;
}
static int m_remove(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)ret; (void)data; THIS_NODE(n);
  if (n->parent) { dom_remove(n); track(S, n); dirty(S->doc); }
  return 0;
}
static int insert_nodes(sstate *S, wnode *parent, wnode *before, int argc, const jsval *argv) {
  wnode **ins = malloc(sizeof *ins * (size_t)(argc ? argc : 1));
  if (!ins) abort();
  int n = 0;
  for (int i = 0; i < argc; i++) {
    /* node_or_text may run toString (JavaScript): no raw pointer is kept across it except
     * parent (this_, rooted by the caller) and before (checked again below) */
    wnode *c = node_or_text(S, argv[i]);
    if (!c) { free(ins); return -1; }
    if (before && before->parent != parent) before = NULL;
    if (check_insert(S->rt, parent, c)) { free(ins); return -1; }
    if (c->type == N_FRAG) {
      wnode *f = c->first;
      dom_insert_before(parent, c, before);
      int k; wnode **m = child_range(f, before, &k);
      ins = realloc(ins, sizeof *ins * (size_t)(n + k + argc));
      for (int j = 0; j < k; j++) ins[n++] = m[j];
      free(m);
    } else { dom_insert_before(parent, c, before); ins[n++] = c; }
  }
  for (int i = 0; i < n; i++) track(S, ins[i]);
  dirty(S->doc);
  run_scripts_list(S, ins, n);
  free(ins);
  return 0;
}
static int m_append(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)ret; (void)data; THIS_NODE(n); return insert_nodes(S, n, NULL, argc, argv); }
static int m_prepend(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)ret; (void)data; THIS_NODE(n); return insert_nodes(S, n, n->first, argc, argv); }
static int m_before(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)ret; (void)data; THIS_NODE(n); return n->parent ? insert_nodes(S, n->parent, n, argc, argv) : 0; }
static int m_after(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)ret; (void)data; THIS_NODE(n); return n->parent ? insert_nodes(S, n->parent, n->next, argc, argv) : 0; }
static int m_replaceWith(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(n);
  if (!n->parent) return 0;
  wnode *p = n->parent, *next = n->next;
  dom_remove(n);
  track(S, n);
  return insert_nodes(S, p, next, argc, argv);
}
static wnode *clone_one(wdoc *d, const wnode *n) {
  wnode *c = dom_new(d, n->type);
  c->tag = n->tag; c->ns = n->ns;
  for (int i = 0; i < n->nattrs; i++) dom_set_attr(c, n->attrs[i].name, n->attrs[i].value, -1);
  if (n->data) { c->data = wstrndup(n->data, n->len); c->len = n->len; }
  return c;
}
/* iterative: s walks the original in document order, t the copy beside it */
static wnode *clone(wdoc *d, wnode *n, int deep) {
  wnode *top = clone_one(d, n);
  if (!deep) return top;
  wnode *s = n, *t = top;
  for (;;) {
    if (s->first) { s = s->first; wnode *c = clone_one(d, s); dom_append(t, c); t = c; continue; }
    while (s != n && !s->next) { s = s->parent; t = t->parent; }
    if (s == n) break;
    s = s->next;
    wnode *c = clone_one(d, s); dom_append(t->parent, c); t = c;
  }
  return top;
}
static int m_cloneNode(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(n);
  *ret = wrap_node(S, clone(S->doc, n, argc && js_to_bool(rt, argv[0])));
  return 0;
}
static int m_contains(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(n);
  wnode *o = node_of(ARG(0));
  int r = 0;
  for (; o; o = o->parent) if (o == n) { r = 1; break; }
  *ret = js_bool(r);
  return 0;
}
static int m_hasChildNodes(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(n); *ret = js_bool(n->first != NULL); return 0; }

/* ------------------------------------------------------------ attributes */
static int attr_name(js_rt *rt, wnode *e, int argc, const jsval *argv) {
  char *s = arg_str(rt, argc, argv, 0);
  if (!s) return -1;
  int a = e->ns == NS_HTML ? lower_tag(s) : atom(s, (int)strlen(s));
  free(s);
  return a;
}
static int m_getAttribute(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(e);
  int a = attr_name(rt, e, argc, argv);
  if (a < 0) return argc ? -1 : 0;
  const char *v = dom_attr(e, a);
  *ret = v ? str(S, v) : js_null();
  return 0;
}
static int m_setAttribute(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  int a = attr_name(rt, e, argc, argv);
  if (a < 0) return argc ? -1 : 0;
  char *v = arg_str(rt, argc, argv, 1);
  if (!v && argc > 1) return -1;
  dom_set_attr(e, a, v ? v : "undefined", -1);
  if (a == A_value && e->form_value) { free(e->form_value); e->form_value = NULL; }
  if (a == A_checked) e->state |= ST_CHECKED;
  free(v);
  dirty(S->doc);
  return 0;
}
static int m_removeAttribute(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  int a = attr_name(rt, e, argc, argv);
  if (a < 0) return argc ? -1 : 0;
  dom_remove_attr(e, a);
  if (a == A_checked) e->state &= (unsigned char)~ST_CHECKED;
  dirty(S->doc);
  return 0;
}
static int m_hasAttribute(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(e);
  int a = attr_name(rt, e, argc, argv);
  if (a < 0) return argc ? -1 : 0;
  *ret = js_bool(dom_attr(e, a) != NULL);
  return 0;
}
static int m_toggleAttribute(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(e);
  int a = attr_name(rt, e, argc, argv);
  if (a < 0) return argc ? -1 : 0;
  int on = argc > 1 ? js_to_bool(rt, argv[1]) : !dom_attr(e, a);
  if (on) { if (!dom_attr(e, a)) dom_set_attr(e, a, "", 0); } else dom_remove_attr(e, a);
  dirty(S->doc);
  *ret = js_bool(on);
  return 0;
}
static int m_getAttributeNames(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  jsval a = js_array_new(rt);
  jsval *k = keep(S, a);
  for (int i = 0; i < e->nattrs; i++) js_set_index(rt, a, (unsigned)i, str(S, web_atom_str(e->attrs[i].name)));
  *ret = a;
  if (k) release(S, 1);
  return 0;
}
/* reflected string attributes: id, className, title, href ... */
static int g_attr(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; THIS_NODE(e);
  int a = (int)(long)data;
  const char *v = dom_attr(e, a);
  if ((a == A_href || a == A_src || a == A_action) && v) { char *u = doc_resolve_url(S->doc, v); *ret = str(S, u); free(u); return 0; }
  *ret = str(S, v);
  return 0;
}
static int s_attr(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; THIS_NODE(e);
  char *v = arg_str(rt, argc, argv, 0);
  if (!v) return argc ? -1 : 0;
  dom_set_attr(e, (int)(long)data, v, -1);
  free(v);
  dirty(S->doc);
  return 0;
}
static int g_bool_attr(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; THIS_NODE(e);
  *ret = js_bool(dom_attr(e, (int)(long)data) != NULL);
  return 0;
}
static int s_bool_attr(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; THIS_NODE(e);
  int a = (int)(long)data;
  if (argc && js_to_bool(rt, argv[0])) { if (!dom_attr(e, a)) dom_set_attr(e, a, "", 0); } else dom_remove_attr(e, a);
  dirty(S->doc);
  return 0;
}
static int g_tagName(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { return g_nodeName(rt, this_, argc, argv, ret, data); }
static int g_localName(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(e); *ret = str(S, web_atom_str(e->tag)); return 0; }

/* form controls */
static int collect_options(wnode *sel, wnode **out, int max);
static int selected_index(wnode *sel);
static int g_value(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  if (e->form_value) { *ret = str(S, e->form_value); return 0; }
  if (e->tag == A_textarea) { wbuf b = {0}; dom_text_content(e, &b); *ret = strn(S, b.p, b.len); wbuf_free(&b); return 0; }
  if (e->tag == A_select) {
    wnode *o[1024]; int n = collect_options(e, o, 1024), si = selected_index(e);
    wnode *sel = si >= 0 && si < n ? o[si] : NULL;
    if (!sel) { *ret = str(S, ""); return 0; }
    const char *v = dom_attr(sel, A_value);
    if (v) { *ret = str(S, v); return 0; }
    wbuf b = {0}; dom_text_content(sel, &b); *ret = strn(S, b.p, b.len); wbuf_free(&b);
    return 0;
  }
  const char *v = dom_attr(e, A_value);
  *ret = str(S, v ? v : (e->tag == A_input && dom_attr(e, A_type) && (wstrieq(dom_attr(e, A_type), "checkbox") || wstrieq(dom_attr(e, A_type), "radio")) ? "on" : ""));
  return 0;
}
static int s_value(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  char *v = arg_str(rt, argc, argv, 0);
  if (!v) return argc ? -1 : 0;
  if (e->tag == A_select) {
    wnode *opt[1024]; int n = collect_options(e, opt, 1024);
    for (int i = 0; i < n; i++) {
      wnode *o = opt[i];
      const char *ov = dom_attr(o, A_value);
      wbuf b = {0}; if (!ov) { dom_text_content(o, &b); ov = b.p ? b.p : ""; }
      if (!strcmp(ov, v)) dom_set_attr(o, A_selected, "", 0); else dom_remove_attr(o, A_selected);
      wbuf_free(&b);
    }
  } else { free(e->form_value); e->form_value = v; v = NULL; }
  free(v);
  dirty(S->doc);
  return 0;
}
static int g_checked(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)argc; (void)argv; (void)data; THIS_NODE(e); *ret = js_bool((e->state & ST_CHECKED) != 0); return 0; }
static int s_checked(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  if (argc && js_to_bool(rt, argv[0])) e->state |= ST_CHECKED; else e->state &= (unsigned char)~ST_CHECKED;
  dirty(S->doc);
  return 0;
}

/* select and option */
static int collect_options(wnode *sel, wnode **out, int max) {
  int n = 0;
  for (wnode *o = sel->first; o && n < max; o = o->next) {
    if (o->type != N_ELEM) continue;
    if (o->tag == A_option) out[n++] = o;
    else if (o->tag == A_optgroup) for (wnode *x = o->first; x && n < max; x = x->next) if (x->type == N_ELEM && x->tag == A_option) out[n++] = x;
  }
  return n;
}
static int selected_index(wnode *sel) {
  wnode *o[1024]; int n = collect_options(sel, o, 1024);
  for (int i = 0; i < n; i++) if (dom_attr(o[i], A_selected)) return i;
  return n ? 0 : -1;
}
static int g_options(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; THIS_NODE(e);
  wnode *o[1024]; int n = e->tag == A_select ? collect_options(e, o, 1024) : 0;
  int only_selected = (int)(long)data, si = only_selected ? selected_index(e) : -1;
  jsval a = js_array_new(rt); jsval *k = keep(S, a); unsigned j = 0;
  for (int i = 0; i < n; i++) if (!only_selected || i == si) js_set_index(rt, a, j++, wrap_node(S, o[i]));
  *ret = a; if (k) release(S, 1);
  return 0;
}
static int g_selectedIndex(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  *ret = js_number(e->tag == A_select ? selected_index(e) : -1);
  return 0;
}
static int s_selectedIndex(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  if (e->tag != A_select || !argc) return 0;
  int want = (int)js_to_number(rt, argv[0]);
  wnode *o[1024]; int n = collect_options(e, o, 1024);
  for (int i = 0; i < n; i++) { if (i == want) dom_set_attr(o[i], A_selected, "", 0); else dom_remove_attr(o[i], A_selected); }
  dirty(S->doc);
  return 0;
}
static int g_option_index(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  wnode *sel = e->parent;
  while (sel && sel->type == N_ELEM && sel->tag != A_select) sel = sel->parent;
  int idx = -1;
  if (sel && sel->type == N_ELEM) { wnode *o[1024]; int n = collect_options(sel, o, 1024); for (int i = 0; i < n; i++) if (o[i] == e) idx = i; }
  *ret = js_number(idx);
  return 0;
}
static int g_label(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  const char *l = dom_attr(e, atom("label", 5));
  if (l) { *ret = str(S, l); return 0; }
  wbuf b = {0}; dom_text_content(e, &b); *ret = strn(S, b.p, b.len); wbuf_free(&b);
  return 0;
}

/* ------------------------------------------------------- innerHTML & co */
static int g_innerHTML(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  wbuf b = {0}; dom_serialize(e, &b, 1); *ret = strn(S, b.p, b.len); wbuf_free(&b);
  return 0;
}
static int s_innerHTML(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  char *v = arg_str(rt, argc, argv, 0);
  if (!v) return argc ? -1 : 0;
  remove_children(S, e);
  html_parse_fragment(e, v, (int)strlen(v));
  free(v);
  dirty(S->doc);
  int nn;
  wnode **added = child_range(e->first, NULL, &nn);
  run_scripts_list(S, added, nn);
  free(added);
  return 0;
}
static int g_outerHTML(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  wbuf b = {0}; dom_serialize(e, &b, 0); *ret = strn(S, b.p, b.len); wbuf_free(&b);
  return 0;
}
static int s_outerHTML(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  if (!e->parent) return 0;
  char *v = arg_str(rt, argc, argv, 0);
  if (!v) return argc ? -1 : 0;
  wnode *tmp = dom_new(S->doc, N_FRAG);
  wnode *ctx = dom_element(S->doc, e->parent->type == N_ELEM ? e->parent->tag : A_body, NS_HTML);
  html_parse_fragment(ctx, v, (int)strlen(v));
  while (ctx->first) dom_append(tmp, ctx->first);
  dom_free(ctx);
  wnode *p = e->parent, *next = e->next;
  dom_remove(e);
  track(S, e);
  wnode *first = tmp->first;
  dom_insert_before(p, tmp, next);
  dom_free(tmp);
  free(v);
  dirty(S->doc);
  int nn;
  wnode **added = child_range(first, next, &nn);
  run_scripts_list(S, added, nn);
  free(added);
  return 0;
}
static int m_insertAdjacentHTML(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data; THIS_NODE(e);
  char *where = arg_str(rt, argc, argv, 0), *html = arg_str(rt, argc, argv, 1);
  if (!where || !html) { free(where); free(html); return -1; }
  wnode *ctx = dom_element(S->doc, A_body, NS_HTML);
  html_parse_fragment(ctx, html, (int)strlen(html));
  wnode *parent = NULL, *before = NULL;
  if (wstrieq(where, "beforebegin")) { parent = e->parent; before = e; }
  else if (wstrieq(where, "afterbegin")) { parent = e; before = e->first; }
  else if (wstrieq(where, "beforeend")) { parent = e; before = NULL; }
  else if (wstrieq(where, "afterend")) { parent = e->parent; before = e->next; }
  wnode **added = NULL; int nn = 0;
  if (parent) {
    int k; added = child_range(ctx->first, NULL, &k);
    while (ctx->first) dom_insert_before(parent, ctx->first, before);
    nn = k;
  }
  dom_free(ctx);
  if (added) { run_scripts_list(S, added, nn); free(added); }
  free(where); free(html);
  dirty(S->doc);
  return 0;
}

/* ------------------------------------------------------------ selectors */
static int qsa_walk(sstate *S, wnode *n, csel *sel, int ns, jsval arr, unsigned *count, int first, wnode **found) {
  size_t seen = 0;
  for (wnode *c = n->first; c; c = dom_next(c, n)) {
    if (c->type != N_ELEM) continue;
    if (!(++seen & 1023)) js_charge(S->rt, 1024 * (size_t)(ns + 1));
    for (int i = 0; i < ns; i++) if (css_match(&sel[i], c)) {
      if (first) { *found = c; return 1; }
      js_set_index(S->rt, arr, (*count)++, wrap_node(S, c));
      break;
    }
  }
  return 0;
}
static int query(js_rt *rt, sstate *S, wnode *root, int argc, const jsval *argv, jsval *ret, int first) {
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return argc ? -1 : js_throw_error(rt, "TypeError", "a selector is needed");
  csel *sel; int ns = css_parse_selectors(q, (int)strlen(q), &sel);
  if (ns < 0) { int r = js_throw_error(rt, "SyntaxError", "'%s' is not a valid selector", q); free(q); return r; }
  free(q);
  wnode *found = NULL;
  if (first) { qsa_walk(S, root, sel, ns, js_undefined(), NULL, 1, &found); *ret = wrap_node(S, found); }
  else {
    jsval a = js_array_new(rt);
    jsval *k = keep(S, a);
    unsigned count = 0;
    qsa_walk(S, root, sel, ns, a, &count, 0, &found);
    *ret = a;
    if (k) release(S, 1);
  }
  css_free_selectors(sel, ns);
  return 0;
}
static int m_querySelector(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)data; THIS_NODE(n); return query(rt, S, n, argc, argv, ret, 1); }
static int m_querySelectorAll(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)data; THIS_NODE(n); return query(rt, S, n, argc, argv, ret, 0); }
static int m_matches(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(e);
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  csel *sel; int ns = css_parse_selectors(q, (int)strlen(q), &sel);
  free(q);
  if (ns < 0) return js_throw_error(rt, "SyntaxError", "not a valid selector");
  int r = 0;
  for (int i = 0; i < ns && !r; i++) r = css_match(&sel[i], e);
  css_free_selectors(sel, ns);
  *ret = js_bool(r);
  return 0;
}
static int m_closest(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(e);
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  csel *sel; int ns = css_parse_selectors(q, (int)strlen(q), &sel);
  free(q);
  if (ns < 0) return js_throw_error(rt, "SyntaxError", "not a valid selector");
  wnode *found = NULL;
  for (wnode *x = e; x && x->type == N_ELEM && !found; x = x->parent) for (int i = 0; i < ns; i++) if (css_match(&sel[i], x)) { found = x; break; }
  css_free_selectors(sel, ns);
  *ret = wrap_node(S, found);
  return 0;
}
static void by_tag(sstate *S, wnode *n, int tag, int cls, jsval arr, unsigned *k) {
  size_t seen = 0;
  for (wnode *c = n->first; c; c = dom_next(c, n)) {
    if (!(++seen & 1023)) js_charge(S->rt, 1024);
    if (c->type == N_ELEM && ((cls && dom_has_class(c, cls)) || (!cls && (tag < 0 || c->tag == tag)))) js_set_index(S->rt, arr, (*k)++, wrap_node(S, c));
  }
}
static int m_getElementsByTagName(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(n);
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  int tag = !strcmp(q, "*") ? -1 : lower_tag(q);
  free(q);
  jsval a = js_array_new(rt); jsval *k = keep(S, a); unsigned c = 0;
  by_tag(S, n, tag, 0, a, &c);
  *ret = a; if (k) release(S, 1);
  return 0;
}
static int m_getElementsByClassName(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(n);
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  char *w = q; while (*w == ' ') w++;
  char *e = w; while (*e && *e != ' ') e++;
  int cls = atom(w, (int)(e - w));
  free(q);
  jsval a = js_array_new(rt); jsval *k = keep(S, a); unsigned c = 0;
  by_tag(S, n, 0, cls, a, &c);
  *ret = a; if (k) release(S, 1);
  return 0;
}
static int m_getElementById(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; THIS_NODE(n);
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  *ret = *q ? wrap_node(S, dom_by_id(n, atom(q, (int)strlen(q)))) : js_null();
  free(q);
  return 0;
}

/* --------------------------------------------------------------- classList */
static int class_list_get(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  *ret = js_host_new(rt, &classlist_class, e, S->classlist_proto);
  return 0;
}
static wnode *cl_node(jsval v) { return js_host_ptr(v, &classlist_class); }
static void class_set(wnode *e, int cls, int on) {
  int has = dom_has_class(e, cls);
  if (has == on) return;
  wbuf b = {0};
  for (int i = 0; i < e->nclasses; i++) {
    if (e->classes[i] == cls && !on) continue;
    if (b.len) wbuf_putc(&b, ' ');
    wbuf_puts(&b, web_atom_str(e->classes[i]));
  }
  if (on) { if (b.len) wbuf_putc(&b, ' '); wbuf_puts(&b, web_atom_str(cls)); }
  dom_set_attr(e, A_class_, b.p ? b.p : "", b.len);
  wbuf_free(&b);
}
static int cl_op(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  wnode *e = cl_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a DOMTokenList");
  int op = (int)(long)data;   /* 0 add, 1 remove, 2 toggle, 3 contains, 4 replace */
  if (op == 4) {
    char *a = arg_str(rt, argc, argv, 0), *b = arg_str(rt, argc, argv, 1);
    if (!a || !b) { free(a); free(b); return -1; }
    int ca = atom(a, (int)strlen(a)), cb = atom(b, (int)strlen(b));
    int had = dom_has_class(e, ca);
    if (had) { class_set(e, ca, 0); class_set(e, cb, 1); }
    free(a); free(b);
    *ret = js_bool(had);
    dirty(e->doc);
    return 0;
  }
  int result = 0;
  for (int i = 0; i < (op >= 2 ? 1 : argc); i++) {
    char *s = arg_str(rt, argc, argv, i);
    if (!s) return -1;
    int c = atom(s, (int)strlen(s));
    free(s);
    if (op == 0) class_set(e, c, 1);
    else if (op == 1) class_set(e, c, 0);
    else if (op == 2) { int on = argc > 1 ? js_to_bool(rt, argv[1]) : !dom_has_class(e, c); class_set(e, c, on); result = on; }
    else result = dom_has_class(e, c);
  }
  if (op >= 2) *ret = js_bool(result);
  if (op != 3) dirty(e->doc);
  return 0;
}
static int cl_length(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data;
  wnode *e = cl_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a DOMTokenList");
  *ret = js_number(e->nclasses);
  return 0;
}
static int cl_item(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data;
  wnode *e = cl_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a DOMTokenList");
  int i = argc ? (int)js_to_number(rt, argv[0]) : 0;
  *ret = i >= 0 && i < e->nclasses ? js_cstring(rt, web_atom_str(e->classes[i])) : js_null();
  return 0;
}
static int cl_value(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data;
  wnode *e = cl_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a DOMTokenList");
  const char *v = dom_attr(e, A_class_);
  *ret = js_cstring(rt, v ? v : "");
  return 0;
}

/* ------------------------------------------------------------------ style */
/* element.style: reads and writes the style attribute. Property names come
 * camelCase (backgroundColor) or with dashes through setProperty. */
static void camel_to_dash(const char *s, wbuf *o) {
  if (!strncmp(s, "css", 3) && s[3] >= 'A' && s[3] <= 'Z' && strcmp(s, "cssText")) s += 3;
  for (; *s; s++) {
    if (*s >= 'A' && *s <= 'Z') { wbuf_putc(o, '-'); wbuf_putc(o, *s + 32); }
    else wbuf_putc(o, *s);
  }
}
static char *style_get_prop(wnode *e, const char *dash) {
  const char *sa = dom_attr(e, A_style);
  if (!sa) return NULL;
  cdecl_ *d; int n = css_parse_decls(sa, (int)strlen(sa), &d);
  char *r = NULL;
  for (int i = n - 1; i >= 0 && !r; i--) {
    const char *name = d[i].name ? d[i].name : web_atom_str(d[i].prop);
    if (!strcmp(name, dash)) {
      /* the value as written: take it from the attribute text */
      const char *p = strstr(sa, dash);
      while (p) {
        const char *q = p + strlen(dash);
        while (*q == ' ') q++;
        if (*q == ':' && (p == sa || p[-1] == ';' || p[-1] == ' ')) {
          q++;
          while (*q == ' ') q++;
          const char *e2 = q;
          int depth = 0;
          while (*e2 && !(*e2 == ';' && !depth)) { if (*e2 == '(') depth++; else if (*e2 == ')') depth--; e2++; }
          int len = (int)(e2 - q);
          while (len && q[len - 1] == ' ') len--;
          r = wstrndup(q, len);
          break;
        }
        p = strstr(p + 1, dash);
      }
    }
  }
  css_free_decls(d, n);
  return r;
}
static void style_set_prop(wnode *e, const char *dash, const char *value) {
  const char *sa = dom_attr(e, A_style);
  wbuf b = {0};
  /* keep every other declaration, as text */
  if (sa) {
    const char *p = sa;
    while (*p) {
      while (*p == ' ' || *p == ';') p++;
      if (!*p) break;
      const char *s = p;
      int depth = 0;
      while (*p && !(*p == ';' && !depth)) { if (*p == '(') depth++; else if (*p == ')') depth--; p++; }
      const char *colon = memchr(s, ':', (size_t)(p - s));
      int nl = colon ? (int)(colon - s) : 0;
      while (nl && s[nl - 1] == ' ') nl--;
      if (!(colon && nl == (int)strlen(dash) && !strncmp(s, dash, (size_t)nl))) { wbuf_put(&b, s, (int)(p - s)); wbuf_puts(&b, "; "); }
    }
  }
  if (value && *value) wbuf_printf(&b, "%s: %s;", dash, value);
  while (b.len && b.p[b.len - 1] == ' ') b.p[--b.len] = 0;
  dom_set_attr(e, A_style, b.p ? b.p : "", b.len);
  wbuf_free(&b);
  dirty(e->doc);
}
static wnode *st_node(jsval v) { return js_host_ptr(v, &style_class); }
static int style_get(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data; (void)argc; (void)argv;
  wnode *e = st_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a style object");
  const char *camel = data;
  if (!strcmp(camel, "cssText")) { const char *sa = dom_attr(e, A_style); *ret = js_cstring(rt, sa ? sa : ""); return 0; }
  wbuf d = {0}; camel_to_dash(camel, &d);
  char *v = style_get_prop(e, d.p);
  *ret = js_cstring(rt, v ? v : "");
  free(v); wbuf_free(&d);
  return 0;
}
static int style_set(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret;
  wnode *e = st_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a style object");
  const char *camel = data;
  char *v = argc && !js_is_null(argv[0]) ? js_to_utf8(rt, argv[0], NULL) : wstrndup("", 0);
  if (!v) return -1;
  if (!strcmp(camel, "cssText")) { dom_set_attr(e, A_style, v, -1); dirty(e->doc); free(v); return 0; }
  /* a bare number for a length: browsers ignore it, except 0 */
  wbuf d = {0}; camel_to_dash(camel, &d);
  style_set_prop(e, d.p, v);
  free(v); wbuf_free(&d);
  return 0;
}
static int style_setProperty(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data;
  wnode *e = st_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a style object");
  char *n = arg_str(rt, argc, argv, 0), *v = argc > 1 ? js_to_utf8(rt, argv[1], NULL) : wstrndup("", 0);
  if (!n || !v) { free(n); free(v); return -1; }
  style_set_prop(e, n, v);
  free(n); free(v);
  return 0;
}
static int style_getPropertyValue(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data;
  wnode *e = st_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a style object");
  char *n = arg_str(rt, argc, argv, 0);
  if (!n) return -1;
  char *v = style_get_prop(e, n);
  *ret = js_cstring(rt, v ? v : "");
  free(v); free(n);
  return 0;
}
static int style_removeProperty(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data;
  wnode *e = st_node(this_);
  if (!e) return js_throw_error(rt, "TypeError", "not a style object");
  char *n = arg_str(rt, argc, argv, 0);
  if (!n) return -1;
  char *v = style_get_prop(e, n);
  style_set_prop(e, n, NULL);
  *ret = js_cstring(rt, v ? v : "");
  free(v); free(n);
  return 0;
}
static int g_style(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  *ret = js_host_new(rt, &style_class, e, S->style_proto);
  return 0;
}
static int g_dataset(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  /* a snapshot: data-foo-bar as fooBar (writes do not reach the attribute) */
  jsval o = js_object_new(rt);
  jsval *k = keep(S, o);
  for (int i = 0; i < e->nattrs; i++) {
    const char *a = web_atom_str(e->attrs[i].name);
    if (strncmp(a, "data-", 5)) continue;
    wbuf c = {0};
    for (const char *p = a + 5; *p; p++) { if (*p == '-' && p[1] >= 'a' && p[1] <= 'z') { wbuf_putc(&c, p[1] - 32); p++; } else wbuf_putc(&c, *p); }
    js_set(rt, o, c.p ? c.p : "", str(S, e->attrs[i].value));
    wbuf_free(&c);
  }
  *ret = o;
  if (k) release(S, 1);
  return 0;
}

/* ---------------------------------------------------------------- geometry */
/* A forced style and layout can take milliseconds on a big page, so its time
 * is counted toward the slice (about 4 ns per VM step): a loop that forces
 * layout each time round still reaches the interrupt hook. */
static wlayout *current_layout(sstate *S) {
  if (!S->layout) return NULL;
  double t0 = web_now_ms();
  wlayout *l = S->layout(S->layout_ctx);
  double ms = web_now_ms() - t0;
  if (ms > 0.05) js_charge(S->rt, (size_t)(ms * 250000.0));
  return l;
}
static int rect_of(sstate *S, wnode *e, float r[4]) {
  wlayout *l = current_layout(S);
  if (!l || !layout_node_rect(l, e, r)) { r[0] = r[1] = r[2] = r[3] = 0; return 0; }
  return 1;
}
static int m_getBoundingClientRect(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)data; THIS_NODE(e);
  float r[4];
  rect_of(S, e, r);
  jsval o = js_object_new(rt);
  jsval *k = keep(S, o);
  js_set(rt, o, "x", js_number(r[0])); js_set(rt, o, "y", js_number(r[1]));
  js_set(rt, o, "left", js_number(r[0])); js_set(rt, o, "top", js_number(r[1]));
  js_set(rt, o, "width", js_number(r[2])); js_set(rt, o, "height", js_number(r[3]));
  js_set(rt, o, "right", js_number(r[0] + r[2])); js_set(rt, o, "bottom", js_number(r[1] + r[3]));
  *ret = o;
  if (k) release(S, 1);
  return 0;
}
static int g_geom(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; THIS_NODE(e);
  float r[4];
  rect_of(S, e, r);
  int which = (int)(long)data;   /* 0 offsetWidth, 1 offsetHeight, 2 offsetLeft, 3 offsetTop */
  float v = which == 0 ? r[2] : which == 1 ? r[3] : which == 2 ? r[0] : r[1];
  *ret = js_number(roundf(v));
  return 0;
}

/* ------------------------------------------------------------ focus, click */
static int dispatch(sstate *S, wnode *target, jsval ev);
static int m_focus(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)ret; (void)data; THIS_NODE(e);
  if (S->doc->focus) S->doc->focus->state &= (unsigned char)~ST_FOCUS;
  S->doc->focus = e;
  e->state |= ST_FOCUS;
  dirty(S->doc);
  return 0;
}
static int m_blur(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)ret; (void)data; THIS_NODE(e);
  if (S->doc->focus == e) { e->state &= (unsigned char)~ST_FOCUS; S->doc->focus = NULL; dirty(S->doc); }
  return 0;
}
static int m_scrollIntoView(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)ret; (void)data; THIS_NODE(e);
  float r[4];
  if (rect_of(S, e, r)) S->scroll_to = r[1];
  return 0;
}
static jsval make_event(sstate *S, const char *type, int bubbles, int cancelable);
static int m_click(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)argc; (void)argv; (void)ret; (void)data; THIS_NODE(e);
  jsval ev = make_event(S, "click", 1, 1);
  jsval *k = keep(S, ev);
  dispatch(S, e, ev);
  if (k) release(S, 1);
  return 0;
}

/* ------------------------------------------------------------------ events */
static jsval make_event(sstate *S, const char *type, int bubbles, int cancelable) {
  jsval g = js_global(S->rt), ctor, ev = js_undefined();
  if (js_get(S->rt, g, "Event", &ctor) == 0 && js_is_function(ctor)) {
    jsval args[2];
    args[0] = js_cstring(S->rt, type);
    jsval *k0 = keep(S, args[0]);
    args[1] = js_object_new(S->rt);
    jsval *k1 = keep(S, args[1]);
    js_set(S->rt, args[1], "bubbles", js_bool(bubbles));
    js_set(S->rt, args[1], "cancelable", js_bool(cancelable));
    if (js_construct(S->rt, ctor, 2, args, &ev) < 0) { js_exception(S->rt); ev = js_object_new(S->rt); }
    if (k1) release(S, 1);
    if (k0) release(S, 1);
  }
  return ev;
}
static void report(sstate *S) {
  const char *m = js_exception_message(S->rt);
  if (S->print) S->print(S->print_ctx, 2, m, (int)strlen(m));
  js_exception(S->rt);
}
static int m_addEventListener(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data;
  sstate *S = cur;
  wnode *n = node_of(this_);   /* NULL: window */
  char *type = arg_str(rt, argc, argv, 0);
  if (!type) return argc ? -1 : 0;
  if (argc < 2 || !(js_is_function(argv[1]) || js_is_object(argv[1]))) { free(type); return 0; }
  int capture = 0, once = 0;
  if (argc > 2) {
    if (js_is_object(argv[2])) {
      jsval v;
      if (js_get(rt, argv[2], "capture", &v) == 0) capture = js_to_bool(rt, v);
      if (js_get(rt, argv[2], "once", &v) == 0) once = js_to_bool(rt, v);
    } else capture = js_to_bool(rt, argv[2]);
  }
  if (n) wrap_node(S, n);   /* this_ is its wrapper already; make sure the record exists */
  listener **head = n ? &((wrap *)n->js)->ls : &S->wlisteners;
  for (listener *l = *head; l; l = l->next)
    if (!l->removed && !strcmp(l->type, type) && js_strict_equals(rt, l->fn, argv[1]) && l->capture == capture) { free(type); return 0; }
  listener *l = calloc(1, sizeof *l);
  if (!l) abort();
  snprintf(l->type, sizeof l->type, "%s", type);
  l->fn = argv[1]; l->capture = capture; l->once = once;
  if (!n) js_root(rt, &l->fn);   /* window listeners are rooted; node listeners are marked by their node */
  /* append, so that listeners run in the order they were added */
  listener **pp = head;
  while (*pp) pp = &(*pp)->next;
  *pp = l;
  free(type);
  return 0;
}
static int m_removeEventListener(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)ret; (void)data;
  sstate *S = cur;
  wnode *n = node_of(this_);
  char *type = arg_str(rt, argc, argv, 0);
  if (!type) return argc ? -1 : 0;
  int capture = argc > 2 && !js_is_object(argv[2]) ? js_to_bool(rt, argv[2]) : 0;
  if (argc > 2 && js_is_object(argv[2])) { jsval v; if (js_get(rt, argv[2], "capture", &v) == 0) capture = js_to_bool(rt, v); }
  listener *head = n ? (n->js ? ((wrap *)n->js)->ls : NULL) : S->wlisteners;
  for (listener *l = head; l; l = l->next)
    if (!l->removed && !strcmp(l->type, type) && argc > 1 && js_strict_equals(rt, l->fn, argv[1]) && l->capture == capture) l->removed = 1;
  free(type);
  return 0;
}
/* the on<type> handler of a node: the property, or the attribute compiled */
static int handler_of(sstate *S, wnode *n, const char *type, jsval *fn) {
  char prop[48];
  snprintf(prop, sizeof prop, "on%s", type);
  jsval target = n ? wrap_node(S, n) : js_global(S->rt);
  if (js_get(S->rt, target, prop, fn) == 0 && js_is_function(*fn)) return 1;
  if (n && n->type == N_ELEM) {
    const char *code = dom_attr(n, atom(prop, (int)strlen(prop)));
    if (code) {
      wbuf b = {0};
      wbuf_printf(&b, "(function(event){%s\n})", code);
      int ok = js_eval(S->rt, b.p, (size_t)b.len, prop, fn) == 0 && js_is_function(*fn);
      if (!ok) report(S);
      wbuf_free(&b);
      if (ok) { js_set(S->rt, target, prop, *fn); return 1; }
    }
  }
  return 0;
}
static int ev_flag(sstate *S, jsval ev, const char *name) { jsval v; return js_get(S->rt, ev, name, &v) == 0 && js_to_bool(S->rt, v); }
static void call_listener(sstate *S, jsval fn, jsval thisv, jsval ev) {
  jsval r;
  if (js_is_function(fn)) { if (js_call(S->rt, fn, thisv, 1, &ev, &r) < 0) report(S); }
  else if (js_is_object(fn)) {   /* an object with handleEvent */
    jsval h;
    if (js_get(S->rt, fn, "handleEvent", &h) == 0 && js_is_function(h) && js_call(S->rt, h, fn, 1, &ev, &r) < 0) report(S);
  }
}
static void fire_at(sstate *S, wnode *n, jsval ev, const char *type, int phase) {
  /* phase: 1 capturing, 2 at target, 3 bubbling */
  jsval cur_target = n ? wrap_node(S, n) : js_global(S->rt);
  js_set(S->rt, ev, "currentTarget", cur_target);
  js_set(S->rt, ev, "eventPhase", js_number(phase));
  /* the listeners present when the dispatch reached this target (one added meanwhile waits for the next event) */
  listener *head = n ? (n->js ? ((wrap *)n->js)->ls : NULL) : S->wlisteners;
  int count = 0;
  for (listener *l = head; l; l = l->next) count++;
  listener *l = head;
  for (int k = 0; k < count && l; k++, l = l->next) {
    if (l->removed || strcmp(l->type, type)) continue;
    if ((phase == 1 && !l->capture) || (phase == 3 && l->capture)) continue;
    if (l->once) l->removed = 1;
    call_listener(S, l->fn, cur_target, ev);
    if (ev_flag(S, ev, "__stopImmediate")) return;
  }
  if (phase != 1) {
    jsval fn;
    if (handler_of(S, n, type, &fn)) {
      jsval r;
      if (js_call(S->rt, fn, cur_target, 1, &ev, &r) < 0) report(S);
      else if (js_is_bool(r) && !js_to_bool(S->rt, r)) js_set(S->rt, ev, "defaultPrevented", js_bool(1));   /* return false */
    }
  }
}
/* Dispatch ev at target: capture down, target, bubble up to the window. */
static int dispatch(sstate *S, wnode *target, jsval ev) {
  jsval tv;
  char *type = js_get(S->rt, ev, "type", &tv) == 0 ? js_to_utf8(S->rt, tv, NULL) : NULL;
  if (!type) return 0;
  int bubbles = ev_flag(S, ev, "bubbles");
  wnode *path[512]; int np = 0;
  for (wnode *p = target; p && np < 512; p = p->parent) path[np++] = p;
  js_set(S->rt, ev, "target", target ? wrap_node(S, target) : js_global(S->rt));
  S->running++;
  /* capture: window, then from the root down */
  fire_at(S, NULL, ev, type, 1);
  for (int i = np - 1; i > 0 && !ev_flag(S, ev, "__stop"); i--) fire_at(S, path[i], ev, type, 1);
  if (!ev_flag(S, ev, "__stop")) fire_at(S, target, ev, type, 2);
  if (bubbles) {
    for (int i = 1; i < np && !ev_flag(S, ev, "__stop"); i++) fire_at(S, path[i], ev, type, 3);
    /* the document node is path[np-1]; then the window */
    if (!ev_flag(S, ev, "__stop") && np && path[np - 1]->type == N_DOC) fire_at(S, NULL, ev, type, 3);
  }
  S->running--;
  js_run_jobs(S->rt);
  free(type);
  return ev_flag(S, ev, "defaultPrevented");
}
static int m_dispatchEvent(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)data;
  sstate *S = cur;
  wnode *n = node_of(this_);
  if (!argc || !js_is_object(argv[0])) return js_throw_error(rt, "TypeError", "dispatchEvent needs an event");
  int prevented = dispatch(S, n, argv[0]);
  *ret = js_bool(!prevented);
  return 0;
}

/* ----------------------------------------------------------------- document */
static int doc_createElement(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *t = arg_str(rt, argc, argv, 0);
  if (!t) return -1;
  wnode *e = dom_element(S->doc, lower_tag(t), NS_HTML);
  free(t);
  *ret = wrap_node(S, e);
  return 0;
}
static int doc_createElementNS(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *ns = arg_str(rt, argc, argv, 0), *t = arg_str(rt, argc, argv, 1);
  if (!t) { free(ns); return -1; }
  int n = ns && strstr(ns, "svg") ? NS_SVG : ns && strstr(ns, "MathML") ? NS_MATHML : NS_HTML;
  wnode *e = dom_element(S->doc, n == NS_HTML ? lower_tag(t) : atom(t, (int)strlen(t)), n);
  free(t); free(ns);
  *ret = wrap_node(S, e);
  return 0;
}
static int doc_createTextNode(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *t = arg_str(rt, argc, argv, 0);
  if (!t) return argc ? -1 : 0;
  *ret = wrap_node(S, dom_text(S->doc, t, (int)strlen(t)));
  free(t);
  return 0;
}
static int doc_createComment(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *t = arg_str(rt, argc, argv, 0);
  wnode *c = dom_new(S->doc, N_COMMENT);
  c->data = t ? t : wstrndup("", 0); c->len = (int)strlen(c->data);
  *ret = wrap_node(S, c);
  return 0;
}
static int doc_createDocumentFragment(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)rt; (void)this_; (void)argc; (void)argv; (void)data;
  sstate *S = cur;
  *ret = wrap_node(S, dom_new(S->doc, N_FRAG));
  return 0;
}
static wnode *html_el(sstate *S) { for (wnode *c = S->doc->root->first; c; c = c->next) if (c->type == N_ELEM) return c; return NULL; }
static int doc_body(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)rt; (void)this_; (void)argc; (void)argv; (void)data; sstate *S = cur; wnode *h = html_el(S); *ret = wrap_node(S, h ? dom_find_tag(h, A_body) : NULL); return 0; }
static int doc_head(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)rt; (void)this_; (void)argc; (void)argv; (void)data; sstate *S = cur; wnode *h = html_el(S); *ret = wrap_node(S, h ? dom_find_tag(h, A_head) : NULL); return 0; }
static int doc_documentElement(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)rt; (void)this_; (void)argc; (void)argv; (void)data; sstate *S = cur; *ret = wrap_node(S, html_el(S)); return 0; }
static int doc_title(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)rt; (void)this_; (void)argc; (void)argv; (void)data; sstate *S = cur; *ret = str(S, S->doc->title); return 0; }
static int doc_set_title(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret; (void)data;
  sstate *S = cur;
  char *t = arg_str(rt, argc, argv, 0);
  if (!t) return argc ? -1 : 0;
  free(S->doc->title);
  S->doc->title = t;
  wnode *h = html_el(S);
  wnode *te = h ? dom_find_tag(h, A_title) : NULL;
  if (te) set_text(S, te, t);
  return 0;
}
static int doc_readyState(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)this_; (void)argc; (void)argv; (void)data; *ret = js_cstring(rt, "complete"); return 0; }
static int doc_write(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret; (void)data;
  sstate *S = cur;
  /* the markup goes after the running script (or at the end of body) */
  wbuf b = {0};
  for (int i = 0; i < argc; i++) { char *s = js_to_utf8(rt, argv[i], NULL); if (!s) { wbuf_free(&b); return -1; } wbuf_puts(&b, s); free(s); }
  if ((long)data) wbuf_putc(&b, '\n');
  wnode *anchor = S->current_script;
  wnode *parent = anchor ? anchor->parent : NULL;
  if (!parent) { wnode *h = html_el(S); parent = h ? dom_find_tag(h, A_body) : NULL; anchor = NULL; }
  if (parent) {
    wnode *ctx = dom_element(S->doc, parent->type == N_ELEM ? parent->tag : A_body, NS_HTML);
    html_parse_fragment(ctx, b.p ? b.p : "", b.len);
    wnode *before = anchor ? anchor->next : NULL;
    while (ctx->first) { wnode *c = ctx->first; dom_insert_before(parent, c, before); }
    dom_free(ctx);
    dirty(S->doc);
  }
  wbuf_free(&b);
  return 0;
}
static int doc_cookie(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)this_; (void)argc; (void)argv; (void)data; *ret = js_cstring(rt, ""); return 0; }
static int doc_set_cookie(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) { (void)rt; (void)this_; (void)argc; (void)argv; (void)ret; (void)data; return 0; }
static int doc_activeElement(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)rt; (void)this_; (void)argc; (void)argv; (void)data;
  sstate *S = cur;
  wnode *h = html_el(S);
  *ret = wrap_node(S, S->doc->focus ? S->doc->focus : h ? dom_find_tag(h, A_body) : NULL);
  return 0;
}

/* ------------------------------------------------------------------ window */
static int w_setTimeout(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_;
  sstate *S = cur;
  int kind = (int)(long)data;   /* 0 timeout, 1 interval, 2 animation frame */
  if (!argc) return 0;
  jsval fn = argv[0];
  if (js_is_string(fn)) {
    char *code = js_to_utf8(rt, fn, NULL);
    wbuf b = {0}; wbuf_printf(&b, "(function(){%s\n})", code ? code : "");
    free(code);
    if (js_eval(rt, b.p, (size_t)b.len, "setTimeout", &fn) < 0) { wbuf_free(&b); return -1; }
    wbuf_free(&b);
  }
  if (!js_is_function(fn)) return 0;
  double ms = kind == 2 ? 16 : argc > 1 ? js_to_number(rt, argv[1]) : 0;
  if (!(ms >= 0)) ms = 0;
  timer *t = calloc(1, sizeof *t);
  t->id = ++S->next_timer;
  t->due = web_now_ms() + ms;
  t->interval = kind == 1 ? (ms < 4 ? 4 : ms) : kind == 2 ? -1 : 0;
  t->fn = fn;
  js_root(rt, &t->fn);
  t->next = S->timers;
  S->timers = t;
  *ret = js_number(t->id);
  return 0;
}
static int w_clearTimeout(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret; (void)data;
  sstate *S = cur;
  if (!argc) return 0;
  int id = (int)js_to_number(rt, argv[0]);
  for (timer *t = S->timers; t; t = t->next) if (t->id == id) t->dead = 1;
  return 0;
}
static int w_alert(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *s = argc ? js_to_utf8(rt, argv[0], NULL) : wstrndup("", 0);
  if (!s) return -1;
  wbuf b = {0}; wbuf_printf(&b, "alert: %s", s);
  if (S->print) S->print(S->print_ctx, 1, b.p, b.len);
  wbuf_free(&b); free(s);
  *ret = (long)data ? js_bool(1) : js_undefined();
  return 0;
}
static int w_getComputedStyle(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  wnode *e = argc ? node_of(argv[0]) : NULL;
  if (!e || e->type != N_ELEM) return js_throw_error(rt, "TypeError", "getComputedStyle needs an element");
  if (S->doc->style_dirty) style_document(S->doc, S->vw, S->vh);
  /* a snapshot object with the common properties, camelCase and dashed */
  static const int props[] = { A_display, A_position, A_color, A_background_color, A_font_size, A_font_weight, A_font_style,
    A_font_family, A_visibility, A_opacity, A_line_height, A_margin_top, A_margin_right, A_margin_bottom, A_margin_left,
    A_padding_top, A_padding_right, A_padding_bottom, A_padding_left, A_text_align, A_z_index };
  jsval o = js_object_new(rt);
  jsval *k = keep(S, o);
  for (unsigned i = 0; i < sizeof props / sizeof *props; i++) {
    wbuf v = {0};
    style_value_string(e, props[i], &v);
    const char *name = web_atom_str(props[i]);
    jsval sv = strn(S, v.p, v.len);
    js_set(rt, o, name, sv);
    wbuf c = {0};
    for (const char *p = name; *p; p++) { if (*p == '-' && p[1]) { wbuf_putc(&c, p[1] >= 'a' && p[1] <= 'z' ? p[1] - 32 : p[1]); p++; } else wbuf_putc(&c, *p); }
    js_set(rt, o, c.p, sv);
    wbuf_free(&c); wbuf_free(&v);
  }
  float r[4];
  rect_of(S, e, r);
  char t[32];
  snprintf(t, sizeof t, "%gpx", (double)r[2]); js_set(rt, o, "width", str(S, t));
  snprintf(t, sizeof t, "%gpx", (double)r[3]); js_set(rt, o, "height", str(S, t));
  *ret = o;
  if (k) release(S, 1);
  return 0;
}
static int w_scrollTo(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret;
  sstate *S = cur;
  double y = 0;
  if (argc == 1 && js_is_object(argv[0])) { jsval v; if (js_get(rt, argv[0], "top", &v) == 0 && !js_is_undefined(v)) y = js_to_number(rt, v); }
  else if (argc > 1) y = js_to_number(rt, argv[1]);
  if ((long)data && S->scroll_to >= 0) y += S->scroll_to;
  S->scroll_to = (float)(y > 0 ? y : 0);
  return 0;
}
static int w_navigate(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)ret;
  sstate *S = cur;
  int kind = (int)(long)data;   /* 0 assign(url), 1 reload(), 2 back, 3 forward */
  free(S->nav);
  S->nav = NULL;
  if (kind == 0) {
    char *u = arg_str(rt, argc, argv, 0);
    if (!u) return argc ? -1 : 0;
    S->nav = doc_resolve_url(S->doc, u);
    free(u);
  } else S->nav = wstrndup(kind == 1 ? "reload:" : kind == 2 ? "back:" : "forward:", kind == 1 ? 7 : kind == 2 ? 5 : 8);
  return 0;
}
static int w_location_href(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)argc; (void)argv; (void)data;
  sstate *S = cur;
  *ret = js_cstring(rt, S->doc->url ? S->doc->url : "about:blank");
  return 0;
}
static int w_fetch_sync(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *u = arg_str(rt, argc, argv, 0);
  if (!u) return argc ? -1 : 0;
  char *url = doc_resolve_url(S->doc, u);
  free(u);
  wresp r;
  int ok = net_fetch(url, &r) == 0;
  jsval o = js_object_new(rt);
  jsval *k = keep(S, o);
  js_set(rt, o, "status", js_number(ok ? r.status : 0));
  js_set(rt, o, "url", str(S, r.url ? r.url : url));
  js_set(rt, o, "body", strn(S, r.body, r.len));
  js_set(rt, o, "type", str(S, r.content_type ? r.content_type : ""));
  js_set(rt, o, "error", str(S, r.error ? r.error : ""));
  *ret = o;
  if (k) release(S, 1);
  net_resp_free(&r);
  free(url);
  return 0;
}
static int w_storage(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_;
  sstate *S = cur;
  int op = (int)(long)data;   /* 0 get, 1 set, 2 remove, 3 clear, 4 length, 5 key */
  if (op == 3) { for (int i = 0; i < S->nstorage; i++) { free(S->storage_k[i]); free(S->storage_v[i]); } S->nstorage = 0; return 0; }
  if (op == 4) { *ret = js_number(S->nstorage); return 0; }
  if (op == 5) { int i = argc ? (int)js_to_number(rt, argv[0]) : -1; *ret = i >= 0 && i < S->nstorage ? str(S, S->storage_k[i]) : js_null(); return 0; }
  char *key = arg_str(rt, argc, argv, 0);
  if (!key) return argc ? -1 : 0;
  int at = -1;
  for (int i = 0; i < S->nstorage; i++) if (!strcmp(S->storage_k[i], key)) at = i;
  if (op == 0) *ret = at >= 0 ? str(S, S->storage_v[at]) : js_null();
  else if (op == 1) {
    char *v = arg_str(rt, argc, argv, 1);
    if (!v) { free(key); return -1; }
    if (at >= 0) { free(S->storage_v[at]); S->storage_v[at] = v; }
    else {
      S->storage_k = realloc(S->storage_k, sizeof(char *) * (size_t)(S->nstorage + 1));
      S->storage_v = realloc(S->storage_v, sizeof(char *) * (size_t)(S->nstorage + 1));
      S->storage_k[S->nstorage] = key; S->storage_v[S->nstorage] = v; S->nstorage++;
      key = NULL;
    }
  } else if (op == 2 && at >= 0) {
    free(S->storage_k[at]); free(S->storage_v[at]);
    memmove(S->storage_k + at, S->storage_k + at + 1, sizeof(char *) * (size_t)(S->nstorage - at - 1));
    memmove(S->storage_v + at, S->storage_v + at + 1, sizeof(char *) * (size_t)(S->nstorage - at - 1));
    S->nstorage--;
  }
  free(key);
  return 0;
}
static int w_matchMedia(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)this_; (void)data;
  sstate *S = cur;
  char *q = arg_str(rt, argc, argv, 0);
  if (!q) return -1;
  /* evaluate with a one-rule sheet: "@media q { x{} }" */
  wbuf b = {0}; wbuf_printf(&b, "@media %s { html { --m: 1 } }", q);
  wsheet *sh = css_parse(b.p, b.len, NULL);
  wbuf_free(&b);
  wdoc tmp; memset(&tmp, 0, sizeof tmp);
  int matches = 0;
  /* the media test is internal to style.c; approximate here: width features against the viewport */
  float w = S->vw / style_zoom();
  const char *p;
  if ((p = strstr(q, "max-width"))) { p = strchr(p, ':'); matches = p && w <= (float)atof(p + 1); }
  else if ((p = strstr(q, "min-width"))) { p = strchr(p, ':'); matches = p && w >= (float)atof(p + 1); }
  else if (strstr(q, "prefers-color-scheme")) matches = strstr(q, "light") != NULL;
  else if (strstr(q, "prefers-reduced-motion")) matches = strstr(q, "no-preference") != NULL;
  else matches = strstr(q, "print") == NULL;
  css_free(sh);
  (void)tmp;
  jsval o = js_object_new(rt);
  jsval *k = keep(S, o);
  js_set(rt, o, "matches", js_bool(matches));
  js_set(rt, o, "media", str(S, q));
  *ret = o;
  if (k) release(S, 1);
  free(q);
  return 0;
}
static int w_now(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data) {
  (void)rt; (void)this_; (void)argc; (void)argv; (void)data;
  static double t0;
  if (!t0) t0 = web_now_ms();
  *ret = js_number(web_now_ms() - t0);
  return 0;
}

/* the parts that are simpler in JavaScript */
static const char prelude[] =
  "(function(g){\n"
  "class Event { constructor(type, init) { init = init || {}; this.type = String(type); this.bubbles = !!init.bubbles; this.cancelable = !!init.cancelable;\n"
  "  this.defaultPrevented = false; this.target = null; this.currentTarget = null; this.eventPhase = 0; this.timeStamp = g.performance.now(); this.isTrusted = false; }\n"
  "  preventDefault() { if (this.cancelable) this.defaultPrevented = true; }\n"
  "  stopPropagation() { this.__stop = true; } stopImmediatePropagation() { this.__stop = true; this.__stopImmediate = true; }\n"
  "  composedPath() { const p = []; for (let n = this.target; n; n = n.parentNode) p.push(n); p.push(g); return p; } }\n"
  "class CustomEvent extends Event { constructor(type, init) { super(type, init); this.detail = init && 'detail' in init ? init.detail : null; } }\n"
  "class UIEvent extends Event {} class MouseEvent extends UIEvent { constructor(t, i) { super(t, i); i = i || {}; this.clientX = i.clientX || 0; this.clientY = i.clientY || 0; this.button = i.button || 0; } }\n"
  "class KeyboardEvent extends UIEvent { constructor(t, i) { super(t, i); i = i || {}; this.key = i.key || ''; this.code = i.code || ''; } }\n"
  "class FocusEvent extends UIEvent {} class InputEvent extends UIEvent {} class SubmitEvent extends Event {}\n"
  "Object.assign(g, { Event, CustomEvent, UIEvent, MouseEvent, KeyboardEvent, FocusEvent, InputEvent, SubmitEvent });\n"
  "g.window = g; g.self = g; g.parent = g; g.top = g; g.frames = g;\n"
  "const mkStorage = () => ({ getItem: g.__storage_get, setItem: (k, v) => g.__storage_set(String(k), String(v)), removeItem: g.__storage_remove,\n"
  "  clear: g.__storage_clear, key: g.__storage_key, get length() { return g.__storage_length(); } });\n"
  "g.localStorage = mkStorage(); g.sessionStorage = mkStorage();\n"
  "class Response { constructor(r) { this.status = r.status; this.ok = r.status >= 200 && r.status < 300; this.url = r.url; this.__body = r.body;\n"
  "  this.statusText = this.ok ? 'OK' : ''; this.headers = { get: (n) => String(n).toLowerCase() === 'content-type' ? r.type : null }; }\n"
  "  text() { return Promise.resolve(this.__body); } json() { return Promise.resolve().then(() => JSON.parse(this.__body)); } }\n"
  "g.Response = Response;\n"
  "g.fetch = function(input, init) { return new Promise((resolve, reject) => { const r = g.__fetch(typeof input === 'string' ? input : input.url);\n"
  "  if (!r.status) reject(new TypeError('fetch failed: ' + r.error)); else resolve(new Response(r)); }); };\n"
  "g.queueMicrotask = (f) => { Promise.resolve().then(f); };\n"
  "g.requestIdleCallback = (f) => g.setTimeout(() => f({ didTimeout: false, timeRemaining: () => 10 }), 1);\n"
  "g.cancelIdleCallback = (id) => g.clearTimeout(id);\n"
  "g.navigator = { userAgent: 'Mozilla/5.0 (UC.OS; WebAssembly) web/1', language: 'en', languages: ['en'], platform: 'UC.OS', cookieEnabled: false, onLine: true,\n"
  "  hardwareConcurrency: 1, maxTouchPoints: 0, vendor: '42 UNIX Club' };\n"
  "g.history = { length: 1, state: null, back: () => g.__navigate_back(), forward: () => g.__navigate_forward(), go: (n) => n < 0 ? g.__navigate_back() : n > 0 ? g.__navigate_forward() : g.location.reload(),\n"
  "  pushState(s) { this.state = s; }, replaceState(s) { this.state = s; } };\n"
  "const loc = {}; const parse = () => { const h = g.__location_href(); const m = /^([a-z][a-z0-9+.-]*:)(\\/\\/([^\\/?#:]*)(:(\\d+))?)?([^?#]*)(\\?[^#]*)?(#.*)?$/i.exec(h) || [];\n"
  "  return { href: h, protocol: m[1] || '', hostname: m[3] || '', port: m[5] || '', host: (m[3] || '') + (m[5] ? ':' + m[5] : ''), pathname: m[6] || '/', search: m[7] || '', hash: m[8] || '',\n"
  "    origin: m[3] ? (m[1] + '//' + m[3] + (m[5] ? ':' + m[5] : '')) : 'null' }; };\n"
  "for (const k of ['href', 'protocol', 'hostname', 'port', 'host', 'pathname', 'search', 'hash', 'origin']) Object.defineProperty(loc, k, { get: () => parse()[k], set: k === 'href' ? (v) => g.__navigate(v) : (k === 'hash' ? (v) => g.__navigate('#' + String(v).replace(/^#/, '')) : undefined), enumerable: true });\n"
  "loc.assign = (u) => g.__navigate(u); loc.replace = (u) => g.__navigate(u); loc.reload = () => g.__navigate_reload(); loc.toString = () => loc.href;\n"
  "g.location = loc; g.document.location = loc;\n"
  "g.screen = { width: g.innerWidth, height: g.innerHeight, availWidth: g.innerWidth, availHeight: g.innerHeight, colorDepth: 24 };\n"
  "g.scrollX = 0; g.scrollY = 0; g.pageXOffset = 0; g.pageYOffset = 0;\n"
  "g.MutationObserver = class { constructor(cb) {} observe() {} disconnect() {} takeRecords() { return []; } };\n"
  "g.ResizeObserver = class { constructor(cb) {} observe() {} unobserve() {} disconnect() {} };\n"
  "g.IntersectionObserver = class { constructor(cb) { this.cb = cb; } observe(el) { const cb = this.cb; g.setTimeout(() => cb([{ target: el, isIntersecting: true, intersectionRatio: 1 }], this), 0); } unobserve() {} disconnect() {} };\n"
  "g.CSS = { supports: () => true, escape: (s) => String(s).replace(/[^a-zA-Z0-9_-]/g, (c) => '\\\\' + c) };\n"
  "g.btoa = (s) => { const t = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'; let o = ''; s = String(s);\n"
  "  for (let i = 0; i < s.length; i += 3) { const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2); const n = (a << 16) | ((b || 0) << 8) | (c || 0);\n"
  "    o += t[n >> 18 & 63] + t[n >> 12 & 63] + (i + 1 < s.length ? t[n >> 6 & 63] : '=') + (i + 2 < s.length ? t[n & 63] : '='); } return o; };\n"
  "g.atob = (s) => { const t = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/'; let o = '', bits = 0, acc = 0;\n"
  "  for (const ch of String(s).replace(/[^A-Za-z0-9+/]/g, '')) { acc = acc << 6 | t.indexOf(ch); bits += 6; if (bits >= 8) { bits -= 8; o += String.fromCharCode(acc >> bits & 255); } } return o; };\n"
  "})(globalThis);\n";

/* ---------------------------------------------------------------- set-up */
static void def_fn(js_rt *rt, jsval obj, const char *name, int nargs, js_native fn, void *data) { js_define(rt, obj, name, js_function_new(rt, name, nargs, fn, data)); }
static void def_get(js_rt *rt, jsval obj, const char *name, js_native g, js_native s, void *data) { js_define_accessor(rt, obj, name, g, s, data); }

static void define_node_proto(sstate *S) {
  js_rt *rt = S->rt;
  jsval p = S->node_proto;
  def_get(rt, p, "nodeType", g_nodeType, NULL, NULL);
  def_get(rt, p, "nodeName", g_nodeName, NULL, NULL);
  def_get(rt, p, "parentNode", g_parentNode, NULL, NULL);
  def_get(rt, p, "parentElement", g_parentElement, NULL, NULL);
  def_get(rt, p, "firstChild", g_firstChild, NULL, NULL);
  def_get(rt, p, "lastChild", g_lastChild, NULL, NULL);
  def_get(rt, p, "nextSibling", g_nextSibling, NULL, NULL);
  def_get(rt, p, "previousSibling", g_previousSibling, NULL, NULL);
  def_get(rt, p, "childNodes", g_childNodes, NULL, NULL);
  def_get(rt, p, "ownerDocument", g_ownerDocument, NULL, NULL);
  def_get(rt, p, "isConnected", g_isConnected, NULL, NULL);
  def_get(rt, p, "textContent", g_textContent, s_textContent, NULL);
  def_get(rt, p, "nodeValue", g_nodeValue, s_nodeValue, NULL);
  def_get(rt, p, "data", g_nodeValue, s_nodeValue, NULL);
  def_fn(rt, p, "appendChild", 1, m_appendChild, NULL);
  def_fn(rt, p, "insertBefore", 2, m_insertBefore, NULL);
  def_fn(rt, p, "removeChild", 1, m_removeChild, NULL);
  def_fn(rt, p, "replaceChild", 2, m_replaceChild, NULL);
  def_fn(rt, p, "cloneNode", 1, m_cloneNode, NULL);
  def_fn(rt, p, "contains", 1, m_contains, NULL);
  def_fn(rt, p, "hasChildNodes", 0, m_hasChildNodes, NULL);
  def_fn(rt, p, "remove", 0, m_remove, NULL);
  def_fn(rt, p, "before", 1, m_before, NULL);
  def_fn(rt, p, "after", 1, m_after, NULL);
  def_fn(rt, p, "replaceWith", 1, m_replaceWith, NULL);
  def_fn(rt, p, "addEventListener", 2, m_addEventListener, NULL);
  def_fn(rt, p, "removeEventListener", 2, m_removeEventListener, NULL);
  def_fn(rt, p, "dispatchEvent", 1, m_dispatchEvent, NULL);
  /* parent-node methods (on elements, documents and fragments) */
  def_get(rt, p, "children", g_children, NULL, NULL);
  def_get(rt, p, "firstElementChild", g_firstElementChild, NULL, NULL);
  def_get(rt, p, "lastElementChild", g_lastElementChild, NULL, NULL);
  def_get(rt, p, "childElementCount", g_childElementCount, NULL, NULL);
  def_get(rt, p, "nextElementSibling", g_nextElementSibling, NULL, NULL);
  def_get(rt, p, "previousElementSibling", g_previousElementSibling, NULL, NULL);
  def_fn(rt, p, "append", 1, m_append, NULL);
  def_fn(rt, p, "prepend", 1, m_prepend, NULL);
  def_fn(rt, p, "querySelector", 1, m_querySelector, NULL);
  def_fn(rt, p, "querySelectorAll", 1, m_querySelectorAll, NULL);
  def_fn(rt, p, "getElementsByTagName", 1, m_getElementsByTagName, NULL);
  def_fn(rt, p, "getElementsByClassName", 1, m_getElementsByClassName, NULL);
  def_fn(rt, p, "getElementById", 1, m_getElementById, NULL);
  js_define(rt, p, "ELEMENT_NODE", js_number(1)); js_define(rt, p, "TEXT_NODE", js_number(3));
  js_define(rt, p, "COMMENT_NODE", js_number(8)); js_define(rt, p, "DOCUMENT_NODE", js_number(9));
}
static void define_elem_proto(sstate *S) {
  js_rt *rt = S->rt;
  jsval p = S->elem_proto;
  def_get(rt, p, "tagName", g_tagName, NULL, NULL);
  def_get(rt, p, "localName", g_localName, NULL, NULL);
  static const struct { const char *name; int atom; } refl[] = {
    {"id", A_id}, {"className", A_class_}, {"title", A_title}, {"href", A_href}, {"src", A_src}, {"alt", A_alt},
    {"name", A_name}, {"type", A_type}, {"rel", A_rel}, {"lang", A_lang}, {"placeholder", A_placeholder},
    {"target", A_target}, {"action", A_action}, {"htmlFor", A_for_}, {"content", A_content}, {"charset", A_charset},
    {"media", A_media}, {"min", A_min}, {"max", A_max}, {"dir", A_dir_} };
  for (unsigned i = 0; i < sizeof refl / sizeof *refl; i++) def_get(rt, p, refl[i].name, g_attr, s_attr, (void *)(long)refl[i].atom);
  static const struct { const char *name; int atom; } bools[] = {
    {"hidden", A_hidden}, {"disabled", A_disabled}, {"selected", A_selected}, {"readOnly", A_readonly}, {"multiple", A_multiple},
    {"open", A_open}, {"defer", A_defer}, {"async", A_async}, {"reversed", A_reversed} };
  for (unsigned i = 0; i < sizeof bools / sizeof *bools; i++) def_get(rt, p, bools[i].name, g_bool_attr, s_bool_attr, (void *)(long)bools[i].atom);
  def_get(rt, p, "value", g_value, s_value, NULL);
  def_get(rt, p, "checked", g_checked, s_checked, NULL);
  def_get(rt, p, "options", g_options, NULL, (void *)0L);
  def_get(rt, p, "selectedOptions", g_options, NULL, (void *)1L);
  def_get(rt, p, "selectedIndex", g_selectedIndex, s_selectedIndex, NULL);
  def_get(rt, p, "index", g_option_index, NULL, NULL);
  def_get(rt, p, "text", g_textContent, s_textContent, NULL);
  def_get(rt, p, "label", g_label, NULL, NULL);
  def_get(rt, p, "innerHTML", g_innerHTML, s_innerHTML, NULL);
  def_get(rt, p, "outerHTML", g_outerHTML, s_outerHTML, NULL);
  def_get(rt, p, "innerText", g_textContent, s_textContent, NULL);
  def_get(rt, p, "outerText", g_textContent, NULL, NULL);
  def_get(rt, p, "classList", class_list_get, NULL, NULL);
  def_get(rt, p, "style", g_style, NULL, NULL);
  def_get(rt, p, "dataset", g_dataset, NULL, NULL);
  def_get(rt, p, "offsetWidth", g_geom, NULL, (void *)0L);
  def_get(rt, p, "offsetHeight", g_geom, NULL, (void *)1L);
  def_get(rt, p, "offsetLeft", g_geom, NULL, (void *)2L);
  def_get(rt, p, "offsetTop", g_geom, NULL, (void *)3L);
  def_get(rt, p, "clientWidth", g_geom, NULL, (void *)0L);
  def_get(rt, p, "clientHeight", g_geom, NULL, (void *)1L);
  def_get(rt, p, "scrollWidth", g_geom, NULL, (void *)0L);
  def_get(rt, p, "scrollHeight", g_geom, NULL, (void *)1L);
  def_fn(rt, p, "getAttribute", 1, m_getAttribute, NULL);
  def_fn(rt, p, "setAttribute", 2, m_setAttribute, NULL);
  def_fn(rt, p, "removeAttribute", 1, m_removeAttribute, NULL);
  def_fn(rt, p, "hasAttribute", 1, m_hasAttribute, NULL);
  def_fn(rt, p, "toggleAttribute", 1, m_toggleAttribute, NULL);
  def_fn(rt, p, "getAttributeNames", 0, m_getAttributeNames, NULL);
  def_fn(rt, p, "matches", 1, m_matches, NULL);
  def_fn(rt, p, "closest", 1, m_closest, NULL);
  def_fn(rt, p, "insertAdjacentHTML", 2, m_insertAdjacentHTML, NULL);
  def_fn(rt, p, "getBoundingClientRect", 0, m_getBoundingClientRect, NULL);
  def_fn(rt, p, "focus", 0, m_focus, NULL);
  def_fn(rt, p, "blur", 0, m_blur, NULL);
  def_fn(rt, p, "click", 0, m_click, NULL);
  def_fn(rt, p, "scrollIntoView", 0, m_scrollIntoView, NULL);
}
static void define_style_proto(sstate *S) {
  js_rt *rt = S->rt;
  jsval p = S->style_proto;
  static const char *props[] = { "cssText", "color", "backgroundColor", "background", "backgroundImage", "display", "position",
    "top", "right", "bottom", "left", "width", "height", "minWidth", "minHeight", "maxWidth", "maxHeight", "margin",
    "marginTop", "marginRight", "marginBottom", "marginLeft", "padding", "paddingTop", "paddingRight", "paddingBottom",
    "paddingLeft", "border", "borderTop", "borderRight", "borderBottom", "borderLeft", "borderColor", "borderWidth",
    "borderStyle", "borderRadius", "fontSize", "fontWeight", "fontStyle", "fontFamily", "font", "lineHeight", "textAlign",
    "textDecoration", "textTransform", "whiteSpace", "verticalAlign", "visibility", "opacity", "zIndex", "overflow",
    "overflowX", "overflowY", "flex", "flexDirection", "flexWrap", "flexGrow", "flexShrink", "flexBasis", "justifyContent",
    "alignItems", "alignSelf", "order", "gap", "boxShadow", "boxSizing", "cursor", "transform", "transition", "float",
    "clear", "listStyle", "listStyleType", "letterSpacing", "wordSpacing", "textIndent", "outline", "pointerEvents",
    "gridTemplateColumns", "inset", "aspectRatio", "userSelect", "animation" };
  for (unsigned i = 0; i < sizeof props / sizeof *props; i++) def_get(rt, p, props[i], style_get, style_set, (void *)props[i]);
  def_fn(rt, p, "setProperty", 2, style_setProperty, NULL);
  def_fn(rt, p, "getPropertyValue", 1, style_getPropertyValue, NULL);
  def_fn(rt, p, "removeProperty", 1, style_removeProperty, NULL);
}
static void define_classlist_proto(sstate *S) {
  js_rt *rt = S->rt;
  jsval p = S->classlist_proto;
  def_fn(rt, p, "add", 1, cl_op, (void *)0L);
  def_fn(rt, p, "remove", 1, cl_op, (void *)1L);
  def_fn(rt, p, "toggle", 1, cl_op, (void *)2L);
  def_fn(rt, p, "contains", 1, cl_op, (void *)3L);
  def_fn(rt, p, "replace", 2, cl_op, (void *)4L);
  def_fn(rt, p, "item", 1, cl_item, NULL);
  def_get(rt, p, "length", cl_length, NULL, NULL);
  def_get(rt, p, "value", cl_value, NULL, NULL);
  def_fn(rt, p, "toString", 0, cl_value, NULL);
}
static void define_document(sstate *S) {
  js_rt *rt = S->rt;
  jsval p = S->doc_proto;
  def_fn(rt, p, "createElement", 1, doc_createElement, NULL);
  def_fn(rt, p, "createElementNS", 2, doc_createElementNS, NULL);
  def_fn(rt, p, "createTextNode", 1, doc_createTextNode, NULL);
  def_fn(rt, p, "createComment", 1, doc_createComment, NULL);
  def_fn(rt, p, "createDocumentFragment", 0, doc_createDocumentFragment, NULL);
  def_get(rt, p, "body", doc_body, NULL, NULL);
  def_get(rt, p, "head", doc_head, NULL, NULL);
  def_get(rt, p, "documentElement", doc_documentElement, NULL, NULL);
  def_get(rt, p, "title", doc_title, doc_set_title, NULL);
  def_get(rt, p, "readyState", doc_readyState, NULL, NULL);
  def_get(rt, p, "cookie", doc_cookie, doc_set_cookie, NULL);
  def_get(rt, p, "activeElement", doc_activeElement, NULL, NULL);
  def_get(rt, p, "URL", w_location_href, NULL, NULL);
  def_fn(rt, p, "write", 1, doc_write, (void *)0L);
  def_fn(rt, p, "writeln", 1, doc_write, (void *)1L);
  def_fn(rt, p, "hasFocus", 0, doc_readyState, NULL);
}
static void define_window(sstate *S) {
  js_rt *rt = S->rt;
  jsval g = js_global(rt);
  js_set(rt, g, "document", S->document);
  def_fn(rt, g, "setTimeout", 2, w_setTimeout, (void *)0L);
  def_fn(rt, g, "setInterval", 2, w_setTimeout, (void *)1L);
  def_fn(rt, g, "requestAnimationFrame", 1, w_setTimeout, (void *)2L);
  def_fn(rt, g, "clearTimeout", 1, w_clearTimeout, NULL);
  def_fn(rt, g, "clearInterval", 1, w_clearTimeout, NULL);
  def_fn(rt, g, "cancelAnimationFrame", 1, w_clearTimeout, NULL);
  def_fn(rt, g, "alert", 1, w_alert, (void *)0L);
  def_fn(rt, g, "confirm", 1, w_alert, (void *)1L);
  def_fn(rt, g, "prompt", 1, w_alert, (void *)0L);
  def_fn(rt, g, "getComputedStyle", 1, w_getComputedStyle, NULL);
  def_fn(rt, g, "scrollTo", 2, w_scrollTo, (void *)0L);
  def_fn(rt, g, "scroll", 2, w_scrollTo, (void *)0L);
  def_fn(rt, g, "scrollBy", 2, w_scrollTo, (void *)1L);
  def_fn(rt, g, "matchMedia", 1, w_matchMedia, NULL);
  def_fn(rt, g, "addEventListener", 2, m_addEventListener, NULL);
  def_fn(rt, g, "removeEventListener", 2, m_removeEventListener, NULL);
  def_fn(rt, g, "dispatchEvent", 1, m_dispatchEvent, NULL);
  def_fn(rt, g, "__navigate", 1, w_navigate, (void *)0L);
  def_fn(rt, g, "__navigate_reload", 0, w_navigate, (void *)1L);
  def_fn(rt, g, "__navigate_back", 0, w_navigate, (void *)2L);
  def_fn(rt, g, "__navigate_forward", 0, w_navigate, (void *)3L);
  def_fn(rt, g, "__location_href", 0, w_location_href, NULL);
  def_fn(rt, g, "__fetch", 1, w_fetch_sync, NULL);
  def_fn(rt, g, "__storage_get", 1, w_storage, (void *)0L);
  def_fn(rt, g, "__storage_set", 2, w_storage, (void *)1L);
  def_fn(rt, g, "__storage_remove", 1, w_storage, (void *)2L);
  def_fn(rt, g, "__storage_clear", 0, w_storage, (void *)3L);
  def_fn(rt, g, "__storage_length", 0, w_storage, (void *)4L);
  def_fn(rt, g, "__storage_key", 1, w_storage, (void *)5L);
  jsval perf = js_object_new(rt);
  jsval *k = keep(S, perf);
  def_fn(rt, perf, "now", 0, w_now, NULL);
  js_set(rt, g, "performance", perf);
  if (k) release(S, 1);
  js_set(rt, g, "innerWidth", js_number(S->vw / style_zoom()));
  js_set(rt, g, "innerHeight", js_number(S->vh / style_zoom()));
  js_set(rt, g, "outerWidth", js_number(S->vw / style_zoom()));
  js_set(rt, g, "outerHeight", js_number(S->vh / style_zoom()));
  js_set(rt, g, "devicePixelRatio", js_number(style_zoom()));
  /* constructors that scripts test with instanceof or read constants from */
  static const char *ctor_names[] = { "Node", "Element", "HTMLElement", "Text", "Document", "DocumentFragment" };
  jsval protos[] = { S->node_proto, S->elem_proto, S->elem_proto, S->text_proto, S->doc_proto, S->frag_proto };
  for (int i = 0; i < 6; i++) {
    jsval c = js_object_new(rt);
    jsval *kc = keep(S, c);
    js_set(rt, c, "prototype", protos[i]);
    js_set(rt, g, ctor_names[i], c);
    if (kc) release(S, 1);
  }
}
/* Limits for page scripts. A task (a script, an event, a timer callback and
 * the promise jobs after it) that runs longer than TASK_MS, or a heap above
 * HEAP_MAX, is stopped with an exception no script can catch. The check runs
 * about every 65,536 VM steps; it also makes a system call, so that other
 * UC.OS processes get their turn while a page computes. */
#define TASK_MS 5000.0
#define HEAP_MAX ((size_t)384 << 20)
/* What one DOM node costs once it is drawn, measured on wasm32: the node 88
 * bytes, its computed style 652, its box 184. Nodes are not in the
 * JavaScript heap, so a script making millions of them would otherwise
 * never reach HEAP_MAX, and the cascade after it would run out of memory. */
#define NODE_COST 1024
static int interrupt_cb(void *ctx) {
  sstate *S = ctx;
  (void)getpid();   /* a system call: the kernel may switch to another process here */
  double ran = web_now_ms() - S->task_start;
  size_t heap = js_heap_size(S->rt) + dom_live * NODE_COST;
  if (ran > TASK_MS || heap > HEAP_MAX) {
    if (!S->stop_reported && S->print) {
      char m[160];
      if (heap > HEAP_MAX) snprintf(m, sizeof m, "a script was stopped: the page used more than %zu MiB", HEAP_MAX >> 20);
      else snprintf(m, sizeof m, "a script was stopped: it ran for more than %.0f seconds", TASK_MS / 1000);
      S->print(S->print_ctx, 2, m, (int)strlen(m));
      S->stop_reported = 1;
    }
    return 2;
  }
  return 0;
}
static void task_begin(sstate *S) { S->task_start = web_now_ms(); S->stop_reported = 0; }
/* the host calling in: the outermost call starts a task (and its time limit) */
static void host_enter(sstate *S) { if (!S->host_depth++) task_begin(S); }
static void host_leave(sstate *S) { if (S->host_depth) S->host_depth--; }

static void print_hook(void *ctx, int level, const char *s, size_t n) {
  sstate *S = ctx;
  if (S->print) S->print(S->print_ctx, level, s, (int)n);
}

int script_init(wdoc *d, void (*print)(void *ctx, int level, const char *s, int n), void *ctx, float vw, float vh) {
  if (d->script) return 0;
  sstate *S = calloc(1, sizeof *S);
  S->rt = js_new();
  if (!S->rt) { free(S); return -1; }
  S->doc = d; S->print = print; S->print_ctx = ctx; S->vw = vw; S->vh = vh;
  S->scroll_to = -1;
  d->script = S;
  cur = S;
  js_rt *rt = S->rt;
  js_set_print(rt, print_hook, S);
  js_set_interrupt(rt, interrupt_cb, S);
  js_set_heap_limit(rt, HEAP_MAX);
  js_set_gc_hook(rt, after_gc, S);
  task_begin(S);
  for (int i = 0; i < 64; i++) { S->temps[i] = js_undefined(); js_root(rt, &S->temps[i]); }
  jsval *slots[] = { &S->node_proto, &S->elem_proto, &S->text_proto, &S->doc_proto, &S->frag_proto, &S->style_proto, &S->classlist_proto, &S->document };
  for (unsigned i = 0; i < sizeof slots / sizeof *slots; i++) { *slots[i] = js_undefined(); js_root(rt, slots[i]); }
  S->node_proto = js_object_new(rt);
  S->elem_proto = js_object_new(rt);
  S->text_proto = js_object_new(rt);
  S->doc_proto = js_object_new(rt);
  S->frag_proto = js_object_new(rt);
  S->style_proto = js_object_new(rt);
  S->classlist_proto = js_object_new(rt);
  /* prototype chains: element, text, document, fragment inherit from node */
  jsval setproto;
  jsval obj;
  if (js_get(rt, js_global(rt), "Object", &obj) == 0 && js_get(rt, obj, "setPrototypeOf", &setproto) == 0 && js_is_function(setproto)) {
    jsval kids[] = { S->elem_proto, S->text_proto, S->doc_proto, S->frag_proto };
    for (int i = 0; i < 4; i++) { jsval args[2] = { kids[i], S->node_proto }, r; js_call(rt, setproto, obj, 2, args, &r); }
  }
  define_node_proto(S);
  define_elem_proto(S);
  define_style_proto(S);
  define_classlist_proto(S);
  define_document(S);
  S->document = wrap_node(S, d->root);
  define_window(S);
  jsval r;
  if (js_eval(rt, prelude, sizeof prelude - 1, "web-prelude", &r) < 0) report(S);
  return 0;
}

/* -------------------------------------------------------------- scripts */
static int script_type_ok(const wnode *e) {
  const char *t = dom_attr(e, A_type);
  if (!t || !*t) return 1;
  return wstrieq(t, "text/javascript") || wstrieq(t, "application/javascript") || wstrieq(t, "text/ecmascript") ||
         wstrieq(t, "application/ecmascript") || wstrieq(t, "text/jscript") || wstrieq(t, "module");
}
static int run_script_node(sstate *S, wnode *e) {
  if (e->dirty == 2) return 0;   /* already run (dirty == 2 marks it) */
  if (!script_type_ok(e)) { e->dirty = 2; return 0; }
  e->dirty = 2;
  const char *src = dom_attr(e, A_src);
  char *code = NULL; int len = 0;
  char *name = NULL;
  if (src) {
    char *u = doc_resolve_url(S->doc, src);
    wresp r;
    if (net_fetch(u, &r) == 0 && r.status >= 200 && r.status < 300 && r.body) { code = r.body; len = r.len; r.body = NULL; }
    else {
      char msg[600];
      snprintf(msg, sizeof msg, "script %s: %s", u, r.error ? r.error : "could not be loaded");
      if (S->print) S->print(S->print_ctx, 1, msg, (int)strlen(msg));
    }
    net_resp_free(&r);
    name = u;
  } else {
    wbuf b = {0};
    dom_text_content(e, &b);
    len = b.len;
    code = wbuf_take(&b);
    name = wstrndup("inline script", 13);
  }
  if (code) {
    sstate *prev = cur;
    cur = S;
    wnode *prev_script = S->current_script;
    S->current_script = e;
    jsval r;
    if (js_eval(S->rt, code, (size_t)len, name, &r) < 0) report(S);
    js_run_jobs(S->rt);
    S->current_script = prev_script;
    cur = prev;
    free(code);
  }
  free(name);
  return 0;
}
int script_run_pending(wdoc *d) {
  sstate *S = S_of(d);
  if (!S) return 0;
  cur = S;
  /* each script is its own task */
  jsval arr = js_array_new(S->rt);
  jsval *k = keep(S, arr);
  if (!k) return 0;
  unsigned count = 0;
  for (wnode *x = d->root; x;) {
    if (x->type == N_ELEM && x->ns == NS_HTML && x->tag == A_script && x->dirty != 2) js_set_index(S->rt, arr, count++, wrap_node(S, x));
    if (x->first) { x = x->first; continue; }
    while (x && !x->next) x = x->parent;
    if (x) x = x->next;
  }
  for (unsigned i = 0; i < count; i++) {
    jsval v;
    if (js_get_index(S->rt, arr, i, &v) < 0) { js_exception(S->rt); continue; }
    wnode *e = node_of(v);
    if (!e || !connected(e)) continue;
    host_enter(S);
    run_script_node(S, e);
    host_leave(S);
  }
  release(S, 1);
  return 0;
}

/* ---------------------------------------------------------------- events in */
int script_dispatch(wdoc *d, wnode *target, const char *type, float x, float y, int button, int key, unsigned cp, int mods) {
  sstate *S = S_of(d);
  if (!S || !target) return 0;
  cur = S;
  host_enter(S);
  int mouse = !strncmp(type, "click", 5) || !strncmp(type, "mouse", 5) || !strcmp(type, "dblclick") || !strcmp(type, "contextmenu");
  int keyev = !strncmp(type, "key", 3);
  int bubbles = strcmp(type, "focus") && strcmp(type, "blur") && strcmp(type, "load") && strcmp(type, "toggle") && strcmp(type, "mouseenter") && strcmp(type, "mouseleave");
  jsval ev = make_event(S, type, bubbles, 1);
  jsval *k = keep(S, ev);
  if (mouse) {
    js_set(S->rt, ev, "clientX", js_number(x)); js_set(S->rt, ev, "clientY", js_number(y));
    js_set(S->rt, ev, "pageX", js_number(x)); js_set(S->rt, ev, "pageY", js_number(y));
    js_set(S->rt, ev, "button", js_number(button));
    js_set(S->rt, ev, "which", js_number(button + 1));
  }
  if (keyev) {
    char kb[8] = {0};
    const char *kn = kb;
    if (cp >= 32) { wbuf t = {0}; wbuf_utf8(&t, cp); memcpy(kb, t.p, (size_t)(t.len < 7 ? t.len : 7)); wbuf_free(&t); }
    else switch (key) {
      case 28: case 96: kn = "Enter"; break; case 1: kn = "Escape"; break; case 14: kn = "Backspace"; break; case 15: kn = "Tab"; break;
      case 103: kn = "ArrowUp"; break; case 108: kn = "ArrowDown"; break; case 105: kn = "ArrowLeft"; break; case 106: kn = "ArrowRight"; break;
      case 57: kn = " "; break; case 102: kn = "Home"; break; case 107: kn = "End"; break; case 104: kn = "PageUp"; break; case 109: kn = "PageDown"; break;
      case 111: kn = "Delete"; break; default: kn = "Unidentified";
    }
    js_set(S->rt, ev, "key", str(S, kn));
    js_set(S->rt, ev, "keyCode", js_number(cp >= 'a' && cp <= 'z' ? cp - 32 : cp ? cp : key == 28 ? 13 : key == 1 ? 27 : key));
  }
  js_set(S->rt, ev, "ctrlKey", js_bool(mods & 2)); js_set(S->rt, ev, "shiftKey", js_bool(mods & 1));
  js_set(S->rt, ev, "altKey", js_bool(mods & 4)); js_set(S->rt, ev, "metaKey", js_bool(mods & 8));
  js_set(S->rt, ev, "isTrusted", js_bool(1));
  int prevented = dispatch(S, target, ev);
  if (k) release(S, 1);
  host_leave(S);
  return prevented;
}
void script_fire(wdoc *d, const char *type) {
  sstate *S = S_of(d);
  if (!S) return;
  cur = S;
  host_enter(S);
  jsval ev = make_event(S, type, 0, 0);
  jsval *k = keep(S, ev);
  js_set(S->rt, ev, "target", S->document);
  if (!strcmp(type, "DOMContentLoaded")) { fire_at(S, d->root, ev, type, 2); fire_at(S, NULL, ev, type, 3); }
  else { fire_at(S, NULL, ev, type, 2); }
  if (!strcmp(type, "load")) {
    /* <body onload> */
    wnode *h = html_el(S), *body = h ? dom_find_tag(h, A_body) : NULL;
    jsval fn;
    if (body && dom_attr(body, A_onload) && handler_of(S, body, "load", &fn)) { jsval r; if (js_call(S->rt, fn, js_global(S->rt), 1, &ev, &r) < 0) report(S); }
  }
  if (k) release(S, 1);
  js_run_jobs(S->rt);
  host_leave(S);
}

/* ------------------------------------------------------------------ timers */
int script_timers(wdoc *d, double now) {
  sstate *S = S_of(d);
  if (!S) return -1;
  cur = S;
  /* run what is due, oldest first; a timer added by a callback waits for the next round */
  int ran = 0;
  for (int round = 0; round < 64; round++) {
    timer *best = NULL;
    for (timer *t = S->timers; t; t = t->next) if (!t->dead && t->due <= now && (!best || t->due < best->due)) best = t;
    if (!best) break;
    jsval fn = best->fn, r;
    jsval arg = js_number(web_now_ms());
    if (best->interval > 0) best->due = now + best->interval; else best->dead = 1;
    host_enter(S);
    if (js_call(S->rt, fn, js_global(S->rt), best->interval < 0 ? 1 : 0, &arg, &r) < 0) report(S);
    js_run_jobs(S->rt);
    host_leave(S);
    ran++;
  }
  /* drop dead timers */
  timer **pp = &S->timers;
  while (*pp) {
    timer *t = *pp;
    if (t->dead) { *pp = t->next; js_unroot(S->rt, &t->fn); free(t); }
    else pp = &t->next;
  }
  /* and removed listeners, when no dispatch is running */
  if (!S->running) {
    listener **lp = &S->wlisteners;
    while (*lp) {
      listener *l = *lp;
      if (l->removed) { *lp = l->next; js_unroot(S->rt, &l->fn); free(l); }
      else lp = &l->next;
    }
    for (wrap *w = S->wraps; w; w = w->next) {
      lp = &w->ls;
      while (*lp) { listener *l = *lp; if (l->removed) { *lp = l->next; free(l); } else lp = &l->next; }
    }
  }
  double next = -1;
  for (timer *t = S->timers; t; t = t->next) { double w = t->due - now; if (w < 0) w = 0; if (next < 0 || w < next) next = w; }
  (void)ran;
  return next < 0 ? -1 : (int)ceil(next);
}

/* --------------------------------------------------------------- host side */
void script_set_layout_hook(wdoc *d, wlayout *(*get)(void *ctx), void *ctx) {
  sstate *S = S_of(d);
  if (S) { S->layout = get; S->layout_ctx = ctx; }
}
char *script_take_navigation(wdoc *d) {
  sstate *S = S_of(d);
  if (!S || !S->nav) return NULL;
  char *n = S->nav;
  S->nav = NULL;
  return n;
}
float script_take_scroll(wdoc *d) {
  sstate *S = S_of(d);
  if (!S) return -1;
  float y = S->scroll_to;
  S->scroll_to = -1;
  return y;
}
void script_free(wdoc *d) {
  sstate *S = S_of(d);
  if (!S) return;
  for (listener *l = S->wlisteners; l;) { listener *n = l->next; js_unroot(S->rt, &l->fn); free(l); l = n; }
  for (timer *t = S->timers; t;) { timer *n = t->next; js_unroot(S->rt, &t->fn); free(t); t = n; }
  for (int i = 0; i < S->nstorage; i++) { free(S->storage_k[i]); free(S->storage_v[i]); }
  free(S->storage_k); free(S->storage_v);
  /* subtrees out of the document that scripts still held: freed after the runtime */
  wnode **tops = NULL; int ntops = 0, ctops = 0;
  for (wrap *w = S->wraps; w; w = w->next) {
    /* nodes on the way up are marked, so a deep detached chain is walked once, not once per node */
    wnode *top = w->node;
    if (connected(top) || (top->state & ST_MARK)) continue;
    while (top->parent && !(top->state & ST_MARK)) { top->state |= ST_MARK; top = top->parent; }
    if ((top->state & ST_MARK) || top->type == N_DOC) continue;   /* joined a chain already seen */
    top->state |= ST_MARK;   /* (these subtrees are freed below, marks and all) */
    if (ntops == ctops) { ctops = ctops ? ctops * 2 : 16; tops = realloc(tops, sizeof *tops * (size_t)ctops); }
    tops[ntops++] = top;
  }
  S->freeing = 1;
  js_free(S->rt);   /* finalizers drop every wrapper record */
  free_dead(S);
  free(S->dead); free(S->pend);
  free(S->nav);
  if (cur == S) cur = NULL;
  free(S);
  d->script = NULL;
  for (int i = 0; i < ntops; i++) dom_free(tops[i]);
  free(tops);
}
#endif
