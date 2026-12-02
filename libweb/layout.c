// SPDX-License-Identifier: GPL-2.0-or-later
/* Layout: the box tree and its geometry.
 *
 * Boxes are built from the DOM and the computed styles, then laid out top
 * down, each child at its final document position. Covered: block flow with
 * margin collapsing (siblings, and parent with first and last child), floats
 * and line boxes that flow around them, inline layout (line breaking,
 * white-space, the half-leading line-height model, vertical-align,
 * text-align with justify, inline boxes with padding and borders,
 * inline-block), lists with markers, tables (automatic column widths from
 * min/max-content, colspan, rowspan, border-spacing), flexbox (wrap, grow
 * and shrink with the automatic minimum size, justify-content, align-items,
 * order, auto margins), a grid subset (column tracks: px, %, fr, repeat,
 * auto-fill with minmax), and relative, absolute and fixed positioning.
 * A box laid out before its final place is known (inline-blocks, flex items,
 * table cells) is laid out at the origin and then moved with shift_box(). */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

/* Layout memory: one arena per layout, released at once by layout_free.
 * Boxes, their text, line fragments, anonymous styles and the scratch arrays
 * of tables and flex containers come from it. (The C library's malloc keeps
 * one address-ordered free list, so thousands of small frees per layout were
 * half of the layout time; measured with node --cpu-prof, 2026-12-01.) */
typedef struct achunk { struct achunk *next; size_t size; } achunk;
typedef struct larena { char *cur, *end; achunk *chunks; size_t used; } larena;
static larena *A;   /* the arena of the layout being built */
static void *aalloc(size_t n) {
  n = (n + 7) & ~(size_t)7;
  if (!A) { void *p = calloc(1, n); if (!p) abort(); return p; }
  if ((size_t)(A->end - A->cur) < n) {
    size_t sz = n + sizeof(achunk) > 65536 ? n + sizeof(achunk) + 64 : 65536;
    achunk *c = malloc(sz);
    if (!c) abort();
    c->next = A->chunks; c->size = sz; A->chunks = c;
    A->cur = (char *)c + ((sizeof(achunk) + 7) & ~(size_t)7);
    A->end = (char *)c + sz;
  }
  void *p = A->cur;
  A->cur += n;
  A->used += n;
  memset(p, 0, n);
  return p;
}
static void *agrow(void *old, size_t oldn, size_t newn) {
  void *p = aalloc(newn);
  if (old && oldn) memcpy(p, old, oldn);
  return p;
}
static char *astrndup(const char *s, int n) { char *p = aalloc((size_t)n + 1); memcpy(p, s, (size_t)n); p[n] = 0; return p; }
static void arena_free(larena *a) {
  achunk *c = a->chunks;
  while (c) { achunk *n = c->next; free(c); c = n; }
  free(a);
}

typedef struct fctx fctx;
typedef struct {
  wlayout *L;
  wdoc *doc;
  wbox **abs; int nabs, cabs;          /* absolutely positioned boxes, in tree order */
  float vw, vh;
} lctx;

static void layout_box(lctx *C, wbox *b, float x, float y, float cbw, float cbh, fctx *fc);
static void shift_box(wbox *b, float dx, float dy);
static void intrinsic(lctx *C, wbox *b, float *mn, float *mx);

/* ------------------------------------------------------------------ helpers */
static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }
static float res(wlen l, float base) { return l.kind == L_LEN ? wl_resolve(l, base) : 0; }
static int definite(wlen l, float base) { return l.kind == L_LEN && (l.pct == 0 || base >= 0); }
static float cw(const wbox *b) { return b->w - b->b[1] - b->b[3] - b->p[1] - b->p[3]; }
static float ch(const wbox *b) { return b->h - b->b[0] - b->b[2] - b->p[0] - b->p[2]; }
static float cx(const wbox *b) { return b->x + b->b[3] + b->p[3]; }
static float cy(const wbox *b) { return b->y + b->b[0] + b->p[0]; }
static float hframe(const wbox *b) { return b->b[1] + b->b[3] + b->p[1] + b->p[3]; }
static float vframe(const wbox *b) { return b->b[0] + b->b[2] + b->p[0] + b->p[2]; }
static float combine(float a, float b) {   /* margin collapsing: the largest positive plus the most negative */
  float pos = maxf(maxf(a, 0), maxf(b, 0)), neg = minf(minf(a, 0), minf(b, 0));
  return pos + neg;
}

/* Computed styles are shared between elements; layout gives a box its own
 * copy (in the arena) before it changes a property. */
static wstyle *own_style(wbox *b) {
  if (!b->own_st) {
    wstyle *c = aalloc(sizeof *c);
    memcpy(c, b->st, sizeof *c);
    b->st = c;
    b->own_st = 1;
  }
  return b->st;
}
static wbox *box_new(int kind, wnode *n, wstyle *st) {
  wbox *b = aalloc(sizeof *b);
  b->kind = (unsigned char)kind;
  b->node = n;
  b->st = st;
  b->display = st ? st->display : D_INLINE;
  return b;
}
static void box_add(wbox *p, wbox *c) {
  c->parent = p;
  if (p->last) p->last->next = c; else p->first = c;
  p->last = c;
}
static void box_free(wbox *b) { (void)b; }   /* boxes live in the layout's arena */
static int is_block_level(int d) {
  switch (d) {
  case D_BLOCK: case D_LIST_ITEM: case D_TABLE: case D_FLEX: case D_GRID: case D_FLOW_ROOT:
  case D_TABLE_ROW_GROUP: case D_TABLE_HEADER_GROUP: case D_TABLE_FOOTER_GROUP: case D_TABLE_ROW:
  case D_TABLE_CELL: case D_TABLE_CAPTION: case D_TABLE_COLUMN: case D_TABLE_COLUMN_GROUP: return 1;
  }
  return 0;
}
static int is_atomic_inline(int d) { return d == D_INLINE_BLOCK || d == D_INLINE_TABLE || d == D_INLINE_FLEX || d == D_INLINE_GRID; }
static int is_replaced_tag(const wnode *n) {
  if (!n || n->type != N_ELEM || n->ns != NS_HTML) return n && n->type == N_ELEM && n->ns == NS_SVG && n->tag == A_svg;
  switch (n->tag) {
  case A_img: case A_input: case A_select: case A_textarea: case A_canvas: case A_iframe: case A_video:
  case A_embed: case A_object: case A_progress: case A_meter: case A_audio: return 1;
  }
  return 0;
}
static wstyle *anon_style(const wstyle *parent, int display) {
  wstyle *s = aalloc(sizeof *s);
  /* inherited properties only; everything else initial */
  s->color = parent->color; s->font_size = parent->font_size; s->font_weight = parent->font_weight;
  s->font_italic = parent->font_italic; s->font_family = parent->font_family; s->line_height = parent->line_height;
  s->text_align = parent->text_align; s->white_space = parent->white_space; s->visibility = parent->visibility;
  s->list_style_type = parent->list_style_type; s->text_transform = parent->text_transform;
  s->letter_spacing = parent->letter_spacing; s->word_spacing = parent->word_spacing; s->word_break = parent->word_break;
  s->border_collapse = parent->border_collapse; s->deco_color = parent->color;
  s->display = (unsigned char)display;
  s->opacity = 1; s->flex_shrink = 1; s->z_auto = 1;
  s->align_items = JC_STRETCH; s->align_self = JC_AUTO;
  wlen a = {0, 0, L_AUTO}, none = {0, 0, L_NONE};
  s->width = s->height = a; s->min_width = s->min_height = a; s->max_width = s->max_height = none; s->flex_basis = a;
  for (int k = 0; k < 4; k++) s->inset[k] = a;
  s->row_gap.kind = s->column_gap.kind = L_NONE;
  return s;
}

/* ----------------------------------------------------------- box building */
static char *transform_text(const char *s, int n, int tt, int *outn, int *cap_state) {
  wbuf o = {0};
  for (int i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (tt == TT_UPPER && c >= 'a' && c <= 'z') c -= 32;
    else if (tt == TT_LOWER && c >= 'A' && c <= 'Z') c += 32;
    else if (tt == TT_CAPITALIZE) {
      int word_start = *cap_state;
      if (c >= 'a' && c <= 'z' && word_start) c -= 32;
      *cap_state = c == ' ' || c == '\t' || c == '\n' || c == '-' || c == '(';
    }
    wbuf_putc(&o, c);
  }
  *outn = o.len;
  char *r = astrndup(o.p ? o.p : "", o.len);
  wbuf_free(&o);
  return r;
}
static void build(lctx *C, wnode *n, wbox *parent);
static void add_text(wbox *parent, const char *s, int n, wstyle *st) {
  if (n <= 0) return;
  wbox *t = box_new(BX_TEXT, NULL, st);
  t->inline_level = 1;
  if (st->text_transform) { int cap = 1; t->text = transform_text(s, n, st->text_transform, &t->tlen, &cap); }
  else { t->text = astrndup(s, n); t->tlen = n; }
  box_add(parent, t);
}
static void add_generated(wbox *parent, wnode *e, wstyle *ps) {
  if (!ps || !ps->content) return;
  int d = ps->display;
  wbox *g = box_new(is_block_level(d) || is_atomic_inline(d) ? BX_BLOCK : BX_INLINE, NULL, ps);
  g->inline_level = !is_block_level(d);
  g->positioned = ps->position != POS_STATIC;
  g->is_float = ps->float_ != FL_NONE;
  (void)e;
  box_add(parent, g);
  add_text(g, ps->content, (int)strlen(ps->content), ps);
}
static void build_children(lctx *C, wnode *n, wbox *b) {
  if (n->before) add_generated(b, n, n->before);
  for (wnode *c = n->first; c; c = c->next) build(C, c, b);
  if (n->after) add_generated(b, n, n->after);
}
static void build(lctx *C, wnode *n, wbox *parent) {
  if (n->type == N_TEXT) {
    wstyle *ps = parent->st;
    add_text(parent, n->data, n->len, ps);
    parent->last->node = n;
    return;
  }
  if (n->type != N_ELEM || !n->style) return;
  wstyle *st = n->style;
  if (st->display == D_NONE) return;
  if (st->display == D_CONTENTS) { build_children(C, n, parent); return; }
  if (n->ns != NS_HTML && n->tag != A_svg) {
    /* SVG and MathML insides: not drawn; their text shows inline */
    for (wnode *c = n->first; c; c = c->next) build(C, c, parent);
    return;
  }
  if (n->ns == NS_HTML && n->tag == A_br) { wbox *b = box_new(BX_BR, n, st); b->inline_level = 1; box_add(parent, b); return; }
  int replaced = is_replaced_tag(n) && !(n->tag == A_input && (dom_attr(n, A_type) && (wstrieq(dom_attr(n, A_type), "submit") || wstrieq(dom_attr(n, A_type), "button") || wstrieq(dom_attr(n, A_type), "reset"))));
  int d = st->display;
  wbox *b;
  unsigned *img = NULL; int iw = 0, ih = 0;
  int decoded = n->tag == A_img && n->doc && doc_image(n->doc, n, &img, &iw, &ih);
  if (n->tag == A_img && !decoded && !dom_attr(n, A_width) && !dom_attr(n, A_height) && st->width.kind != L_LEN && st->height.kind != L_LEN) {
    /* an image we cannot decode and whose size we do not know: its alt text */
    const char *alt = dom_attr(n, A_alt);
    if (!alt || !*alt) return;
    b = box_new(BX_INLINE, n, st);
    b->inline_level = 1;
    box_add(parent, b);
    add_text(b, alt, (int)strlen(alt), st);
    return;
  }
  if (replaced) { b = box_new(BX_REPLACED, n, st); b->inline_level = !is_block_level(d); if (decoded) { b->img = img; b->iw = iw; b->ih = ih; } }
  else if (is_block_level(d) || is_atomic_inline(d)) { b = box_new(BX_BLOCK, n, st); b->inline_level = !is_block_level(d); }
  else { b = box_new(BX_INLINE, n, st); b->inline_level = 1; }
  b->positioned = st->position != POS_STATIC;
  b->fixed = st->position == POS_FIXED;
  b->is_float = st->float_ != FL_NONE && !b->positioned;
  if (b->positioned && (st->position == POS_ABSOLUTE || st->position == POS_FIXED)) b->inline_level = 0;
  b->clips = st->overflow_x != OV_VISIBLE || st->overflow_y != OV_VISIBLE;
  box_add(parent, b);
  if (n->tag == A_input && !replaced) {   /* buttons made with <input>: their value is their text */
    const char *v = dom_attr(n, A_value);
    if (!v) v = wstrieq(dom_attr(n, A_type), "reset") ? "Reset" : wstrieq(dom_attr(n, A_type), "submit") ? "Submit" : "";
    add_text(b, v, (int)strlen(v), st);
    return;
  }
  if (replaced) return;
  build_children(C, n, b);
  /* an inline element with block-level children becomes a block box (the
   * standard splits the inline around the block instead; for the common
   * <a><div>...</div></a> the result looks the same: the block is full width) */
  if (b->kind == BX_INLINE)
    for (wbox *c = b->first; c; c = c->next)
      if (!c->inline_level && !c->is_float && !(c->positioned && (c->st->position == POS_ABSOLUTE || c->st->position == POS_FIXED))) { b->kind = BX_BLOCK; b->inline_level = 0; b->display = D_BLOCK; break; }
}

static int only_blank_text_box(const wbox *b) {
  for (const wbox *c = b->first; c; c = c->next) {
    if (c->kind != BX_TEXT) return 0;
    for (int i = 0; i < c->tlen; i++) { char x = c->text[i]; if (!(x == ' ' || x == '\n' || x == '\t' || x == '\r' || x == '\f')) return 0; }
  }
  return 1;
}
/* Inside a block container, wrap runs of inline-level children in anonymous
 * blocks when the container also has block-level children. */
