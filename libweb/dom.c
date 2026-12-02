// SPDX-License-Identifier: GPL-2.0-or-later
/* The DOM tree, atoms, buffers and serialization. */
#include <stdarg.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "web.h"

/* ------------------------------------------------------------------ buffers */
static void wbuf_room(wbuf *b, int n) {
  if (b->len + n + 1 <= b->cap) return;
  int c = b->cap ? b->cap : 64;
  while (c < b->len + n + 1) c *= 2;
  char *p = realloc(b->p, (size_t)c);
  if (!p) abort();
  b->p = p; b->cap = c;
}
void wbuf_put(wbuf *b, const void *s, int n) {
  if (n <= 0) return;
  wbuf_room(b, n);
  memcpy(b->p + b->len, s, (size_t)n);
  b->len += n;
  b->p[b->len] = 0;
}
void wbuf_putc(wbuf *b, int c) { wbuf_room(b, 1); b->p[b->len++] = (char)c; b->p[b->len] = 0; }
void wbuf_puts(wbuf *b, const char *s) { wbuf_put(b, s, (int)strlen(s)); }
void wbuf_utf8(wbuf *b, unsigned c) {
  char t[4]; int n;
  if (c < 0x80) { t[0] = (char)c; n = 1; }
  else if (c < 0x800) { t[0] = (char)(0xC0 | c >> 6); t[1] = (char)(0x80 | (c & 63)); n = 2; }
  else if (c < 0x10000) { t[0] = (char)(0xE0 | c >> 12); t[1] = (char)(0x80 | ((c >> 6) & 63)); t[2] = (char)(0x80 | (c & 63)); n = 3; }
  else { t[0] = (char)(0xF0 | c >> 18); t[1] = (char)(0x80 | ((c >> 12) & 63)); t[2] = (char)(0x80 | ((c >> 6) & 63)); t[3] = (char)(0x80 | (c & 63)); n = 4; }
  wbuf_put(b, t, n);
}
void wbuf_printf(wbuf *b, const char *fmt, ...) {
  char t[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n < (int)sizeof t) { wbuf_put(b, t, n); return; }
  wbuf_room(b, n);
  va_start(ap, fmt);
  vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
  va_end(ap);
  b->len += n;
}
char *wbuf_take(wbuf *b) {
  char *p = b->p ? b->p : calloc(1, 1);
  b->p = NULL; b->len = b->cap = 0;
  return p;
}
void wbuf_free(wbuf *b) { free(b->p); b->p = NULL; b->len = b->cap = 0; }
char *wstrndup(const char *s, int n) {
  char *p = malloc((size_t)n + 1);
  if (!p) abort();
  if (n > 0) memcpy(p, s, (size_t)n);
  p[n] = 0;
  return p;
}
static int lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int wstrieq(const char *a, const char *b) {
  while (*a && lc((unsigned char)*a) == lc((unsigned char)*b)) a++, b++;
  return !*a && !*b;
}
int wstrnieq(const char *a, const char *b, int n) {
  for (int i = 0; i < n; i++) {
    if (lc((unsigned char)a[i]) != lc((unsigned char)b[i])) return 0;
    if (!a[i]) return 1;
  }
  return 1;
}
unsigned wutf8_next(const char **pp, const char *end) {
  const unsigned char *p = (const unsigned char *)*pp;
  unsigned c = *p;
  if (c < 0x80) { *pp += 1; return c; }
  int n = c >= 0xF8 ? 0 : c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0;
  if (!n || end - *pp <= n) { *pp += 1; return 0xFFFD; }
  unsigned v = c & (0x3Fu >> n);
  for (int i = 1; i <= n; i++) {
    if ((p[i] & 0xC0) != 0x80) { *pp += 1; return 0xFFFD; }
    v = v << 6 | (p[i] & 63u);
  }
  if ((n == 2 && v < 0x800) || (n == 3 && (v < 0x10000 || v > 0x10FFFF)) || (v >= 0xD800 && v <= 0xDFFF)) { *pp += 1; return 0xFFFD; }
  *pp += n + 1;
  return v;
}

