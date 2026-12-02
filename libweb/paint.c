// SPDX-License-Identifier: GPL-2.0-or-later
/* Paint: boxes to pixels.
 *
 * Order (a simplified CSS 2.1 appendix E): each box paints its background
 * and borders, then its line content (inline backgrounds, then text), then
 * its in-flow children; positioned boxes are kept aside and painted after
 * the normal flow of their stacking context, sorted by z-index. Opacity
 * multiplies the alpha of everything painted inside (overlaps inside an
 * element blend twice, which a real compositing layer would not do).
 * Only boxes and fragments that cross the visible rectangle are drawn. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

typedef struct {
  gfx_surface *g;
  float sx, sy;             /* document point at the surface's (0, 0) */
  float alpha;              /* opacity multiplier */
  int cx0, cy0, cx1, cy1;   /* the current clip, in surface pixels */
  wdoc *doc;
  const wbox *canvas_bg;    /* the box whose background became the canvas: not painted again */
} pctx;

static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }
static unsigned with_alpha(pctx *P, unsigned c) {
  if (P->alpha >= 1) return c;
  unsigned a = (unsigned)lroundf(GFX_A(c) * P->alpha);
  return (c & 0x00FFFFFFu) | (a << 24);
}
static void apply_clip(pctx *P) { gfx_set_clip(P->g, P->cx0, P->cy0, P->cx1 - P->cx0, P->cy1 - P->cy0); }
static int X(pctx *P, float x) { return (int)lroundf(x - P->sx); }
static int Y(pctx *P, float y) { return (int)lroundf(y - P->sy); }

static void fill(pctx *P, float x, float y, float w, float h, unsigned c) {
  c = with_alpha(P, c);
  if (!GFX_A(c) || w <= 0 || h <= 0) return;
  int x0 = X(P, x), y0 = Y(P, y), x1 = X(P, x + w), y1 = Y(P, y + h);
  if (x1 <= x0) x1 = x0 + 1;
  if (y1 <= y0) y1 = y0 + 1;
  if (GFX_A(c) == 255) gfx_fill_rect(P->g, x0, y0, x1 - x0, y1 - y0, c);
  else gfx_blend_rect(P->g, x0, y0, x1 - x0, y1 - y0, c);
}

/* The horizontal inset of a rounded rectangle's edge at row dy from the top. */
static float corner_inset(float r, float d) {
  if (r <= 0 || d >= r) return 0;
  float t = r - d - 0.5f;
  return r - sqrtf(maxf(r * r - t * t, 0));
}
static unsigned lerp_color(unsigned a, unsigned b, float t) {
  t = minf(maxf(t, 0), 1);
  return GFX_RGBA((unsigned)lroundf(GFX_R(a) + (GFX_R(b) - (float)GFX_R(a)) * t), (unsigned)lroundf(GFX_G(a) + (GFX_G(b) - (float)GFX_G(a)) * t),
                  (unsigned)lroundf(GFX_B(a) + (GFX_B(b) - (float)GFX_B(a)) * t), (unsigned)lroundf(GFX_A(a) + (GFX_A(b) - (float)GFX_A(a)) * t));
}
static unsigned grad_at(const wstyle *s, float t) {
  int n = s->bg_ngrad;
  if (n <= 1) return s->bg_grad[0];
  float pos = t * (n - 1);
  int i = (int)pos;
  if (i >= n - 1) return s->bg_grad[n - 1];
  return lerp_color(s->bg_grad[i], s->bg_grad[i + 1], pos - i);
}