static int out_of_flow(const wbox *c) { return c->is_float || (c->positioned && (c->st->position == POS_ABSOLUTE || c->st->position == POS_FIXED)); }
static void fix_children(wbox *b) {
  if (b->kind == BX_BLOCK && b->display != D_FLEX && b->display != D_INLINE_FLEX && b->display != D_GRID && b->display != D_INLINE_GRID) {
    int has_block = 0, has_inline = 0;
    for (wbox *c = b->first; c; c = c->next) {
      if (out_of_flow(c)) continue;
      if (c->inline_level) has_inline = 1; else has_block = 1;
    }
    if (has_block && has_inline) {
      wbox *list = b->first;
      b->first = b->last = NULL;
      wbox *anon = NULL;
      while (list) {
        wbox *c = list; list = list->next; c->next = NULL;
        if (c->inline_level || (out_of_flow(c) && anon)) {
          if (!anon) {
            anon = box_new(BX_BLOCK, NULL, anon_style(b->st, D_BLOCK));
            anon->anon = 2;
            box_add(b, anon);
          }
          box_add(anon, c);
        } else { anon = NULL; box_add(b, c); }
      }
      /* anonymous blocks holding only collapsible white space are not generated */
      wbox *prev = NULL;
      for (wbox *c = b->first; c;) {
        wbox *nx = c->next;
        int ws_pre = c->st && (c->st->white_space == WS_PRE || c->st->white_space == WS_PRE_WRAP || c->st->white_space == WS_BREAK_SPACES);
        if (c->anon == 2 && c->kind == BX_BLOCK && !ws_pre && only_blank_text_box(c)) {
          if (prev) prev->next = nx; else b->first = nx;
          if (b->last == c) b->last = prev;
          c->next = NULL;
          box_free(c);
        } else prev = c;
        c = nx;
      }
    }
  }
  /* flex and grid containers: each in-flow child is an item; text runs become anonymous items */
  if (b->display == D_FLEX || b->display == D_INLINE_FLEX || b->display == D_GRID || b->display == D_INLINE_GRID) {
    wbox *list = b->first;
    b->first = b->last = NULL;
    wbox *anon = NULL;
    while (list) {
      wbox *c = list; list = list->next; c->next = NULL;
      if (c->kind == BX_TEXT || c->kind == BX_INLINE || c->kind == BX_BR) {
        int blank = 1;
        if (c->kind == BX_TEXT) for (int i = 0; i < c->tlen; i++) if (!(c->text[i] == ' ' || c->text[i] == '\n' || c->text[i] == '\t' || c->text[i] == '\r')) blank = 0;
        if (c->kind != BX_TEXT) blank = 0;
        if (blank && !anon) { box_free(c); continue; }
        if (!anon) { anon = box_new(BX_BLOCK, NULL, anon_style(b->st, D_BLOCK)); anon->anon = 2; box_add(b, anon); }
        box_add(anon, c);
      } else {
        anon = NULL;
        if (!out_of_flow(c)) c->inline_level = 0;   /* blockified */
        box_add(b, c);
      }
    }
  }
  for (wbox *c = b->first; c; c = c->next) fix_children(c);
}

/* ------------------------------------------------------------------ floats */
typedef struct { float x, y, w, h; int side; } frect;
struct fctx { frect *f; int n, cap; };
static void fc_free(fctx *fc) { free(fc->f); fc->f = NULL; fc->n = fc->cap = 0; }
/* The free band [*l, *r) at heights y..y+h, given the container's [x0, x1). */
static void fc_band(const fctx *fc, float y, float h, float x0, float x1, float *l, float *r) {
  *l = x0; *r = x1;
  if (!fc) return;
  for (int i = 0; i < fc->n; i++) {
    const frect *f = &fc->f[i];
    if (f->y + f->h <= y || f->y >= y + (h > 0 ? h : 0.01f)) continue;
    if (f->side == FL_LEFT && f->x + f->w > *l) *l = f->x + f->w;
    if (f->side == FL_RIGHT && f->x < *r) *r = f->x;
  }
}
static float fc_next_edge(const fctx *fc, float y) {   /* the lowest float bottom below y, to retry at */
  float best = -1;
  for (int i = 0; fc && i < fc->n; i++) { float b = fc->f[i].y + fc->f[i].h; if (b > y && (best < 0 || b < best)) best = b; }
  return best;
}
static float fc_clear(const fctx *fc, int side, float y) {
  for (int i = 0; fc && i < fc->n; i++) {
    const frect *f = &fc->f[i];
    if (side == 3 || side == f->side) y = maxf(y, f->y + f->h);
  }
  return y;
}
static float fc_bottom(const fctx *fc) { float y = 0; for (int i = 0; fc && i < fc->n; i++) y = maxf(y, fc->f[i].y + fc->f[i].h); return y; }
static void fc_add(fctx *fc, float x, float y, float w, float h, int side) {
  if (fc->n == fc->cap) { fc->cap = fc->cap ? fc->cap * 2 : 8; fc->f = realloc(fc->f, sizeof *fc->f * (size_t)fc->cap); }
  frect r = {x, y, w, h, side};
  fc->f[fc->n++] = r;
}

/* --------------------------------------------------------- box dimensions */
static void resolve_frame(wbox *b, float cbw) {
  wstyle *s = b->st;
  for (int k = 0; k < 4; k++) {
    b->b[k] = s->bwidth[k];
    b->p[k] = res(s->padding[k], cbw);
    if (b->p[k] < 0) b->p[k] = 0;
    b->m[k] = s->margin[k].kind == L_AUTO ? 0 : res(s->margin[k], cbw);
  }
}
/* The used border-box width for a length (honours box-sizing). */
static float border_box_w(const wbox *b, float specified) { return b->st->box_sizing ? maxf(specified, hframe(b)) : specified + hframe(b); }
static float border_box_h(const wbox *b, float specified) { return b->st->box_sizing ? maxf(specified, vframe(b)) : specified + vframe(b); }
static float clamp_w(const wbox *b, float w, float cbw) {
  const wstyle *s = b->st;
  if (s->max_width.kind == L_LEN) w = minf(w, border_box_w(b, res(s->max_width, cbw)));
  if (s->min_width.kind == L_LEN) w = maxf(w, border_box_w(b, res(s->min_width, cbw)));
  return maxf(w, hframe(b));
}
static float clamp_h(const wbox *b, float h, float cbh) {
  const wstyle *s = b->st;
  if (s->max_height.kind == L_LEN && definite(s->max_height, cbh)) h = minf(h, border_box_h(b, res(s->max_height, cbh)));
  if (s->min_height.kind == L_LEN && definite(s->min_height, cbh)) h = maxf(h, border_box_h(b, res(s->min_height, cbh)));
  return maxf(h, vframe(b));
}
static int is_bfc_root(const wbox *b) {
  const wstyle *s = b->st;
  return b->is_float || b->inline_level || out_of_flow(b) || b->display == D_FLOW_ROOT || b->display == D_TABLE_CELL ||
         b->display == D_FLEX || b->display == D_GRID || b->display == D_TABLE || b->display == D_TABLE_CAPTION ||
         s->overflow_x != OV_VISIBLE || s->overflow_y != OV_VISIBLE || !b->parent || !b->parent->parent || b->kind == BX_REPLACED ||
         (b->parent && (b->parent->display == D_FLEX || b->parent->display == D_INLINE_FLEX || b->parent->display == D_GRID || b->parent->display == D_INLINE_GRID));
}

/* ---------------------------------------------------------- replaced boxes */
static void replaced_size(lctx *C, wbox *b, float cbw, float cbh, float *w, float *h) {
  wnode *n = b->node;
  wstyle *s = b->st;
  float iw = 0, ih = 0;
  if (n && n->tag == A_img) { const char *a = dom_attr(n, A_width), *c = dom_attr(n, A_height); iw = a ? (float)atof(a) : 0; ih = c ? (float)atof(c) : 0; if (b->img) { iw = iw ? iw : (float)b->iw; ih = ih ? ih : (float)b->ih; } }
  else if (n && (n->tag == A_canvas || n->tag == A_video)) { iw = 300; ih = 150; }
  else if (n && n->tag == A_svg) { const char *a = dom_attr(n, A_width), *c = dom_attr(n, A_height); iw = a ? (float)atof(a) : 300; ih = c ? (float)atof(c) : 150; }
  else if (n && (n->tag == A_iframe || n->tag == A_embed || n->tag == A_object)) { iw = 300; ih = 150; }
  else if (n && n->tag == A_select) {
    wfont *f = font_get(s->font_family, s->font_weight, s->font_italic, s->font_size);
    float mw = 0;
    for (wnode *o = n->first; o; o = o->next) if (o->type == N_ELEM && o->tag == A_option) { wbuf t = {0}; dom_text_content(o, &t); mw = maxf(mw, font_width(f, t.p ? t.p : "", t.len, 0, 0)); wbuf_free(&t); }
    iw = mw + 24 + b->p[1] + b->p[3]; ih = (f ? f->ascent + f->descent : s->font_size) + 2;
    iw -= b->p[1] + b->p[3];
  } else if (n && n->tag == A_input) {
    wfont *f = font_get(s->font_family, s->font_weight, s->font_italic, s->font_size);
    iw = 150; ih = f ? f->ascent + f->descent + 1 : s->font_size * 1.2f;
  } else if (n && n->tag == A_textarea) { iw = 182; ih = 36; }
  else if (n && (n->tag == A_progress || n->tag == A_meter)) { iw = 160; ih = 16; }
  if (n && n->tag != A_select && n->tag != A_input) { iw *= style_zoom(); ih *= style_zoom(); }
  float ratio = iw > 0 && ih > 0 ? iw / ih : s->aspect_ratio;
  float cw_ = s->width.kind == L_LEN ? res(s->width, cbw) : -1;
  float ch_ = s->height.kind == L_LEN && definite(s->height, cbh) ? res(s->height, cbh) : -1;
  if (s->box_sizing) { if (cw_ >= 0) cw_ = maxf(0, cw_ - hframe(b)); if (ch_ >= 0) ch_ = maxf(0, ch_ - vframe(b)); }
  if (cw_ < 0 && ch_ < 0) { cw_ = iw; ch_ = ih; }
  else if (cw_ < 0) cw_ = ratio > 0 ? ch_ * ratio : iw;
  else if (ch_ < 0) ch_ = ratio > 0 ? cw_ / ratio : ih;
  /* max-width: 100% on images scales them down, keeping the ratio */
  if (s->max_width.kind == L_LEN) { float mw = res(s->max_width, cbw); if (s->box_sizing) mw -= hframe(b); if (cw_ > mw) { if (ratio > 0 && s->height.kind != L_LEN) ch_ = mw / ratio; cw_ = mw; } }
  if (s->min_width.kind == L_LEN) cw_ = maxf(cw_, res(s->min_width, cbw));
  if (s->max_height.kind == L_LEN && definite(s->max_height, cbh)) { float mh = res(s->max_height, cbh); if (ch_ > mh) { if (ratio > 0 && s->width.kind != L_LEN) cw_ = mh * ratio; ch_ = mh; } }
  (void)C;
  *w = maxf(cw_, 0); *h = maxf(ch_, 0);
}
static void layout_replaced(lctx *C, wbox *b, float x, float y, float cbw, float cbh) {
  resolve_frame(b, cbw);
  float w, h;
  replaced_size(C, b, cbw, cbh, &w, &h);
  b->x = x + b->m[3]; b->y = y + b->m[0];
  b->w = w + hframe(b); b->h = h + vframe(b);
  if (b->st->margin[1].kind == L_AUTO && b->st->margin[3].kind == L_AUTO && !b->inline_level) {
    float free_ = cbw - b->w; if (free_ > 0) { b->m[3] = b->m[1] = free_ / 2; b->x = x + b->m[3]; }
  }
  b->baseline = b->h;
}

/* ---------------------------------------------------------- inline layout */
enum { IT_TEXT = 1, IT_SPACE, IT_ATOMIC, IT_OPEN, IT_CLOSE, IT_BREAK, IT_FLOAT };
typedef struct {
  int kind;
  wbox *box;                 /* text box, inline box, atomic box */
  const char *s; int n;
  float w;                   /* advance */
  wfont *font;
  float asc, desc;           /* half-leading extents above and below the baseline */
  float shift;               /* vertical-align shift (positive is up) */
  int va;
} item;
typedef struct {
  lctx *C;
  wbox *blk;                 /* the block container that owns the lines */
  fctx *fc;
  float x0, x1;              /* content box edges */
  float y;                   /* current line top */
  float strut_asc, strut_desc;
  item *it; int n, cap;      /* the current line */
  float used;                /* width of the line so far */
  int last_space;            /* the previous character was a collapsible space */
  int ws;                    /* white-space of the text being added */
  float line_l, line_r;      /* the band of the current line, after floats */
  int first_line;
  float indent;
  wbox **open; int nopen, copen; /* inline boxes open at the end of the line (they continue) */
  float max_used;
  int lines;
  float last_baseline, first_baseline;
} inl;

static void font_extents(const wstyle *s, wfont *f, float *asc, float *desc) {
  float A = f ? f->ascent : s->font_size * 0.8f, D = f ? f->descent : s->font_size * 0.2f;
  float lh;
  if (s->line_height > 0) lh = s->line_height;
  else if (s->line_height < 0) lh = -s->line_height * s->font_size;
  else lh = f ? A + D + f->line_gap : s->font_size * 1.15f;
  float half = (lh - (A + D)) / 2;
  *asc = A + half; *desc = D + half;
}
static wfont *style_font(const wstyle *s) { return font_for((wstyle *)s); }
static void inl_push(inl *I, item it) {
  if (I->n == I->cap) { I->cap = I->cap ? I->cap * 2 : 64; I->it = realloc(I->it, sizeof *I->it * (size_t)I->cap); }
  I->it[I->n++] = it;
}
static void add_frag(wbox *blk, wfrag f) {
  if (blk->nfrags == blk->cfrags) {
    int nc = blk->cfrags ? blk->cfrags * 2 : 2;   /* most blocks hold one or two fragments: 16 wasted 2.8 MB on a 6,000-element page */
    blk->frags = agrow(blk->frags, sizeof *blk->frags * (size_t)blk->cfrags, sizeof *blk->frags * (size_t)nc);
    blk->cfrags = nc;
  }
  blk->frags[blk->nfrags++] = f;
}
static void line_band(inl *I) {
  float h = I->strut_asc + I->strut_desc;
  fc_band(I->fc, I->y, h, I->x0, I->x1, &I->line_l, &I->line_r);
  /* no room at all next to floats: go below them */
  int guard = 0;
  while (I->line_r - I->line_l < 1 && guard++ < 64) {
    float ny = fc_next_edge(I->fc, I->y);
    if (ny < 0) break;
    I->y = ny;
    fc_band(I->fc, I->y, h, I->x0, I->x1, &I->line_l, &I->line_r);
  }
}
static float avail(inl *I) { return I->line_r - I->line_l - (I->first_line ? I->indent : 0); }

static int va_of(const wstyle *s) { return s->vertical_align; }
static float va_shift(const wstyle *s, const wstyle *parent, float asc, float desc) {
  float pfs = parent ? parent->font_size : s->font_size;
  switch (s->vertical_align) {
  case VA_SUB: return -pfs * 0.25f;
  case VA_SUPER: return pfs * 0.4f;
  case VA_MIDDLE: return pfs * 0.25f - (asc - desc) / 2;
  case VA_LEN: return wl_resolve(s->vertical_len, s->line_height > 0 ? s->line_height : s->font_size * 1.2f);
  case VA_TEXT_TOP: return 0;
  }
  return 0;
}