double web_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

/* -------------------------------------------------------------------- atoms */
/* Open addressing, power-of-two table; strings live for the program's life. */
static const char *atom_names[] = {
#define X(id, s) s,
  WEB_ATOMS(X)
#undef X
};
static char **astr;
static int *alen;
static int nat, cat;
static int *ahash;     /* slot -> atom + 1 */
static int hcap;

static unsigned fnv(const char *s, int n) {
  unsigned h = 2166136261u;
  for (int i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
  return h;
}
static void ahash_put(int a) {
  unsigned i = fnv(astr[a], alen[a]) & (unsigned)(hcap - 1);
  while (ahash[i]) i = (i + 1) & (unsigned)(hcap - 1);
  ahash[i] = a + 1;
}
static int atom_add(const char *s, int n) {
  if (nat == cat) {
    cat = cat ? cat * 2 : 1024;
    astr = realloc(astr, sizeof *astr * (size_t)cat);
    alen = realloc(alen, sizeof *alen * (size_t)cat);
  }
  astr[nat] = wstrndup(s, n);
  alen[nat] = n;
  int a = nat++;
  if (nat * 2 > hcap) {
    free(ahash);
    hcap = hcap ? hcap * 2 : 2048;
    while (nat * 2 > hcap) hcap *= 2;
    ahash = calloc((size_t)hcap, sizeof *ahash);
    for (int k = 0; k < nat; k++) ahash_put(k);
  } else ahash_put(a);
  return a;
}
static void atoms_init(void) {
  if (nat) return;
  for (int i = 0; i < A__COUNT; i++) atom_add(atom_names[i], (int)strlen(atom_names[i]));
}
int atom(const char *s, int n) {
  atoms_init();
  unsigned i = fnv(s, n) & (unsigned)(hcap - 1);
  while (ahash[i]) {
    int a = ahash[i] - 1;
    if (alen[a] == n && !memcmp(astr[a], s, (size_t)n)) return a;
    i = (i + 1) & (unsigned)(hcap - 1);
  }
  return atom_add(s, n);
}
int atom_lower(const char *s, int n) {
  char t[64];
  if (n > (int)sizeof t) {
    char *b = malloc((size_t)n);
    for (int i = 0; i < n; i++) b[i] = (char)lc((unsigned char)s[i]);
    int a = atom(b, n);
    free(b);
    return a;
  }
  for (int i = 0; i < n; i++) t[i] = (char)lc((unsigned char)s[i]);
  return atom(t, n);
}
const char *web_atom_str(int a) { atoms_init(); return a >= 0 && a < nat ? astr[a] : ""; }

/* ---------------------------------------------------------------------- DOM */
wnode *dom_new(wdoc *d, int type) {
  wnode *n = calloc(1, sizeof *n);
  if (!n) abort();
  n->type = (unsigned char)type;
  n->doc = d;
  dom_live++;
  n->dirty = 1;
  if (type == N_DOC) n->state = ST_CONNECTED;
  return n;
}
wnode *dom_element(wdoc *d, int tag, int ns) {
  wnode *n = dom_new(d, N_ELEM);
  n->tag = tag;
  n->ns = (unsigned char)ns;
  return n;
}
wnode *dom_text(wdoc *d, const char *s, int len) {
  wnode *n = dom_new(d, N_TEXT);
  n->data = wstrndup(s, len);
  n->len = len;
  return n;
}
unsigned dom_epoch;
size_t dom_live;

/* set or clear ST_CONNECTED in a whole subtree (iterative: it can be deep) */
static void set_connected(wnode *n, int on) {
  wnode *x = n;
  while (x) {
    if (on) x->state |= ST_CONNECTED; else x->state &= (unsigned char)~ST_CONNECTED;
    if (x->first) { x = x->first; continue; }
    while (x && x != n && !x->next) x = x->parent;
    if (!x || x == n) break;
    x = x->next;
  }
}
/* take c out of its parent's child list; ST_CONNECTED is left to the caller */
static void unlink_node(wnode *c) {
  wnode *p = c->parent;
  if (!p) return;
  dom_epoch++;
  if (c->prev) c->prev->next = c->next; else p->first = c->next;
  if (c->next) c->next->prev = c->prev; else p->last = c->prev;
  c->parent = c->prev = c->next = NULL;
  if (p->doc) {
    p->doc->style_dirty = p->doc->layout_dirty = 1;
    /* hover and focus are always in the tree, so only a connected subtree can hold them */
    if (c->state & ST_CONNECTED) {
      for (wnode *x = p->doc->hover; x; x = x->parent) if (x == c) { p->doc->hover = NULL; break; }
      for (wnode *x = p->doc->focus; x; x = x->parent) if (x == c) { p->doc->focus = NULL; break; }
    }
  }
}
void dom_insert_before(wnode *p, wnode *c, wnode *ref) {
  if (c->parent) unlink_node(c);
  if (c->type == N_FRAG) {          /* a fragment moves its children */
    while (c->first) dom_insert_before(p, c->first, ref);
    return;
  }
  c->parent = p;
  dom_epoch++;
  if (!ref) {
    c->prev = p->last; c->next = NULL;
    if (p->last) p->last->next = c; else p->first = c;
    p->last = c;
  } else {
    c->next = ref; c->prev = ref->prev;
    if (ref->prev) ref->prev->next = c; else p->first = c;
    ref->prev = c;
  }
  /* walk the subtree only when it changes sides: a move inside the document,
   * or the parser appending a new node, costs nothing */
  if ((p->state ^ c->state) & ST_CONNECTED) set_connected(c, (p->state & ST_CONNECTED) != 0);
  if (p->doc) p->doc->style_dirty = p->doc->layout_dirty = 1;
}
void dom_append(wnode *p, wnode *c) { dom_insert_before(p, c, NULL); }
void dom_remove(wnode *c) {
  if (!c->parent) return;
  unlink_node(c);
  if (c->state & ST_CONNECTED) set_connected(c, 0);
}
/* Freeing many blocks at once (a document, a big subtree): they are gathered
 * between web_free_begin and web_free_end and given back sorted from the
 * highest address down. The C library's free keeps one address-ordered list
 * and walks it from the bottom, so blocks freed one by one in tree order made
 * freeing 100,000 nodes quadratic (65 s in UC.OS); in this order each block
 * meets its neighbour, just freed, at once and merges with it. */
typedef struct { void **v; size_t n, cap; } blocks;
static blocks batch;
static int batching;
void web_free_begin(void) { batching++; }
void web_free(void *p) {
  if (!p) return;
  if (!batching) { free(p); return; }
  if (batch.n == batch.cap) {
    size_t nc = batch.cap ? batch.cap * 2 : 256;
    void **nv = realloc(batch.v, sizeof *nv * nc);
    if (!nv) { free(p); return; }   /* no room to sort: free it now */
    batch.v = nv; batch.cap = nc;
  }
  batch.v[batch.n++] = p;
}
/* Addresses sorted ascending, by radix (8 bits a pass; a pass where every
 * address has the same byte is skipped). Linear: the C library's qsort took
 * 1.9 s on the 200,000 addresses of one deep page, in the order they came. */
static int sort_addrs(void **v, size_t n) {
  void **t = malloc(sizeof *t * n);
  if (!t) return -1;
  for (unsigned shift = 0; shift < 8 * sizeof(uintptr_t); shift += 8) {
    size_t cnt[256] = {0};
    for (size_t i = 0; i < n; i++) cnt[((uintptr_t)v[i] >> shift) & 255]++;
    if (cnt[((uintptr_t)v[0] >> shift) & 255] == n) continue;
    size_t pos = 0;
    for (int d = 0; d < 256; d++) { size_t c = cnt[d]; cnt[d] = pos; pos += c; }
    for (size_t i = 0; i < n; i++) t[cnt[((uintptr_t)v[i] >> shift) & 255]++] = v[i];
    memcpy(v, t, sizeof *v * n);
  }
  free(t);
  return 0;
}
void web_free_end(void) {
  if (--batching > 0) return;
  if (batch.n > 1 && sort_addrs(batch.v, batch.n) == 0)
    for (size_t i = batch.n; i-- > 0;) free(batch.v[i]);   /* highest address first */
  else for (size_t i = 0; i < batch.n; i++) free(batch.v[i]);
  free(batch.v);
  batch.v = NULL; batch.n = batch.cap = 0;
}
static void free_one(wnode *n) {
  dom_live--;
  for (int i = 0; i < n->nattrs; i++) web_free(n->attrs[i].value);
  web_free(n->attrs);
  web_free(n->classes);
  web_free(n->data);
  web_free(n->form_value);
  style_release(n->style);
  style_release(n->before);
  style_release(n->after);
  web_free(n);
}
/* Free n and everything under it. Iterative: a script can nest 100,000 deep.
 * Leaves go first; each freed node is unlinked from its parent so the walk
 * always finds the next one at parent->first. n's own parent is not touched. */
void dom_free(wnode *n) {
  if (!n) return;
  dom_epoch++;   /* freed nodes' addresses come back: position caches must not trust them */
  web_free_begin();
  wnode *x = n;
  for (;;) {
    while (x->first) x = x->first;
    wnode *p = x == n ? NULL : x->parent;
    if (p) { p->first = x->next; if (x->next) x->next->prev = NULL; else p->last = NULL; }
    free_one(x);
    if (!p) break;
    x = p;
  }
  web_free_end();
}
const char *dom_attr(const wnode *e, int name) {
  if (!e || e->type != N_ELEM) return NULL;
  for (int i = 0; i < e->nattrs; i++) if (e->attrs[i].name == name) return e->attrs[i].value;
  return NULL;
}
static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static void cache_attr(wnode *e, int name) {
  if (name == A_id) {
    const char *v = dom_attr(e, A_id);
    e->id_atom = v && *v ? atom(v, (int)strlen(v)) : 0;
  } else if (name == A_class_) {
    free(e->classes); e->classes = NULL; e->nclasses = 0;
    const char *v = dom_attr(e, A_class_);
    if (!v) return;
    int cap = 0;
    for (const char *p = v; *p;) {
      while (*p && is_ws((unsigned char)*p)) p++;
      const char *s = p;
      while (*p && !is_ws((unsigned char)*p)) p++;
      if (p == s) continue;
      if (e->nclasses == cap) { cap = cap ? cap * 2 : 4; e->classes = realloc(e->classes, sizeof(int) * (size_t)cap); }
      e->classes[e->nclasses++] = atom(s, (int)(p - s));
    }
  }
}
void dom_set_attr(wnode *e, int name, const char *v, int n) {
  if (n < 0) n = (int)strlen(v);
  for (int i = 0; i < e->nattrs; i++)
    if (e->attrs[i].name == name) {
      free(e->attrs[i].value);
      e->attrs[i].value = wstrndup(v, n);
      cache_attr(e, name);
      if (e->doc) e->doc->style_dirty = e->doc->layout_dirty = 1;
      return;
    }
  if (e->nattrs == e->cattrs) {
    e->cattrs = e->cattrs ? e->cattrs * 2 : 4;
    e->attrs = realloc(e->attrs, sizeof *e->attrs * (size_t)e->cattrs);
  }
  e->attrs[e->nattrs].name = name;
  e->attrs[e->nattrs].value = wstrndup(v, n);
  e->nattrs++;
  cache_attr(e, name);
  if (e->doc) e->doc->style_dirty = e->doc->layout_dirty = 1;
}
void dom_remove_attr(wnode *e, int name) {
  for (int i = 0; i < e->nattrs; i++)
    if (e->attrs[i].name == name) {
      free(e->attrs[i].value);
      memmove(e->attrs + i, e->attrs + i + 1, sizeof *e->attrs * (size_t)(e->nattrs - i - 1));
      e->nattrs--;
      cache_attr(e, name);
      if (e->doc) e->doc->style_dirty = e->doc->layout_dirty = 1;
      return;
    }
}
int dom_has_class(const wnode *e, int cls) {
  for (int i = 0; i < e->nclasses; i++) if (e->classes[i] == cls) return 1;
  return 0;
}
void dom_text_content(const wnode *n, wbuf *out) {
  if (n->type == N_TEXT) { wbuf_put(out, n->data, n->len); return; }
  if (n->type == N_COMMENT || n->type == N_DOCTYPE) return;
  for (const wnode *c = n->first; c; c = dom_next(c, n)) if (c->type == N_TEXT) wbuf_put(out, c->data, c->len);
}
wnode *dom_find_tag(wnode *n, int tag) {
  for (wnode *c = n->first; c; c = dom_next(c, n)) if (c->type == N_ELEM && c->tag == tag) return c;
  return NULL;
}
wnode *dom_by_id(wnode *n, int id) {
  for (wnode *c = n->first; c; c = dom_next(c, n)) if (c->type == N_ELEM && c->id_atom == id) return c;
  return NULL;
}
int dom_is_void(int t) {
  switch (t) {
  case A_area: case A_base: case A_basefont: case A_bgsound: case A_br: case A_col: case A_embed:
  case A_frame: case A_hr: case A_img: case A_input: case A_keygen: case A_link: case A_meta:
  case A_param: case A_source: case A_track: case A_wbr: return 1;
  }
  return 0;
}

/* -------------------------------------------------------------- serializing */
static void escape(wbuf *o, const char *s, int n, int attr) {
  int a = 0;
  for (int i = 0; i < n; i++) {
    const char *r = NULL;
    unsigned char c = (unsigned char)s[i];
    if (c == '&') r = "&amp;";
    else if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] == 0xA0) { wbuf_put(o, s + a, i - a); wbuf_puts(o, "&nbsp;"); i++; a = i + 1; continue; }
    else if (attr && c == '"') r = "&quot;";
    else if (!attr && c == '<') r = "&lt;";
    else if (!attr && c == '>') r = "&gt;";
    if (r) { wbuf_put(o, s + a, i - a); wbuf_puts(o, r); a = i + 1; }
  }
  wbuf_put(o, s + a, n - a);
}
static int raw_text_parent(const wnode *p) {
  if (!p || p->type != N_ELEM || p->ns != NS_HTML) return 0;
  switch (p->tag) {
  case A_style: case A_script: case A_xmp: case A_iframe: case A_noembed: case A_noframes:
  case A_plaintext: case A_noscript: return 1;
  }
  return 0;
}
/* the opening part of n; 1 when n can hold children (and so has a closing part) */
static int ser_open(const wnode *n, wbuf *o) {
  switch (n->type) {
  case N_TEXT:
    if (raw_text_parent(n->parent)) wbuf_put(o, n->data, n->len);
    else escape(o, n->data, n->len, 0);
    return 0;
  case N_COMMENT: wbuf_puts(o, "<!--"); wbuf_put(o, n->data, n->len); wbuf_puts(o, "-->"); return 0;
  case N_DOCTYPE: wbuf_puts(o, "<!DOCTYPE "); wbuf_put(o, n->data, n->len); wbuf_puts(o, ">"); return 0;
  case N_ELEM:
    wbuf_putc(o, '<'); wbuf_puts(o, web_atom_str(n->tag));
    for (int i = 0; i < n->nattrs; i++) {
      wbuf_putc(o, ' '); wbuf_puts(o, web_atom_str(n->attrs[i].name)); wbuf_puts(o, "=\"");
      escape(o, n->attrs[i].value, (int)strlen(n->attrs[i].value), 1);
      wbuf_putc(o, '"');
    }
    wbuf_putc(o, '>');
    return !(n->ns == NS_HTML && dom_is_void(n->tag));
  default: return 1;
  }
}
static void ser_close(const wnode *n, wbuf *o) {
  if (n->type == N_ELEM) { wbuf_puts(o, "</"); wbuf_puts(o, web_atom_str(n->tag)); wbuf_putc(o, '>'); }
}
/* iterative: a script can nest 100,000 deep */
static void serialize(const wnode *n, wbuf *o) {
  const wnode *x = n;
  for (;;) {
    if (ser_open(x, o)) {
      if (x->first) { x = x->first; continue; }
      ser_close(x, o);
    }
    while (x != n && !x->next) { x = x->parent; ser_close(x, o); }
    if (x == n) return;
    x = x->next;
  }
}
void dom_serialize(const wnode *n, wbuf *o, int inner) {
  if (!inner) { serialize(n, o); return; }
  for (const wnode *c = n->first; c; c = c->next) serialize(c, o);
}