static void background(pctx *P, const wbox *b, float x, float y, float w, float h) {
  const wstyle *s = b->st;
  float r = s->radius[0];
  int same_r = s->radius[0] == s->radius[1] && s->radius[1] == s->radius[2] && s->radius[2] == s->radius[3];
  float rmax = minf(w, h) / 2;
  if (s->bg_ngrad >= 2) {
    float ang = fmodf(s->bg_grad_angle, 360); if (ang < 0) ang += 360;
    int horizontal = (ang > 45 && ang < 135) || (ang > 225 && ang < 315);
    int rev = (ang >= 315 || ang <= 45) || (ang > 225 && ang < 315);   /* "to top", "to left" run the other way */
    int y0 = Y(P, y), y1 = Y(P, y + h), x0 = X(P, x), x1 = X(P, x + w);
    for (int py = y0; py < y1; py++) {
      if (py < P->cy0 || py >= P->cy1) continue;
      float dy = (float)(py - y0) + 0.5f;
      float inset = 0;
      if (r > 0) {
        float rr = minf(r, rmax);
        if (dy < rr) inset = corner_inset(rr, dy);
        else if (h - dy < rr) inset = corner_inset(rr, h - dy);
      }
      if (horizontal) {
        for (int px = x0 + (int)inset; px < x1 - (int)inset; px++) {
          float t = ((float)(px - x0) + 0.5f) / maxf(w, 1);
          unsigned c = with_alpha(P, grad_at(s, rev ? 1 - t : t));
          if (GFX_A(c) == 255) gfx_fill_rect(P->g, px, py, 1, 1, c); else gfx_blend_rect(P->g, px, py, 1, 1, c);
        }
      } else {
        float t = dy / maxf(h, 1);
        unsigned c = with_alpha(P, grad_at(s, rev ? 1 - t : t));
        int a = x0 + (int)inset, z = x1 - (int)inset;
        if (GFX_A(c) == 255) gfx_fill_rect(P->g, a, py, z - a, 1, c); else gfx_blend_rect(P->g, a, py, z - a, 1, c);
      }
    }
    return;
  }
  unsigned c = with_alpha(P, s->bg_color);
  if (!GFX_A(c)) return;
  if (r > 0 && same_r) {
    int rr = (int)lroundf(minf(r, rmax));
    gfx_round_rect_fill(P->g, X(P, x), Y(P, y), X(P, x + w) - X(P, x), Y(P, y + h) - Y(P, y), rr, c);
    return;
  }
  if (r > 0 || s->radius[1] > 0 || s->radius[2] > 0 || s->radius[3] > 0) {
    /* different radii per corner: row spans */
    int y0 = Y(P, y), y1 = Y(P, y + h), x0 = X(P, x), x1 = X(P, x + w);
    for (int py = y0; py < y1; py++) {
      float dy = (float)(py - y0) + 0.5f;
      float il = 0, ir = 0;
      if (dy < s->radius[0]) il = corner_inset(minf(s->radius[0], rmax), dy);
      if (dy < s->radius[1]) ir = corner_inset(minf(s->radius[1], rmax), dy);
      if (h - dy < s->radius[3]) il = corner_inset(minf(s->radius[3], rmax), h - dy);
      if (h - dy < s->radius[2]) ir = corner_inset(minf(s->radius[2], rmax), h - dy);
      int a = x0 + (int)il, z = x1 - (int)ir;
      if (GFX_A(c) == 255) gfx_fill_rect(P->g, a, py, z - a, 1, c); else gfx_blend_rect(P->g, a, py, z - a, 1, c);
    }
    return;
  }
  fill(P, x, y, w, h, c);
}

static unsigned shade(unsigned c, float k) {
  float r = GFX_R(c) * k, g = GFX_G(c) * k, b = GFX_B(c) * k;
  if (k > 1) { r = GFX_R(c) + (255 - GFX_R(c)) * (k - 1); g = GFX_G(c) + (255 - GFX_G(c)) * (k - 1); b = GFX_B(c) + (255 - GFX_B(c)) * (k - 1); }
  return GFX_RGBA((unsigned)minf(r, 255), (unsigned)minf(g, 255), (unsigned)minf(b, 255), GFX_A(c));
}
static void border_side(pctx *P, int side, int style, unsigned c, float x, float y, float w, float h) {
  if (style == BS_DASHED || style == BS_DOTTED) {
    int horiz = side == 0 || side == 2;
    float th = horiz ? h : w, len = horiz ? w : h;
    float seg = style == BS_DOTTED ? th : maxf(th * 3, 3), gap = style == BS_DOTTED ? th : seg;
    for (float t = 0; t < len; t += seg + gap) {
      float l = minf(seg, len - t);
      if (horiz) fill(P, x + t, y, l, h, c); else fill(P, x, y + t, w, l, c);
    }
    return;
  }
  if (style == BS_DOUBLE && (w >= 3 || h >= 3)) {
    if (side == 0 || side == 2) { float t = h / 3; fill(P, x, y, w, t, c); fill(P, x, y + h - t, w, t, c); }
    else { float t = w / 3; fill(P, x, y, t, h, c); fill(P, x + w - t, y, t, h, c); }
    return;
  }
  fill(P, x, y, w, h, c);
}
static void borders(pctx *P, const wbox *b) {
  const wstyle *s = b->st;
  if (!(b->b[0] || b->b[1] || b->b[2] || b->b[3])) return;
  float x = b->x, y = b->y, w = b->w, h = b->h;
  unsigned c[4];
  for (int k = 0; k < 4; k++) {
    c[k] = s->bcolor[k];
    int st = s->bstyle[k];
    /* 3D styles: the light comes from the top left */
    int dark = (st == BS_INSET && (k == 0 || k == 3)) || (st == BS_OUTSET && (k == 1 || k == 2)) ||
               (st == BS_GROOVE && (k == 0 || k == 3)) || (st == BS_RIDGE && (k == 1 || k == 2));
    int light = (st == BS_INSET || st == BS_OUTSET || st == BS_GROOVE || st == BS_RIDGE) && !dark;
    if (dark) c[k] = shade(c[k], 0.6f);
    else if (light) c[k] = shade(c[k], 1.3f);
  }
  int uniform = b->b[0] == b->b[1] && b->b[1] == b->b[2] && b->b[2] == b->b[3] && c[0] == c[1] && c[1] == c[2] && c[2] == c[3] &&
                s->bstyle[0] == BS_SOLID && s->bstyle[1] == BS_SOLID && s->bstyle[2] == BS_SOLID && s->bstyle[3] == BS_SOLID;
  if (s->radius[0] > 0 && uniform) {
    int rr = (int)lroundf(minf(s->radius[0], minf(w, h) / 2));
    gfx_round_rect_stroke(P->g, X(P, x), Y(P, y), X(P, x + w) - X(P, x), Y(P, y + h) - Y(P, y), rr, (int)lroundf(b->b[0]), with_alpha(P, c[0]));
    return;
  }
  if (b->b[0] > 0) border_side(P, 0, s->bstyle[0], c[0], x, y, w, b->b[0]);
  if (b->b[2] > 0) border_side(P, 2, s->bstyle[2], c[2], x, y + h - b->b[2], w, b->b[2]);
  if (b->b[3] > 0) border_side(P, 3, s->bstyle[3], c[3], x, y + b->b[0], b->b[3], h - b->b[0] - b->b[2]);
  if (b->b[1] > 0) border_side(P, 1, s->bstyle[1], c[1], x + w - b->b[1], y + b->b[0], b->b[1], h - b->b[0] - b->b[2]);
}
static void shadow(pctx *P, const wbox *b) {
  const wstyle *s = b->st;
  if (!s->has_shadow) return;
  float blur = s->shadow.blur, sp = s->shadow.spread;
  float x = b->x + s->shadow.x - sp, y = b->y + s->shadow.y - sp, w = b->w + 2 * sp, h = b->h + 2 * sp;
  unsigned c = s->shadow.color;
  int layers = blur > 0 ? (int)minf(blur, 8) : 1;
  int r = (int)lroundf(s->radius[0]);
  for (int i = layers; i >= 1; i--) {
    float grow = blur * i / layers / 2;
    unsigned a = (unsigned)(GFX_A(c) / (float)layers);
    unsigned lc = with_alpha(P, (c & 0x00FFFFFFu) | (a << 24));
    if (!GFX_A(lc)) continue;
    int xx = X(P, x - grow), yy = Y(P, y - grow);
    gfx_round_rect_fill(P->g, xx, yy, X(P, x + w + grow) - xx, Y(P, y + h + grow) - yy, r + (int)grow, lc);
  }
}