/* Finish the current line: place everything, emit fragments. */
static void finish_line(inl *I, int last) {
  /* trailing collapsible spaces do not count */
  while (I->n && I->it[I->n - 1].kind == IT_SPACE && I->ws != WS_PRE && I->ws != WS_BREAK_SPACES) { I->used -= I->it[I->n - 1].w; I->n--; }
  int has_content = 0;
  for (int i = 0; i < I->n; i++) if (I->it[i].kind != IT_OPEN && I->it[i].kind != IT_CLOSE) has_content = 1;
  if (!has_content && !I->nopen) {
    /* an empty line (only open/close markers): still emit inline box frags so
     * empty spans with padding show, but take no height */
    I->n = 0; I->used = 0;
    return;
  }
  if (!has_content) {
    int boxes = 0;
    for (int i = 0; i < I->n; i++) if (I->it[i].kind == IT_OPEN) boxes = 1;
    if (!boxes) { I->n = 0; I->used = 0; return; }
  }
  /* baseline: the largest ascent, the strut included */
  float asc = I->strut_asc, desc = I->strut_desc;
  float top_extra = 0, bottom_extra = 0;
  for (int i = 0; i < I->n; i++) {
    item *it = &I->it[i];
    if (it->kind == IT_SPACE || it->kind == IT_CLOSE || it->kind == IT_FLOAT) continue;
    if (it->va == VA_TOP) { top_extra = maxf(top_extra, it->asc + it->desc); continue; }
    if (it->va == VA_BOTTOM) { bottom_extra = maxf(bottom_extra, it->asc + it->desc); continue; }
    asc = maxf(asc, it->asc + it->shift);
    desc = maxf(desc, it->desc - it->shift);
  }
  float lh = asc + desc;
  if (top_extra > lh) desc += top_extra - lh;
  if (bottom_extra > asc + desc) asc += bottom_extra - (asc + desc);
  lh = asc + desc;
  float baseline = I->y + asc;
  /* horizontal alignment */
  float room = avail(I);
  int ta = I->blk->st->text_align;
  float off = 0, extra_per_space = 0;
  int spaces = 0;
  for (int i = 0; i < I->n; i++) if (I->it[i].kind == IT_SPACE) spaces++;
  if (ta == TA_RIGHT || ta == TA_END) off = room - I->used;
  else if (ta == TA_CENTER) off = (room - I->used) / 2;
  else if (ta == TA_JUSTIFY && !last && spaces && room > I->used) extra_per_space = (room - I->used) / spaces;
  if (off < 0) off = 0;
  float x = I->line_l + (I->first_line ? I->indent : 0) + off;
  /* inline boxes open at the start of this line continue from the last one */
  typedef struct { wbox *b; float x0; int first; } openb;
  openb ob[64]; int nob = 0;
  for (int k = 0; k < I->nopen && nob < 64; k++) { ob[nob].b = I->open[k]; ob[nob].x0 = x; ob[nob].first = 0; nob++; }
  for (int i = 0; i < I->n; i++) {
    item *it = &I->it[i];
    switch (it->kind) {
    case IT_TEXT: {
      /* join with the previous word when they came from the same text with one space between */
      wfrag *pf = I->blk->nfrags ? &I->blk->frags[I->blk->nfrags - 1] : NULL;
      if (pf && pf->kind == FR_TEXT && pf->box == it->box && pf->font == it->font && pf->baseline == baseline - it->shift &&
          extra_per_space == 0 && pf->s + pf->n + 1 == it->s && pf->s[pf->n] == ' ' && i > 0 && I->it[i - 1].kind == IT_SPACE && I->it[i - 1].box == it->box) {
        pf->n += 1 + it->n;
        pf->w = x + it->w - pf->x;
        x += it->w;
        break;
      }
      if (pf && pf->kind == FR_TEXT && pf->box == it->box && pf->font == it->font && pf->baseline == baseline - it->shift && pf->s + pf->n == it->s && fabsf(pf->x + pf->w - x) < 0.01f) {
        pf->n += it->n; pf->w += it->w; x += it->w; break;   /* a word split after a hyphen */
      }
      wfrag f = {0};
      f.kind = FR_TEXT; f.x = x; f.y = I->y; f.w = it->w; f.h = lh; f.baseline = baseline - it->shift;
      f.s = it->s; f.n = it->n; f.font = it->font; f.box = it->box;
      add_frag(I->blk, f);
      x += it->w;
      break;
    }
    case IT_SPACE: x += it->w + extra_per_space; break;
    case IT_ATOMIC: {
      wbox *a = it->box;
      float ty;
      if (it->va == VA_TOP) ty = I->y + a->m[0];
      else if (it->va == VA_BOTTOM) ty = I->y + lh - a->h - a->m[2];
      else if (it->va == VA_MIDDLE) ty = baseline - it->shift - (it->asc - it->desc) / 2 - a->h / 2 + (it->asc - it->desc) / 2 - (I->blk->st->font_size * 0.25f) + (a->h / 2) - a->h / 2;
      else ty = baseline - it->shift - a->baseline;
      shift_box(a, x + a->m[3] - a->x, ty - a->y);
      x += it->w;
      break;
    }
    case IT_OPEN:
      if (nob < 64) { ob[nob].b = it->box; ob[nob].x0 = x; ob[nob].first = 1; nob++; }
      x += it->w;
      break;
    case IT_CLOSE:
      x += it->w;
      for (int k = nob - 1; k >= 0; k--) if (ob[k].b == it->box) {
        wbox *b = ob[k].b;
        wfont *f = style_font(b->st);
        float A = f ? f->ascent : b->st->font_size * 0.8f, D = f ? f->descent : b->st->font_size * 0.2f;
        float sh = va_shift(b->st, b->parent ? b->parent->st : NULL, A, D);
        wfrag fr = {0};
        fr.kind = FR_INLINE_BOX; fr.first = (unsigned char)ob[k].first; fr.last = 1;
        fr.x = ob[k].x0 + (ob[k].first ? b->m[3] : 0);
        fr.w = x - (ob[k].first ? b->m[3] : 0) - b->m[1] - fr.x;
        fr.y = baseline - sh - A - b->p[0] - b->b[0];
        fr.h = A + D + b->p[0] + b->p[2] + b->b[0] + b->b[2];
        fr.box = b;
        add_frag(I->blk, fr);
        memmove(ob + k, ob + k + 1, sizeof *ob * (size_t)(nob - k - 1));
        nob--;
        break;
      }
      break;
    }
  }
  /* boxes still open continue on the next line */
  I->nopen = 0;
  for (int k = 0; k < nob; k++) {
    wbox *b = ob[k].b;
    wfont *f = style_font(b->st);
    float A = f ? f->ascent : b->st->font_size * 0.8f, D = f ? f->descent : b->st->font_size * 0.2f;
    float sh = va_shift(b->st, b->parent ? b->parent->st : NULL, A, D);
    wfrag fr = {0};
    fr.kind = FR_INLINE_BOX; fr.first = (unsigned char)ob[k].first; fr.last = 0;
    fr.x = ob[k].x0 + (ob[k].first ? b->m[3] : 0);
    fr.w = x - fr.x;
    fr.y = baseline - sh - A - b->p[0] - b->b[0];
    fr.h = A + D + b->p[0] + b->p[2] + b->b[0] + b->b[2];
    fr.box = b;
    if (fr.w > 0) add_frag(I->blk, fr);
    if (I->nopen == I->copen) { I->copen = I->copen ? I->copen * 2 : 8; I->open = realloc(I->open, sizeof *I->open * (size_t)I->copen); }
    I->open[I->nopen++] = b;
  }
  I->max_used = maxf(I->max_used, I->used + (I->first_line ? I->indent : 0));
  if (!I->lines) I->first_baseline = baseline;
  I->last_baseline = baseline;
  I->lines++;
  I->y += lh;
  I->n = 0;
  I->used = 0;
  I->first_line = 0;
  I->last_space = 1;
  line_band(I);
}

static void place_float(lctx *C, wbox *b, fctx *fc, float x0, float x1, float y, float cbh);
static void layout_atomic(lctx *C, wbox *b, float cbw, float cbh);

static void add_word(inl *I, wbox *tb, const char *s, int n, wfont *f, float asc, float desc, float shift, int va) {
  const wstyle *st = tb->st;
  float w = font_width(f, s, n, st->letter_spacing, st->word_spacing);
  if (I->used + w > avail(I) + 0.01f && I->n) {
    int content = 0;
    for (int i = 0; i < I->n; i++) if (I->it[i].kind != IT_OPEN && I->it[i].kind != IT_CLOSE && I->it[i].kind != IT_SPACE) content = 1;
    if (content) finish_line(I, 0);
  }
  /* a word longer than the line, where breaking anywhere is allowed */
  if (w > avail(I) + 0.01f && (st->word_break == 1 || st->word_break == 2) && n > 1) {
    const char *p = s, *e = s + n;
    while (p < e) {
      const char *q = p;
      float acc = 0;
      while (q < e) {
        const char *r = q;
        wutf8_next(&r, e);
        float cw_ = font_width(f, q, (int)(r - q), st->letter_spacing, 0);
        if (acc + cw_ > avail(I) - I->used && q > p) break;
        acc += cw_;
        q = r;
      }
      item it = { IT_TEXT, tb, p, (int)(q - p), acc, f, asc, desc, shift, va };
      inl_push(I, it);
      I->used += acc;
      p = q;
      if (p < e) finish_line(I, 0);
    }
    I->last_space = 0;
    return;
  }
  item it = { IT_TEXT, tb, s, n, w, f, asc, desc, shift, va };
  inl_push(I, it);
  I->used += w;
  I->last_space = 0;
}
static void flow_text(inl *I, wbox *tb) {
  const wstyle *st = tb->st;
  wfont *f = style_font(st);
  float asc, desc;
  font_extents(st, f, &asc, &desc);
  /* the vertical-align shifts of the inline boxes the text sits in (sub, super, lengths) */
  int va = VA_BASELINE;
  float shift = 0;
  for (const wbox *a = tb->parent; a && a->kind == BX_INLINE; a = a->parent) {
    int v = a->st->vertical_align;
    if (v == VA_SUB || v == VA_SUPER || v == VA_LEN || v == VA_MIDDLE) {
      wfont *af = style_font(a->st);
      float A = af ? af->ascent : a->st->font_size * 0.8f, D = af ? af->descent : a->st->font_size * 0.2f;
      shift += va_shift(a->st, a->parent ? a->parent->st : NULL, A, D);
    }
  }
  int ws = st->white_space;
  I->ws = ws;
  int collapse = ws == WS_NORMAL || ws == WS_NOWRAP || ws == WS_PRE_LINE;
  int wrap = ws != WS_NOWRAP && ws != WS_PRE;
  float space_w = font_width(f, " ", 1, st->letter_spacing, st->word_spacing);
  const char *p = tb->text, *e = tb->text + tb->tlen;
  while (p < e) {
    char c = *p;
    if (c == '\n' && !collapse) { finish_line(I, 1); p++; continue; }
    if (c == '\n' && ws == WS_PRE_LINE) { finish_line(I, 1); p++; continue; }
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f') {
      if (collapse) {
        while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\f' || (*p == '\n' && ws != WS_PRE_LINE))) p++;
        if (I->last_space) continue;
        if (I->used == 0 && !I->n) { I->last_space = 1; continue; }   /* no space at the start of a line */
        item it = { IT_SPACE, tb, " ", 1, space_w, f, asc, desc, shift, va };
        if (wrap && I->used + space_w > avail(I) + 0.01f) { finish_line(I, 0); continue; }
        inl_push(I, it);
        I->used += space_w;
        I->last_space = 1;
        continue;
      }
      /* preserved white space: tabs to 8 spaces */
      float w = c == '\t' ? space_w * 8 : space_w;
      if (c == '\r' || c == '\f') { p++; continue; }
      if (wrap && I->used + w > avail(I) + 0.01f && I->n) finish_line(I, 0);
      item it = { IT_SPACE, tb, " ", 1, w, f, asc, desc, shift, va };
      inl_push(I, it);
      I->used += w;
      p++;
      continue;
    }
    /* a word: up to the next space (or a break after a hyphen) */
    const char *s = p;
    while (p < e && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != '\f') {
      p++;
      if (wrap && p[-1] == '-' && p < e && p - s > 2 && *p != ' ') break;
    }
    if (!wrap) {
      item it = { IT_TEXT, tb, s, (int)(p - s), font_width(f, s, (int)(p - s), st->letter_spacing, st->word_spacing), f, asc, desc, shift, va };
      inl_push(I, it);
      I->used += it.w;
      I->last_space = 0;
    } else add_word(I, tb, s, (int)(p - s), f, asc, desc, shift, va);
  }
}
static void flow(inl *I, wbox *b);
static void flow_children(inl *I, wbox *b) { for (wbox *c = b->first; c; c = c->next) flow(I, c); }
static void flow(inl *I, wbox *b) {
  lctx *C = I->C;
  if (b->kind == BX_TEXT) { flow_text(I, b); return; }
  if (b->kind == BX_BR) {
    /* a line break: the line takes at least the strut height */
    wfont *f = style_font(b->st);
    float a, d;
    font_extents(b->st, f, &a, &d);
    item it = { IT_TEXT, b, "", 0, 0, f, a, d, 0, VA_BASELINE };
    inl_push(I, it);
    finish_line(I, 1);
    return;
  }
  if (out_of_flow(b)) {
    if (b->is_float) {
      float x0 = I->x0, x1 = I->x1;
      layout_atomic(C, b, x1 - x0, -1);
      float w = b->w + b->m[1] + b->m[3];
      /* place it on this line when it fits, else below the line */
      float y = I->y;
      if (I->used + w > avail(I) && I->n) y = I->y + I->strut_asc + I->strut_desc;
      place_float(C, b, I->fc, x0, x1, y, -1);
      line_band(I);
    } else {
      b->static_x = I->line_l + I->used; b->static_y = I->y;
      if (C->nabs == C->cabs) { C->cabs = C->cabs ? C->cabs * 2 : 16; C->abs = realloc(C->abs, sizeof *C->abs * (size_t)C->cabs); }
      C->abs[C->nabs++] = b;
    }
    return;
  }
  if (b->kind == BX_INLINE) {
    resolve_frame(b, I->x1 - I->x0);
    wfont *f = style_font(b->st);
    float a, d;
    font_extents(b->st, f, &a, &d);
    float lw = b->m[3] + b->b[3] + b->p[3];
    if (I->used + lw > avail(I) && I->n) finish_line(I, 0);
    item op = { IT_OPEN, b, NULL, 0, lw, f, a, d, va_shift(b->st, b->parent ? b->parent->st : NULL, a, d), va_of(b->st) };
    if (b->st->vertical_align == VA_TOP || b->st->vertical_align == VA_BOTTOM) op.va = VA_BASELINE;
    inl_push(I, op);
    I->used += lw;
    if (lw > 0) I->last_space = 0;
    flow_children(I, b);
    float rw = b->m[1] + b->b[1] + b->p[1];
    item cl = { IT_CLOSE, b, NULL, 0, rw, f, a, d, 0, VA_BASELINE };
    inl_push(I, cl);
    I->used += rw;
    if (rw > 0) I->last_space = 0;
    return;
  }
  /* atomic inline: inline-block, inline-table, inline-flex, replaced */
  layout_atomic(C, b, I->x1 - I->x0, -1);
  float w = b->w + b->m[1] + b->m[3];
  if (I->used + w > avail(I) + 0.01f && I->n) finish_line(I, 0);
  float asc = b->baseline + b->m[0], desc = b->h - b->baseline + b->m[2];
  item it = { IT_ATOMIC, b, NULL, 0, w, NULL, asc, desc, 0, va_of(b->st) };
  it.shift = b->st->vertical_align == VA_MIDDLE ? 0 : va_shift(b->st, b->parent ? b->parent->st : NULL, asc, desc);
  if (b->st->vertical_align == VA_MIDDLE) {
    /* middle: the box's middle on the parent's baseline plus half an x-height */
    float xh = (b->parent ? b->parent->st->font_size : 16) * 0.25f;
    float mid = (b->h + b->m[0] + b->m[2]) / 2;
    it.asc = mid + xh; it.desc = mid - xh;
    b->baseline = b->h / 2 + xh;
    it.va = VA_BASELINE;
  }
  inl_push(I, it);
  I->used += w;
  I->last_space = 0;
}