/* html5lib's tree format: "| " plus two spaces per level; attributes sorted. */
static int cmp_attr(const void *a, const void *b) {
  return strcmp(web_atom_str(((const wattr *)a)->name), web_atom_str(((const wattr *)b)->name));
}
static void dump(const wnode *n, wbuf *o, int depth) {
  for (const wnode *c = n->first; c; c = c->next) {
    wbuf_puts(o, "| ");
    for (int i = 0; i < depth; i++) wbuf_puts(o, "  ");
    switch (c->type) {
    case N_ELEM:
      wbuf_putc(o, '<');
      if (c->ns == NS_SVG) wbuf_puts(o, "svg ");
      else if (c->ns == NS_MATHML) wbuf_puts(o, "math ");
      wbuf_puts(o, web_atom_str(c->tag)); wbuf_puts(o, ">\n");
      if (c->nattrs) {
        wattr *s = malloc(sizeof *s * (size_t)c->nattrs);
        memcpy(s, c->attrs, sizeof *s * (size_t)c->nattrs);
        qsort(s, (size_t)c->nattrs, sizeof *s, cmp_attr);
        for (int i = 0; i < c->nattrs; i++) {
          wbuf_puts(o, "| ");
          for (int k = 0; k <= depth; k++) wbuf_puts(o, "  ");
          wbuf_printf(o, "%s=\"%s\"\n", web_atom_str(s[i].name), s[i].value);
        }
        free(s);
      }
      if (c->ns == NS_HTML && c->tag == A_template_) {
        wbuf_puts(o, "| ");
        for (int k = 0; k <= depth; k++) wbuf_puts(o, "  ");
        wbuf_puts(o, "content\n");
        dump(c, o, depth + 2);
        continue;
      }
      break;
    case N_TEXT: wbuf_putc(o, '"'); wbuf_put(o, c->data, c->len); wbuf_puts(o, "\"\n"); break;
    case N_COMMENT: wbuf_puts(o, "<!-- "); wbuf_put(o, c->data, c->len); wbuf_puts(o, " -->\n"); break;
    case N_DOCTYPE: wbuf_puts(o, "<!DOCTYPE "); wbuf_put(o, c->data, c->len); wbuf_puts(o, ">\n"); break;
    }
    dump(c, o, depth + 1);
  }
}
void dom_dump(const wnode *n, wbuf *o) { dump(n, o, 0); }

void doc_free(wdoc *d) {
  if (!d) return;
  web_free_begin();   /* the wrapper records and the nodes go back together (see web_free) */
  script_free(d);
  doc_free_images(d);
  dom_free(d->root);
  for (int i = 0; i < d->nsheets; i++) css_free(d->sheets[i]);
  free(d->sheets);
  style_table_free(d);   /* last: every node has let go of its style by now */
  free(d->url); free(d->base); free(d->title);
  free(d);
  web_free_end();
}
void doc_mark_dirty(wdoc *d, int what) {
  if (what & 1) d->style_dirty = 1;
  if (what & 2) d->layout_dirty = 1;
}
char *doc_resolve_url(wdoc *d, const char *rel) {
  const char *base = d->base ? d->base : d->url ? d->url : "";
  return url_resolve(base, rel);
}