/* Decorations come from the box and its inline ancestors (and the block
 * container they sit in). */
static void decorations(pctx *P, const wfrag *f, const wbox *tb) {
  int seen = 0;
  for (const wbox *a = tb; a; a = a->parent) {
    const wstyle *s = a->st;
    if (!s) break;
    if (s->decoration && !(seen & s->decoration & 7) && (a != tb || a->kind != BX_TEXT || 1)) {
      wfont *fn = f->font;
      float fs = fn ? fn->px : s->font_size;
      float th = maxf(1, roundf(fs / 14));
      unsigned c = with_alpha(P, s->deco_color ? s->deco_color : s->color);
      if (s->decoration & TD_UNDERLINE && !(seen & TD_UNDERLINE)) fill(P, f->x, f->baseline + maxf(1, fs * 0.12f), f->w, th, c);
      if (s->decoration & TD_LINE_THROUGH && !(seen & TD_LINE_THROUGH)) fill(P, f->x, f->baseline - fs * 0.3f, f->w, th, c);
      if (s->decoration & TD_OVERLINE && !(seen & TD_OVERLINE)) fill(P, f->x, f->baseline - (fn ? fn->ascent : fs * 0.8f), f->w, th, c);
      seen |= s->decoration;
    }
    /* decorations do not reach into inline-blocks, floats or positioned boxes from outside */
    if (a->kind == BX_BLOCK && (a->inline_level || a->is_float || a->positioned)) break;
    if (a->kind == BX_BLOCK && a != tb && a->parent && a->parent->kind == BX_BLOCK && !a->anon) { /* keep going up through blocks */ }
  }
}