/* Lay out the inline content of block b, starting at y. Returns the height used. */
/* The line-building arrays, one pair per nesting depth (an inline-block
 * lays out its own lines while its parent's line is half built), kept from
 * one block to the next. */
#define MAX_INL_DEPTH 48
static item *inl_items[MAX_INL_DEPTH]; static int inl_items_cap[MAX_INL_DEPTH];
static wbox **inl_open[MAX_INL_DEPTH]; static int inl_open_cap[MAX_INL_DEPTH];
static int inl_depth;
static float layout_inline_content(lctx *C, wbox *b, float y, fctx *fc) {
  inl I;
  memset(&I, 0, sizeof I);
  int depth = inl_depth++;
  if (depth < MAX_INL_DEPTH) { I.it = inl_items[depth]; I.cap = inl_items_cap[depth]; I.open = inl_open[depth]; I.copen = inl_open_cap[depth]; }
  I.C = C; I.blk = b; I.fc = fc;
  I.x0 = cx(b); I.x1 = cx(b) + cw(b);
  I.y = y;
  wfont *f = style_font(b->st);
  font_extents(b->st, f, &I.strut_asc, &I.strut_desc);
  I.first_line = 1;
  I.indent = res(b->st->text_indent, cw(b));
  I.last_space = 1;
  b->nfrags = 0;
  line_band(&I);
  /* the list marker of an outside list item goes on the first line */
  flow_children(&I, b);
  finish_line(&I, 1);
  inl_depth--;
  if (depth < MAX_INL_DEPTH) { inl_items[depth] = I.it; inl_items_cap[depth] = I.cap; inl_open[depth] = I.open; inl_open_cap[depth] = I.copen; }
  else { free(I.it); free(I.open); }
  b->baseline = I.lines ? I.first_baseline - b->y : 0;
  b->max_content = maxf(b->max_content, I.max_used);
  return I.y - y;
}

/* ---------------------------------------------------------- block layout */
static int has_inline_children(const wbox *b) {
  for (const wbox *c = b->first; c; c = c->next) if (!out_of_flow(c)) return c->inline_level;
  for (const wbox *c = b->first; c; c = c->next) if (c->inline_level) return 1;
  return 0;
}
static int only_blank_text(const wbox *b) {
  for (const wbox *c = b->first; c; c = c->next) {
    if (c->kind != BX_TEXT) return 0;
    for (int i = 0; i < c->tlen; i++) { char ch_ = c->text[i]; if (!(ch_ == ' ' || ch_ == '\n' || ch_ == '\t' || ch_ == '\r')) return 0; }
  }
  return 1;
}
/* The top margin of b after collapsing with its first in-flow child chain. */
static float top_margin_chain(const wbox *b, float cbw) {
  float m = b->st->margin[0].kind == L_AUTO ? 0 : res(b->st->margin[0], cbw);
  if (is_bfc_root(b) || b->kind != BX_BLOCK || b->st->bwidth[0] > 0 || res(b->st->padding[0], cbw) > 0) return m;
  if (b->display == D_TABLE || b->display == D_FLEX || b->display == D_GRID) return m;
  for (const wbox *c = b->first; c; c = c->next) {
    if (out_of_flow(c)) continue;
    if (c->inline_level) { if (!only_blank_text(b)) return m; continue; }
    if (c->st->clear) return m;
    return combine(m, top_margin_chain(c, cbw));
  }
  return m;
}
static void place_float(lctx *C, wbox *b, fctx *fc, float x0, float x1, float y, float cbh) {
  (void)C; (void)cbh;
  float w = b->w + b->m[1] + b->m[3], h = b->h + b->m[0] + b->m[2];
  int side = b->st->float_;
  if (b->st->clear) y = fc_clear(fc, b->st->clear == 3 ? 3 : b->st->clear, y);
  for (int guard = 0; guard < 256; guard++) {
    float l, r;
    fc_band(fc, y, h, x0, x1, &l, &r);
    if (r - l >= w - 0.01f || (l == x0 && r == x1)) {
      float fx = side == FL_LEFT ? l : r - w;
      shift_box(b, fx + b->m[3] - b->x, y + b->m[0] - b->y);
      fc_add(fc, fx, y, w, h, side);
      return;
    }
    float ny = fc_next_edge(fc, y);
    if (ny < 0) break;
    y = ny;
  }
  float fx = side == FL_LEFT ? x0 : x1 - w;
  shift_box(b, fx + b->m[3] - b->x, y + b->m[0] - b->y);
  fc_add(fc, fx, y, w, h, side);
}
static void layout_list_marker(wbox *b);
static void layout_table(lctx *C, wbox *b, float x, float y, float cbw, float cbh);
static void layout_flex(lctx *C, wbox *b, float cbh);
static void layout_grid(lctx *C, wbox *b, float cbh);

/* Block-level children stacked vertically. Returns the content height. */
static float layout_block_children(lctx *C, wbox *b, float y0, fctx *fc, int collapse_top, float *last_mb, int collapse_bottom) {
  float y = y0;
  float prev_mb = 0;
  int first = 1;
  float cbh = b->st->height.kind == L_LEN ? ch(b) : -1;
  for (wbox *c = b->first; c; c = c->next) {
    if (c->is_float) {
      layout_atomic(C, c, cw(b), cbh);
      place_float(C, c, fc, cx(b), cx(b) + cw(b), y + prev_mb, cbh);
      continue;
    }
    if (out_of_flow(c)) {
      c->static_x = cx(b); c->static_y = y + prev_mb;
      if (C->nabs == C->cabs) { C->cabs = C->cabs ? C->cabs * 2 : 16; C->abs = realloc(C->abs, sizeof *C->abs * (size_t)C->cabs); }
      C->abs[C->nabs++] = c;
      continue;
    }
    if (c->kind == BX_BLOCK && c->anon && only_blank_text(c) && !c->first) continue;
    float mt = top_margin_chain(c, cw(b));
    float gap;
    if (first && collapse_top) gap = 0;   /* absorbed into b's own top margin */
    else gap = combine(prev_mb, mt);
    float cy0 = y + (first && collapse_top ? 0 : gap);
    if (c->st->clear && fc) {
      float cl = fc_clear(fc, c->st->clear, cy0);
      if (cl > cy0) cy0 = cl;
    }
    /* a box that starts a new formatting context does not overlap floats:
     * it goes beside them, in the free band (or below, if it does not fit) */
    float bx = cx(b), bw = cw(b);
    if (fc && fc->n && is_bfc_root(c) && c->kind != BX_REPLACED) {
      for (int guard = 0; guard < 64; guard++) {
        float l, r;
        fc_band(fc, cy0, 1, cx(b), cx(b) + cw(b), &l, &r);
        float need = 0;
        if (c->st->width.kind == L_LEN) { resolve_frame(c, cw(b)); need = border_box_w(c, res(c->st->width, cw(b))) + c->m[1] + c->m[3]; }
        if (r - l >= need || (l == cx(b) && r == cx(b) + cw(b))) { bx = l; bw = r - l; break; }
        float ny = fc_next_edge(fc, cy0);
        if (ny < 0) break;
        cy0 = ny;
      }
    }
    /* layout_box puts the border box at y + margin-top; pass y so that the
     * collapsed margin lands where computed above */
    layout_box(C, c, bx, cy0 - mt, bw, cbh, fc);
    /* the child's own top margin was resolved inside; re-place to our collapsed position */
    float want_y = cy0;
    if (c->y != want_y) shift_box(c, 0, want_y - c->y);
    y = c->y + c->h;
    prev_mb = c->m[2];
    /* bottom margin collapsing through the child's last child */
    first = 0;
  }
  if (collapse_bottom) { *last_mb = prev_mb; return y - y0; }
  *last_mb = 0;
  return y + prev_mb - y0;
}

static void layout_flow(lctx *C, wbox *b, float x, float y, float cbw, float cbh, fctx *outer, int shrink) {
  wstyle *s = b->st;
  resolve_frame(b, cbw);
  /* width */
  float w;
  int auto_w = s->width.kind != L_LEN;
  if (!auto_w) w = border_box_w(b, res(s->width, cbw));
  else if (shrink) {
    float mn, mx;
    intrinsic(C, b, &mn, &mx);
    float av = cbw - b->m[1] - b->m[3];
    w = minf(maxf(mn, av), mx);
  } else w = cbw - b->m[1] - b->m[3];
  w = clamp_w(b, w, cbw);
  /* auto margins center a block with a width */
  if (!shrink && !b->inline_level) {
    float free_ = cbw - w - b->m[1] - b->m[3];
    int la = s->margin[3].kind == L_AUTO, ra = s->margin[1].kind == L_AUTO;
    if (la && ra) { if (free_ > 0) b->m[3] = b->m[1] = free_ / 2; }
    else if (la) { if (free_ > 0) b->m[3] = free_; }
    else if (ra) b->m[1] = maxf(free_, 0) + b->m[1];
  }
  b->w = w;
  b->x = x + b->m[3];
  /* collapsing with the first child: our margin becomes the collapsed one */
  int bfc = is_bfc_root(b);
  int collapse_top = !bfc && b->kind == BX_BLOCK && s->bwidth[0] == 0 && b->p[0] == 0 && b->display != D_TABLE && !has_inline_children(b);
  if (collapse_top) b->m[0] = top_margin_chain(b, cbw);
  b->y = y + b->m[0];
  fctx own = {0};
  fctx *fc = bfc ? &own : outer;
  float content_top = cy(b);
  float hgt;
  int auto_h = !(s->height.kind == L_LEN && definite(s->height, cbh) && (s->height.pct == 0 || cbh >= 0));
  int collapse_bottom = !bfc && auto_h && s->bwidth[2] == 0 && b->p[2] == 0 && b->kind == BX_BLOCK && !has_inline_children(b);
  float last_mb = 0;
  b->h = vframe(b);   /* so that ch(b) is sane while children lay out */
  if (!auto_h) b->h = border_box_h(b, res(s->height, cbh));
  if (b->display == D_LIST_ITEM) layout_list_marker(b);
  if (has_inline_children(b)) hgt = layout_inline_content(C, b, content_top, fc);
  else hgt = layout_block_children(C, b, content_top, fc, collapse_top, &last_mb, collapse_bottom);
  if (bfc) hgt = maxf(hgt, fc_bottom(fc) - content_top);   /* a BFC root contains its floats */
  if (auto_h) b->h = hgt + vframe(b);
  else b->h = border_box_h(b, res(s->height, cbh));
  if (s->aspect_ratio > 0 && auto_h && !auto_w) b->h = maxf(b->h, b->w / s->aspect_ratio);
  b->h = clamp_h(b, b->h, cbh);
  if (collapse_bottom) b->m[2] = combine(b->m[2], last_mb);
  if (bfc) fc_free(&own);
}

/* List markers: an anonymous inline box with the bullet or the number, at
 * the start of the content (inside) or left of it (outside, painted by
 * paint.c from the item's first line). */
static void roman(int n, int upper, wbuf *o) {
  static const int v[] = { 1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1 };
  static const char *s[] = { "m", "cm", "d", "cd", "c", "xc", "l", "xl", "x", "ix", "v", "iv", "i" };
  if (n <= 0 || n >= 4000) { wbuf_printf(o, "%d", n); return; }
  for (int i = 0; i < 13; i++) while (n >= v[i]) { for (const char *p = s[i]; *p; p++) wbuf_putc(o, upper ? *p - 32 : *p); n -= v[i]; }
}
static void marker_text(const wstyle *s, int index, wbuf *o) {
  switch (s->list_style_type) {
  case LS_DISC: wbuf_puts(o, "\xe2\x80\xa2"); return;
  case LS_CIRCLE: wbuf_puts(o, "\xe2\x97\xa6"); return;
  case LS_SQUARE: wbuf_puts(o, "\xe2\x96\xaa"); return;
  case LS_DECIMAL: wbuf_printf(o, "%d.", index); return;
  case LS_DECIMAL_ZERO: wbuf_printf(o, "%02d.", index); return;
  case LS_LOWER_ALPHA: case LS_UPPER_ALPHA: {
    char t[8]; int k = 0, n = index;
    while (n > 0 && k < 7) { n--; t[k++] = (char)((s->list_style_type == LS_LOWER_ALPHA ? 'a' : 'A') + n % 26); n /= 26; }
    while (k) wbuf_putc(o, t[--k]);
    wbuf_putc(o, '.');
    return;
  }
  case LS_LOWER_ROMAN: roman(index, 0, o); wbuf_putc(o, '.'); return;
  case LS_UPPER_ROMAN: roman(index, 1, o); wbuf_putc(o, '.'); return;
  case LS_LOWER_GREEK: wbuf_utf8(o, 0x3B1 + (unsigned)((index - 1) % 24)); wbuf_putc(o, '.'); return;
  case LS_DISCLOSURE_OPEN: wbuf_puts(o, "\xe2\x96\xbe"); return;
  case LS_DISCLOSURE_CLOSED: wbuf_puts(o, "\xe2\x96\xb8"); return;
  case LS_STRING: if (s->list_style_string) wbuf_puts(o, s->list_style_string); return;
  }
}
static void layout_list_marker(wbox *b) {
  if (b->st->list_style_type == LS_NONE) return;
  /* the ordinal: count earlier list items of the same parent; <ol start>, <li value> */
  int index = 1;
  wnode *n = b->node;
  if (n && n->parent && n->parent->type == N_ELEM) {
    wnode *list = n->parent;
    const char *st = list->tag == A_ol ? dom_attr(list, A_start) : NULL;
    int rev = list->tag == A_ol && dom_attr(list, A_reversed);
    int count = 0;
    for (wnode *c = list->first; c; c = c->next) if (c->type == N_ELEM && c->style && c->style->display == D_LIST_ITEM) count++;
    index = st ? atoi(st) : rev ? count : 1;
    for (wnode *c = list->first; c && c != n; c = c->next)
      if (c->type == N_ELEM && c->style && c->style->display == D_LIST_ITEM) {
        const char *v = dom_attr(c, A_value);
        if (v) index = atoi(v);
        index += rev ? -1 : 1;
      }
    const char *v = dom_attr(n, A_value);
    if (v) index = atoi(v);
  }
  b->list_index = index;
  if (b->st->list_style_pos == 1) {
    /* inside: a real inline box at the start of the content */
    if (b->first && b->first->anon == 3) return;
    wbuf t = {0};
    marker_text(b->st, index, &t);
    wbuf_putc(&t, ' ');
    wstyle *ms = anon_style(b->st, D_INLINE);
    wbox *m = box_new(BX_INLINE, NULL, ms);
    m->anon = 2;
    m->inline_level = 1;
    wbox *tx = box_new(BX_TEXT, NULL, ms);
    tx->inline_level = 1;
    tx->text = astrndup(t.p ? t.p : "", t.len); tx->tlen = t.len;
    wbuf_free(&t);
    box_add(m, tx);
    /* prepend */
    m->parent = b; m->next = b->first; b->first = m; if (!b->last) b->last = m;
    m->anon = 3;
  }
}