static wlayout *sel_layout;   /* the layout being painted, for the selection */
/* The selected byte range of fragment i of block b, or 0. */
static int selected(const wbox *b, int i, int *s0, int *s1) {
  wlayout *l = sel_layout;
  if (!l || l->sel_a < 0 || !l->order) return 0;
  int a = l->sel_a, ao = l->sel_ao, z = l->sel_b, zo = l->sel_bo;
  if (a > z || (a == z && ao > zo)) { int t = a; a = z; z = t; t = ao; ao = zo; zo = t; }
  for (int k = a; k <= z && k < l->norder; k++)
    if (l->order[k].blk == b && l->order[k].idx == i) {
      *s0 = k == a ? ao : 0;
      *s1 = k == z ? zo : b->frags[i].n;
      return *s1 > *s0;
    }
  return 0;
}
static void paint_frags(pctx *P, const wbox *b) {
  float vy0 = P->sy, vy1 = P->sy + P->g->h;
  for (int i = 0; i < b->nfrags; i++) {
    const wfrag *f = &b->frags[i];
    if (f->kind != FR_INLINE_BOX) continue;
    if (f->y + f->h < vy0 || f->y > vy1) continue;
    const wbox *ib = f->box;
    if (!ib || ib->st->visibility) continue;
    const wstyle *s = ib->st;
    if (GFX_A(s->bg_color) || s->bg_ngrad) {
      wbox tmp = *ib;
      tmp.x = f->x; tmp.y = f->y; tmp.w = f->w; tmp.h = f->h;
      background(P, &tmp, f->x, f->y, f->w, f->h);
    }
    /* borders: left only on the first piece, right only on the last */
    if (ib->b[0] > 0) border_side(P, 0, s->bstyle[0], s->bcolor[0], f->x, f->y, f->w, ib->b[0]);
    if (ib->b[2] > 0) border_side(P, 2, s->bstyle[2], s->bcolor[2], f->x, f->y + f->h - ib->b[2], f->w, ib->b[2]);
    if (f->first && ib->b[3] > 0) border_side(P, 3, s->bstyle[3], s->bcolor[3], f->x, f->y, ib->b[3], f->h);
    if (f->last && ib->b[1] > 0) border_side(P, 1, s->bstyle[1], s->bcolor[1], f->x + f->w - ib->b[1], f->y, ib->b[1], f->h);
  }
  for (int i = 0; i < b->nfrags; i++) {
    const wfrag *f = &b->frags[i];
    if (f->kind != FR_TEXT || !f->n) continue;
    if (f->y + f->h < vy0 || f->y > vy1) continue;
    const wbox *tb = f->box;
    const wstyle *s = tb ? tb->st : b->st;
    if (s->visibility) continue;
    unsigned c = with_alpha(P, s->color);
    int s0, s1;
    if (selected(b, i, &s0, &s1)) {
      float x0 = f->x + font_width(f->font, f->s, s0, s->letter_spacing, s->word_spacing);
      float x1 = f->x + font_width(f->font, f->s, s1, s->letter_spacing, s->word_spacing);
      fill(P, x0, f->y, x1 - x0, f->h, GFX_RGBA(51, 144, 255, 110));
    }
    if (GFX_A(c)) {
      gfx_surface *g = P->g;
      /* text-overflow: ellipsis in a clipping block: cut at the content edge with "\xe2\x80\xa6" */
      float right = b->x + b->w - b->b[1] - b->p[1];
      if (b->st->text_overflow && b->clips && f->x + f->w > right + 0.5f) {
        if (f->x >= right) continue;
        float ell = font_width(f->font, "\xe2\x80\xa6", 3, 0, 0);
        const char *p = f->s, *e = f->s + f->n;
        float pen = f->x;
        while (p < e) {
          const char *q = p;
          wutf8_next(&q, e);
          float w = font_width(f->font, p, (int)(q - p), s->letter_spacing, s->word_spacing);
          if (pen + w > right - ell) break;
          pen += w;
          p = q;
        }
        float x = font_draw(g, f->font, f->x - P->sx, f->baseline - P->sy, f->s, (int)(p - f->s), c, s->letter_spacing, s->word_spacing);
        font_draw(g, f->font, x, f->baseline - P->sy, "\xe2\x80\xa6", 3, c, 0, 0);
        continue;
      }
      font_draw(g, f->font, f->x - P->sx, f->baseline - P->sy, f->s, f->n, c, s->letter_spacing, s->word_spacing);
    }
    decorations(P, f, tb ? tb : b);
  }
}

/* The marker of an outside list item, left of its first line. */
static int first_baseline(const wbox *b, float *bl, wfont **font) {
  for (int i = 0; i < b->nfrags; i++) if (b->frags[i].kind == FR_TEXT) { *bl = b->frags[i].baseline; *font = b->frags[i].font; return 1; }
  for (const wbox *c = b->first; c; c = c->next) if (!c->positioned && !c->is_float && first_baseline(c, bl, font)) return 1;
  return 0;
}
static void marker(pctx *P, const wbox *b) {
  const wstyle *s = b->st;
  if (s->list_style_type == LS_NONE || s->list_style_pos == 1 || s->visibility) return;
  float bl; wfont *f = NULL;
  wfont *own = font_get(s->font_family, s->font_weight, s->font_italic, s->font_size);
  if (!first_baseline(b, &bl, &f)) { bl = b->y + b->b[0] + b->p[0] + (own ? own->ascent : s->font_size * 0.8f); }
  f = own;
  unsigned c = with_alpha(P, s->color);
  float x = b->x + b->b[3] + b->p[3];
  int t = s->list_style_type;
  if (t == LS_DISC || t == LS_CIRCLE || t == LS_SQUARE) {
    float d = maxf(4, s->font_size * 0.35f);
    float mx = x - s->font_size * 0.65f - d / 2, my = bl - s->font_size * 0.3f - d / 2;
    int ix = X(P, mx), iy = Y(P, my), id = (int)lroundf(d);
    if (t == LS_SQUARE) gfx_fill_rect(P->g, ix, iy, id, id, c);
    else if (t == LS_DISC) gfx_round_rect_fill(P->g, ix, iy, id, id, id / 2, c);
    else gfx_round_rect_stroke(P->g, ix, iy, id, id, id / 2, 1, c);
    return;
  }
  wbuf o = {0};
  extern void layout_marker_text(const wstyle *s, int index, wbuf *o);
  layout_marker_text(s, b->list_index, &o);
  if (o.len && f) {
    float w = font_width(f, o.p, o.len, 0, 0);
    font_draw(P->g, f, x - w - s->font_size * 0.3f - P->sx, bl - P->sy, o.p, o.len, c, 0, 0);
  }
  wbuf_free(&o);
}