/* An atomic box (float, inline-block, replaced, table cell content ...):
 * laid out at the origin with a shrink-to-fit width, to be moved later. */
static void layout_atomic(lctx *C, wbox *b, float cbw, float cbh) {
  if (b->kind == BX_REPLACED) { layout_replaced(C, b, 0, 0, cbw, cbh); return; }
  if (b->display == D_TABLE || b->display == D_INLINE_TABLE) { layout_table(C, b, 0, 0, cbw, cbh); return; }
  if (b->display == D_FLEX || b->display == D_INLINE_FLEX || b->display == D_GRID || b->display == D_INLINE_GRID) {
    wstyle *s = b->st;
    resolve_frame(b, cbw);
    float w;
    if (s->width.kind == L_LEN) w = border_box_w(b, res(s->width, cbw));
    else { float mn, mx; intrinsic(C, b, &mn, &mx); w = minf(maxf(mn, cbw - b->m[1] - b->m[3]), mx); }
    b->w = clamp_w(b, w, cbw);
    b->x = b->m[3]; b->y = b->m[0];
    b->h = vframe(b);
    if (b->display == D_FLEX || b->display == D_INLINE_FLEX) layout_flex(C, b, cbh); else layout_grid(C, b, cbh);
    return;
  }
  layout_flow(C, b, 0, 0, cbw, cbh, NULL, 1);
  /* an inline-block's baseline is its last line's (or its bottom margin edge) */
  if (!b->nfrags && b->first) {
    float bl = -1;
    for (wbox *c = b->first; c; c = c->next) if (!out_of_flow(c) && c->baseline > 0) bl = c->y - b->y + c->baseline;
    b->baseline = bl > 0 ? bl : b->h;
  } else if (!b->nfrags) b->baseline = b->h;
  else {
    float last = b->frags[b->nfrags - 1].baseline - b->y;
    for (int i = b->nfrags - 1; i >= 0; i--) if (b->frags[i].kind == FR_TEXT) { last = b->frags[i].baseline - b->y; break; }
    b->baseline = last;
  }
  if (b->clips) b->baseline = b->h;
}