/* Form controls and other replaced elements. */
static const char *selected_option(const wnode *sel, wbuf *out) {
  const wnode *first = NULL, *chosen = NULL;
  for (const wnode *o = sel->first; o; o = o->next) {
    const wnode *opts[2] = { o, NULL };
    if (o->type == N_ELEM && o->tag == A_optgroup) opts[0] = o->first;
    for (const wnode *x = opts[0]; x; x = o->tag == A_optgroup ? x->next : NULL) {
      if (x->type == N_ELEM && x->tag == A_option) {
        if (!first) first = x;
        if (dom_attr(x, A_selected) || (x->state & ST_CHECKED)) chosen = x;
      }
      if (o->tag != A_optgroup) break;
    }
  }
  if (!chosen) chosen = first;
  if (chosen) dom_text_content(chosen, out);
  return out->p ? out->p : "";
}
static void replaced(pctx *P, const wbox *b) {
  const wnode *n = b->node;
  const wstyle *s = b->st;
  float x = b->x + b->b[3] + b->p[3], y = b->y + b->b[0] + b->p[0];
  float w = b->w - b->b[1] - b->b[3] - b->p[1] - b->p[3], h = b->h - b->b[0] - b->b[2] - b->p[0] - b->p[2];
  if (!n) return;
  wfont *f = font_get(s->font_family, s->font_weight, s->font_italic, s->font_size);
  unsigned fg = with_alpha(P, s->color);
  if (n->tag == A_img) {
    if (b->img && b->iw > 0 && b->ih > 0) {
      /* bilinear scaling into the content box (16.16 fixed point); 1:1 copies are exact */
      int x0 = X(P, x), y0 = Y(P, y), dw = (int)lroundf(w), dh = (int)lroundf(h);
      if (dw <= 0 || dh <= 0) return;
      int iw = b->iw, ih = b->ih;
      long stepx = ((long)iw << 16) / dw, stepy = ((long)ih << 16) / dh;
      int alpha_mul = (int)lroundf(P->alpha * 256);
      for (int j = 0; j < dh; j++) {
        int py = y0 + j;
        if (py < P->cy0 || py >= P->cy1) continue;
        long fy = j * stepy + stepy / 2 - 32768;
        if (fy < 0) fy = 0;
        int sy0 = (int)(fy >> 16), sy1 = sy0 + 1 < ih ? sy0 + 1 : sy0;
        unsigned wy = (unsigned)(fy >> 8) & 255;
        if (dh == ih) { sy0 = sy1 = j; wy = 0; }
        const unsigned *r0 = b->img + (long)sy0 * iw, *r1 = b->img + (long)sy1 * iw;
        unsigned *drow = &P->g->px[py * P->g->stride];
        for (int i = 0; i < dw; i++) {
          int px = x0 + i;
          if (px < P->cx0 || px >= P->cx1) continue;
          long fx = i * stepx + stepx / 2 - 32768;
          if (fx < 0) fx = 0;
          int sx0 = (int)(fx >> 16), sx1 = sx0 + 1 < iw ? sx0 + 1 : sx0;
          unsigned wx = (unsigned)(fx >> 8) & 255;
          if (dw == iw) { sx0 = sx1 = i; wx = 0; }
          unsigned c00 = r0[sx0], c01 = r0[sx1], c10 = r1[sx0], c11 = r1[sx1];
          unsigned out = 0;
          for (int sh = 0; sh < 32; sh += 8) {
            unsigned a = (c00 >> sh) & 255, bb = (c01 >> sh) & 255, cc = (c10 >> sh) & 255, dd = (c11 >> sh) & 255;
            unsigned top = a * (256 - wx) + bb * wx, bot = cc * (256 - wx) + dd * wx;
            out |= (((top * (256 - wy) + bot * wy) >> 16) & 255) << sh;
          }
          unsigned a = (GFX_A(out) * (unsigned)alpha_mul) >> 8;
          if (!a) continue;
          drow[px] = a >= 255 ? out | 0xFF000000u : gfx_blend_px(drow[px], out, a) | 0xFF000000u;
        }
      }
      return;
    }
    /* no image data: a light frame and the alt text */
    gfx_round_rect_stroke(P->g, X(P, x), Y(P, y), (int)lroundf(w), (int)lroundf(h), 0, 1, with_alpha(P, GFX_RGB(192, 192, 192)));
    const char *alt = dom_attr(n, A_alt);
    if (alt && f && w > 8 && h > 8) {
      int save[4] = { P->cx0, P->cy0, P->cx1, P->cy1 };
      P->cx0 = (int)maxf(P->cx0, X(P, x)); P->cy0 = (int)maxf(P->cy0, Y(P, y)); P->cx1 = (int)minf(P->cx1, X(P, x + w)); P->cy1 = (int)minf(P->cy1, Y(P, y + h));
      apply_clip(P);
      font_draw(P->g, f, x + 3 - P->sx, y + 3 + f->ascent - P->sy, alt, (int)strlen(alt), fg, 0, 0);
      P->cx0 = save[0]; P->cy0 = save[1]; P->cx1 = save[2]; P->cy1 = save[3];
      apply_clip(P);
    }
    return;
  }
  if (n->tag == A_input) {
    const char *type = dom_attr(n, A_type);
    if (type && (wstrieq(type, "checkbox") || wstrieq(type, "radio"))) {
      int on = (n->state & ST_CHECKED) != 0;
      unsigned accent = with_alpha(P, GFX_RGB(0, 117, 255));
      if (on) {
        if (wstrieq(type, "checkbox")) {
          gfx_round_rect_fill(P->g, X(P, b->x), Y(P, b->y), (int)lroundf(b->w), (int)lroundf(b->h), 2, accent);
          unsigned wh = with_alpha(P, GFX_RGB(255, 255, 255));
          float cx_ = b->x, cy_ = b->y, sw = b->w;
          gfx_line_aa(P->g, cx_ + sw * 0.22f - P->sx, cy_ + sw * 0.52f - P->sy, cx_ + sw * 0.42f - P->sx, cy_ + sw * 0.72f - P->sy, wh);
          gfx_line_aa(P->g, cx_ + sw * 0.42f - P->sx, cy_ + sw * 0.72f - P->sy, cx_ + sw * 0.78f - P->sx, cy_ + sw * 0.3f - P->sy, wh);
          gfx_line_aa(P->g, cx_ + sw * 0.22f - P->sx, cy_ + sw * 0.56f - P->sy, cx_ + sw * 0.42f - P->sx, cy_ + sw * 0.76f - P->sy, wh);
          gfx_line_aa(P->g, cx_ + sw * 0.42f - P->sx, cy_ + sw * 0.76f - P->sy, cx_ + sw * 0.78f - P->sx, cy_ + sw * 0.34f - P->sy, wh);
        } else {
          int d = (int)lroundf(b->w);
          gfx_round_rect_stroke(P->g, X(P, b->x), Y(P, b->y), d, d, d / 2, 2, accent);
          int id = d / 2;
          gfx_round_rect_fill(P->g, X(P, b->x) + (d - id) / 2, Y(P, b->y) + (d - id) / 2, id, id, id / 2, accent);
        }
      }
      return;
    }
    if (type && (wstrieq(type, "range"))) {
      float mid = y + h / 2;
      fill(P, x, mid - 2, w, 4, GFX_RGB(200, 200, 200));
      const char *v = n->form_value ? n->form_value : dom_attr(n, A_value);
      float t = v ? (float)atof(v) / 100 : 0.5f;
      int d = (int)lroundf(h);
      gfx_round_rect_fill(P->g, X(P, x + (w - d) * minf(maxf(t, 0), 1)), Y(P, y), d, d, d / 2, with_alpha(P, GFX_RGB(0, 117, 255)));
      return;
    }
    if (type && wstrieq(type, "color")) { unsigned c; ctoken t = {0}; (void)t; (void)c; fill(P, x, y, w, h, GFX_RGB(0, 0, 0)); return; }
    /* a text field: the value (or the placeholder), clipped, with the caret when focused */
    const char *v = n->form_value ? n->form_value : dom_attr(n, A_value);
    int placeholder = 0;
    if ((!v || !*v) && dom_attr(n, A_placeholder)) { v = dom_attr(n, A_placeholder); placeholder = 1; }
    wbuf masked = {0};
    if (v && type && wstrieq(type, "password") && !placeholder) { for (const char *p = v; *p; p++) if (((unsigned char)*p & 0xC0) != 0x80) wbuf_puts(&masked, "\xe2\x80\xa2"); v = masked.p ? masked.p : ""; }
    int save[4] = { P->cx0, P->cy0, P->cx1, P->cy1 };
    P->cx0 = (int)maxf(P->cx0, X(P, x)); P->cy0 = (int)maxf(P->cy0, Y(P, b->y)); P->cx1 = (int)minf(P->cx1, X(P, x + w)); P->cy1 = (int)minf(P->cy1, Y(P, b->y + b->h));
    apply_clip(P);
    float base = y + (h - (f ? f->ascent + f->descent : s->font_size)) / 2 + (f ? f->ascent : s->font_size * 0.8f);
    float tw = v && f ? font_width(f, v, (int)strlen(v), 0, 0) : 0;
    float scroll = tw > w - 2 ? tw - w + 2 : 0;
    if (v && f) font_draw(P->g, f, x - scroll - P->sx, base - P->sy, v, (int)strlen(v), placeholder ? with_alpha(P, GFX_RGB(117, 117, 117)) : fg, 0, 0);
    if (P->doc && P->doc->focus == n && f) {
      float cxp = x + (placeholder ? 0 : tw) - scroll;
      fill(P, cxp, base - f->ascent, 1, f->ascent + f->descent, fg);
    }
    P->cx0 = save[0]; P->cy0 = save[1]; P->cx1 = save[2]; P->cy1 = save[3];
    apply_clip(P);
    wbuf_free(&masked);
    return;
  }
  if (n->tag == A_textarea) {
    wbuf t = {0};
    const char *v = n->form_value;
    if (!v) { dom_text_content(n, &t); v = t.p ? t.p : ""; }
    int save[4] = { P->cx0, P->cy0, P->cx1, P->cy1 };
    P->cx0 = (int)maxf(P->cx0, X(P, x)); P->cy0 = (int)maxf(P->cy0, Y(P, y)); P->cx1 = (int)minf(P->cx1, X(P, x + w)); P->cy1 = (int)minf(P->cy1, Y(P, y + h));
    apply_clip(P);
    if (f) {
      float lh = f->ascent + f->descent + f->line_gap, ly = y + f->ascent;
      const char *p = v;
      while (*p) {
        const char *e = strchr(p, '\n');
        int len = e ? (int)(e - p) : (int)strlen(p);
        font_draw(P->g, f, x - P->sx, ly - P->sy, p, len, fg, 0, 0);
        ly += lh;
        if (!e) break;
        p = e + 1;
      }
    }
    P->cx0 = save[0]; P->cy0 = save[1]; P->cx1 = save[2]; P->cy1 = save[3];
    apply_clip(P);
    wbuf_free(&t);
    return;
  }
  if (n->tag == A_select) {
    wbuf t = {0};
    const char *v = selected_option(n, &t);
    if (f) {
      float base = y + (h - (f->ascent + f->descent)) / 2 + f->ascent;
      font_draw(P->g, f, x + 2 - P->sx, base - P->sy, v, (int)strlen(v), fg, 0, 0);
      /* the arrow */
      float ax = x + w - 12, ay = y + h / 2 - 2;
      gfx_line_aa(P->g, ax - P->sx, ay - P->sy, ax + 4 - P->sx, ay + 4 - P->sy, fg);
      gfx_line_aa(P->g, ax + 4 - P->sx, ay + 4 - P->sy, ax + 8 - P->sx, ay - P->sy, fg);
    }
    wbuf_free(&t);
    return;
  }
  if (n->tag == A_progress || n->tag == A_meter) {
    const char *v = dom_attr(n, A_value), *m = dom_attr(n, A_max);
    float val = v ? (float)atof(v) : 0, mx = m ? (float)atof(m) : 1;
    if (mx <= 0) mx = 1;
    fill(P, x, y, w * minf(maxf(val / mx, 0), 1), h, n->tag == A_meter ? GFX_RGB(0, 160, 64) : GFX_RGB(0, 117, 255));
    return;
  }
  /* canvas, video, iframe, svg ...: a frame, so the space is visible */
  gfx_round_rect_stroke(P->g, X(P, x), Y(P, y), (int)lroundf(w), (int)lroundf(h), 0, 1, with_alpha(P, GFX_RGB(200, 200, 200)));
}