/* ------------------------------------------------------- intrinsic sizes */
static void inline_intrinsic(lctx *C, wbox *b, float *mn, float *line, float *mx, int ws_parent) {
  for (wbox *c = b->first; c; c = c->next) {
    if (c->kind == BX_TEXT) {
      wfont *f = style_font(c->st);
      int ws = c->st->white_space;
      int wrap = ws != WS_NOWRAP && ws != WS_PRE;
      const char *p = c->text, *e = c->text + c->tlen;
      float sp = font_width(f, " ", 1, c->st->letter_spacing, c->st->word_spacing);
      while (p < e) {
        if (*p == '\n' && (ws == WS_PRE || ws == WS_PRE_WRAP || ws == WS_PRE_LINE || ws == WS_BREAK_SPACES)) { *mx = maxf(*mx, *line); *line = 0; p++; continue; }
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { *line += sp; p++; while (p < e && (ws == WS_NORMAL || ws == WS_NOWRAP) && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')) p++; continue; }
        const char *s = p;
        while (p < e && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
        float w = font_width(f, s, (int)(p - s), c->st->letter_spacing, c->st->word_spacing);
        if (c->st->word_break == 1 || c->st->word_break == 2) *mn = maxf(*mn, minf(w, c->st->font_size));
        else *mn = maxf(*mn, wrap ? w : *line + w);
        *line += w;
      }
      (void)ws_parent;
    } else if (c->kind == BX_BR) { *mx = maxf(*mx, *line); *line = 0; }
    else if (c->kind == BX_INLINE) {
      resolve_frame(c, 0);
      *line += c->m[3] + c->b[3] + c->p[3];
      inline_intrinsic(C, c, mn, line, mx, ws_parent);
      *line += c->m[1] + c->b[1] + c->p[1];
    } else if (out_of_flow(c) && !c->is_float) continue;
    else {
      float a, z;
      intrinsic(C, c, &a, &z);
      resolve_frame(c, 0);
      float m = c->m[1] + c->m[3];
      *mn = maxf(*mn, a + m);
      if (c->is_float) { *mx = maxf(*mx, *line + z + m); continue; }
      *line += z + m;
    }
  }
}
static void intrinsic(lctx *C, wbox *b, float *mn, float *mx) {
  if (b->sized) { *mn = b->min_content; *mx = b->max_content; return; }
  wstyle *s = b->st;
  resolve_frame(b, 0);
  float frame = hframe(b);
  float a = 0, z = 0;
  if (b->kind == BX_REPLACED) {
    float w, h;
    replaced_size(C, b, 0, -1, &w, &h);
    if (s->width.kind == L_LEN && s->width.pct) w = 0;
    a = z = w;
  } else if (s->width.kind == L_LEN && !s->width.pct) {
    a = z = border_box_w(b, s->width.px) - frame;
  } else if (b->display == D_TABLE || b->display == D_INLINE_TABLE) {
    /* columns side by side: sum of cell widths per row, the widest row */
    float spacing = s->border_collapse ? 0 : s->border_spacing;
    for (wbox *g = b->first; g; g = g->next) {
      wbox *rows = g->display == D_TABLE_ROW ? g : g->first;
      for (wbox *r = rows; r; r = (g->display == D_TABLE_ROW ? NULL : r->next)) {
        float ra = 0, rz = 0;
        for (wbox *c = r->first; c; c = c->next) { float ca, cz; intrinsic(C, c, &ca, &cz); resolve_frame(c, 0); ra += ca + spacing; rz += cz + spacing; }
        a = maxf(a, ra + spacing); z = maxf(z, rz + spacing);
        if (g->display == D_TABLE_ROW) break;
      }
      if (g->display == D_TABLE_CAPTION) { float ca, cz; intrinsic(C, g, &ca, &cz); a = maxf(a, ca); }
    }
  } else if ((b->display == D_FLEX || b->display == D_INLINE_FLEX) && (s->flex_direction == FD_ROW || s->flex_direction == FD_ROW_REVERSE)) {
    float gap = s->column_gap.kind == L_LEN ? s->column_gap.px : 0;
    int k = 0;
    for (wbox *c = b->first; c; c = c->next) {
      if (out_of_flow(c)) continue;
      float ca, cz; intrinsic(C, c, &ca, &cz); resolve_frame(c, 0);
      float m = c->m[1] + c->m[3];
      if (s->flex_wrap) a = maxf(a, ca + m); else a += ca + m;
      z += cz + m + (k ? gap : 0);
      if (!s->flex_wrap && k) a += gap;
      k++;
    }
  } else if (b->display == D_GRID || b->display == D_INLINE_GRID) {
    int cols = s->grid_ncols > 0 ? s->grid_ncols : 1;
    float gap = s->column_gap.kind == L_LEN ? s->column_gap.px : 0;
    float ca_max = 0, cz_max = 0;
    for (wbox *c = b->first; c; c = c->next) { if (out_of_flow(c)) continue; float ca, cz; intrinsic(C, c, &ca, &cz); resolve_frame(c, 0); ca_max = maxf(ca_max, ca + c->m[1] + c->m[3]); cz_max = maxf(cz_max, cz + c->m[1] + c->m[3]); }
    a = ca_max * (s->grid_ncols > 0 ? cols : 1) + gap * (cols - 1);
    z = cz_max * cols + gap * (cols - 1);
    if (s->grid_ncols < 0) a = ca_max;
  } else if (has_inline_children(b)) {
    float line = res(s->text_indent, 0);
    if (b->display == D_LIST_ITEM && s->list_style_pos == 1) line += s->font_size;
    inline_intrinsic(C, b, &a, &line, &z, s->white_space);
    z = maxf(z, line);
  } else {
    for (wbox *c = b->first; c; c = c->next) {
      if (out_of_flow(c) && !c->is_float) continue;
      float ca, cz; intrinsic(C, c, &ca, &cz); resolve_frame(c, 0);
      float m = (c->st->margin[1].kind == L_AUTO ? 0 : c->m[1]) + (c->st->margin[3].kind == L_AUTO ? 0 : c->m[3]);
      a = maxf(a, ca + m); z = maxf(z, cz + m);
    }
  }
  if (s->min_width.kind == L_LEN && !s->min_width.pct) { float mw = border_box_w(b, s->min_width.px) - frame; a = maxf(a, mw); z = maxf(z, mw); }
  if (s->max_width.kind == L_LEN && !s->max_width.pct) { float mw = border_box_w(b, s->max_width.px) - frame; z = minf(z, mw); a = minf(a, mw); }
  z = maxf(z, a);
  b->min_content = a + frame; b->max_content = z + frame; b->sized = 1;
  *mn = b->min_content; *mx = b->max_content;
}

/* ------------------------------------------------------------------ tables */
typedef struct { wbox *cell; int r, c, rs, cs; } tcell;
static void layout_table(lctx *C, wbox *b, float x, float y, float cbw, float cbh) {
  wstyle *s = b->st;
  resolve_frame(b, cbw);
  int collapse = s->border_collapse;
  float sp = collapse ? 0 : s->border_spacing;
  if (collapse) { for (int k = 0; k < 4; k++) b->p[k] = 0; }
  /* gather rows: header groups first, footers last */
  wbox *rows[1024]; int nrows = 0;
  wbox *captions[4]; int ncap = 0;
  for (int pass = 0; pass < 3; pass++)
    for (wbox *g = b->first; g; g = g->next) {
      int want = g->display == D_TABLE_HEADER_GROUP ? 0 : g->display == D_TABLE_FOOTER_GROUP ? 2 : 1;
      if (g->display == D_TABLE_CAPTION) { if (pass == 0 && ncap < 4) captions[ncap++] = g; continue; }
      if (want != pass) continue;
      if (g->display == D_TABLE_ROW) { if (nrows < 1024) rows[nrows++] = g; }
      else if (g->display == D_TABLE_ROW_GROUP || g->display == D_TABLE_HEADER_GROUP || g->display == D_TABLE_FOOTER_GROUP) {
        for (wbox *r = g->first; r; r = r->next) if (r->display == D_TABLE_ROW && nrows < 1024) rows[nrows++] = r;
      }
    }
  /* the grid */
  tcell *cells = NULL; int ncells = 0, ccells = 0;
  int ncols = 0;
  unsigned char *taken = aalloc((size_t)(nrows ? nrows : 1) * 64);   /* row x column occupancy for rowspans, 64 columns tracked */
  for (int r = 0; r < nrows; r++) {
    int c = 0;
    for (wbox *cell = rows[r]->first; cell; cell = cell->next) {
      if (cell->display != D_TABLE_CELL) {
        /* stray content in a row: treat as a cell */
        if (out_of_flow(cell)) continue;
      }
      while (c < 64 && taken[r * 64 + c]) c++;
      int cs = 1, rs = 1;
      if (cell->node) { const char *v = dom_attr(cell->node, A_colspan); if (v) cs = atoi(v); v = dom_attr(cell->node, A_rowspan); if (v) rs = atoi(v); }
      if (cs < 1) cs = 1;
      if (cs > 64) cs = 64;
      if (rs < 1) rs = rs == 0 ? nrows - r : 1;
      if (r + rs > nrows) rs = nrows - r;
      for (int i = 0; i < rs; i++) for (int k = 0; k < cs && c + k < 64; k++) taken[(r + i) * 64 + c + k] = 1;
      if (ncells == ccells) { int nc = ccells ? ccells * 2 : 32; cells = agrow(cells, sizeof *cells * (size_t)ccells, sizeof *cells * (size_t)nc); ccells = nc; }
      tcell t = { cell, r, c, rs, cs };
      cells[ncells++] = t;
      c += cs;
      if (c > ncols) ncols = c;
    }
  }
  if (ncols > 64) ncols = 64;
  /* column min/max widths */
  float *cmin = aalloc(((size_t)ncols + 1) * sizeof(float)), *cmax = aalloc(((size_t)ncols + 1) * sizeof(float)), *cpct = aalloc(((size_t)ncols + 1) * sizeof(float));
  for (int pass = 0; pass < 2; pass++)
    for (int i = 0; i < ncells; i++) {
      tcell *t = &cells[i];
      if ((t->cs == 1) != (pass == 0)) continue;
      float a, z;
      intrinsic(C, t->cell, &a, &z);
      if (t->cell->st->width.kind == L_LEN && t->cell->st->width.pct > 0) { cpct[t->c] = maxf(cpct[t->c], t->cell->st->width.pct / t->cs); }
      if (t->cs == 1) { cmin[t->c] = maxf(cmin[t->c], a); cmax[t->c] = maxf(cmax[t->c], z); continue; }
      float sa = 0, sz = 0;
      for (int k = 0; k < t->cs && t->c + k < ncols; k++) { sa += cmin[t->c + k]; sz += cmax[t->c + k]; }
      float span_sp = sp * (t->cs - 1);
      if (a > sa + span_sp) { float extra = (a - sa - span_sp) / t->cs; for (int k = 0; k < t->cs && t->c + k < ncols; k++) cmin[t->c + k] += extra; }
      if (z > sz + span_sp) { float extra = (z - sz - span_sp) / t->cs; for (int k = 0; k < t->cs && t->c + k < ncols; k++) cmax[t->c + k] += extra; }
    }
  float summin = 0, summax = 0;
  for (int k = 0; k < ncols; k++) { cmax[k] = maxf(cmax[k], cmin[k]); summin += cmin[k]; summax += cmax[k]; }
  float frame = hframe(b) + sp * (ncols + 1);
  /* the table width */
  float tw;
  if (s->width.kind == L_LEN) tw = maxf(border_box_w(b, res(s->width, cbw)), summin + frame);
  else tw = minf(maxf(summin + frame, cbw - b->m[1] - b->m[3]), summax + frame);
  if (s->width.kind != L_LEN) tw = maxf(tw, summin + frame);
  if (s->max_width.kind == L_LEN) tw = minf(tw, maxf(res(s->max_width, cbw), summin + frame));
  float avail_cols = tw - frame;
  float *cw_ = aalloc(((size_t)ncols + 1) * sizeof(float));
  /* percentage columns first, then distribute */
  float pct_used = 0;
  for (int k = 0; k < ncols; k++) if (cpct[k] > 0) { cw_[k] = maxf(cmin[k], avail_cols * cpct[k] / 100); pct_used += cw_[k]; }
  float rest = avail_cols - pct_used, rmin = 0, rmax = 0;
  for (int k = 0; k < ncols; k++) if (cpct[k] <= 0) { rmin += cmin[k]; rmax += cmax[k]; }
  for (int k = 0; k < ncols; k++) {
    if (cpct[k] > 0) continue;
    if (rest >= rmax) cw_[k] = cmax[k] + (rmax > 0 ? (rest - rmax) * cmax[k] / rmax : (rest - rmax) / ncols);
    else if (rest <= rmin) cw_[k] = cmin[k];
    else cw_[k] = cmin[k] + (cmax[k] - cmin[k]) * (rmax > rmin ? (rest - rmin) / (rmax - rmin) : 0);
  }
  b->w = tw;
  b->x = x + b->m[3];
  if (s->margin[1].kind == L_AUTO && s->margin[3].kind == L_AUTO && !b->inline_level && !b->is_float) {
    float free_ = cbw - tw; if (free_ > 0) { b->m[3] = b->m[1] = free_ / 2; b->x = x + b->m[3]; }
  }
  b->y = y + b->m[0];
  float cury = cy(b);
  /* captions on top */
  for (int i = 0; i < ncap; i++) if (!captions[i]->st->caption_side) { layout_flow(C, captions[i], b->x, cury, tw, -1, NULL, 0); cury = captions[i]->y + captions[i]->h + captions[i]->m[2]; }
  float grid_top = cury;
  float *colx = aalloc(((size_t)ncols + 2) * sizeof(float));
  colx[0] = cx(b) + sp;
  for (int k = 0; k < ncols; k++) colx[k + 1] = colx[k] + cw_[k] + sp;
  float *rowh = aalloc(((size_t)nrows + 1) * sizeof(float));
  /* lay out each cell at its column width to find the row heights */
  for (int i = 0; i < ncells; i++) {
    tcell *t = &cells[i];
    if (t->c >= ncols) continue;
    float w = colx[t->c + t->cs < ncols + 1 ? t->c + t->cs : ncols] - colx[t->c] - sp;
    wbox *cell = t->cell;
    cell->col = t->c; cell->row = t->r; cell->colspan = t->cs; cell->rowspan = t->rs;
    /* the cell is a BFC root with a fixed width */
    own_style(cell);
    wlen save = cell->st->width;
    cell->st->width.kind = L_AUTO;
    layout_flow(C, cell, 0, 0, w, -1, NULL, 0);
    cell->st->width = save;
    cell->w = w;
    float hgt = cell->h;
    if (cell->st->height.kind == L_LEN && !cell->st->height.pct) hgt = maxf(hgt, border_box_h(cell, cell->st->height.px));
    if (t->rs == 1) rowh[t->r] = maxf(rowh[t->r], hgt);
  }
  for (int r = 0; r < nrows; r++) if (rows[r]->st->height.kind == L_LEN && !rows[r]->st->height.pct) rowh[r] = maxf(rowh[r], rows[r]->st->height.px);
  /* rowspans: grow the last spanned row if needed */
  for (int i = 0; i < ncells; i++) {
    tcell *t = &cells[i];
    if (t->rs <= 1) continue;
    float span = sp * (t->rs - 1);
    for (int k = 0; k < t->rs; k++) span += rowh[t->r + k];
    if (t->cell->h > span) rowh[t->r + t->rs - 1] += t->cell->h - span;
  }
  float *rowy = aalloc(((size_t)nrows + 2) * sizeof(float));
  rowy[0] = grid_top + sp;
  for (int r = 0; r < nrows; r++) rowy[r + 1] = rowy[r] + rowh[r] + sp;
  /* specified table height: stretch rows */
  float grid_h = rowy[nrows] - grid_top;
  if (s->height.kind == L_LEN && definite(s->height, cbh) && nrows) {
    float want = border_box_h(b, res(s->height, cbh)) - vframe(b);
    if (want > grid_h) { float extra = (want - grid_h) / nrows; for (int r = 0; r < nrows; r++) rowh[r] += extra; for (int r = 0; r < nrows; r++) rowy[r + 1] = rowy[r] + rowh[r] + sp; grid_h = want; }
  }
  /* place rows and cells */
  for (int r = 0; r < nrows; r++) {
    wbox *row = rows[r];
    row->x = colx[0]; row->y = rowy[r]; row->w = colx[ncols] - colx[0] - sp; row->h = rowh[r];
    if (row->parent && row->parent != b) {
      wbox *g = row->parent;
      if (r == 0 || rows[r - 1]->parent != g) { g->x = row->x; g->y = row->y; g->w = row->w; g->h = 0; }
      g->h = row->y + row->h - g->y;
    }
  }
  for (int i = 0; i < ncells; i++) {
    tcell *t = &cells[i];
    if (t->c >= ncols) continue;
    wbox *cell = t->cell;
    float hgt = sp * (t->rs - 1);
    for (int k = 0; k < t->rs; k++) hgt += rowh[t->r + k];
    float content_h = cell->h - vframe(cell);
    float dy = 0;
    int va = cell->st->vertical_align;
    if (va == VA_MIDDLE) dy = (hgt - cell->h) / 2;
    else if (va == VA_BOTTOM) dy = hgt - cell->h;
    shift_box(cell, colx[t->c] - cell->x, rowy[t->r] - cell->y);
    /* the content moves down inside the stretched cell */
    if (dy > 0) for (wbox *c = cell->first; c; c = c->next) shift_box(c, 0, dy);
    if (dy > 0) for (int k = 0; k < cell->nfrags; k++) { cell->frags[k].y += dy; cell->frags[k].baseline += dy; }
    (void)content_h;
    cell->h = hgt;
  }
  cury = grid_top + grid_h;
  for (int i = 0; i < ncap; i++) if (captions[i]->st->caption_side) { layout_flow(C, captions[i], b->x, cury, tw, -1, NULL, 0); cury = captions[i]->y + captions[i]->h + captions[i]->m[2]; }
  b->h = cury - b->y + b->p[2] + b->b[2];
  b->baseline = nrows && cells ? (cells[0].cell->y - b->y) + cells[0].cell->baseline : b->h;
}

/* -------------------------------------------------------------- flexbox */
typedef struct { wbox *b; float base, hyp, main, cross, mn, mx; int frozen; float m_main0, m_main1, m_cross0, m_cross1; } fitem;
static int cmp_order(const void *a, const void *b) {
  const fitem *x = a, *y = b;
  if (x->b->st->order != y->b->st->order) return x->b->st->order - y->b->st->order;
  return 0;
}
static void layout_flex(lctx *C, wbox *b, float cbh) {
  wstyle *s = b->st;
  int row = s->flex_direction == FD_ROW || s->flex_direction == FD_ROW_REVERSE;
  int reverse = s->flex_direction == FD_ROW_REVERSE || s->flex_direction == FD_COLUMN_REVERSE;
  float inner_w = cw(b);
  float spec_h = s->height.kind == L_LEN && definite(s->height, cbh) ? border_box_h(b, res(s->height, cbh)) - vframe(b) : -1;
  if (spec_h < 0 && s->min_height.kind == L_LEN && definite(s->min_height, cbh) && !row) spec_h = -1;
  float main_size = row ? inner_w : spec_h;   /* -1: indefinite (a column with auto height) */
  float gap_main = row ? (s->column_gap.kind == L_LEN ? res(s->column_gap, inner_w) : 0) : (s->row_gap.kind == L_LEN ? res(s->row_gap, inner_w) : 0);
  float gap_cross = row ? (s->row_gap.kind == L_LEN ? res(s->row_gap, inner_w) : 0) : (s->column_gap.kind == L_LEN ? res(s->column_gap, inner_w) : 0);
  /* collect items */
  int n = 0;
  for (wbox *c = b->first; c; c = c->next) if (!out_of_flow(c)) n++;
  fitem *it = aalloc(((size_t)n + 1) * sizeof *it);
  int k = 0;
  for (wbox *c = b->first; c; c = c->next) {
    if (out_of_flow(c)) {
      if (c->is_float) { c->is_float = 0; }
      else {
        c->static_x = cx(b); c->static_y = cy(b);
        if (C->nabs == C->cabs) { C->cabs = C->cabs ? C->cabs * 2 : 16; C->abs = realloc(C->abs, sizeof *C->abs * (size_t)C->cabs); }
        C->abs[C->nabs++] = c;
        continue;
      }
    }
    it[k++].b = c;
  }
  n = k;
  qsort(it, (size_t)n, sizeof *it, cmp_order);   /* stable enough: qsort is not stable, ties keep order below */
  /* qsort may reorder equal keys; restore document order among equals */
  for (int i = 1; i < n; i++) for (int j = i; j > 0 && it[j - 1].b->st->order == it[j].b->st->order; j--) {
    int before = 0;
    for (wbox *c = b->first; c; c = c->next) { if (c == it[j].b) { before = 1; break; } if (c == it[j - 1].b) break; }
    if (before) { fitem t = it[j]; it[j] = it[j - 1]; it[j - 1] = t; } else break;
  }
  /* base sizes */
  for (int i = 0; i < n; i++) {
    fitem *f = &it[i];
    wbox *c = f->b;
    wstyle *cs = c->st;
    resolve_frame(c, inner_w);
    f->m_main0 = row ? c->m[3] : c->m[0]; f->m_main1 = row ? c->m[1] : c->m[2];
    f->m_cross0 = row ? c->m[0] : c->m[3]; f->m_cross1 = row ? c->m[2] : c->m[1];
    wlen basis = cs->flex_basis;
    wlen msize = row ? cs->width : cs->height;
    float mn_c, mx_c;
    intrinsic(C, c, &mn_c, &mx_c);
    if (basis.kind == L_LEN && (basis.pct == 0 || main_size >= 0)) f->base = (row ? border_box_w(c, res(basis, main_size)) : border_box_h(c, res(basis, main_size)));
    else if (msize.kind == L_LEN && (msize.pct == 0 || main_size >= 0)) f->base = row ? border_box_w(c, res(msize, main_size)) : border_box_h(c, res(msize, main_size));
    else if (row) f->base = mx_c;
    else {
      /* a column item: its height at the container's width */
      if (c->kind == BX_REPLACED) layout_replaced(C, c, 0, 0, inner_w, -1);
      else { cs = own_style(c); wlen save = cs->width; layout_flow(C, c, 0, 0, inner_w, -1, NULL, cs->align_self == JC_STRETCH || (cs->align_self == JC_AUTO && s->align_items == JC_STRETCH) ? 0 : 1); cs->width = save; }
      f->base = c->h;
    }
    /* the automatic minimum size: content size, unless overflow clips */
    f->mn = 0;
    if (row) {
      if (cs->min_width.kind == L_LEN) f->mn = border_box_w(c, res(cs->min_width, inner_w));
      else if (!c->clips) f->mn = msize.kind == L_LEN && msize.pct == 0 ? minf(mn_c, border_box_w(c, msize.px)) : mn_c;
      f->mx = cs->max_width.kind == L_LEN ? border_box_w(c, res(cs->max_width, inner_w)) : 1e9f;
    } else {
      if (cs->min_height.kind == L_LEN && definite(cs->min_height, main_size)) f->mn = border_box_h(c, res(cs->min_height, main_size));
      f->mx = cs->max_height.kind == L_LEN && definite(cs->max_height, main_size) ? border_box_h(c, res(cs->max_height, main_size)) : 1e9f;
    }
    if (f->mn > f->mx) f->mn = f->mx;
    f->hyp = minf(maxf(f->base, f->mn), f->mx);
  }
  /* lines */
  int *line_start = aalloc(((size_t)n + 2) * sizeof(int));
  int nlines = 0;
  line_start[0] = 0;
  if (n) nlines = 1;
  if (s->flex_wrap && main_size >= 0) {
    float used = 0;
    for (int i = 0; i < n; i++) {
      float outer = it[i].hyp + it[i].m_main0 + it[i].m_main1;
      if (i > line_start[nlines - 1] && used + gap_main + outer > main_size + 0.01f) { line_start[nlines++] = i; used = outer; }
      else used += (i > line_start[nlines - 1] ? gap_main : 0) + outer;
    }
  }
  line_start[nlines] = n;
  float cross_pos = row ? cy(b) : cx(b);
  float total_main = 0;
  float *line_cross = aalloc(((size_t)nlines + 1) * sizeof(float));
  for (int L = 0; L < nlines; L++) {
    int a = line_start[L], z = line_start[L + 1];
    /* resolve flexible lengths */
    float sum = 0;
    for (int i = a; i < z; i++) { it[i].main = it[i].hyp; it[i].frozen = 0; sum += it[i].hyp + it[i].m_main0 + it[i].m_main1; }
    sum += gap_main * (z - a - 1);
    float container = main_size >= 0 ? main_size : sum;
    float free_ = container - sum;
    int grow = free_ > 0;
    for (int iter = 0; iter < 8 && main_size >= 0; iter++) {
      float factor_sum = 0, fixed = 0;
      for (int i = a; i < z; i++) {
        if (it[i].frozen) { fixed += it[i].main + it[i].m_main0 + it[i].m_main1; continue; }
        factor_sum += grow ? it[i].b->st->flex_grow : it[i].b->st->flex_shrink * it[i].base;
        fixed += it[i].m_main0 + it[i].m_main1;
      }
      float remaining = container - fixed - gap_main * (z - a - 1);
      for (int i = a; i < z; i++) if (!it[i].frozen) remaining -= it[i].base;
      if (factor_sum <= 0) break;
      if (grow && factor_sum < 1) remaining *= factor_sum;
      int violated = 0;
      for (int i = a; i < z; i++) {
        if (it[i].frozen) continue;
        float target;
        if (grow) target = it[i].base + remaining * it[i].b->st->flex_grow / factor_sum;
        else target = it[i].base + remaining * it[i].b->st->flex_shrink * it[i].base / factor_sum;
        float clamped = minf(maxf(target, it[i].mn), it[i].mx);
        if (clamped != target) { it[i].frozen = 1; violated = 1; }
        it[i].main = clamped;
      }
      if (!violated) break;
    }
    /* cross sizes: lay out each item at its main size */
    float lc = 0;
    for (int i = a; i < z; i++) {
      fitem *f = &it[i];
      wbox *c = f->b;
      if (row) {
        own_style(c);
        wlen sw = c->st->width;
        c->st->width = wl_px(c->st->box_sizing ? f->main : f->main - hframe(c));
        c->st->width.kind = L_LEN;
        wlen smin = c->st->min_width, smax = c->st->max_width;
        c->st->min_width.kind = L_AUTO; c->st->max_width.kind = L_NONE;
        float chh = spec_h >= 0 ? spec_h : -1;
        if (c->kind == BX_REPLACED) layout_replaced(C, c, 0, 0, f->main, chh);
        else if (c->display == D_TABLE) layout_table(C, c, 0, 0, f->main, chh);
        else if (c->display == D_FLEX || c->display == D_INLINE_FLEX || c->display == D_GRID) layout_atomic(C, c, f->main + f->m_main0 + f->m_main1, chh);
        else layout_flow(C, c, 0, 0, f->main + f->m_main0 + f->m_main1, chh, NULL, 0);
        c->st->width = sw; c->st->min_width = smin; c->st->max_width = smax;
        if (c->kind == BX_REPLACED) c->w = f->main;
        f->cross = c->h;
      } else {
        int stretch = (c->st->align_self == JC_AUTO ? s->align_items : c->st->align_self) == JC_STRETCH && c->st->width.kind != L_LEN;
        if (c->kind == BX_REPLACED) layout_replaced(C, c, 0, 0, inner_w, -1);
        else layout_flow(C, c, 0, 0, inner_w, f->main, NULL, !stretch);
        if (c->st->height.kind != L_LEN || f->main != f->hyp) c->h = maxf(f->main, vframe(c));
        f->cross = c->w;
      }
      lc = maxf(lc, f->cross + f->m_cross0 + f->m_cross1);
    }
    if (!row && main_size < 0) {}
    /* a single line in a container with a definite cross size takes all of it */
    if (nlines == 1) {
      float defc = row ? spec_h : inner_w;
      if (defc >= 0) lc = maxf(lc, defc);
      if (!row) lc = inner_w;
    }
    line_cross[L] = lc;
    /* main-axis placement */
    float used = 0;
    int autos = 0;
    for (int i = a; i < z; i++) {
      used += it[i].main + it[i].m_main0 + it[i].m_main1;
      wstyle *cs = it[i].b->st;
      if (row) { autos += cs->margin[3].kind == L_AUTO; autos += cs->margin[1].kind == L_AUTO; }
      else { autos += cs->margin[0].kind == L_AUTO; autos += cs->margin[2].kind == L_AUTO; }
    }
    used += gap_main * (z - a - 1);
    float space = (main_size >= 0 ? main_size : used) - used;
    float lead = 0, between = gap_main;
    int cnt = z - a;
    if (autos && space > 0) {
      float per = space / autos;
      for (int i = a; i < z; i++) {
        wstyle *cs = it[i].b->st;
        if (row) { if (cs->margin[3].kind == L_AUTO) it[i].m_main0 += per; if (cs->margin[1].kind == L_AUTO) it[i].m_main1 += per; }
        else { if (cs->margin[0].kind == L_AUTO) it[i].m_main0 += per; if (cs->margin[2].kind == L_AUTO) it[i].m_main1 += per; }
      }
      space = 0;
    }
    int jc = s->justify_content;
    if (reverse && (jc == JC_START || jc == JC_END)) jc = jc == JC_START ? JC_END : JC_START;
    if (space > 0 || jc == JC_CENTER || jc == JC_END) {
      switch (jc) {
      case JC_END: lead = space; break;
      case JC_CENTER: lead = space / 2; break;
      case JC_BETWEEN: if (cnt > 1 && space > 0) between += space / (cnt - 1); break;
      case JC_AROUND: if (space > 0) { lead = space / cnt / 2; between += space / cnt; } break;
      case JC_EVENLY: if (space > 0) { lead = space / (cnt + 1); between += space / (cnt + 1); } break;
      }
    }
    float pos = (row ? cx(b) : cy(b)) + lead;
    for (int q = 0; q < cnt; q++) {
      int i = reverse ? z - 1 - q : a + q;
      fitem *f = &it[i];
      wbox *c = f->b;
      pos += f->m_main0;
      int al = c->st->align_self == JC_AUTO ? s->align_items : c->st->align_self;
      float cross_free = lc - f->cross - f->m_cross0 - f->m_cross1;
      float co = 0;
      int cross_auto0 = row ? c->st->margin[0].kind == L_AUTO : c->st->margin[3].kind == L_AUTO;
      int cross_auto1 = row ? c->st->margin[2].kind == L_AUTO : c->st->margin[1].kind == L_AUTO;
      if ((cross_auto0 || cross_auto1) && cross_free > 0) co = cross_auto0 && cross_auto1 ? cross_free / 2 : cross_auto0 ? cross_free : 0;
      else if (al == JC_END) co = cross_free;
      else if (al == JC_CENTER) co = cross_free / 2;
      else if (al == JC_STRETCH) {
        int auto_cross = row ? c->st->height.kind != L_LEN : c->st->width.kind != L_LEN;
        if (auto_cross && cross_free > 0) {
          if (row) {
            float nh = lc - f->m_cross0 - f->m_cross1;
            if (c->st->max_height.kind == L_LEN && !c->st->max_height.pct) nh = minf(nh, border_box_h(c, c->st->max_height.px));
            c->h = nh;
          } else {
            float nw = lc - f->m_cross0 - f->m_cross1;
            if (c->st->max_width.kind == L_LEN) nw = minf(nw, border_box_w(c, res(c->st->max_width, inner_w)));
            if (nw != c->w) { float hh = c->h; layout_flow(C, c, 0, 0, nw + f->m_cross0 + f->m_cross1, f->main, NULL, 0); c->h = maxf(hh, c->h); }
          }
        }
      }
      float nx, ny;
      if (row) { nx = pos; ny = cross_pos + f->m_cross0 + co; }
      else { nx = cross_pos + f->m_cross0 + co; ny = pos; }
      shift_box(c, nx - c->x, ny - c->y);
      pos += (row ? c->w : c->h) + f->m_main1 + between;
    }
    total_main = maxf(total_main, pos - between - (row ? cx(b) : cy(b)) + 0);
    cross_pos += lc + gap_cross;
  }
  /* container height */
  float content_h;
  if (row) { content_h = 0; for (int L = 0; L < nlines; L++) content_h += line_cross[L]; content_h += gap_cross * (nlines > 0 ? nlines - 1 : 0); }
  else content_h = total_main;
  if (spec_h >= 0) b->h = spec_h + vframe(b);
  else b->h = content_h + vframe(b);
  b->h = clamp_h(b, b->h, cbh);
  /* align-content for multi-line wrap is approximated by start */
  /* baseline: the first item's */
  b->baseline = n ? it[0].b->y - b->y + it[0].b->baseline : b->h;
}

/* ----------------------------------------------------------------- grid */
static void layout_grid(lctx *C, wbox *b, float cbh) {
  wstyle *s = b->st;
  float inner = cw(b);
  float cg = s->column_gap.kind == L_LEN ? res(s->column_gap, inner) : 0;
  float rg = s->row_gap.kind == L_LEN ? res(s->row_gap, inner) : 0;
  int ncols = s->grid_ncols;
  float colw[64];
  if (ncols < 0) {   /* repeat(auto-fill, minmax(min, 1fr)) */
    float mn = s->grid_cols[0].kind == L_AUTO || s->grid_cols[0].kind == L_LEN ? res(s->grid_cols[0], inner) : 100;
    if (mn <= 0) mn = 100;
    ncols = (int)((inner + cg) / (mn + cg));
    if (ncols < 1) ncols = 1;
    if (ncols > 64) ncols = 64;
    float w = (inner - cg * (ncols - 1)) / ncols;
    for (int k = 0; k < ncols; k++) colw[k] = w;
  } else {
    if (ncols <= 0) ncols = 1;
    float fixed = cg * (ncols - 1), fr = 0;
    for (int k = 0; k < ncols; k++) {
      wlen t = s->grid_ncols > 0 ? s->grid_cols[k] : (wlen){1, 0, L_CONTENT};
      if (t.kind == L_CONTENT) { fr += t.px; colw[k] = -t.px; }
      else { colw[k] = t.kind == L_LEN ? res(t, inner) : 0; fixed += colw[k]; }
    }
    /* auto tracks (L_AUTO) share like 1fr */
    for (int k = 0; k < ncols; k++) if (s->grid_ncols > 0 && s->grid_cols[k].kind == L_AUTO) { colw[k] = -1; fr += 1; }
    float left = maxf(inner - fixed, 0);
    for (int k = 0; k < ncols; k++) if (colw[k] < 0) colw[k] = fr > 0 ? left * -colw[k] / fr : 0;
  }
  float y = cy(b), rowh = 0;
  int col = 0;
  for (wbox *c = b->first; c; c = c->next) {
    if (out_of_flow(c)) {
      c->static_x = cx(b); c->static_y = y;
      if (C->nabs == C->cabs) { C->cabs = C->cabs ? C->cabs * 2 : 16; C->abs = realloc(C->abs, sizeof *C->abs * (size_t)C->cabs); }
      C->abs[C->nabs++] = c;
      continue;
    }
    if (col == ncols) { col = 0; y += rowh + rg; rowh = 0; }
    float x = cx(b);
    for (int k = 0; k < col; k++) x += colw[k] + cg;
    float w = colw[col];
    layout_box(C, c, x, y, w, -1, NULL);
    shift_box(c, x + c->m[3] - c->x, y + c->m[0] - c->y);
    rowh = maxf(rowh, c->h + c->m[0] + c->m[2]);
    col++;
  }
  float content_h = (b->first ? y + rowh : y) - cy(b);
  if (s->height.kind == L_LEN && definite(s->height, cbh)) b->h = border_box_h(b, res(s->height, cbh));
  else b->h = content_h + vframe(b);
  b->h = clamp_h(b, b->h, cbh);
  b->baseline = b->h;
}

/* ---------------------------------------------------------- the dispatcher */
static void layout_box(lctx *C, wbox *b, float x, float y, float cbw, float cbh, fctx *fc) {
  if (b->kind == BX_REPLACED) { layout_replaced(C, b, x, y, cbw, cbh); }
  else if (b->display == D_TABLE || b->display == D_INLINE_TABLE) layout_table(C, b, x, y, cbw, cbh);
  else if (b->display == D_FLEX || b->display == D_GRID || b->display == D_INLINE_FLEX || b->display == D_INLINE_GRID) {
    wstyle *s = b->st;
    resolve_frame(b, cbw);
    float w = s->width.kind == L_LEN ? border_box_w(b, res(s->width, cbw)) : cbw - b->m[1] - b->m[3];
    w = clamp_w(b, w, cbw);
    if (s->width.kind == L_LEN || s->max_width.kind == L_LEN) {
      float free_ = cbw - w - b->m[1] - b->m[3];
      if (s->margin[3].kind == L_AUTO && s->margin[1].kind == L_AUTO && free_ > 0) b->m[3] = b->m[1] = free_ / 2;
      else if (s->margin[3].kind == L_AUTO && free_ > 0) b->m[3] = free_;
    }
    b->w = w;
    b->x = x + b->m[3]; b->y = y + b->m[0];
    b->h = vframe(b);
    if (b->display == D_FLEX || b->display == D_INLINE_FLEX) layout_flex(C, b, cbh); else layout_grid(C, b, cbh);
  } else layout_flow(C, b, x, y, cbw, cbh, fc, 0);
  /* relative positioning moves the box and everything in it */
  if (b->st->position == POS_RELATIVE || b->st->position == POS_STICKY) {
    float dx = 0, dy = 0;
    wstyle *s = b->st;
    if (s->inset[3].kind == L_LEN) dx = res(s->inset[3], cbw); else if (s->inset[1].kind == L_LEN) dx = -res(s->inset[1], cbw);
    if (s->inset[0].kind == L_LEN && (s->inset[0].pct == 0 || cbh >= 0)) dy = res(s->inset[0], cbh); else if (s->inset[2].kind == L_LEN && (s->inset[2].pct == 0 || cbh >= 0)) dy = -res(s->inset[2], cbh);
    if (s->position == POS_STICKY) dx = dy = 0;
    if (dx || dy) shift_box(b, dx, dy);
  }
}

/* Move a box, its descendants and their line fragments. */
static void shift_box(wbox *b, float dx, float dy) {
  if (!dx && !dy) return;
  b->x += dx; b->y += dy;
  b->static_x += dx; b->static_y += dy;
  for (int i = 0; i < b->nfrags; i++) { b->frags[i].x += dx; b->frags[i].y += dy; b->frags[i].baseline += dy; }
  for (wbox *c = b->first; c; c = c->next) if (!(out_of_flow(c) && !c->is_float && !c->abs_done)) shift_box(c, dx, dy); else if (!c->abs_done) { c->static_x += dx; c->static_y += dy; }
}

/* Absolutely positioned boxes, after the normal flow (tree order, so a
 * containing block is always final before the boxes inside it). */
static wbox *containing_block(wbox *b) {
  if (b->st->position == POS_FIXED) return NULL;
  for (wbox *p = b->parent; p; p = p->parent) if (p->positioned && p->kind != BX_INLINE) return p;
  return NULL;
}
static void layout_abs(lctx *C, wbox *b) {
  wbox *cb = containing_block(b);
  float bx, by, bw, bh;
  if (cb) { bx = cb->x + cb->b[3]; by = cb->y + cb->b[0]; bw = cb->w - cb->b[1] - cb->b[3]; bh = cb->h - cb->b[0] - cb->b[2]; }
  else { bx = 0; by = 0; bw = C->vw; bh = C->vh; }
  wstyle *s = b->st;
  resolve_frame(b, bw);
  for (int k = 0; k < 4; k++) if (s->margin[k].kind == L_AUTO) b->m[k] = 0;
  int hl = s->inset[3].kind == L_LEN, hr = s->inset[1].kind == L_LEN, vt = s->inset[0].kind == L_LEN, vb = s->inset[2].kind == L_LEN;
  float l = res(s->inset[3], bw), r = res(s->inset[1], bw), t = res(s->inset[0], bh), btm = res(s->inset[2], bh);
  /* width: specified, or left+right stretch, or shrink to fit */
  float w;
  if (s->width.kind == L_LEN) w = border_box_w(b, res(s->width, bw));
  else if (hl && hr) w = bw - l - r - b->m[1] - b->m[3];
  else { float mn, mx; intrinsic(C, b, &mn, &mx); w = minf(maxf(mn, bw - (hl ? l : 0) - (hr ? r : 0) - b->m[1] - b->m[3]), mx); }
  w = clamp_w(b, w, bw);
  /* lay out at the origin with that width */
  wlen save = s->width;
  s->width = wl_px(s->box_sizing ? w : w - hframe(b));
  float hh = -1;
  if (s->height.kind == L_LEN && definite(s->height, bh)) hh = bh;
  else if (vt && vb) {
    /* top and bottom both set: the height is what is left */
    wlen sh = s->height;
    s->height = wl_px(maxf(0, bh - t - btm - b->m[0] - b->m[2] - (s->box_sizing ? 0 : vframe(b))));
    layout_box(C, b, 0, 0, w + b->m[1] + b->m[3], bh, NULL);
    s->height = sh;
    s->width = save;
    goto place;
  }
  layout_box(C, b, 0, 0, w + b->m[1] + b->m[3], hh, NULL);
  s->width = save;
place:;
  float x, y;
  if (hl) x = bx + l + b->m[3];
  else if (hr) x = bx + bw - r - b->w - b->m[1];
  else x = b->static_x + b->m[3];
  if (hl && hr && s->margin[3].kind == L_AUTO && s->margin[1].kind == L_AUTO && s->width.kind == L_LEN) x = bx + l + (bw - l - r - b->w) / 2;
  if (vt) y = by + t + b->m[0];
  else if (vb) y = by + bh - btm - b->h - b->m[2];
  else y = b->static_y + b->m[0];
  if (vt && vb && s->margin[0].kind == L_AUTO && s->margin[2].kind == L_AUTO && s->height.kind == L_LEN) y = by + t + (bh - t - btm - b->h) / 2;
  b->abs_done = 1;
  shift_box(b, x - b->x, y - b->y);
}

/* ---------------------------------------------------------- entry points */
static float doc_bottom(wbox *b) {
  float y = b->y + b->h + (b->parent ? b->m[2] : 0);
  if (b->clips && b->parent) return y;
  for (wbox *c = b->first; c; c = c->next) y = maxf(y, doc_bottom(c));
  for (int i = 0; i < b->nfrags; i++) y = maxf(y, b->frags[i].y + b->frags[i].h);
  return y;
}
wlayout *layout_document(wdoc *d, float vw, float vh) {
  lctx C;
  memset(&C, 0, sizeof C);
  C.doc = d; C.vw = vw; C.vh = vh;
  wlayout *L = calloc(1, sizeof *L);
  L->vw = vw; L->vh = vh; L->width = vw;
  L->sel_a = -1;
  larena *arena = calloc(1, sizeof *arena);
  L->arena = arena;
  larena *saved_arena = A;
  A = arena;
  C.L = L;
  wnode *html = NULL;
  for (wnode *c = d->root->first; c; c = c->next) if (c->type == N_ELEM) { html = c; break; }
  if (!html || !html->style || html->style->display == D_NONE) { L->root = NULL; A = saved_arena; return L; }
  /* the root box: the initial containing block holds the html element */
  wstyle *rs = anon_style(html->style, D_BLOCK);
  wbox *root = box_new(BX_BLOCK, NULL, rs);
  root->anon = 2;
  root->w = vw; root->h = vh;
  build(&C, html, root);
  fix_children(root);
  L->root = root;
  root->x = 0; root->y = 0;
  fctx fc = {0};
  if (root->first) layout_box(&C, root->first, 0, 0, vw, vh, &fc);
  /* the html element: its height is at least the viewport for painting the canvas */
  for (int i = 0; i < C.nabs; i++) layout_abs(&C, C.abs[i]);
  fc_free(&fc);
  free(C.abs);
  L->height = maxf(doc_bottom(root), vh);
  root->h = L->height;
  A = saved_arena;
  return L;
}
void layout_free(wlayout *l) {
  if (!l) return;
  if (l->arena) arena_free(l->arena);
  free(l->order);
  free(l);
}

/* ---------------------------------------------------------- hit testing */
static wbox *hit(wbox *b, float x, float y, wbox *best) {
  if (b->st && b->st->visibility == 0 && b->st->pointer_events == 0) {
    int inside = x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
    if (inside && b->kind != BX_INLINE && b->kind != BX_TEXT) best = b;
    for (int i = 0; i < b->nfrags; i++) {
      wfrag *f = &b->frags[i];
      if (x >= f->x && x < f->x + f->w && y >= f->y && y < f->y + f->h) best = f->box ? f->box : b;
    }
  }
  if (b->clips && b->parent && !(x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h)) return best;
  for (wbox *c = b->first; c; c = c->next) {
    if (c->positioned) continue;
    best = hit(c, x, y, best);
  }
  for (wbox *c = b->first; c; c = c->next) if (c->positioned) best = hit(c, x, y, best);
  return best;
}
wbox *layout_hit(wlayout *l, float x, float y) { return l && l->root ? hit(l->root, x, y, NULL) : NULL; }
wnode *layout_hit_node(wlayout *l, float x, float y) {
  wbox *b = layout_hit(l, x, y);
  for (; b; b = b->parent) {
    if (b->node && b->node->type == N_ELEM) return b->node;
    if (b->node && b->node->type == N_TEXT && b->node->parent) return b->node->parent;
  }
  return NULL;
}
static int node_rect(wbox *b, wnode *n, float r[4], int found) {
  if (b->node == n) {
    if (!found) { r[0] = b->x; r[1] = b->y; r[2] = b->x + b->w; r[3] = b->y + b->h; }
    else { r[0] = minf(r[0], b->x); r[1] = minf(r[1], b->y); r[2] = maxf(r[2], b->x + b->w); r[3] = maxf(r[3], b->y + b->h); }
    found = 1;
  }
  for (wbox *c = b->first; c; c = c->next) {
    for (int i = 0; i < c->nfrags; i++) {
      wfrag *f = &c->frags[i];
      if (f->box && f->box->node == n) {
        if (!found) { r[0] = f->x; r[1] = f->y; r[2] = f->x + f->w; r[3] = f->y + f->h; found = 1; }
        else { r[0] = minf(r[0], f->x); r[1] = minf(r[1], f->y); r[2] = maxf(r[2], f->x + f->w); r[3] = maxf(r[3], f->y + f->h); }
      }
    }
    found = node_rect(c, n, r, found);
  }
  return found;
}
int layout_node_rect(wlayout *l, wnode *n, float r[4]) {
  if (!l || !l->root) return 0;
  /* frags of the root box itself */
  int found = 0;
  for (int i = 0; i < l->root->nfrags; i++) if (l->root->frags[i].box && l->root->frags[i].box->node == n) { wfrag *f = &l->root->frags[i]; r[0] = f->x; r[1] = f->y; r[2] = f->x + f->w; r[3] = f->y + f->h; found = 1; }
  found = node_rect(l->root, n, r, found);
  if (found) { r[2] -= r[0]; r[3] -= r[1]; }
  return found;
}

/* ------------------------------------------------------------------ dump */
static void dump_box(const wbox *b, wbuf *o, int depth) {
  static const char *kinds[] = { "", "block", "inline", "text", "replaced", "line", "marker", "br" };
  for (int i = 0; i < depth; i++) wbuf_puts(o, "  ");
  wbuf_printf(o, "%s", kinds[b->kind]);
  if (b->node && b->node->type == N_ELEM) wbuf_printf(o, " <%s>", web_atom_str(b->node->tag));
  else if (b->anon) wbuf_puts(o, " (anonymous)");
  if (b->kind != BX_TEXT && b->kind != BX_INLINE) wbuf_printf(o, " %.1f,%.1f %.1fx%.1f", (double)b->x, (double)b->y, (double)b->w, (double)b->h);
  if (b->kind == BX_TEXT) { wbuf_puts(o, " \""); for (int i = 0; i < b->tlen && i < 40; i++) wbuf_putc(o, b->text[i] == '\n' ? ' ' : b->text[i]); wbuf_puts(o, b->tlen > 40 ? "...\"" : "\""); }
  wbuf_putc(o, '\n');
  for (int i = 0; i < b->nfrags; i++) {
    const wfrag *f = &b->frags[i];
    if (f->kind != FR_TEXT || !f->n) continue;
    for (int k = 0; k <= depth; k++) wbuf_puts(o, "  ");
    wbuf_printf(o, "line-text %.1f,%.1f w%.1f \"%.*s\"\n", (double)f->x, (double)f->baseline, (double)f->w, f->n, f->s);
  }
  for (const wbox *c = b->first; c; c = c->next) if (c->kind != BX_TEXT || depth < 0) dump_box(c, o, depth + 1);
}
void layout_dump(wlayout *l, wbuf *o) { if (l && l->root) dump_box(l->root, o, 0); }
/* ---------------------------------------------------------- text selection */
static void order_walk(wlayout *l, wbox *b, int *cap) {
  for (int i = 0; i < b->nfrags; i++) {
    if (b->frags[i].kind != FR_TEXT || !b->frags[i].n) continue;
    if (l->norder == *cap) { *cap = *cap ? *cap * 2 : 256; l->order = realloc(l->order, sizeof *l->order * (size_t)*cap); }
    l->order[l->norder].blk = b; l->order[l->norder].idx = i; l->norder++;
  }
  for (wbox *c = b->first; c; c = c->next) order_walk(l, c, cap);
}
static void order_build(wlayout *l) {
  if (l->order || !l->root) return;
  int cap = 0;
  order_walk(l, l->root, &cap);
}
/* The fragment and byte offset nearest (x, y): the line under y, then the
 * fragment under x on it (or the nearest end). */
int layout_text_pos(wlayout *l, float x, float y, int *frag, int *off) {
  order_build(l);
  int best = -1; float bestd = 1e30f;
  for (int i = 0; i < l->norder; i++) {
    wfrag *f = &l->order[i].blk->frags[l->order[i].idx];
    float dy = y < f->y ? f->y - y : y > f->y + f->h ? y - f->y - f->h : 0;
    float dx = x < f->x ? f->x - x : x > f->x + f->w ? x - f->x - f->w : 0;
    float d = dy * 1000 + dx;
    if (d < bestd) { bestd = d; best = i; }
  }
  if (best < 0) return 0;
  wfrag *f = &l->order[best].blk->frags[l->order[best].idx];
  const wstyle *s = f->box ? f->box->st : l->order[best].blk->st;
  int o = 0;
  float pen = f->x;
  const char *p = f->s, *e = f->s + f->n;
  while (p < e) {
    const char *q = p;
    wutf8_next(&q, e);
    float w = font_width(f->font, p, (int)(q - p), s->letter_spacing, s->word_spacing);
    if (x < pen + w / 2) break;
    pen += w;
    p = q;
  }
  o = (int)(p - f->s);
  *frag = best; *off = o;
  return 1;
}
static int is_word_byte(unsigned char c) { return c >= 0x80 || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_' || c == '-' || c == '\''; }
void layout_select_word(wlayout *l, int frag, int off) {
  order_build(l);
  if (frag < 0 || frag >= l->norder) return;
  wfrag *f = &l->order[frag].blk->frags[l->order[frag].idx];
  int a = off, b = off;
  while (a > 0 && is_word_byte((unsigned char)f->s[a - 1])) a--;
  while (b < f->n && is_word_byte((unsigned char)f->s[b])) b++;
  l->sel_a = l->sel_b = frag; l->sel_ao = a; l->sel_bo = b;
}
char *layout_selection_text(wlayout *l, int *len) {
  if (l->sel_a < 0 || !l->order) return NULL;
  int a = l->sel_a, ao = l->sel_ao, b = l->sel_b, bo = l->sel_bo;
  if (a > b || (a == b && ao > bo)) { int t = a; a = b; b = t; t = ao; ao = bo; bo = t; }
  wbuf o = {0};
  for (int i = a; i <= b && i < l->norder; i++) {
    wfrag *f = &l->order[i].blk->frags[l->order[i].idx];
    int s0 = i == a ? ao : 0, s1 = i == b ? bo : f->n;
    if (i > a) {
      wfrag *p = &l->order[i - 1].blk->frags[l->order[i - 1].idx];
      if (l->order[i - 1].blk != l->order[i].blk || p->y != f->y) wbuf_putc(&o, '\n');
      else if (f->x - (p->x + p->w) > 1) wbuf_putc(&o, ' ');
    }
    if (s1 > s0) wbuf_put(&o, f->s + s0, s1 - s0);
  }
  *len = o.len;
  return wbuf_take(&o);
}

static int frag_node_pos(wlayout *l, int i, int off, wnode **n, int *o) {
  if (i < 0 || i >= l->norder) return 0;
  wfrag *f = &l->order[i].blk->frags[l->order[i].idx];
  if (!f->box || !f->box->node || f->box->kind != BX_TEXT || !f->box->text) return 0;
  *n = f->box->node;
  *o = (int)(f->s - f->box->text) + off;
  return 1;
}
int layout_sel_save(wlayout *l, wnode **an, int *ao, wnode **bn, int *bo) {
  if (!l || l->sel_a < 0 || !l->order) return 0;
  return frag_node_pos(l, l->sel_a, l->sel_ao, an, ao) && frag_node_pos(l, l->sel_b, l->sel_bo, bn, bo);
}
static int node_frag_pos(wlayout *l, wnode *n, int o, int *frag, int *off) {
  for (int i = 0; i < l->norder; i++) {
    wfrag *f = &l->order[i].blk->frags[l->order[i].idx];
    if (!f->box || f->box->node != n || !f->box->text) continue;
    int start = (int)(f->s - f->box->text);
    if (o >= start && o <= start + f->n) { *frag = i; *off = o - start; return 1; }
  }
  return 0;
}
void layout_sel_restore(wlayout *l, wnode *an, int ao, wnode *bn, int bo) {
  if (!l) return;
  order_build(l);
  int a, aoff, b, boff;
  if (node_frag_pos(l, an, ao, &a, &aoff) && node_frag_pos(l, bn, bo, &b, &boff)) { l->sel_a = a; l->sel_ao = aoff; l->sel_b = b; l->sel_bo = boff; }
}

/* For paint.c: the text of an outside list marker. */
void layout_marker_text(const wstyle *s, int index, wbuf *o) { marker_text(s, index, o); }