/* ------------------------------------------------------------ the walk */
typedef struct { const wbox **v; int n, cap; } blist;
static void blist_add(blist *l, const wbox *b) {
  if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 16; l->v = realloc(l->v, sizeof *l->v * (size_t)l->cap); }
  l->v[l->n++] = b;
}
static int zof(const wbox *b) { return b->st->z_auto ? 0 : b->st->z_index; }
static void paint_layer(pctx *P, const wbox *b, blist *deferred);
static void paint_deferred(pctx *P, blist *l) {
  /* stable sort by z-index */
  for (int i = 1; i < l->n; i++) for (int j = i; j > 0 && zof(l->v[j - 1]) > zof(l->v[j]); j--) { const wbox *t = l->v[j]; l->v[j] = l->v[j - 1]; l->v[j - 1] = t; }
  for (int i = 0; i < l->n; i++) {
    blist inner = {0};
    const wbox *b = l->v[i];
    float save_sy = P->sy, save_sx = P->sx;
    if (b->fixed) { P->sy = 0; P->sx = 0; }   /* fixed boxes stay put on the screen */
    paint_layer(P, b, &inner);
    paint_deferred(P, &inner);
    P->sy = save_sy; P->sx = save_sx;
    free(inner.v);
  }
}
static void paint_children(pctx *P, const wbox *b, blist *deferred) {
  /* floats after in-flow blocks, as in the standard's order */
  for (int pass = 0; pass < 2; pass++)
    for (const wbox *c = b->first; c; c = c->next) {
      if (c->kind == BX_TEXT || c->kind == BX_INLINE || c->kind == BX_BR) {
        /* inline boxes paint through the block's fragments; atomic children inside them are boxes */
        if (c->kind == BX_INLINE && pass == 0) paint_children(P, c, deferred);
        continue;
      }
      if (c->positioned) { if (pass == 0) blist_add(deferred, c); continue; }
      if ((pass == 1) != (c->is_float != 0)) continue;
      paint_layer(P, c, deferred);
    }
}
static void paint_layer(pctx *P, const wbox *b, blist *deferred) {
  const wstyle *s = b->st;
  /* sticky with a top offset: stays at that distance from the top of the view
   * while its containing block is still on screen */
  if (s->position == POS_STICKY && s->inset[0].kind == L_LEN && b->parent) {
    float top = s->inset[0].px, dy = P->sy + top - b->y;
    const wbox *cb = b->parent;
    float limit = cb->y + cb->h - (b->y + b->h);
    if (dy > limit) dy = limit;
    if (dy > 0) {
      float save_sy = P->sy;
      P->sy -= dy;
      wbox tmp = *b;
      tmp.st = (wstyle *)s;
      ((wstyle *)s)->position = POS_RELATIVE;   /* paint it once, not again through this branch */
      paint_layer(P, &tmp, deferred);
      ((wstyle *)s)->position = POS_STICKY;
      P->sy = save_sy;
      return;
    }
  }
  float save_alpha = P->alpha;
  P->alpha *= s->opacity;
  if (P->alpha <= 0.003f) { P->alpha = save_alpha; return; }
  int visible = !s->visibility;
  /* cull: a box far outside the view with no visible overflow paints nothing */
  int outside = b->y > P->sy + P->g->h || b->y + b->h < P->sy;
  if (b->kind != BX_INLINE && visible && !outside) {
    shadow(P, b);
    if (b != P->canvas_bg) background(P, b, b->x, b->y, b->w, b->h);
    borders(P, b);
    if (b->kind == BX_REPLACED) replaced(P, b);
    if (b->display == D_LIST_ITEM) marker(P, b);
  }
  int save[4] = { P->cx0, P->cy0, P->cx1, P->cy1 };
  if (b->clips && b->parent) {
    int x0 = X(P, b->x + b->b[3]), y0 = Y(P, b->y + b->b[0]), x1 = X(P, b->x + b->w - b->b[1]), y1 = Y(P, b->y + b->h - b->b[2]);
    P->cx0 = x0 > P->cx0 ? x0 : P->cx0; P->cy0 = y0 > P->cy0 ? y0 : P->cy0;
    P->cx1 = x1 < P->cx1 ? x1 : P->cx1; P->cy1 = y1 < P->cy1 ? y1 : P->cy1;
    if (P->cx1 < P->cx0) P->cx1 = P->cx0;
    if (P->cy1 < P->cy0) P->cy1 = P->cy0;
    apply_clip(P);
  }
  paint_frags(P, b);
  paint_children(P, b, deferred);
  /* a focused form control gets a ring */
  if (b->node && P->doc && P->doc->focus == b->node && b->node->type == N_ELEM && (b->node->tag == A_input || b->node->tag == A_textarea || b->node->tag == A_select || b->node->tag == A_button || b->node->tag == A_a)) {
    unsigned ring = with_alpha(P, GFX_RGB(16, 108, 220));
    gfx_round_rect_stroke(P->g, X(P, b->x) - 2, Y(P, b->y) - 2, (int)lroundf(b->w) + 4, (int)lroundf(b->h) + 4, 3, 2, ring);
  }
  if (b->clips && b->parent) { P->cx0 = save[0]; P->cy0 = save[1]; P->cx1 = save[2]; P->cy1 = save[3]; apply_clip(P); }
  P->alpha = save_alpha;
}

void paint_document(wlayout *l, gfx_surface *g, float sx, float sy) {
  pctx P = { g, sx, sy, 1, 0, 0, g->w, g->h, NULL, NULL };
  sel_layout = l;
  /* the canvas: the root's background, or body's when the root has none */
  unsigned canvas = GFX_RGB(255, 255, 255);
  const wbox *html = l && l->root ? l->root->first : NULL;
  if (html && html->node) P.doc = html->node->doc;
  const wbox *bg_from = NULL;
  if (html && (GFX_A(html->st->bg_color) || html->st->bg_ngrad)) bg_from = html;
  else if (html) for (const wbox *c = html->first; c; c = c->next) if (c->node && c->node->tag == A_body) { if (GFX_A(c->st->bg_color) || c->st->bg_ngrad) bg_from = c; break; }
  if (bg_from && !bg_from->st->bg_ngrad && GFX_A(bg_from->st->bg_color) == 255) canvas = bg_from->st->bg_color;
  gfx_reset_clip(g);
  gfx_clear(g, canvas);
  if (bg_from && (bg_from->st->bg_ngrad || GFX_A(bg_from->st->bg_color) < 255)) {
    wbox tmp = *bg_from;
    float h = maxf(l->height, sy + g->h);
    background(&P, &tmp, 0, 0, l->width, h);
  }
  if (!html) return;
  /* the element whose background became the canvas does not paint it again
   * (a flag, not a change to its style: styles are shared) */
  P.canvas_bg = bg_from;
  blist deferred = {0};
  paint_layer(&P, html, &deferred);
  paint_deferred(&P, &deferred);
  free(deferred.v);
  gfx_reset_clip(g);
}
