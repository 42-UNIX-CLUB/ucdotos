// SPDX-License-Identifier: GPL-2.0-or-later
/* The cascade: a computed style for every element.
 *
 * Sources, in cascade order: the built-in style sheet (written from the HTML
 * standard's rendering section), presentational attributes (bgcolor, align,
 * <font> ...), author style sheets in document order, the style attribute;
 * then !important declarations. Rules are indexed by the id, class or tag of
 * their rightmost compound, so an element only tests rules that can match.
 * Custom properties are inherited and substituted into var() before a value
 * is read. calc() folds to "px + percent", resolved later by layout. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

/* ------------------------------------------------- the built-in style sheet */
static const char ua_css[] =
  "html, address, blockquote, body, center, dialog, div, figure, figcaption, footer, form, header, hr,"
  " legend, listing, main, p, plaintext, pre, search, xmp, details, summary, article, aside, h1, h2, h3, h4, h5, h6,"
  " hgroup, nav, section, dir, dd, dl, dt, menu, ol, ul, fieldset, optgroup { display: block; }"
  "head, script, style, title, meta, link, base, template, noscript, datalist, param, source, track, area, map,"
  " noframes, noembed, [hidden], input[type=hidden], dialog:not([open]), rp { display: none; }"
  "li { display: list-item; }"
  "table { display: table; border-spacing: 2px; border-collapse: separate; box-sizing: border-box; text-indent: 0; }"
  "caption { display: table-caption; text-align: center; }"
  "colgroup { display: table-column-group; } col { display: table-column; }"
  "thead { display: table-header-group; vertical-align: middle; } tbody { display: table-row-group; vertical-align: middle; }"
  "tfoot { display: table-footer-group; vertical-align: middle; } tr { display: table-row; vertical-align: inherit; }"
  "td, th { display: table-cell; padding: 1px; vertical-align: inherit; } th { font-weight: bold; text-align: center; }"
  "body { margin: 8px; } p, dl, multicol { margin: 1em 0; } dd { margin-left: 40px; }"
  "blockquote, figure { margin: 1em 40px; } address { font-style: italic; }"
  "dir, menu, ol, ul { margin: 1em 0; padding-left: 40px; } ol { list-style-type: decimal; }"
  "ul, menu, dir { list-style-type: disc; }"
  "ol ul, ul ul, menu ul, dir ul, ol menu, ul menu { list-style-type: circle; }"
  "ol ol ul, ol ul ul, ul ol ul, ul ul ul { list-style-type: square; }"
  "dir dir, dir dl, dir menu, dir ol, dir ul, dl dir, dl dl, dl menu, dl ol, dl ul, menu dir, menu dl, menu menu, menu ol,"
  " menu ul, ol dir, ol dl, ol menu, ol ol, ol ul, ul dir, ul dl, ul menu, ul ol, ul ul { margin-top: 0; margin-bottom: 0; }"
  "h1 { font-size: 2em; margin: 0.67em 0; } h2 { font-size: 1.5em; margin: 0.83em 0; } h3 { font-size: 1.17em; margin: 1em 0; }"
  "h4 { margin: 1.33em 0; } h5 { font-size: 0.83em; margin: 1.67em 0; } h6 { font-size: 0.67em; margin: 2.33em 0; }"
  "h1, h2, h3, h4, h5, h6, b, strong { font-weight: bold; }"
  "article h1, aside h1, nav h1, section h1 { font-size: 1.5em; margin: 0.83em 0; }"
  "hr { color: gray; border-style: inset; border-width: 1px; margin: 0.5em auto; overflow: hidden; }"
  "pre, listing, xmp, plaintext { white-space: pre; margin: 1em 0; }"
  "pre, code, kbd, samp, tt, listing, xmp, plaintext { font-family: monospace; font-size: 0.8125em; }"
  "pre code, pre kbd, pre samp, pre tt { font-size: 1em; }"
  "i, cite, em, var, dfn { font-style: italic; }"
  "u, ins { text-decoration: underline; } s, strike, del { text-decoration: line-through; }"
  "small { font-size: smaller; } big { font-size: larger; }"
  "sub { vertical-align: sub; font-size: smaller; } sup { vertical-align: super; font-size: smaller; }"
  "mark { background-color: #ff0; color: black; }"
  "a:link, a:visited { color: #0000ee; text-decoration: underline; cursor: pointer; }"
  "a:link:active { color: #ee0000; }"
  "abbr[title] { text-decoration: underline dotted; }"
  "q::before { content: open-quote; } q::after { content: close-quote; }"
  "center { text-align: center; } nobr { white-space: nowrap; }"
  "img { display: inline-block; } iframe { border: 2px inset; width: 300px; height: 150px; display: inline-block; }"
  "video, canvas, object, embed, svg { display: inline-block; }"
  "fieldset { margin: 0 2px; padding: 0.35em 0.75em 0.625em; border: 2px groove #c0c0c0; }"
  "legend { padding: 0 2px; }"
  "input, select, textarea, button { display: inline-block; font-family: sans-serif; font-size: 13.333px;"
  " color: black; letter-spacing: normal; word-spacing: normal; line-height: normal; text-transform: none;"
  " text-indent: 0; text-align: start; box-sizing: border-box; }"
  "input, textarea { border: 2px inset #767676; background-color: white; padding: 1px 2px; }"
  "input[type=text], input[type=search], input[type=email], input[type=url], input[type=password], input[type=number],"
  " input[type=tel], input:not([type]) { width: 160px; }"
  "textarea { white-space: pre-wrap; width: 182px; height: 36px; font-family: monospace; }"
  "button, input[type=submit], input[type=button], input[type=reset] { border: 2px outset #767676;"
  " background-color: #efefef; padding: 1px 6px; text-align: center; }"
  "input[type=checkbox], input[type=radio] { width: 13px; height: 13px; margin: 3px 3px 3px 4px; padding: 0; border: 1px solid #767676; }"
  "input[type=radio] { border-radius: 50%; }"
  "select { border: 1px solid #767676; background-color: white; padding: 1px 2px; }"
  "option { display: none; } select option[selected] { display: none; }"
  "progress, meter { display: inline-block; width: 10em; height: 1em; background-color: #e6e6e6; }"
  "details > summary:first-of-type { display: list-item; list-style-type: disclosure-closed; }"
  "details[open] > summary:first-of-type { list-style-type: disclosure-open; }"
  "details:not([open]) > :not(summary:first-of-type) { display: none; }"
  "ruby { display: ruby; } rt { font-size: 50%; }"
  "bdi, output { unicode-bidi: isolate; }"
  "dialog[open] { position: absolute; left: 0; right: 0; margin: auto; border: solid; padding: 1em; background: white; color: black; }"
  "marquee { display: inline-block; }";

static wsheet *ua;
wsheet *style_ua_sheet(void) {
  if (!ua) { ua = css_parse(ua_css, (int)sizeof ua_css - 1, NULL); ua->origin = 0; }
  return ua;
}

/* ------------------------------------------------------------------ colours */
typedef struct { const char *name; unsigned rgb; } named_color;
static const named_color colors[] = {
  {"aliceblue", 0xf0f8ff}, {"antiquewhite", 0xfaebd7}, {"aqua", 0x00ffff}, {"aquamarine", 0x7fffd4}, {"azure", 0xf0ffff},
  {"beige", 0xf5f5dc}, {"bisque", 0xffe4c4}, {"black", 0x000000}, {"blanchedalmond", 0xffebcd}, {"blue", 0x0000ff},
  {"blueviolet", 0x8a2be2}, {"brown", 0xa52a2a}, {"burlywood", 0xdeb887}, {"cadetblue", 0x5f9ea0}, {"chartreuse", 0x7fff00},
  {"chocolate", 0xd2691e}, {"coral", 0xff7f50}, {"cornflowerblue", 0x6495ed}, {"cornsilk", 0xfff8dc}, {"crimson", 0xdc143c},
  {"cyan", 0x00ffff}, {"darkblue", 0x00008b}, {"darkcyan", 0x008b8b}, {"darkgoldenrod", 0xb8860b}, {"darkgray", 0xa9a9a9},
  {"darkgreen", 0x006400}, {"darkgrey", 0xa9a9a9}, {"darkkhaki", 0xbdb76b}, {"darkmagenta", 0x8b008b},
  {"darkolivegreen", 0x556b2f}, {"darkorange", 0xff8c00}, {"darkorchid", 0x9932cc}, {"darkred", 0x8b0000},
  {"darksalmon", 0xe9967a}, {"darkseagreen", 0x8fbc8f}, {"darkslateblue", 0x483d8b}, {"darkslategray", 0x2f4f4f},
  {"darkslategrey", 0x2f4f4f}, {"darkturquoise", 0x00ced1}, {"darkviolet", 0x9400d3}, {"deeppink", 0xff1493},
  {"deepskyblue", 0x00bfff}, {"dimgray", 0x696969}, {"dimgrey", 0x696969}, {"dodgerblue", 0x1e90ff},
  {"firebrick", 0xb22222}, {"floralwhite", 0xfffaf0}, {"forestgreen", 0x228b22}, {"fuchsia", 0xff00ff},
  {"gainsboro", 0xdcdcdc}, {"ghostwhite", 0xf8f8ff}, {"gold", 0xffd700}, {"goldenrod", 0xdaa520}, {"gray", 0x808080},
  {"green", 0x008000}, {"greenyellow", 0xadff2f}, {"grey", 0x808080}, {"honeydew", 0xf0fff0}, {"hotpink", 0xff69b4},
  {"indianred", 0xcd5c5c}, {"indigo", 0x4b0082}, {"ivory", 0xfffff0}, {"khaki", 0xf0e68c}, {"lavender", 0xe6e6fa},
  {"lavenderblush", 0xfff0f5}, {"lawngreen", 0x7cfc00}, {"lemonchiffon", 0xfffacd}, {"lightblue", 0xadd8e6},
  {"lightcoral", 0xf08080}, {"lightcyan", 0xe0ffff}, {"lightgoldenrodyellow", 0xfafad2}, {"lightgray", 0xd3d3d3},
  {"lightgreen", 0x90ee90}, {"lightgrey", 0xd3d3d3}, {"lightpink", 0xffb6c1}, {"lightsalmon", 0xffa07a},
  {"lightseagreen", 0x20b2aa}, {"lightskyblue", 0x87cefa}, {"lightslategray", 0x778899}, {"lightslategrey", 0x778899},
  {"lightsteelblue", 0xb0c4de}, {"lightyellow", 0xffffe0}, {"lime", 0x00ff00}, {"limegreen", 0x32cd32}, {"linen", 0xfaf0e6},
  {"magenta", 0xff00ff}, {"maroon", 0x800000}, {"mediumaquamarine", 0x66cdaa}, {"mediumblue", 0x0000cd},
  {"mediumorchid", 0xba55d3}, {"mediumpurple", 0x9370db}, {"mediumseagreen", 0x3cb371}, {"mediumslateblue", 0x7b68ee},
  {"mediumspringgreen", 0x00fa9a}, {"mediumturquoise", 0x48d1cc}, {"mediumvioletred", 0xc71585},
  {"midnightblue", 0x191970}, {"mintcream", 0xf5fffa}, {"mistyrose", 0xffe4e1}, {"moccasin", 0xffe4b5},
  {"navajowhite", 0xffdead}, {"navy", 0x000080}, {"oldlace", 0xfdf5e6}, {"olive", 0x808000}, {"olivedrab", 0x6b8e23},
  {"orange", 0xffa500}, {"orangered", 0xff4500}, {"orchid", 0xda70d6}, {"palegoldenrod", 0xeee8aa}, {"palegreen", 0x98fb98},
  {"paleturquoise", 0xafeeee}, {"palevioletred", 0xdb7093}, {"papayawhip", 0xffefd5}, {"peachpuff", 0xffdab9},
  {"peru", 0xcd853f}, {"pink", 0xffc0cb}, {"plum", 0xdda0dd}, {"powderblue", 0xb0e0e6}, {"purple", 0x800080},
  {"rebeccapurple", 0x663399}, {"red", 0xff0000}, {"rosybrown", 0xbc8f8f}, {"royalblue", 0x4169e1},
  {"saddlebrown", 0x8b4513}, {"salmon", 0xfa8072}, {"sandybrown", 0xf4a460}, {"seagreen", 0x2e8b57},
  {"seashell", 0xfff5ee}, {"sienna", 0xa0522d}, {"silver", 0xc0c0c0}, {"skyblue", 0x87ceeb}, {"slateblue", 0x6a5acd},
  {"slategray", 0x708090}, {"slategrey", 0x708090}, {"snow", 0xfffafa}, {"springgreen", 0x00ff7f}, {"steelblue", 0x4682b4},
  {"tan", 0xd2b48c}, {"teal", 0x008080}, {"thistle", 0xd8bfd8}, {"tomato", 0xff6347}, {"turquoise", 0x40e0d0},
  {"violet", 0xee82ee}, {"wheat", 0xf5deb3}, {"white", 0xffffff}, {"whitesmoke", 0xf5f5f5}, {"yellow", 0xffff00},
  {"yellowgreen", 0x9acd32},
  /* system colours */
  {"canvas", 0xffffff}, {"canvastext", 0x000000}, {"linktext", 0x0000ee}, {"visitedtext", 0x551a8b},
  {"activetext", 0xee0000}, {"buttonface", 0xefefef}, {"buttontext", 0x000000}, {"buttonborder", 0x767676},
  {"field", 0xffffff}, {"fieldtext", 0x000000}, {"highlight", 0x3390ff}, {"highlighttext", 0xffffff},
  {"graytext", 0x6d6d6d}, {"mark", 0xffff00}, {"marktext", 0x000000}, {"window", 0xffffff}, {"windowtext", 0x000000},
};
static int hex2(const char *s) {
  int v = 0;
  for (int i = 0; i < 2; i++) { int c = s[i]; v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : (c | 32) - 'a' + 10); }
  return v;
}
static int is_hexstr(const char *s, int n) {
  for (int i = 0; i < n; i++) { int c = s[i]; if (!((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'f'))) return 0; }
  return 1;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float hue2rgb(float p, float q, float t) {
  if (t < 0) t += 1;
  if (t > 1) t -= 1;
  if (t < 1.0f / 6) return p + (q - p) * 6 * t;
  if (t < 0.5f) return q;
  if (t < 2.0f / 3) return p + (q - p) * (2.0f / 3 - t) * 6;
  return p;
}
/* The numbers inside rgb()/hsl(): commas, spaces and "/" all separate. */
static int fn_args(const ctoken *t, int n, int *i, float v[4], int pct[4]) {
  int k = 0;
  while (*i < n && t[*i].type != CT_RPAREN) {
    const ctoken *x = &t[*i];
    if (x->type == CT_NUMBER || x->type == CT_PERCENT || x->type == CT_DIMENSION) {
      if (k < 4) { v[k] = x->num; pct[k] = x->type == CT_PERCENT; if (x->type == CT_DIMENSION && x->n == 4 && wstrnieq(x->s, "turn", 4)) v[k] *= 360; k++; }
    } else if (x->type == CT_IDENT && x->n == 4 && wstrnieq(x->s, "none", 4)) { if (k < 4) { v[k] = 0; pct[k] = 0; k++; } }
    (*i)++;
  }
  if (*i < n) (*i)++;
  return k;
}
int css_parse_color(const ctoken *t, int n, unsigned *out, unsigned current) {
  int i = 0;
  while (i < n && t[i].type == CT_WS) i++;
  if (i >= n) return 0;
  const ctoken *x = &t[i];
  if (x->type == CT_HASH) {
    const char *h = x->s; int l = x->n;
    if (!is_hexstr(h, l)) return 0;
    char e[8];
    if (l == 3 || l == 4) { for (int k = 0; k < l; k++) e[2 * k] = e[2 * k + 1] = h[k]; h = e; l *= 2; }
    if (l == 6) { *out = GFX_RGB(hex2(h), hex2(h + 2), hex2(h + 4)); return 1; }
    if (l == 8) { *out = GFX_RGBA(hex2(h), hex2(h + 2), hex2(h + 4), hex2(h + 6)); return 1; }
    return 0;
  }
  if (x->type == CT_IDENT) {
    if (x->n == 11 && wstrnieq(x->s, "transparent", 11)) { *out = 0; return 1; }
    if (x->n == 12 && wstrnieq(x->s, "currentcolor", 12)) { *out = current; return 1; }
    int lo = 0, hi = (int)(sizeof colors / sizeof *colors) - 1;
    for (int k = 0; k <= hi; k++) if ((int)strlen(colors[k].name) == x->n && wstrnieq(colors[k].name, x->s, x->n)) { *out = GFX_HEX(colors[k].rgb); return 1; }
    (void)lo;
    return 0;
  }
  if (x->type == CT_FUNCTION) {
    if (x->n == 10 && wstrnieq(x->s, "light-dark", 10)) {   /* the light value: UC.OS pages are light */
      int j = i + 1, d = 0, e = j;
      for (; e < n; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) break; d--; } else if (t[e].type == CT_COMMA && !d) break; }
      return css_parse_color(t + j, e - j, out, current);
    }
    int rgb = (x->n == 3 && wstrnieq(x->s, "rgb", 3)) || (x->n == 4 && wstrnieq(x->s, "rgba", 4));
    int hsl = (x->n == 3 && wstrnieq(x->s, "hsl", 3)) || (x->n == 4 && wstrnieq(x->s, "hsla", 4));
    if (!rgb && !hsl) return 0;
    i++;
    float v[4] = {0, 0, 0, 1}; int pct[4] = {0};
    int k = fn_args(t, n, &i, v, pct);
    if (k < 3) return 0;
    float a = k >= 4 ? (pct[3] ? v[3] / 100 : v[3]) : 1;
    a = clampf(a, 0, 1);
    if (rgb) {
      float c[3];
      for (int j = 0; j < 3; j++) c[j] = clampf(pct[j] ? v[j] * 2.55f : v[j], 0, 255);
      *out = GFX_RGBA((int)lroundf(c[0]), (int)lroundf(c[1]), (int)lroundf(c[2]), (int)lroundf(a * 255));
      return 1;
    }
    float h = fmodf(v[0], 360) / 360; if (h < 0) h += 1;
    float s = clampf(v[1] / 100, 0, 1), l = clampf(v[2] / 100, 0, 1);
    float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
    float r = hue2rgb(p, q, h + 1.0f / 3), g = hue2rgb(p, q, h), b = hue2rgb(p, q, h - 1.0f / 3);
    *out = GFX_RGBA((int)lroundf(r * 255), (int)lroundf(g * 255), (int)lroundf(b * 255), (int)lroundf(a * 255));
    return 1;
  }
  return 0;
}

/* ------------------------------------------------------------ value context */
typedef struct {
  wstyle *s;            /* the style being computed */
  const wstyle *parent; /* the parent's computed style (the root uses defaults) */
  float root_fs;        /* the root element's font size, for rem */
  float vw, vh;
  wnode *e;
} vctx;

static int is_kw(const ctoken *t, const char *k) { return t->type == CT_IDENT && (int)strlen(k) == t->n && wstrnieq(t->s, k, t->n); }
static int skipws(const ctoken *t, int n, int i) { while (i < n && t[i].type == CT_WS) i++; return i; }

/* Page zoom: CSS pixels to device pixels. Absolute lengths and font size
 * keywords are multiplied; em, rem, % and viewport units follow from those. */
static float zoom = 1;
void style_set_zoom(float z) { zoom = z > 0.25f ? (z < 5 ? z : 5) : 0.25f; }
float style_zoom(void) { return zoom; }

/* length units to px (font sizes for em, ex, ch from the context) */
static int unit_px(const char *u, int n, float v, float fs, vctx *c, float *out) {
  if (n == 2 && wstrnieq(u, "px", 2)) *out = v;
  else if (n == 2 && wstrnieq(u, "em", 2)) *out = v * fs;
  else if (n == 3 && wstrnieq(u, "rem", 3)) *out = v * c->root_fs;
  else if (n == 2 && wstrnieq(u, "ex", 2)) *out = v * fs * 0.5f;
  else if (n == 2 && wstrnieq(u, "ch", 2)) *out = v * fs * 0.55f;
  else if (n == 2 && wstrnieq(u, "pt", 2)) *out = v * 96.0f / 72.0f;
  else if (n == 2 && wstrnieq(u, "pc", 2)) *out = v * 16;
  else if (n == 2 && wstrnieq(u, "in", 2)) *out = v * 96;
  else if (n == 2 && wstrnieq(u, "cm", 2)) *out = v * 96.0f / 2.54f;
  else if (n == 2 && wstrnieq(u, "mm", 2)) *out = v * 96.0f / 25.4f;
  else if (n == 1 && (*u | 32) == 'q') *out = v * 96.0f / 101.6f;
  else if (n == 2 && wstrnieq(u, "vw", 2)) *out = v * c->vw / 100;
  else if (n == 2 && wstrnieq(u, "vh", 2)) *out = v * c->vh / 100;
  else if ((n == 4 && wstrnieq(u, "vmin", 4))) *out = v * (c->vw < c->vh ? c->vw : c->vh) / 100;
  else if ((n == 4 && wstrnieq(u, "vmax", 4))) *out = v * (c->vw > c->vh ? c->vw : c->vh) / 100;
  else if ((n == 3 && (wstrnieq(u, "dvh", 3) || wstrnieq(u, "svh", 3) || wstrnieq(u, "lvh", 3)))) *out = v * c->vh / 100;
  else if ((n == 3 && (wstrnieq(u, "dvw", 3) || wstrnieq(u, "svw", 3) || wstrnieq(u, "lvw", 3)))) *out = v * c->vw / 100;
  else if (n == 3 && wstrnieq(u, "lh", 2)) *out = v * fs * 1.2f;
  else return 0;
  /* absolute units scale with the zoom */
  if ((n == 2 && (wstrnieq(u, "px", 2) || wstrnieq(u, "pt", 2) || wstrnieq(u, "pc", 2) || wstrnieq(u, "in", 2) || wstrnieq(u, "cm", 2) || wstrnieq(u, "mm", 2))) || (n == 1 && (*u | 32) == 'q')) *out *= zoom;
  return 1;
}

/* calc(): a small recursive-descent evaluator over px + percent values. */
typedef struct { float px, pct; int is_num; } cval;
static int calc_sum(const ctoken *t, int n, int *i, float fs, vctx *c, cval *out);
static int calc_atom(const ctoken *t, int n, int *i, float fs, vctx *c, cval *out) {
  *i = skipws(t, n, *i);
  if (*i >= n) return 0;
  const ctoken *x = &t[*i];
  out->px = out->pct = 0; out->is_num = 0;
  if (x->type == CT_NUMBER) { out->px = x->num; out->is_num = 1; (*i)++; return 1; }
  if (x->type == CT_PERCENT) { out->pct = x->num; (*i)++; return 1; }
  if (x->type == CT_DIMENSION) { if (!unit_px(x->s, x->n, x->num, fs, c, &out->px)) return 0; (*i)++; return 1; }
  if (x->type == CT_LPAREN || (x->type == CT_FUNCTION && x->n == 4 && wstrnieq(x->s, "calc", 4))) {
    (*i)++;
    if (!calc_sum(t, n, i, fs, c, out)) return 0;
    *i = skipws(t, n, *i);
    if (*i < n && t[*i].type == CT_RPAREN) (*i)++;
    return 1;
  }
  if (x->type == CT_FUNCTION && ((x->n == 3 && (wstrnieq(x->s, "min", 3) || wstrnieq(x->s, "max", 3))) || (x->n == 5 && wstrnieq(x->s, "clamp", 5)))) {
    int is_min = x->n == 3 && wstrnieq(x->s, "min", 3), is_clamp = x->n == 5;
    (*i)++;
    cval v[8]; int k = 0;
    for (;;) {
      if (k < 8 && !calc_sum(t, n, i, fs, c, &v[k])) return 0;
      k++;
      *i = skipws(t, n, *i);
      if (*i < n && t[*i].type == CT_COMMA) { (*i)++; continue; }
      break;
    }
    if (*i < n && t[*i].type == CT_RPAREN) (*i)++;
    if (k > 8) k = 8;
    if (is_clamp && k == 3) {
      /* clamp(lo, val, hi): exact when nothing is a percentage */
      if (!v[0].pct && !v[1].pct && !v[2].pct) { float r = v[1].px < v[0].px ? v[0].px : v[1].px; if (r > v[2].px) r = v[2].px; out->px = r; return 1; }
      *out = v[1];
      return 1;
    }
    int allpx = 1;
    for (int j = 0; j < k; j++) if (v[j].pct) allpx = 0;
    *out = v[0];
    if (allpx) for (int j = 1; j < k; j++) if (is_min ? v[j].px < out->px : v[j].px > out->px) *out = v[j];
    return 1;
  }
  if (x->type == CT_FUNCTION && x->n == 3 && wstrnieq(x->s, "var", 3)) return 0;
  return 0;
}
static int calc_prod(const ctoken *t, int n, int *i, float fs, vctx *c, cval *out) {
  if (!calc_atom(t, n, i, fs, c, out)) return 0;
  for (;;) {
    int j = skipws(t, n, *i);
    if (j < n && t[j].type == CT_DELIM && (t[j].delim == '*' || t[j].delim == '/')) {
      int mul = t[j].delim == '*';
      *i = j + 1;
      cval r;
      if (!calc_atom(t, n, i, fs, c, &r)) return 0;
      if (mul) {
        if (r.is_num) { out->px *= r.px; out->pct *= r.px; }
        else if (out->is_num) { float k = out->px; *out = r; out->px *= k; out->pct *= k; }
      } else if (r.is_num && r.px != 0) { out->px /= r.px; out->pct /= r.px; }
      continue;
    }
    return 1;
  }
}
static int calc_sum(const ctoken *t, int n, int *i, float fs, vctx *c, cval *out) {
  if (!calc_prod(t, n, i, fs, c, out)) return 0;
  for (;;) {
    int j = skipws(t, n, *i);
    if (j < n && t[j].type == CT_DELIM && (t[j].delim == '+' || t[j].delim == '-')) {
      int plus = t[j].delim == '+';
      *i = j + 1;
      cval r;
      if (!calc_prod(t, n, i, fs, c, &r)) return 0;
      out->px += plus ? r.px : -r.px; out->pct += plus ? r.pct : -r.pct;
      out->is_num = out->is_num && r.is_num;
      continue;
    }
    /* "+1px" read as a signed number by the tokenizer */
    if (j < n && (t[j].type == CT_DIMENSION || t[j].type == CT_NUMBER || t[j].type == CT_PERCENT) && j > 0 && t[j - 1].type == CT_WS) {
      *i = j;
      cval r;
      if (!calc_prod(t, n, i, fs, c, &r)) return 0;
      out->px += r.px; out->pct += r.pct;
      continue;
    }
    return 1;
  }
}

/* One length or percentage token (or calc). fs: the font size em refers to.
 * Returns 1 and sets *out; 0 if the token is not a length. */
static int parse_len(const ctoken *t, int n, int *i, float fs, vctx *c, wlen *out, int allow_auto) {
  *i = skipws(t, n, *i);
  if (*i >= n) return 0;
  const ctoken *x = &t[*i];
  if (x->type == CT_IDENT) {
    if (allow_auto && is_kw(x, "auto")) { out->kind = L_AUTO; out->px = out->pct = 0; (*i)++; return 1; }
    if (is_kw(x, "none")) { out->kind = L_NONE; out->px = out->pct = 0; (*i)++; return 1; }
    if (is_kw(x, "min-content") || is_kw(x, "max-content") || is_kw(x, "fit-content") || is_kw(x, "content")) { out->kind = L_CONTENT; out->px = out->pct = 0; (*i)++; return 1; }
    return 0;
  }
  if (x->type == CT_NUMBER) { if (x->num != 0 && !c) return 0; out->kind = L_LEN; out->px = x->num == 0 ? 0 : x->num * zoom; out->pct = 0; (*i)++; return 1; }
  if (x->type == CT_PERCENT) { out->kind = L_LEN; out->px = 0; out->pct = x->num; (*i)++; return 1; }
  if (x->type == CT_DIMENSION) {
    float v;
    if (!unit_px(x->s, x->n, x->num, fs, c, &v)) return 0;
    out->kind = L_LEN; out->px = v; out->pct = 0; (*i)++;
    return 1;
  }
  if (x->type == CT_FUNCTION && ((x->n == 4 && wstrnieq(x->s, "calc", 4)) || (x->n == 3 && (wstrnieq(x->s, "min", 3) || wstrnieq(x->s, "max", 3))) || (x->n == 5 && wstrnieq(x->s, "clamp", 5)))) {
    cval v;
    int j = *i;
    if (!calc_atom(t, n, &j, fs, c, &v)) return 0;
    *i = j;
    out->kind = L_LEN; out->px = v.px; out->pct = v.pct;
    return 1;
  }
  return 0;
}

/* ------------------------------------------------------------ custom props */
static const char *custom_get(const wstyle *s, const char *name, int n) {
  for (int i = s->ncustom - 1; i >= 0; i--) if ((int)strlen(s->custom_name[i]) == n && !memcmp(s->custom_name[i], name, (size_t)n)) return s->custom_val[i];
  return NULL;
}
static void custom_set(wstyle *s, const char *name, const char *val) {
  for (int i = 0; i < s->ncustom; i++)
    if (!strcmp(s->custom_name[i], name)) { free(s->custom_val[i]); s->custom_val[i] = wstrndup(val, (int)strlen(val)); return; }
  s->custom_name = realloc(s->custom_name, sizeof(char *) * (size_t)(s->ncustom + 1));
  s->custom_val = realloc(s->custom_val, sizeof(char *) * (size_t)(s->ncustom + 1));
  s->custom_name[s->ncustom] = wstrndup(name, (int)strlen(name));
  s->custom_val[s->ncustom] = wstrndup(val, (int)strlen(val));
  s->ncustom++;
}
/* Token list back to text, for custom property values and var() substitution. */
static void tokens_to_text(const ctoken *t, int n, wbuf *o) {
  for (int i = 0; i < n; i++) {
    const ctoken *x = &t[i];
    switch (x->type) {
    case CT_WS: wbuf_putc(o, ' '); break;
    case CT_IDENT: wbuf_put(o, x->s, x->n); break;
    case CT_FUNCTION: wbuf_put(o, x->s, x->n); wbuf_putc(o, '('); break;
    case CT_AT: wbuf_putc(o, '@'); wbuf_put(o, x->s, x->n); break;
    case CT_HASH: wbuf_putc(o, '#'); wbuf_put(o, x->s, x->n); break;
    case CT_STRING: wbuf_putc(o, '"'); for (int k = 0; k < x->n; k++) { if (x->s[k] == '"' || x->s[k] == '\\') wbuf_putc(o, '\\'); wbuf_putc(o, x->s[k]); } wbuf_putc(o, '"'); break;
    case CT_URL: wbuf_puts(o, "url(\""); wbuf_put(o, x->s, x->n); wbuf_puts(o, "\")"); break;
    case CT_NUMBER: wbuf_printf(o, "%g", (double)x->num); break;
    case CT_PERCENT: wbuf_printf(o, "%g%%", (double)x->num); break;
    case CT_DIMENSION: wbuf_printf(o, "%g", (double)x->num); wbuf_put(o, x->s, x->n); break;
    case CT_DELIM: wbuf_utf8(o, x->delim); break;
    case CT_COLON: wbuf_putc(o, ':'); break;
    case CT_SEMI: wbuf_putc(o, ';'); break;
    case CT_COMMA: wbuf_putc(o, ','); break;
    case CT_LBRACKET: wbuf_putc(o, '['); break;
    case CT_RBRACKET: wbuf_putc(o, ']'); break;
    case CT_LPAREN: wbuf_putc(o, '('); break;
    case CT_RPAREN: wbuf_putc(o, ')'); break;
    case CT_LBRACE: wbuf_putc(o, '{'); break;
    case CT_RBRACE: wbuf_putc(o, '}'); break;
    default: break;
    }
  }
}
/* Substitute var(--x, fallback) into text, recursively (depth-limited). */
static int substitute(const wstyle *s, const ctoken *t, int n, wbuf *o, int depth) {
  for (int i = 0; i < n; i++) {
    if (t[i].type == CT_FUNCTION && t[i].n == 3 && wstrnieq(t[i].s, "var", 3)) {
      int j = skipws(t, n, i + 1);
      if (j >= n || t[j].type != CT_IDENT) return 0;
      const char *v = custom_get(s, t[j].s, t[j].n);
      /* find the fallback and the closing paren */
      int k = j + 1, deep = 0, fb = -1;
      for (; k < n; k++) {
        if (t[k].type == CT_FUNCTION || t[k].type == CT_LPAREN) deep++;
        else if (t[k].type == CT_RPAREN) { if (!deep) break; deep--; }
        else if (t[k].type == CT_COMMA && !deep && fb < 0) fb = k + 1;
      }
      if (v && *v && depth < 16) {
        ctoken *vt; int vn = css_tokenize(v, (int)strlen(v), &vt);
        int ok = substitute(s, vt, vn - 1, o, depth + 1);
        css_free_tokens(vt, vn);
        if (!ok) return 0;
      } else if (fb >= 0) {
        if (!substitute(s, t + fb, k - fb, o, depth + 1)) return 0;
      } else return 0;
      i = k;
      continue;
    }
    tokens_to_text(t + i, 1, o);
  }
  return 1;
}

/* ------------------------------------------------------------- the values */
static void set4(wlen *dst, wlen *v, int k) {
  if (k == 1) dst[0] = dst[1] = dst[2] = dst[3] = v[0];
  else if (k == 2) { dst[0] = dst[2] = v[0]; dst[1] = dst[3] = v[1]; }
  else if (k == 3) { dst[0] = v[0]; dst[1] = dst[3] = v[1]; dst[2] = v[2]; }
  else if (k >= 4) { dst[0] = v[0]; dst[1] = v[1]; dst[2] = v[2]; dst[3] = v[3]; }
}
static int border_style_kw(const ctoken *x) {
  static const char *n[] = { "none", "hidden", "solid", "dashed", "dotted", "double", "groove", "ridge", "inset", "outset" };
  for (int i = 0; i < 10; i++) if (is_kw(x, n[i])) return i;
  return -1;
}
static int border_width_kw(const ctoken *x, float *w) {
  if (is_kw(x, "thin")) { *w = 1 * zoom; return 1; }
  if (is_kw(x, "medium")) { *w = 3 * zoom; return 1; }
  if (is_kw(x, "thick")) { *w = 5 * zoom; return 1; }
  return 0;
}
/* "border: 1px solid red" and the per-side forms */
static void border_side(vctx *c, int side, const ctoken *t, int n) {
  wstyle *s = c->s;
  float w = 3; int st = BS_NONE; unsigned col = s->color;
  int have_w = 0, have_c = 0;
  for (int i = 0; i < n;) {
    i = skipws(t, n, i);
    if (i >= n) break;
    wlen l; float kw;
    int bs = border_style_kw(&t[i]);
    if (bs >= 0) { st = bs; i++; continue; }
    if (border_width_kw(&t[i], &kw)) { w = kw; have_w = 1; i++; continue; }
    int j = i;
    if (parse_len(t, n, &j, s->font_size, c, &l, 0) && l.kind == L_LEN) { w = l.px; have_w = 1; i = j; continue; }
    unsigned cc;
    int e = i + 1;
    if (t[i].type == CT_FUNCTION) { int d = 0; for (e = i + 1; e < n; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) { e++; break; } d--; } } }
    if (css_parse_color(t + i, e - i, &cc, s->color)) { col = cc; have_c = 1; i = e; continue; }
    i++;
  }
  (void)have_w; (void)have_c;
  for (int k = 0; k < 4; k++) if (side < 0 || side == k) { s->bstyle[k] = (unsigned char)st; s->bwidth[k] = w; s->bcolor[k] = col; }
}
static int display_kw(const ctoken *t, int n) {
  int i = skipws(t, n, 0);
  if (i >= n || t[i].type != CT_IDENT) return -1;
  /* two-value forms: "inline flex", "block flow-root" ... */
  int j = skipws(t, n, i + 1);
  int outer_inline = is_kw(&t[i], "inline");
  if (j < n && t[j].type == CT_IDENT && (outer_inline || is_kw(&t[i], "block"))) {
    const ctoken *in = &t[j];
    if (is_kw(in, "flex")) return outer_inline ? D_INLINE_FLEX : D_FLEX;
    if (is_kw(in, "grid")) return outer_inline ? D_INLINE_GRID : D_GRID;
    if (is_kw(in, "flow-root")) return outer_inline ? D_INLINE_BLOCK : D_FLOW_ROOT;
    if (is_kw(in, "table")) return outer_inline ? D_INLINE_TABLE : D_TABLE;
    if (is_kw(in, "flow")) return outer_inline ? D_INLINE : D_BLOCK;
  }
  static const struct { const char *k; int d; } m[] = {
    {"none", D_NONE}, {"inline", D_INLINE}, {"block", D_BLOCK}, {"inline-block", D_INLINE_BLOCK}, {"list-item", D_LIST_ITEM},
    {"table", D_TABLE}, {"inline-table", D_INLINE_TABLE}, {"table-row-group", D_TABLE_ROW_GROUP},
    {"table-header-group", D_TABLE_HEADER_GROUP}, {"table-footer-group", D_TABLE_FOOTER_GROUP}, {"table-row", D_TABLE_ROW},
    {"table-cell", D_TABLE_CELL}, {"table-column", D_TABLE_COLUMN}, {"table-column-group", D_TABLE_COLUMN_GROUP},
    {"table-caption", D_TABLE_CAPTION}, {"flex", D_FLEX}, {"inline-flex", D_INLINE_FLEX}, {"grid", D_GRID},
    {"inline-grid", D_INLINE_GRID}, {"contents", D_CONTENTS}, {"flow-root", D_FLOW_ROOT}, {"ruby", D_INLINE},
    {"ruby-text", D_INLINE}, {"-webkit-box", D_FLEX}, {"-webkit-inline-box", D_INLINE_FLEX}, {"-ms-flexbox", D_FLEX},
  };
  for (unsigned k = 0; k < sizeof m / sizeof *m; k++) if (is_kw(&t[i], m[k].k)) return m[k].d;
  return -1;
}
static int kw_index(const ctoken *t, int n, const char *const *names, int count) {
  int i = skipws(t, n, 0);
  if (i >= n) return -1;
  for (int k = 0; k < count; k++) if (names[k] && is_kw(&t[i], names[k])) return k;
  return -1;
}
static float font_size_kw(const ctoken *x, float parent) {
  static const struct { const char *k; float v; } m[] = {
    {"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48} };
  for (unsigned i = 0; i < sizeof m / sizeof *m; i++) if (is_kw(x, m[i].k)) return m[i].v * zoom;
  if (is_kw(x, "smaller")) return parent / 1.2f;
  if (is_kw(x, "larger")) return parent * 1.2f;
  return -1;
}
static void set_font_family(wstyle *s, const ctoken *t, int n) {
  wbuf b = {0};
  tokens_to_text(t, n, &b);
  free(s->font_family_names);
  s->font_family_names = wbuf_take(&b);
  s->font_family = (unsigned char)font_family_from_list(s->font_family_names);
}
static void set_list_style_type(wstyle *s, const ctoken *t, int n) {
  static const char *names[] = { "none", "disc", "circle", "square", "decimal", "decimal-leading-zero", "lower-alpha",
    "upper-alpha", "lower-roman", "upper-roman", "lower-greek", "disclosure-open", "disclosure-closed" };
  int k = kw_index(t, n, names, 13);
  if (k >= 0) { s->list_style_type = (unsigned char)k; return; }
  int i = skipws(t, n, 0);
  if (i < n && is_kw(&t[i], "lower-latin")) s->list_style_type = LS_LOWER_ALPHA;
  else if (i < n && is_kw(&t[i], "upper-latin")) s->list_style_type = LS_UPPER_ALPHA;
  else if (i < n && t[i].type == CT_STRING) { s->list_style_type = LS_STRING; free(s->list_style_string); s->list_style_string = wstrndup(t[i].s, t[i].n); }
  else if (i < n && t[i].type == CT_IDENT) s->list_style_type = LS_DECIMAL;   /* unknown counter styles */
}
static int align_kw(const ctoken *t, int n) {
  static const char *names[] = { "flex-start", "flex-end", "center", "space-between", "space-around", "space-evenly", "stretch", "baseline", "auto" };
  int k = kw_index(t, n, names, 9);
  if (k >= 0) return k;
  int i = skipws(t, n, 0);
  if (i < n && (is_kw(&t[i], "start") || is_kw(&t[i], "left") || is_kw(&t[i], "self-start") || is_kw(&t[i], "normal"))) return is_kw(&t[i], "normal") ? JC_STRETCH : JC_START;
  if (i < n && (is_kw(&t[i], "end") || is_kw(&t[i], "right") || is_kw(&t[i], "self-end"))) return JC_END;
  if (i < n && (is_kw(&t[i], "first") || is_kw(&t[i], "last"))) return JC_BASELINE;
  if (i < n && (is_kw(&t[i], "safe") || is_kw(&t[i], "unsafe"))) return align_kw(t + i + 1, n - i - 1);
  return -1;
}
static void linear_gradient(wstyle *s, const ctoken *t, int n, int *i) {
  /* linear-gradient([angle | to side,] color [pos], color [pos] ...) : keep up to 4 colours */
  (*i)++;
  s->bg_ngrad = 0;
  s->bg_grad_angle = 180;
  int start = *i, depth = 0, seg = start;
  for (int k = start; k <= n; k++) {
    int end_arg = k == n || (t[k].type == CT_COMMA && !depth) || (t[k].type == CT_RPAREN && !depth);
    if (k < n && (t[k].type == CT_FUNCTION || t[k].type == CT_LPAREN)) depth++;
    else if (k < n && t[k].type == CT_RPAREN && depth) { depth--; continue; }
    if (!end_arg) continue;
    int a = skipws(t, k, seg);
    unsigned col;
    if (a < k && t[a].type == CT_DIMENSION) {
      float v = t[a].num;
      if (t[a].n == 3 && wstrnieq(t[a].s, "deg", 3)) s->bg_grad_angle = v;
      else if (t[a].n == 4 && wstrnieq(t[a].s, "turn", 4)) s->bg_grad_angle = v * 360;
      else if (t[a].n == 3 && wstrnieq(t[a].s, "rad", 3)) s->bg_grad_angle = v * 57.29578f;
    } else if (a < k && is_kw(&t[a], "to")) {
      int b = skipws(t, k, a + 1);
      if (b < k) {
        if (is_kw(&t[b], "right")) s->bg_grad_angle = 90;
        else if (is_kw(&t[b], "left")) s->bg_grad_angle = 270;
        else if (is_kw(&t[b], "top")) s->bg_grad_angle = 0;
        else s->bg_grad_angle = 180;
      }
    } else {
      /* the colour is the first component; a position may follow */
      int e = a + 1;
      if (a < k && t[a].type == CT_FUNCTION) { int d = 0; for (e = a + 1; e < k; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) { e++; break; } d--; } } }
      if (a < k && css_parse_color(t + a, e - a, &col, s->color) && s->bg_ngrad < 4) s->bg_grad[s->bg_ngrad++] = col;
    }
    seg = k + 1;
    if (k < n && t[k].type == CT_RPAREN) { *i = k + 1; break; }
  }
  if (s->bg_ngrad == 1) { s->bg_color = s->bg_grad[0]; s->bg_ngrad = 0; }
}
static void background(vctx *c, const ctoken *t, int n) {
  wstyle *s = c->s;
  s->bg_color = 0;
  s->bg_ngrad = 0;
  for (int i = 0; i < n;) {
    i = skipws(t, n, i);
    if (i >= n) break;
    if (t[i].type == CT_FUNCTION && ((t[i].n == 15 && wstrnieq(t[i].s, "linear-gradient", 15)) || (t[i].n == 25 && wstrnieq(t[i].s, "repeating-linear-gradient", 25)) ||
                                     (t[i].n == 15 && wstrnieq(t[i].s, "radial-gradient", 15)))) {
      linear_gradient(s, t, n, &i);
      continue;
    }
    int e = i + 1;
    if (t[i].type == CT_FUNCTION) { int d = 0; for (e = i + 1; e < n; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) { e++; break; } d--; } } }
    unsigned col;
    if (css_parse_color(t + i, e - i, &col, s->color)) s->bg_color = col;
    i = e;
  }
}
static void font_shorthand(vctx *c, const ctoken *t, int n) {
  wstyle *s = c->s;
  float pfs = c->parent ? c->parent->font_size : 16;
  int i = 0;
  s->font_italic = 0; s->font_weight = 400; s->line_height = 0;
  /* style, variant, weight, stretch in any order, then size[/line-height] family */
  for (;;) {
    i = skipws(t, n, i);
    if (i >= n) return;
    if (is_kw(&t[i], "italic") || is_kw(&t[i], "oblique")) { s->font_italic = 1; i++; continue; }
    if (is_kw(&t[i], "normal") || is_kw(&t[i], "small-caps") || is_kw(&t[i], "condensed") || is_kw(&t[i], "expanded")) { i++; continue; }
    if (is_kw(&t[i], "bold") || is_kw(&t[i], "bolder")) { s->font_weight = 700; i++; continue; }
    if (is_kw(&t[i], "lighter")) { s->font_weight = 300; i++; continue; }
    if (t[i].type == CT_NUMBER && t[i].num >= 1 && t[i].num <= 1000) { s->font_weight = (short)t[i].num; i++; continue; }
    break;
  }
  if (t[i].type == CT_IDENT) {
    if (is_kw(&t[i], "caption") || is_kw(&t[i], "menu") || is_kw(&t[i], "message-box") || is_kw(&t[i], "icon") || is_kw(&t[i], "small-caption") || is_kw(&t[i], "status-bar")) {
      s->font_size = 13.333f * zoom; s->font_family = FF_SANS; return;
    }
    float k = font_size_kw(&t[i], pfs);
    if (k > 0) { s->font_size = k; i++; }
    else return;
  } else {
    wlen l;
    if (!parse_len(t, n, &i, pfs, c, &l, 0) || l.kind != L_LEN) return;
    s->font_size = wl_resolve(l, pfs);
  }
  i = skipws(t, n, i);
  if (i < n && t[i].type == CT_DELIM && t[i].delim == '/') {
    i = skipws(t, n, i + 1);
    if (i < n && t[i].type == CT_NUMBER) { s->line_height = -t[i].num; i++; }
    else if (i < n && is_kw(&t[i], "normal")) { s->line_height = 0; i++; }
    else { wlen l; if (parse_len(t, n, &i, s->font_size, c, &l, 0) && l.kind == L_LEN) s->line_height = wl_resolve(l, s->font_size); }
  }
  i = skipws(t, n, i);
  if (i < n) set_font_family(s, t + i, n - i);
}

/* Inherited properties copy from the parent with "inherit"; this table
 * lists every property this engine understands. */
static void apply(vctx *c, int prop, const ctoken *t, int n);
static void apply_inherit(vctx *c, int prop) {
  const wstyle *p = c->parent;
  wstyle *s = c->s;
  if (!p) return;
  switch (prop) {
  case A_color: s->color = p->color; break;
  case A_background_color: s->bg_color = p->bg_color; break;
  case A_font_size: s->font_size = p->font_size; break;
  case A_font_weight: s->font_weight = p->font_weight; break;
  case A_font_style: s->font_italic = p->font_italic; break;
  case A_font_family: s->font_family = p->font_family; break;
  case A_line_height: s->line_height = p->line_height; break;
  case A_text_align: s->text_align = p->text_align; break;
  case A_white_space: s->white_space = p->white_space; break;
  case A_display: s->display = p->display; break;
  case A_visibility: s->visibility = p->visibility; break;
  case A_width: s->width = p->width; break;
  case A_height: s->height = p->height; break;
  case A_margin: for (int k = 0; k < 4; k++) s->margin[k] = p->margin[k]; break;
  case A_padding: for (int k = 0; k < 4; k++) s->padding[k] = p->padding[k]; break;
  case A_margin_top: s->margin[0] = p->margin[0]; break;
  case A_margin_right: s->margin[1] = p->margin[1]; break;
  case A_margin_bottom: s->margin[2] = p->margin[2]; break;
  case A_margin_left: s->margin[3] = p->margin[3]; break;
  case A_text_decoration: case A_text_decoration_line: s->decoration = p->decoration; break;
  case A_border_color: case A_border_top_color: case A_border_right_color: case A_border_bottom_color: case A_border_left_color:
    for (int k = 0; k < 4; k++) s->bcolor[k] = p->bcolor[k]; break;
  case A_list_style_type: s->list_style_type = p->list_style_type; break;
  case A_text_transform: s->text_transform = p->text_transform; break;
  case A_vertical_align: s->vertical_align = p->vertical_align; break;
  case A_opacity: s->opacity = p->opacity; break;
  default: break;
  }
}
/* "initial": back to the property's initial value */
static void apply_initial(vctx *c, int prop) {
  static const ctoken initial_tok = { CT_IDENT, 0, 0, 0, 0, (char *)"initial", 7 };
  wstyle *s = c->s;
  switch (prop) {
  case A_color: s->color = GFX_RGB(0, 0, 0); break;
  case A_background_color: case A_background: s->bg_color = 0; s->bg_ngrad = 0; break;
  case A_display: s->display = D_INLINE; break;
  case A_font_size: s->font_size = 16 * zoom; break;
  case A_font_weight: s->font_weight = 400; break;
  case A_margin: for (int k = 0; k < 4; k++) s->margin[k] = wl_px(0); break;
  case A_padding: for (int k = 0; k < 4; k++) s->padding[k] = wl_px(0); break;
  case A_border: for (int k = 0; k < 4; k++) { s->bstyle[k] = BS_NONE; s->bwidth[k] = 3; } break;
  case A_width: case A_height: { wlen a = {0, 0, L_AUTO}; if (prop == A_width) s->width = a; else s->height = a; break; }
  case A_text_decoration: case A_text_decoration_line: s->decoration = 0; break;
  case A_box_shadow: s->has_shadow = 0; break;
  case A_float_: s->float_ = FL_NONE; break;
  case A_position: s->position = POS_STATIC; break;
  default: (void)initial_tok; break;
  }
}
static int is_inherited(int prop) {
  switch (prop) {
  case A_color: case A_font_size: case A_font_weight: case A_font_style: case A_font_family: case A_line_height:
  case A_text_align: case A_white_space: case A_visibility: case A_list_style_type: case A_list_style_position:
  case A_text_transform: case A_letter_spacing: case A_word_spacing: case A_text_indent: case A_cursor:
  case A_border_collapse: case A_border_spacing: case A_quotes: case A_word_break: case A_overflow_wrap:
  case A_caption_side: case A_pointer_events: return 1;
  }
  return 0;
}

static void apply(vctx *c, int prop, const ctoken *t, int n) {
  wstyle *s = c->s;
  int i = skipws(t, n, 0);
  if (i >= n) return;
  const ctoken *x = &t[i];
  float pfs = c->parent ? c->parent->font_size : 16;
  float fs = s->font_size;
  if (x->type == CT_IDENT && n - i == 1) {
    if (is_kw(x, "inherit")) { apply_inherit(c, prop); return; }
    if (is_kw(x, "initial")) { apply_initial(c, prop); return; }
    if (is_kw(x, "unset") || is_kw(x, "revert") || is_kw(x, "revert-layer")) { if (is_inherited(prop)) apply_inherit(c, prop); else apply_initial(c, prop); return; }
  }
  wlen l, v[4];
  unsigned col;
  switch (prop) {
  case A_display: { int d = display_kw(t, n); if (d >= 0) s->display = (unsigned char)d; break; }
  case A_position: {
    static const char *k[] = { "static", "relative", "absolute", "fixed", "sticky" };
    int r = kw_index(t, n, k, 5); if (r >= 0) s->position = (unsigned char)r; break;
  }
  case A_float_: { static const char *k[] = { "none", "left", "right", "inline-start", "inline-end" }; int r = kw_index(t, n, k, 5); if (r >= 0) s->float_ = (unsigned char)(r == 3 ? FL_LEFT : r == 4 ? FL_RIGHT : r); break; }
  case A_clear: { static const char *k[] = { "none", "left", "right", "both", "inline-start", "inline-end" }; int r = kw_index(t, n, k, 6); if (r >= 0) s->clear = (unsigned char)(r == 4 ? 1 : r == 5 ? 2 : r); break; }
  case A_box_sizing: s->box_sizing = (unsigned char)(is_kw(x, "border-box")); break;
  case A_visibility: s->visibility = (unsigned char)(is_kw(x, "hidden") || is_kw(x, "collapse")); break;
  case A_width: if (parse_len(t, n, &i, fs, c, &l, 1)) s->width = l; break;
  case A_height: if (parse_len(t, n, &i, fs, c, &l, 1)) s->height = l; break;
  case A_min_width: if (parse_len(t, n, &i, fs, c, &l, 1)) s->min_width = l; break;
  case A_min_height: if (parse_len(t, n, &i, fs, c, &l, 1)) s->min_height = l; break;
  case A_max_width: if (parse_len(t, n, &i, fs, c, &l, 1)) s->max_width = l; break;
  case A_max_height: if (parse_len(t, n, &i, fs, c, &l, 1)) s->max_height = l; break;
  case A_top: if (parse_len(t, n, &i, fs, c, &l, 1)) s->inset[0] = l; break;
  case A_right: if (parse_len(t, n, &i, fs, c, &l, 1)) s->inset[1] = l; break;
  case A_bottom: if (parse_len(t, n, &i, fs, c, &l, 1)) s->inset[2] = l; break;
  case A_left: if (parse_len(t, n, &i, fs, c, &l, 1)) s->inset[3] = l; break;
  case A_inset: { int k = 0; while (k < 4 && parse_len(t, n, &i, fs, c, &v[k], 1)) k++; if (k) set4(s->inset, v, k); break; }
  case A_margin: { int k = 0; while (k < 4 && parse_len(t, n, &i, fs, c, &v[k], 1)) k++; if (k) set4(s->margin, v, k); break; }
  case A_margin_top: if (parse_len(t, n, &i, fs, c, &l, 1)) s->margin[0] = l; break;
  case A_margin_right: if (parse_len(t, n, &i, fs, c, &l, 1)) s->margin[1] = l; break;
  case A_margin_bottom: if (parse_len(t, n, &i, fs, c, &l, 1)) s->margin[2] = l; break;
  case A_margin_left: if (parse_len(t, n, &i, fs, c, &l, 1)) s->margin[3] = l; break;
  case A_padding: { int k = 0; while (k < 4 && parse_len(t, n, &i, fs, c, &v[k], 0)) k++; if (k) set4(s->padding, v, k); break; }
  case A_padding_top: if (parse_len(t, n, &i, fs, c, &l, 0)) s->padding[0] = l; break;
  case A_padding_right: if (parse_len(t, n, &i, fs, c, &l, 0)) s->padding[1] = l; break;
  case A_padding_bottom: if (parse_len(t, n, &i, fs, c, &l, 0)) s->padding[2] = l; break;
  case A_padding_left: if (parse_len(t, n, &i, fs, c, &l, 0)) s->padding[3] = l; break;
  case A_border: border_side(c, -1, t + i, n - i); break;
  case A_border_top: border_side(c, 0, t + i, n - i); break;
  case A_border_right: border_side(c, 1, t + i, n - i); break;
  case A_border_bottom: border_side(c, 2, t + i, n - i); break;
  case A_border_left: border_side(c, 3, t + i, n - i); break;
  case A_border_width: case A_border_top_width: case A_border_right_width: case A_border_bottom_width: case A_border_left_width: {
    float w[4]; int k = 0;
    while (k < 4) {
      i = skipws(t, n, i);
      if (i >= n) break;
      float kw;
      if (border_width_kw(&t[i], &kw)) { w[k++] = kw; i++; continue; }
      if (parse_len(t, n, &i, fs, c, &l, 0) && l.kind == L_LEN) { w[k++] = l.px; continue; }
      break;
    }
    if (!k) break;
    if (prop != A_border_width) { s->bwidth[prop == A_border_top_width ? 0 : prop == A_border_right_width ? 1 : prop == A_border_bottom_width ? 2 : 3] = w[0]; break; }
    if (k == 1) w[1] = w[2] = w[3] = w[0]; else if (k == 2) { w[2] = w[0]; w[3] = w[1]; } else if (k == 3) w[3] = w[1];
    for (int j = 0; j < 4; j++) s->bwidth[j] = w[j];
    break;
  }
  case A_border_style: case A_border_top_style: case A_border_right_style: case A_border_bottom_style: case A_border_left_style: {
    int st[4], k = 0;
    while (k < 4) { i = skipws(t, n, i); if (i >= n) break; int b = border_style_kw(&t[i]); if (b < 0) break; st[k++] = b; i++; }
    if (!k) break;
    if (prop != A_border_style) { s->bstyle[prop == A_border_top_style ? 0 : prop == A_border_right_style ? 1 : prop == A_border_bottom_style ? 2 : 3] = (unsigned char)st[0]; break; }
    if (k == 1) st[1] = st[2] = st[3] = st[0]; else if (k == 2) { st[2] = st[0]; st[3] = st[1]; } else if (k == 3) st[3] = st[1];
    for (int j = 0; j < 4; j++) s->bstyle[j] = (unsigned char)st[j];
    break;
  }
  case A_border_color: case A_border_top_color: case A_border_right_color: case A_border_bottom_color: case A_border_left_color: {
    unsigned cs[4]; int k = 0;
    while (k < 4 && i < n) {
      i = skipws(t, n, i);
      if (i >= n) break;
      int e = i + 1;
      if (t[i].type == CT_FUNCTION) { int d = 0; for (e = i + 1; e < n; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) { e++; break; } d--; } } }
      if (!css_parse_color(t + i, e - i, &cs[k], s->color)) break;
      k++; i = e;
    }
    if (!k) break;
    if (prop != A_border_color) { s->bcolor[prop == A_border_top_color ? 0 : prop == A_border_right_color ? 1 : prop == A_border_bottom_color ? 2 : 3] = cs[0]; break; }
    if (k == 1) cs[1] = cs[2] = cs[3] = cs[0]; else if (k == 2) { cs[2] = cs[0]; cs[3] = cs[1]; } else if (k == 3) cs[3] = cs[1];
    for (int j = 0; j < 4; j++) s->bcolor[j] = cs[j];
    break;
  }
  case A_border_radius: case A_border_top_left_radius: case A_border_top_right_radius: case A_border_bottom_right_radius: case A_border_bottom_left_radius: {
    float r[4]; int k = 0;
    while (k < 4) {
      i = skipws(t, n, i);
      if (i >= n || (t[i].type == CT_DELIM && t[i].delim == '/')) break;
      if (!parse_len(t, n, &i, fs, c, &l, 0) || l.kind != L_LEN) break;
      /* percentages: of the box, which layout does not tell us here; 50% means round */
      r[k++] = l.pct ? (l.pct >= 50 ? 99999 : l.pct * 0.02f * 100) : l.px;
    }
    if (!k) break;
    if (prop != A_border_radius) { s->radius[prop == A_border_top_left_radius ? 0 : prop == A_border_top_right_radius ? 1 : prop == A_border_bottom_right_radius ? 2 : 3] = r[0]; break; }
    if (k == 1) r[1] = r[2] = r[3] = r[0]; else if (k == 2) { r[2] = r[0]; r[3] = r[1]; } else if (k == 3) r[3] = r[1];
    for (int j = 0; j < 4; j++) s->radius[j] = r[j];
    break;
  }
  case A_color: if (css_parse_color(t, n, &col, c->parent ? c->parent->color : GFX_RGB(0, 0, 0))) s->color = col; break;
  case A_background_color: if (css_parse_color(t, n, &col, s->color)) s->bg_color = col; break;
  case A_background: background(c, t, n); break;
  case A_background_image:
    if (x->type == CT_FUNCTION && x->n >= 15 && (wstrnieq(x->s, "linear-gradient", 15) || wstrnieq(x->s, "radial-gradient", 15) || wstrnieq(x->s, "repeating-linear-gradient", 25))) linear_gradient(s, t, n, &i);
    else if (is_kw(x, "none")) s->bg_ngrad = 0;
    break;
  case A_font_family: set_font_family(s, t + i, n - i); break;
  case A_font_: font_shorthand(c, t, n); break;
  case A_font_size: {
    float k = x->type == CT_IDENT ? font_size_kw(x, pfs) : -1;
    if (k > 0) s->font_size = k;
    else if (parse_len(t, n, &i, pfs, c, &l, 0) && l.kind == L_LEN) s->font_size = wl_resolve(l, pfs);
    if (s->font_size < 0) s->font_size = 0;
    break;
  }
  case A_font_weight:
    if (is_kw(x, "normal")) s->font_weight = 400;
    else if (is_kw(x, "bold")) s->font_weight = 700;
    else if (is_kw(x, "bolder")) s->font_weight = (short)((c->parent ? c->parent->font_weight : 400) < 600 ? 700 : 900);
    else if (is_kw(x, "lighter")) s->font_weight = (short)((c->parent ? c->parent->font_weight : 400) > 500 ? 400 : 100);
    else if (x->type == CT_NUMBER) s->font_weight = (short)x->num;
    break;
  case A_font_style: s->font_italic = (unsigned char)(is_kw(x, "italic") || is_kw(x, "oblique")); break;
  case A_line_height:
    if (is_kw(x, "normal")) s->line_height = 0;
    else if (x->type == CT_NUMBER) s->line_height = -x->num;
    else if (parse_len(t, n, &i, fs, c, &l, 0) && l.kind == L_LEN) s->line_height = wl_resolve(l, fs);
    break;
  case A_text_align: {
    static const char *k[] = { "start", "left", "right", "center", "justify", "end", "-webkit-center", "-moz-center", "match-parent", "-webkit-left", "-webkit-right" };
    int r = kw_index(t, n, k, 11);
    if (r >= 0) s->text_align = (unsigned char)(r == 6 || r == 7 ? TA_CENTER : r == 8 ? (c->parent ? c->parent->text_align : 0) : r == 9 ? TA_LEFT : r == 10 ? TA_RIGHT : r);
    break;
  }
  case A_text_decoration: case A_text_decoration_line: {
    int d = 0, have = 0;
    for (; i < n; i++) {
      if (is_kw(&t[i], "underline")) { d |= TD_UNDERLINE; have = 1; }
      else if (is_kw(&t[i], "overline")) { d |= TD_OVERLINE; have = 1; }
      else if (is_kw(&t[i], "line-through")) { d |= TD_LINE_THROUGH; have = 1; }
      else if (is_kw(&t[i], "none")) have = 1;
      else if (is_kw(&t[i], "dotted") || is_kw(&t[i], "dashed") || is_kw(&t[i], "wavy")) s->deco_style = 1;
      else if (prop == A_text_decoration && css_parse_color(t + i, 1, &col, s->color)) s->deco_color = col;
    }
    if (have) s->decoration = (unsigned char)d;
    break;
  }
  case A_text_decoration_color: if (css_parse_color(t, n, &col, s->color)) s->deco_color = col; break;
  case A_text_transform: { static const char *k[] = { "none", "uppercase", "lowercase", "capitalize" }; int r = kw_index(t, n, k, 4); if (r >= 0) s->text_transform = (unsigned char)r; break; }
  case A_text_indent: if (parse_len(t, n, &i, fs, c, &l, 0)) s->text_indent = l; break;
  case A_letter_spacing: if (is_kw(x, "normal")) s->letter_spacing = 0; else if (parse_len(t, n, &i, fs, c, &l, 0)) s->letter_spacing = l.px; break;
  case A_word_spacing: if (is_kw(x, "normal")) s->word_spacing = 0; else if (parse_len(t, n, &i, fs, c, &l, 0)) s->word_spacing = l.px; break;
  case A_white_space: {
    static const char *k[] = { "normal", "nowrap", "pre", "pre-wrap", "pre-line", "break-spaces" };
    int r = kw_index(t, n, k, 6); if (r >= 0) s->white_space = (unsigned char)r; break;
  }
  case A_vertical_align: {
    static const char *k[] = { "baseline", "sub", "super", "top", "bottom", "middle", "text-top", "text-bottom" };
    int r = kw_index(t, n, k, 8);
    if (r >= 0) s->vertical_align = (unsigned char)r;
    else if (parse_len(t, n, &i, fs, c, &l, 0) && l.kind == L_LEN) { s->vertical_align = VA_LEN; s->vertical_len = l; }
    break;
  }
  case A_list_style_type: set_list_style_type(s, t, n); break;
  case A_list_style_position: s->list_style_pos = (unsigned char)is_kw(x, "inside"); break;
  case A_list_style:
    for (; i < n; i++) {
      if (t[i].type == CT_WS) continue;
      if (is_kw(&t[i], "inside")) s->list_style_pos = 1;
      else if (is_kw(&t[i], "outside")) s->list_style_pos = 0;
      else if (t[i].type == CT_IDENT || t[i].type == CT_STRING) set_list_style_type(s, t + i, 1);
    }
    break;
  case A_overflow: case A_overflow_x: case A_overflow_y: {
    static const char *k[] = { "visible", "hidden", "scroll", "auto", "clip", "overlay" };
    int a = kw_index(t, n, k, 6);
    if (a < 0) break;
    if (a == 5) a = OV_AUTO;
    if (prop != A_overflow_y) s->overflow_x = (unsigned char)a;
    if (prop != A_overflow_x) s->overflow_y = (unsigned char)a;
    if (prop == A_overflow) { int j = skipws(t, n, i + 1); if (j < n) { int b = kw_index(t + j, n - j, k, 6); if (b >= 0) s->overflow_y = (unsigned char)(b == 5 ? OV_AUTO : b); } }
    break;
  }
  case A_opacity: if (x->type == CT_NUMBER) s->opacity = clampf(x->num, 0, 1); else if (x->type == CT_PERCENT) s->opacity = clampf(x->num / 100, 0, 1); break;
  case A_z_index: if (is_kw(x, "auto")) s->z_auto = 1; else if (x->type == CT_NUMBER) { s->z_index = (int)x->num; s->z_auto = 0; } break;
  case A_flex_direction: { static const char *k[] = { "row", "row-reverse", "column", "column-reverse" }; int r = kw_index(t, n, k, 4); if (r >= 0) s->flex_direction = (unsigned char)r; break; }
  case A_flex_wrap: s->flex_wrap = (unsigned char)(is_kw(x, "wrap") ? 1 : is_kw(x, "wrap-reverse") ? 2 : 0); break;
  case A_flex_flow:
    for (; i < n; i++) {
      static const char *k[] = { "row", "row-reverse", "column", "column-reverse" };
      int r = kw_index(t + i, 1, k, 4);
      if (r >= 0) s->flex_direction = (unsigned char)r;
      else if (is_kw(&t[i], "wrap")) s->flex_wrap = 1;
      else if (is_kw(&t[i], "wrap-reverse")) s->flex_wrap = 2;
      else if (is_kw(&t[i], "nowrap")) s->flex_wrap = 0;
    }
    break;
  case A_flex_grow: if (x->type == CT_NUMBER) s->flex_grow = x->num; break;
  case A_flex_shrink: if (x->type == CT_NUMBER) s->flex_shrink = x->num; break;
  case A_flex_basis: if (parse_len(t, n, &i, fs, c, &l, 1)) s->flex_basis = l; break;
  case A_flex: {
    if (is_kw(x, "none")) { s->flex_grow = 0; s->flex_shrink = 0; s->flex_basis.kind = L_AUTO; break; }
    if (is_kw(x, "auto")) { s->flex_grow = 1; s->flex_shrink = 1; s->flex_basis.kind = L_AUTO; break; }
    int nums = 0, basis = 0;
    float g = 1, sh = 1; wlen b = wl_px(0);
    for (; i < n; i++) {
      if (t[i].type == CT_WS) continue;
      if (t[i].type == CT_NUMBER && nums < 2 && !(t[i].num == 0 && nums == 2)) { if (nums == 0) g = t[i].num; else sh = t[i].num; nums++; continue; }
      int j = i;
      if (parse_len(t, n, &j, fs, c, &l, 1)) { b = l; basis = 1; i = j - 1; }
    }
    s->flex_grow = g; s->flex_shrink = sh; s->flex_basis = basis ? b : wl_px(0);
    break;
  }
  case A_justify_content: { int r = align_kw(t, n); if (r >= 0) s->justify_content = (unsigned char)(r == JC_STRETCH ? JC_START : r); break; }
  case A_align_items: { int r = align_kw(t, n); if (r >= 0) s->align_items = (unsigned char)r; break; }
  case A_align_self: { int r = align_kw(t, n); if (r >= 0) s->align_self = (unsigned char)r; break; }
  case A_align_content: { int r = align_kw(t, n); if (r >= 0) s->align_content = (unsigned char)r; break; }
  case A_place_items: { int r = align_kw(t, n); if (r >= 0) s->align_items = (unsigned char)r; break; }
  case A_order: if (x->type == CT_NUMBER) s->order = (int)x->num; break;
  case A_gap: { int k = 0; if (parse_len(t, n, &i, fs, c, &v[0], 0)) k++; if (parse_len(t, n, &i, fs, c, &v[1], 0)) k++; if (k) { s->row_gap = v[0]; s->column_gap = k == 2 ? v[1] : v[0]; } break; }
  case A_row_gap: if (parse_len(t, n, &i, fs, c, &l, 0)) s->row_gap = l; break;
  case A_column_gap: if (parse_len(t, n, &i, fs, c, &l, 0)) s->column_gap = l; break;
  case A_border_collapse: s->border_collapse = (unsigned char)is_kw(x, "collapse"); break;
  case A_border_spacing: if (parse_len(t, n, &i, fs, c, &l, 0) && l.kind == L_LEN) s->border_spacing = l.px; break;
  case A_table_layout: s->table_layout = (unsigned char)is_kw(x, "fixed"); break;
  case A_caption_side: s->caption_side = (unsigned char)is_kw(x, "bottom"); break;
  case A_text_overflow: s->text_overflow = (unsigned char)is_kw(x, "ellipsis"); break;
  case A_word_break: s->word_break = (unsigned char)(is_kw(x, "break-all") ? 1 : is_kw(x, "break-word") ? 2 : 0); break;
  case A_overflow_wrap: case A_word_wrap: if (is_kw(x, "break-word") || is_kw(x, "anywhere")) s->word_break = 2; break;
  case A_pointer_events: s->pointer_events = (unsigned char)is_kw(x, "none"); break;
  case A_aspect_ratio:
    if (x->type == CT_NUMBER) {
      float a = x->num, b = 1;
      int j = skipws(t, n, i + 1);
      if (j < n && t[j].type == CT_DELIM && t[j].delim == '/') { j = skipws(t, n, j + 1); if (j < n && t[j].type == CT_NUMBER && t[j].num) b = t[j].num; }
      s->aspect_ratio = a / b;
    }
    break;
  case A_box_shadow: {
    if (is_kw(x, "none")) { s->has_shadow = 0; break; }
    float nums[4] = {0}; int k = 0; unsigned sc = GFX_RGBA(0, 0, 0, 64); int inset = 0;
    for (; i < n; i++) {
      if (t[i].type == CT_COMMA) break;   /* only the first shadow */
      if (t[i].type == CT_WS) continue;
      if (is_kw(&t[i], "inset")) { inset = 1; continue; }
      int j = i;
      if (k < 4 && parse_len(t, n, &j, fs, c, &l, 0) && l.kind == L_LEN) { nums[k++] = l.px; i = j - 1; continue; }
      int e = i + 1;
      if (t[i].type == CT_FUNCTION) { int d = 0; for (e = i + 1; e < n; e++) { if (t[e].type == CT_FUNCTION || t[e].type == CT_LPAREN) d++; else if (t[e].type == CT_RPAREN) { if (!d) { e++; break; } d--; } } }
      if (css_parse_color(t + i, e - i, &col, s->color)) { sc = col; i = e - 1; }
    }
    if (k >= 2) { s->shadow.x = nums[0]; s->shadow.y = nums[1]; s->shadow.blur = nums[2]; s->shadow.spread = nums[3]; s->shadow.color = sc; s->shadow.inset = (unsigned char)inset; s->has_shadow = !inset; }
    break;
  }
  case A_content: {
    if (is_kw(x, "none") || is_kw(x, "normal")) { free(s->content); s->content = NULL; break; }
    wbuf b = {0};
    int any = 0;
    for (; i < n; i++) {
      if (t[i].type == CT_STRING) { wbuf_put(&b, t[i].s, t[i].n); any = 1; }
      else if (is_kw(&t[i], "open-quote")) { wbuf_puts(&b, "\xe2\x80\x9c"); any = 1; }
      else if (is_kw(&t[i], "close-quote")) { wbuf_puts(&b, "\xe2\x80\x9d"); any = 1; }
      else if (t[i].type == CT_FUNCTION && t[i].n == 4 && wstrnieq(t[i].s, "attr", 4)) {
        int j = skipws(t, n, i + 1);
        if (j < n && t[j].type == CT_IDENT && c->e) { const char *a = dom_attr(c->e, atom_lower(t[j].s, t[j].n)); if (a) wbuf_puts(&b, a); }
        while (i < n && t[i].type != CT_RPAREN) i++;
        any = 1;
      } else if (t[i].type == CT_FUNCTION) { while (i < n && t[i].type != CT_RPAREN) i++; any = 1; }  /* counter(), url(): nothing */
      else if (t[i].type == CT_URL) any = 1;
    }
    free(s->content);
    s->content = any ? wbuf_take(&b) : NULL;
    if (!any) wbuf_free(&b);
    break;
  }
  case A_grid_template_columns: {
    s->grid_ncols = 0;
    for (; i < n && s->grid_ncols < 12; i++) {
      if (t[i].type == CT_WS) continue;
      if (t[i].type == CT_DIMENSION && t[i].n == 2 && wstrnieq(t[i].s, "fr", 2)) { wlen f = {t[i].num, 0, L_CONTENT}; s->grid_cols[s->grid_ncols++] = f; continue; }
      if (t[i].type == CT_FUNCTION && t[i].n == 6 && wstrnieq(t[i].s, "repeat", 6)) {
        int j = skipws(t, n, i + 1), cnt = 0;
        if (j < n && t[j].type == CT_NUMBER) cnt = (int)t[j].num;
        else if (j < n && (is_kw(&t[j], "auto-fill") || is_kw(&t[j], "auto-fit"))) cnt = -1;
        while (j < n && t[j].type != CT_COMMA) j++;
        j = skipws(t, n, j + 1);
        wlen tr = {1, 0, L_CONTENT};
        if (j < n && t[j].type == CT_DIMENSION && t[j].n == 2 && wstrnieq(t[j].s, "fr", 2)) tr.px = t[j].num;
        else if (j < n && t[j].type == CT_FUNCTION && t[j].n == 6 && wstrnieq(t[j].s, "minmax", 6)) {
          int q = skipws(t, n, j + 1); wlen mm;
          if (parse_len(t, n, &q, fs, c, &mm, 1) && mm.kind == L_LEN) { tr = mm; tr.kind = L_AUTO; }   /* auto-fill: the minimum */
        } else { int q = j; wlen mm; if (parse_len(t, n, &q, fs, c, &mm, 1)) tr = mm; }
        if (cnt < 0) { s->grid_ncols = -1; s->grid_cols[0] = tr; break; }
        for (int k = 0; k < cnt && s->grid_ncols < 12; k++) s->grid_cols[s->grid_ncols++] = tr;
        int d = 0;
        for (i = i + 1; i < n; i++) { if (t[i].type == CT_FUNCTION || t[i].type == CT_LPAREN) d++; else if (t[i].type == CT_RPAREN) { if (!d) break; d--; } }
        continue;
      }
      int j = i;
      if (parse_len(t, n, &j, fs, c, &l, 1)) { s->grid_cols[s->grid_ncols++] = l; i = j - 1; }
    }
    break;
  }
  default: break;
  }
}

/* ------------------------------------------------------------ the index */
typedef struct { const csel *sel; const crule *rule; int order; unsigned char origin; } ientry;
typedef struct { int key; ientry *v; int n, cap; } bucket;
typedef struct {
  bucket *b; int nb, capb;            /* open hash table keyed by (kind << 24 | atom) */
  ientry *universal; int nu, capu;
  int order;
  int dynamic;                        /* some rule uses :hover, :focus or :active */
} ruleidx;

static unsigned hkey(int k) { return (unsigned)k * 2654435761u; }
static bucket *bucket_get(ruleidx *x, int key, int create) {
  if (!x->capb) { if (!create) return NULL; x->capb = 256; x->b = calloc((size_t)x->capb, sizeof *x->b); for (int i = 0; i < x->capb; i++) x->b[i].key = -1; }
  if (create && x->nb * 2 >= x->capb) {
    bucket *old = x->b; int oc = x->capb;
    x->capb *= 2;
    x->b = calloc((size_t)x->capb, sizeof *x->b);
    for (int i = 0; i < x->capb; i++) x->b[i].key = -1;
    for (int i = 0; i < oc; i++) if (old[i].key >= 0) {
      unsigned h = hkey(old[i].key) & (unsigned)(x->capb - 1);
      while (x->b[h].key >= 0) h = (h + 1) & (unsigned)(x->capb - 1);
      x->b[h] = old[i];
    }
    free(old);
  }
  unsigned h = hkey(key) & (unsigned)(x->capb - 1);
  while (x->b[h].key >= 0) { if (x->b[h].key == key) return &x->b[h]; h = (h + 1) & (unsigned)(x->capb - 1); }
  if (!create) return NULL;
  x->b[h].key = key;
  x->nb++;
  return &x->b[h];
}
static void entry_add(ientry **v, int *n, int *cap, ientry e) {
  if (*n == *cap) { *cap = *cap ? *cap * 2 : 8; *v = realloc(*v, sizeof **v * (size_t)*cap); }
  (*v)[(*n)++] = e;
}
static int sel_dynamic(const csel *s) {
  for (int i = 0; i < s->n; i++) for (int k = 0; k < s->c[i].n; k++) {
    const csimple *x = &s->c[i].s[k];
    if (x->kind == SS_PSEUDO && (x->name == PC_HOVER || x->name == PC_ACTIVE || x->name == PC_FOCUS || x->name == PC_FOCUS_WITHIN || x->name == PC_FOCUS_VISIBLE)) return 1;
    for (int j = 0; j < x->nargs; j++) if (sel_dynamic(&x->args[j])) return 1;
  }
  return 0;
}
static void index_sel(ruleidx *x, const csel *s, const crule *r, int origin) {
  ientry e = { s, r, x->order, (unsigned char)origin };
  if (sel_dynamic(s)) x->dynamic = 1;
  const ccompound *c = &s->c[s->n - 1];
  int key = -1;
  for (int k = 0; k < c->n; k++) if (c->s[k].kind == SS_ID) key = 1 << 24 | c->s[k].name;
  if (key < 0) for (int k = 0; k < c->n; k++) if (c->s[k].kind == SS_CLASS) { key = 2 << 24 | c->s[k].name; break; }
  if (key < 0) for (int k = 0; k < c->n; k++) if (c->s[k].kind == SS_TAG) { key = 3 << 24 | c->s[k].name; break; }
  if (key < 0) { entry_add(&x->universal, &x->nu, &x->capu, e); return; }
  bucket *b = bucket_get(x, key, 1);
  entry_add(&b->v, &b->n, &b->cap, e);
}

/* A media query list, against the viewport: screen, print, all; width,
 * height, orientation, prefers-color-scheme (light), prefers-reduced-motion. */
static int media_feature(const char *f, float vw, float vh) {
  while (*f == ' ' || *f == '(') f++;
  char name[48]; int n = 0;
  while (*f && *f != ':' && *f != ')' && *f != ' ' && *f != '<' && *f != '>' && *f != '=' && n < 47) name[n++] = (char)(*f | 0x20), f++;
  name[n] = 0;
  while (*f == ' ') f++;
  int op = 0;   /* 0 ':', 1 '<', 2 '<=', 3 '>', 4 '>=' */
  if (*f == ':') f++;
  else if (*f == '<') { f++; op = 1; if (*f == '=') { f++; op = 2; } }
  else if (*f == '>') { f++; op = 3; if (*f == '=') { f++; op = 4; } }
  else if (*f == '=') f++;
  else if (*f == ')' || !*f) {   /* boolean features */
    return !strcmp(name, "color") || !strcmp(name, "hover") || !strcmp(name, "pointer") || !strcmp(name, "width") || !strcmp(name, "height") || !strcmp(name, "grid");
  }
  while (*f == ' ') f++;
  char *end;
  double v = strtod(f, &end);
  float px = (float)v;
  if (end != f) {
    if (!strncmp(end, "em", 2) || !strncmp(end, "rem", 3)) px *= 16;
    else if (!strncmp(end, "pt", 2)) px *= 96.0f / 72;
  }
  const char *word = f;
  float vlen = !strcmp(name, "width") || !strcmp(name, "min-width") || !strcmp(name, "max-width") ? vw : vh;
  if (!strcmp(name, "min-width") || !strcmp(name, "min-height")) return vlen >= px;
  if (!strcmp(name, "max-width") || !strcmp(name, "max-height")) return vlen <= px;
  if (!strcmp(name, "width") || !strcmp(name, "height")) {
    switch (op) { case 1: return vlen < px; case 2: return vlen <= px; case 3: return vlen > px; case 4: return vlen >= px; }
    return vlen == px;
  }
  if (!strcmp(name, "orientation")) return wstrnieq(word, "landscape", 9) ? vw >= vh : vw < vh;
  if (!strcmp(name, "prefers-color-scheme")) return wstrnieq(word, "light", 5);
  if (!strcmp(name, "prefers-reduced-motion")) return wstrnieq(word, "no-preference", 13);
  if (!strcmp(name, "hover") || !strcmp(name, "any-hover")) return wstrnieq(word, "hover", 5);
  if (!strcmp(name, "pointer") || !strcmp(name, "any-pointer")) return wstrnieq(word, "fine", 4);
  if (!strcmp(name, "min-resolution") || !strcmp(name, "-webkit-min-device-pixel-ratio")) return px <= 1;
  if (!strcmp(name, "max-resolution") || !strcmp(name, "-webkit-max-device-pixel-ratio")) return px >= 1;
  if (!strcmp(name, "display-mode")) return wstrnieq(word, "browser", 7);
  if (!strcmp(name, "aspect-ratio") || !strcmp(name, "min-aspect-ratio") || !strcmp(name, "max-aspect-ratio")) return 1;
  return 0;
}
static int media_one(const char *q, int n, float vw, float vh) {
  /* "[not|only] type [and (f)]*" or "(f) [and (f)]*"; "or" also accepted */
  char *s = wstrndup(q, n);
  for (char *p = s; *p; p++) if (*p >= 'A' && *p <= 'Z') *p += 32;
  char *p = s;
  while (*p == ' ') p++;
  int neg = 0;
  if (!strncmp(p, "not ", 4)) { neg = 1; p += 4; }
  else if (!strncmp(p, "only ", 5)) p += 5;
  while (*p == ' ') p++;
  int ok = 1;
  if (*p && *p != '(') {
    char *w = p;
    while (*p && *p != ' ') p++;
    int wl = (int)(p - w);
    if (!((wl == 6 && !strncmp(w, "screen", 6)) || (wl == 3 && !strncmp(w, "all", 3)))) ok = 0;
  }
  int any_or = 0, or_ok = 0;
  while (*p) {
    while (*p == ' ') p++;
    if (!*p) break;
    if (!strncmp(p, "and", 3)) { p += 3; continue; }
    if (!strncmp(p, "or", 2)) { p += 2; any_or = 1; continue; }
    if (*p == '(') {
      char *e = p; int d = 0;
      for (; *e; e++) { if (*e == '(') d++; else if (*e == ')') { if (!--d) break; } }
      char save = *e; *e = 0;
      int fneg = 0;
      char *in = p + 1;
      while (*in == ' ') in++;
      if (!strncmp(in, "not ", 4)) { fneg = 1; in += 4; }
      int r = media_feature(in, vw, vh);
      if (fneg) r = !r;
      *e = save;
      if (any_or) or_ok |= r; else if (!r) ok = 0;
      if (any_or) or_ok |= ok;
      p = *e ? e + 1 : e;
      continue;
    }
    p++;
  }
  if (any_or) ok = or_ok;
  free(s);
  return neg ? !ok : ok;
}
static int media_ok(const char *q, float vw, float vh) {
  if (!q || !*q) return 1;
  int n = (int)strlen(q);
  int start = 0, depth = 0;
  for (int i = 0; i <= n; i++) {
    if (i < n && q[i] == '(') depth++;
    else if (i < n && q[i] == ')') depth--;
    if (i == n || (q[i] == ',' && !depth)) {
      if (media_one(q + start, i - start, vw, vh)) return 1;
      start = i + 1;
    }
  }
  return 0;
}
/* @supports: true when every "(property: value)" names a property we know. */
static int supports_ok(const char *q) {
  if (!q) return 1;
  if (strstr(q, "not ")) return 0;
  const char *p = q;
  while ((p = strchr(p, '('))) {
    p++;
    while (*p == ' ') p++;
    const char *e = p;
    while (*e && *e != ':' && *e != ')') e++;
    if (*e == ':') {
      int len = (int)(e - p);
      while (len && p[len - 1] == ' ') len--;
      if (!(len > 2 && p[0] == '-' && p[1] == '-')) {
        int a = atom_lower(p, len);
        if (a >= A__COUNT || a < A_display) return 0;
      }
    }
  }
  return 1;
}
static void index_rules(ruleidx *x, const crule *r, int n, int origin, float vw, float vh) {
  for (int i = 0; i < n; i++) {
    if (r[i].type == CR_STYLE) {
      for (int k = 0; k < r[i].nsel; k++) index_sel(x, &r[i].sel[k], &r[i], origin);
      x->order++;
    } else if (r[i].type == CR_MEDIA && media_ok(r[i].prelude, vw, vh)) index_rules(x, r[i].kids, r[i].nkids, origin, vw, vh);
    else if (r[i].type == CR_SUPPORTS && supports_ok(r[i].prelude)) index_rules(x, r[i].kids, r[i].nkids, origin, vw, vh);
  }
}
static void index_free(ruleidx *x) {
  for (int i = 0; i < x->capb; i++) if (x->b[i].key >= 0) free(x->b[i].v);
  free(x->b);
  free(x->universal);
  memset(x, 0, sizeof *x);
}

/* ---------------------------------------------------------------- cascade */
typedef struct { const cdecl_ *d; int nd; unsigned spec; int order; unsigned char origin; } match;
static int cmp_match(const void *a, const void *b) {
  const match *x = a, *y = b;
  if (x->origin != y->origin) return x->origin - y->origin;
  if (x->spec != y->spec) return x->spec < y->spec ? -1 : 1;
  return x->order - y->order;
}
static wstyle *style_new(void) { wstyle *s = calloc(1, sizeof(wstyle)); if (!s) abort(); return s; }
static void style_destroy(wstyle *s) {
  if (!s) return;
  free(s->content); free(s->list_style_string); free(s->font_family_names);
  for (int i = 0; i < s->ncustom; i++) { free(s->custom_name[i]); free(s->custom_val[i]); }
  free(s->custom_name); free(s->custom_val);
  free(s);
}

/* ---- the shared styles of a document (see wstyle in web.h) ---- */
struct stable { wstyle **b; unsigned cap, n; };
/* The bytes that make two styles equal: everything before `content` (plain
 * data; padding is zero because styles start zeroed), then the strings by
 * content. Compared and hashed in place, 4 bytes at a time. */
#define KEY_WORDS (offsetof(wstyle, content) / 4)
static unsigned fnv(unsigned h, const void *p, size_t n) {
  const unsigned char *c = p;
  for (size_t i = 0; i < n; i++) h = (h ^ c[i]) * 16777619u;
  return h;
}
static unsigned fnv_str(unsigned h, const char *s) { return s ? fnv(h, s, strlen(s) + 1) : (h ^ 0xff) * 16777619u; }
static unsigned style_hash(const wstyle *s) {
  const uint32_t *w = (const uint32_t *)(const void *)s;
  /* four independent lanes: a single multiply chain over 150 words was the cascade's cost */
  uint32_t a = 2166136261u, b = 0x9e3779b9u, c = 0x85ebca6bu, d = 0xc2b2ae35u;
  size_t i = 0;
  for (; i + 4 <= KEY_WORDS; i += 4) { a = (a ^ w[i]) * 16777619u; b = (b ^ w[i + 1]) * 16777619u; c = (c ^ w[i + 2]) * 16777619u; d = (d ^ w[i + 3]) * 16777619u; }
  for (; i < KEY_WORDS; i++) a = (a ^ w[i]) * 16777619u;
  unsigned h = (a ^ (b << 7 | b >> 25) ^ (c << 13 | c >> 19) ^ (d << 21 | d >> 11)) * 16777619u;
  if (s->content || s->list_style_string || s->font_family_names || s->ncustom) {
    h = fnv_str(h, s->content); h = fnv_str(h, s->list_style_string); h = fnv_str(h, s->font_family_names);
    for (int k = 0; k < s->ncustom; k++) { h = fnv_str(h, s->custom_name[k]); h = fnv_str(h, s->custom_val[k]); }
  }
  return h;
}
static int str_same(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }
/* equal styles; the hashes are not looked at (a may not have one yet) */
static int style_same(const wstyle *a, const wstyle *b) {
  if (a->ncustom != b->ncustom) return 0;
  const uint32_t *x = (const uint32_t *)(const void *)a, *y = (const uint32_t *)(const void *)b;
  for (size_t i = 0; i < KEY_WORDS; i++) if (x[i] != y[i]) return 0;
  if (!str_same(a->content, b->content) || !str_same(a->list_style_string, b->list_style_string) || !str_same(a->font_family_names, b->font_family_names)) return 0;
  for (int i = 0; i < a->ncustom; i++) if (!str_same(a->custom_name[i], b->custom_name[i]) || !str_same(a->custom_val[i], b->custom_val[i])) return 0;
  return 1;
}
/* s was just computed: return the document's equal style (and free s), or s itself, now in the table */
/* free what a style owns, not the style itself */
static void style_drop_strings(wstyle *s) {
  free(s->content); free(s->list_style_string); free(s->font_family_names);
  for (int i = 0; i < s->ncustom; i++) { free(s->custom_name[i]); free(s->custom_val[i]); }
  free(s->custom_name); free(s->custom_val);
}
/* s was just computed: return the document's equal style, or s itself, now
 * in the table. scratch: s is the styler's reusable buffer, so an equal style
 * only drops s's strings, and a new one is copied to its own allocation. */
static wstyle *style_intern(wdoc *d, wstyle *s, const wstyle *hint, int scratch) {
  if (!d->styles) { d->styles = calloc(1, sizeof *d->styles); if (!d->styles) abort(); }
  struct stable *t = d->styles;
  wstyle *found = NULL;
  /* siblings usually share a style: try the previous one before hashing */
  if (hint && hint->refs && style_same(hint, s)) found = (wstyle *)hint;
  else {
    s->hash = style_hash(s);
    if (t->cap) for (wstyle *x = t->b[s->hash & (t->cap - 1)]; x; x = x->hnext)
      if (x->hash == s->hash && style_same(x, s)) { found = x; break; }
  }
  if (found) { found->refs++; if (scratch) style_drop_strings(s); else style_destroy(s); return found; }
  if (scratch) { wstyle *c = malloc(sizeof *c); if (!c) abort(); memcpy(c, s, sizeof *c); s = c; }
  if (t->n >= t->cap) {   /* grow: load factor 1 */
    unsigned nc = t->cap ? t->cap * 2 : 256;
    wstyle **nb = calloc(nc, sizeof *nb);
    if (!nb) abort();
    for (unsigned i = 0; i < t->cap; i++)
      for (wstyle *x = t->b[i], *nx; x; x = nx) { nx = x->hnext; x->hnext = nb[x->hash & (nc - 1)]; nb[x->hash & (nc - 1)] = x; }
    free(t->b); t->b = nb; t->cap = nc;
  }
  s->refs = 1;
  s->hnext = t->b[s->hash & (t->cap - 1)];
  t->b[s->hash & (t->cap - 1)] = s;
  t->n++;
  return s;
}
void style_release(wstyle *s) { if (s && s->refs) s->refs--; }
void style_sweep(wdoc *d) {
  struct stable *t = d ? d->styles : NULL;
  if (!t) return;
  for (unsigned i = 0; i < t->cap; i++) {
    wstyle **pp = &t->b[i];
    while (*pp) {
      wstyle *x = *pp;
      if (!x->refs) { *pp = x->hnext; style_destroy(x); t->n--; }
      else pp = &x->hnext;
    }
  }
}
void style_table_free(wdoc *d) {
  struct stable *t = d ? d->styles : NULL;
  if (!t) return;
  for (unsigned i = 0; i < t->cap; i++) for (wstyle *x = t->b[i], *nx; x; x = nx) { nx = x->hnext; style_destroy(x); }
  free(t->b); free(t);
  d->styles = NULL;
}
static void style_init(wstyle *s, const wstyle *p) {
  /* inherited properties from the parent, the rest initial */
  memset(s, 0, sizeof *s);
  if (p) {
    s->color = p->color; s->font_size = p->font_size; s->font_weight = p->font_weight; s->font_italic = p->font_italic;
    s->font_family = p->font_family; s->line_height = p->line_height; s->text_align = p->text_align;
    s->white_space = p->white_space; s->visibility = p->visibility; s->list_style_type = p->list_style_type;
    s->list_style_pos = p->list_style_pos; s->text_transform = p->text_transform; s->letter_spacing = p->letter_spacing;
    s->word_spacing = p->word_spacing; s->text_indent = p->text_indent; s->border_collapse = p->border_collapse; s->border_spacing = p->border_spacing;
    s->word_break = p->word_break; s->caption_side = p->caption_side; s->pointer_events = p->pointer_events;
    s->font_family_names = p->font_family_names ? wstrndup(p->font_family_names, (int)strlen(p->font_family_names)) : NULL;
    if (p->list_style_string) s->list_style_string = wstrndup(p->list_style_string, (int)strlen(p->list_style_string));
    for (int i = 0; i < p->ncustom; i++) custom_set(s, p->custom_name[i], p->custom_val[i]);
    if (p->vertical_align != VA_BASELINE && p->display == D_TABLE_ROW) s->vertical_align = p->vertical_align;
  } else {
    s->color = GFX_RGB(0, 0, 0); s->font_size = 16 * zoom; s->font_weight = 400; s->font_family = FF_SERIF;
    s->list_style_type = LS_DISC;
  }
  s->display = D_INLINE;
  s->opacity = 1;
  s->flex_shrink = 1;
  s->z_auto = 1;
  s->align_items = JC_STRETCH; s->align_self = JC_AUTO; s->align_content = JC_STRETCH;
  wlen a = {0, 0, L_AUTO}, none = {0, 0, L_NONE};
  s->width = s->height = a;
  s->max_width = s->max_height = none;
  s->min_width = s->min_height = a;
  s->flex_basis = a;
  for (int k = 0; k < 4; k++) { s->inset[k] = a; s->margin[k] = wl_px(0); s->padding[k] = wl_px(0); s->bwidth[k] = 3; s->bcolor[k] = s->color; }
  s->row_gap.kind = L_NONE; s->column_gap.kind = L_NONE;
  s->deco_color = 0;
}

/* Presentational attributes, as a declaration list in the author origin
 * with zero specificity (HTML standard, section 15). */
static void hint(wbuf *b, const char *prop, const char *v) { wbuf_printf(b, "%s:%s;", prop, v); }
static void hint_len(wbuf *b, const char *prop, const char *v) {
  char *end; double d = strtod(v, &end);
  if (end == v) return;
  if (*end == '%') wbuf_printf(b, "%s:%g%%;", prop, d); else wbuf_printf(b, "%s:%gpx;", prop, d);
}
static void hint_color(wbuf *b, const char *prop, const char *v) {
  /* legacy colours: bare hex without '#' is accepted */
  int hex = 1, n = (int)strlen(v);
  for (int i = 0; i < n; i++) if (!((v[i] >= '0' && v[i] <= '9') || ((v[i] | 32) >= 'a' && (v[i] | 32) <= 'f'))) hex = 0;
  if (hex && (n == 3 || n == 6)) wbuf_printf(b, "%s:#%s;", prop, v); else wbuf_printf(b, "%s:%s;", prop, v);
}
static char *presentational(const wnode *e) {
  wbuf b = {0};
  const char *v;
  int t = e->tag;
  if ((v = dom_attr(e, A_bgcolor))) hint_color(&b, "background-color", v);
  if (t == A_body) {
    if ((v = dom_attr(e, A_text))) hint_color(&b, "color", v);
    if ((v = dom_attr(e, atom("leftmargin", 10)))) hint_len(&b, "margin-left", v);
    if ((v = dom_attr(e, atom("topmargin", 9)))) hint_len(&b, "margin-top", v);
    if ((v = dom_attr(e, atom("marginwidth", 11)))) { hint_len(&b, "margin-left", v); hint_len(&b, "margin-right", v); }
    if ((v = dom_attr(e, atom("marginheight", 12)))) { hint_len(&b, "margin-top", v); hint_len(&b, "margin-bottom", v); }
  }
  if (t == A_font) {
    if ((v = dom_attr(e, A_color))) hint_color(&b, "color", v);
    if ((v = dom_attr(e, A_face))) hint(&b, "font-family", v);
    if ((v = dom_attr(e, A_size))) {
      static const char *sizes[] = { "x-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large" };
      int k = atoi(v);
      if (*v == '+') k = 3 + atoi(v + 1); else if (*v == '-') k = 3 - atoi(v + 1);
      if (k < 1) k = 1;
      if (k > 7) k = 7;
      hint(&b, "font-size", sizes[k]);
    }
  }
  if ((t == A_div || t == A_p || t == A_h1 || t == A_h2 || t == A_h3 || t == A_h4 || t == A_h5 || t == A_h6 || t == A_td || t == A_th ||
       t == A_tr || t == A_thead || t == A_tbody || t == A_tfoot || t == A_caption || t == A_legend) && (v = dom_attr(e, A_align))) {
    if (wstrieq(v, "center") || wstrieq(v, "middle")) hint(&b, "text-align", "center");
    else if (wstrieq(v, "left")) hint(&b, "text-align", "left");
    else if (wstrieq(v, "right")) hint(&b, "text-align", "right");
    else if (wstrieq(v, "justify")) hint(&b, "text-align", "justify");
  }
  if ((t == A_td || t == A_th || t == A_tr || t == A_tbody || t == A_thead || t == A_tfoot) && (v = dom_attr(e, A_valign))) hint(&b, "vertical-align", v);
  if ((t == A_table || t == A_img) && (v = dom_attr(e, A_align))) {
    if (wstrieq(v, "left")) hint(&b, "float", "left");
    else if (wstrieq(v, "right")) hint(&b, "float", "right");
    else if (wstrieq(v, "center") && t == A_table) { hint(&b, "margin-left", "auto"); hint(&b, "margin-right", "auto"); }
  }
  if ((t == A_table || t == A_td || t == A_th || t == A_img || t == A_col || t == A_hr || t == A_iframe || t == A_video || t == A_canvas || t == A_embed || t == A_object || t == A_input) && (v = dom_attr(e, A_width))) hint_len(&b, "width", v);
  if ((t == A_table || t == A_td || t == A_th || t == A_tr || t == A_img || t == A_iframe || t == A_video || t == A_canvas || t == A_embed || t == A_object) && (v = dom_attr(e, A_height))) hint_len(&b, "height", v);
  if ((t == A_td || t == A_th) && dom_attr(e, A_nowrap)) hint(&b, "white-space", "nowrap");
  if (t == A_table) {
    if ((v = dom_attr(e, A_border))) {
      int w = *v ? atoi(v) : 1;
      if (w > 0) wbuf_printf(&b, "border:%dpx outset gray;", w);
    }
    if ((v = dom_attr(e, A_cellspacing))) wbuf_printf(&b, "border-spacing:%dpx;", atoi(v));
  }
  if (t == A_hr) {
    if ((v = dom_attr(e, A_color))) { hint_color(&b, "color", v); hint_color(&b, "background-color", v); hint(&b, "border-style", "none"); }
    if ((v = dom_attr(e, A_size))) { wbuf_printf(&b, "height:%dpx;border-style:none;background-color:gray;", atoi(v) > 2 ? atoi(v) - 2 : 0); }
    if ((v = dom_attr(e, A_align))) { if (wstrieq(v, "left")) hint(&b, "margin-left", "0"); else if (wstrieq(v, "right")) hint(&b, "margin-right", "0"); }
  }
  if ((t == A_ol || t == A_ul || t == A_li) && (v = dom_attr(e, A_type))) {
    if (!strcmp(v, "1")) hint(&b, "list-style-type", "decimal");
    else if (!strcmp(v, "a")) hint(&b, "list-style-type", "lower-alpha");
    else if (!strcmp(v, "A")) hint(&b, "list-style-type", "upper-alpha");
    else if (!strcmp(v, "i")) hint(&b, "list-style-type", "lower-roman");
    else if (!strcmp(v, "I")) hint(&b, "list-style-type", "upper-roman");
    else if (wstrieq(v, "disc") || wstrieq(v, "circle") || wstrieq(v, "square")) hint(&b, "list-style-type", v);
  }
  if (t == A_textarea) {
    if ((v = dom_attr(e, A_cols))) wbuf_printf(&b, "width:%dch;", atoi(v) + 2);
    if ((v = dom_attr(e, A_rows))) wbuf_printf(&b, "height:%gem;", atoi(v) * 1.2 + 0.4);
  }
  if (t == A_input && (v = dom_attr(e, A_size)) && atoi(v) > 0) wbuf_printf(&b, "width:%dch;", atoi(v) + 2);
  if (!b.len) return NULL;
  return wbuf_take(&b);
}

/* table border="1": cells get a 1px inset border */
static int in_bordered_table(const wnode *e) {
  for (const wnode *p = e->parent; p && p->type == N_ELEM; p = p->parent)
    if (p->tag == A_table) { const char *b = dom_attr(p, A_border); return b && (*b == 0 || atoi(b) > 0); }
  return 0;
}
static int table_cellpadding(const wnode *e) {
  for (const wnode *p = e->parent; p && p->type == N_ELEM; p = p->parent)
    if (p->tag == A_table) { const char *v = dom_attr(p, A_cellpadding); return v ? atoi(v) : -1; }
  return -1;
}

typedef struct {
  ruleidx idx;
  match *m; int nm, cm;
  float vw, vh, root_fs;
  wdoc *doc;
  wstyle scratch;   /* an element's style is computed here, then shared or copied out */
} styler;

static void add_matches_from(styler *S, const ientry *v, int n, const wnode *e, int pe) {
  for (int i = 0; i < n; i++) {
    if (v[i].sel->pe != pe) continue;
    if (!css_match(v[i].sel, e)) continue;
    if (S->nm == S->cm) { S->cm = S->cm ? S->cm * 2 : 64; S->m = realloc(S->m, sizeof *S->m * (size_t)S->cm); }
    match *m = &S->m[S->nm++];
    m->d = v[i].rule->decl; m->nd = v[i].rule->ndecl; m->spec = v[i].sel->spec; m->order = v[i].order; m->origin = v[i].origin;
  }
}
static void collect(styler *S, const wnode *e, int pe) {
  S->nm = 0;
  add_matches_from(S, S->idx.universal, S->idx.nu, e, pe);
  bucket *b;
  if (e->id_atom && (b = bucket_get(&S->idx, 1 << 24 | e->id_atom, 0))) add_matches_from(S, b->v, b->n, e, pe);
  for (int k = 0; k < e->nclasses; k++) {
    int dup = 0;
    for (int j = 0; j < k; j++) if (e->classes[j] == e->classes[k]) dup = 1;
    if (!dup && (b = bucket_get(&S->idx, 2 << 24 | e->classes[k], 0))) add_matches_from(S, b->v, b->n, e, pe);
  }
  if ((b = bucket_get(&S->idx, 3 << 24 | e->tag, 0))) add_matches_from(S, b->v, b->n, e, pe);
  qsort(S->m, (size_t)S->nm, sizeof *S->m, cmp_match);
}
/* Apply one declaration, substituting var() first. */
static void apply_decl(vctx *c, const cdecl_ *d) {
  int has_var = 0;
  for (int k = 0; k < d->nv; k++) if (d->v[k].type == CT_FUNCTION && d->v[k].n == 3 && wstrnieq(d->v[k].s, "var", 3)) { has_var = 1; break; }
  if (!has_var) { apply(c, d->prop, d->v, d->nv); return; }
  wbuf b = {0};
  if (substitute(c->s, d->v, d->nv, &b, 0)) {
    ctoken *t; int n = css_tokenize(b.p ? b.p : "", b.len, &t);
    apply(c, d->prop, t, n - 1);
    css_free_tokens(t, n);
  } else if (is_inherited(d->prop)) apply_inherit(c, d->prop);   /* invalid at computed-value time: unset */
  else apply_initial(c, d->prop);
  wbuf_free(&b);
}
/* Font size first (em depends on it), then custom properties, then the rest. */
static void run_cascade(styler *S, vctx *c, const cdecl_ *pres, int npres, const cdecl_ *inl, int ninl) {
  for (int pass = 0; pass < 3; pass++) {
    for (int imp = 0; imp < 2; imp++) {
#define DO(d) do { const cdecl_ *_d = (d); if (_d->important != imp) break; \
        int is_custom = _d->prop < 0, is_fs = _d->prop == A_font_size || _d->prop == A_font_ || _d->prop == A_font_family; \
        if (pass == 0 && is_custom) { wbuf _b = {0}; if (substitute(c->s, _d->v, _d->nv, &_b, 0)) custom_set(c->s, _d->name, _b.p ? _b.p : ""); wbuf_free(&_b); } \
        else if (pass == 1 && is_fs) apply_decl(c, _d); \
        else if (pass == 2 && !is_custom && !is_fs) apply_decl(c, _d); } while (0)
      /* the user agent sheet, then presentational hints, then authors, then inline */
      for (int i = 0; i < S->nm; i++) if (S->m[i].origin == 0) for (int k = 0; k < S->m[i].nd; k++) DO(&S->m[i].d[k]);
      for (int k = 0; k < npres; k++) DO(&pres[k]);
      for (int i = 0; i < S->nm; i++) if (S->m[i].origin == 1) for (int k = 0; k < S->m[i].nd; k++) DO(&S->m[i].d[k]);
      for (int k = 0; k < ninl; k++) DO(&inl[k]);
#undef DO
    }
  }
}

static void compute(styler *S, wnode *e, const wstyle *parent) {
  /* a fresh style every time: the old one may be shared with other elements */
  wstyle *old = e->style;
  wstyle *s = &S->scratch;
  style_init(s, parent);
  s->font_cache = NULL;
  e->style = s;
  vctx c = { s, parent, S->root_fs, S->vw, S->vh, e };
  collect(S, e, 0);
  cdecl_ *pres = NULL, *inl = NULL; int npres = 0, ninl = 0;
  char *ph = presentational(e);
  if (ph) { npres = css_parse_decls(ph, (int)strlen(ph), &pres); free(ph); }
  const char *sa = dom_attr(e, A_style);
  if (sa) ninl = css_parse_decls(sa, (int)strlen(sa), &inl);
  run_cascade(S, &c, pres, npres, inl, ninl);
  css_free_decls(pres, npres);
  css_free_decls(inl, ninl);
  /* cells of a table with border=1, and cellpadding */
  if ((e->tag == A_td || e->tag == A_th) && e->ns == NS_HTML) {
    if (in_bordered_table(e) && s->bstyle[0] == BS_NONE && s->bstyle[1] == BS_NONE) for (int k = 0; k < 4; k++) { s->bstyle[k] = BS_INSET; s->bwidth[k] = 1; s->bcolor[k] = GFX_RGB(128, 128, 128); }
    int cp = table_cellpadding(e);
    if (cp >= 0) for (int k = 0; k < 4; k++) if (s->padding[k].px == 1 && !s->padding[k].pct) s->padding[k] = wl_px((float)cp);
  }
  /* used-value fixes: borders with no style have no width; floats and
   * positioned boxes are blockified; the root too */
  for (int k = 0; k < 4; k++) if (s->bstyle[k] == BS_NONE || s->bstyle[k] == BS_HIDDEN) s->bwidth[k] = 0;
  int blockify = s->float_ != FL_NONE || s->position == POS_ABSOLUTE || s->position == POS_FIXED || !parent;
  if (blockify) {
    if (s->display == D_INLINE || s->display == D_INLINE_BLOCK || (s->display >= D_TABLE_ROW_GROUP && s->display <= D_TABLE_CAPTION)) s->display = D_BLOCK;
    else if (s->display == D_INLINE_TABLE) s->display = D_TABLE;
    else if (s->display == D_INLINE_FLEX) s->display = D_FLEX;
    else if (s->display == D_INLINE_GRID) s->display = D_GRID;
  }
  if (s->position == POS_ABSOLUTE || s->position == POS_FIXED) s->float_ = FL_NONE;
  if (!parent) S->root_fs = s->font_size;
  if (!s->deco_color) s->deco_color = s->color;
  if (s->font_size > 1000) s->font_size = 1000;
  /* ::before and ::after */
  for (int pe = PE_BEFORE; pe <= PE_AFTER; pe++) {
    wstyle **slot = pe == PE_BEFORE ? &e->before : &e->after;
    collect(S, e, pe);
    if (!S->nm || s->display == D_NONE) { style_release(*slot); *slot = NULL; continue; }
    wstyle *ps = style_new();
    style_init(ps, s);
    vctx pc = { ps, s, S->root_fs, S->vw, S->vh, e };
    run_cascade(S, &pc, NULL, 0, NULL, 0);
    for (int k = 0; k < 4; k++) if (ps->bstyle[k] == BS_NONE || ps->bstyle[k] == BS_HIDDEN) ps->bwidth[k] = 0;
    if (ps->float_ != FL_NONE || ps->position == POS_ABSOLUTE) { if (ps->display == D_INLINE || ps->display == D_INLINE_BLOCK) ps->display = D_BLOCK; }
    if (!ps->deco_color) ps->deco_color = ps->color;
    style_release(*slot);
    if (!ps->content || ps->display == D_NONE) { style_destroy(ps); *slot = NULL; continue; }
    *slot = style_intern(S->doc, ps, NULL, 0);
  }
  /* last: the pseudo-elements above inherit from s */
  const wnode *pv = e->prev;
  while (pv && pv->type != N_ELEM) pv = pv->prev;
  e->style = style_intern(S->doc, s, pv ? pv->style : NULL, 1);
  style_release(old);
}
/* drop the styles in a subtree (iterative) */
static void unstyle(wnode *n) {
  wnode *x = n;
  while (x) {
    style_release(x->style); style_release(x->before); style_release(x->after);
    x->style = x->before = x->after = NULL;
    if (x->first) { x = x->first; continue; }
    while (x && x != n && !x->next) x = x->parent;
    if (!x || x == n) break;
    x = x->next;
  }
}
/* Every element under root, in document order, without recursion. display:
 * none hides a subtree, but its styles are still computed (cheap, and script
 * may ask). Past WEB_MAX_DEPTH nothing is styled, and old styles are dropped. */
static void walk(styler *S, wnode *root) {
  wnode *x = root->first;
  int depth = 1;
  while (x) {
    int down = 0;
    if (x->type == N_ELEM) {
      if (depth > WEB_MAX_DEPTH) unstyle(x);
      else { compute(S, x, x->parent == root ? NULL : x->parent->style); down = x->first != NULL; }
    }
    if (down) { x = x->first; depth++; continue; }
    while (x && x != root && !x->next) { x = x->parent; depth--; }
    if (!x || x == root) break;
    x = x->next;
  }
}

static ruleidx cached;
static wdoc *cached_doc;
static int cached_nsheets;
static float cached_vw, cached_vh, cached_zoom;

void style_document(wdoc *d, float vw, float vh) {
  styler S;
  memset(&S, 0, sizeof S);
  S.vw = vw; S.vh = vh; S.root_fs = 16; S.doc = d;
  /* the index depends on the sheets and on the viewport (media queries) */
  if (cached_doc != d || cached_nsheets != d->nsheets || cached_vw != vw || cached_vh != vh || cached_zoom != zoom) {
    index_free(&cached);
    wsheet *u = style_ua_sheet();
    /* media queries see CSS pixels */
    index_rules(&cached, u->rules, u->nrules, 0, vw / zoom, vh / zoom);
    for (int i = 0; i < d->nsheets; i++) index_rules(&cached, d->sheets[i]->rules, d->sheets[i]->nrules, 1, vw / zoom, vh / zoom);
    cached_doc = d; cached_nsheets = d->nsheets; cached_vw = vw; cached_vh = vh; cached_zoom = zoom;
  }
  S.idx = cached;
  walk(&S, d->root);
  free(S.m);
  d->style_dirty = 0;
}
int style_has_dynamic_rules(void) { return cached.dynamic; }
void style_forget(wdoc *d) { if (cached_doc == d) { index_free(&cached); cached_doc = NULL; } }

/* getComputedStyle, for the properties scripts ask about most */
static void put_color(wbuf *o, unsigned c) {
  if (GFX_A(c) == 255) wbuf_printf(o, "rgb(%u, %u, %u)", GFX_R(c), GFX_G(c), GFX_B(c));
  else wbuf_printf(o, "rgba(%u, %u, %u, %g)", GFX_R(c), GFX_G(c), GFX_B(c), GFX_A(c) / 255.0);
}
void style_value_string(const wnode *e, int prop, wbuf *o) {
  const wstyle *s = e->style;
  if (!s) return;
  static const char *disp[] = { "none", "inline", "block", "inline-block", "list-item", "table", "inline-table", "table-row-group",
    "table-header-group", "table-footer-group", "table-row", "table-cell", "table-column", "table-column-group", "table-caption",
    "flex", "inline-flex", "grid", "inline-grid", "contents", "flow-root" };
  static const char *pos[] = { "static", "relative", "absolute", "fixed", "sticky" };
  switch (prop) {
  case A_display: wbuf_puts(o, disp[s->display]); break;
  case A_position: wbuf_puts(o, pos[s->position]); break;
  case A_color: put_color(o, s->color); break;
  case A_background_color: put_color(o, s->bg_color); break;
  case A_font_size: wbuf_printf(o, "%gpx", (double)s->font_size); break;
  case A_font_weight: wbuf_printf(o, "%d", s->font_weight); break;
  case A_font_style: wbuf_puts(o, s->font_italic ? "italic" : "normal"); break;
  case A_font_family: wbuf_puts(o, s->font_family_names ? s->font_family_names : s->font_family == FF_SANS ? "sans-serif" : s->font_family == FF_MONO ? "monospace" : "serif"); break;
  case A_visibility: wbuf_puts(o, s->visibility ? "hidden" : "visible"); break;
  case A_opacity: wbuf_printf(o, "%g", (double)s->opacity); break;
  case A_line_height: if (s->line_height == 0) wbuf_puts(o, "normal"); else if (s->line_height < 0) wbuf_printf(o, "%gpx", (double)(-s->line_height * s->font_size)); else wbuf_printf(o, "%gpx", (double)s->line_height); break;
  case A_margin_top: case A_margin_right: case A_margin_bottom: case A_margin_left: {
    int k = prop == A_margin_top ? 0 : prop == A_margin_right ? 1 : prop == A_margin_bottom ? 2 : 3;
    wbuf_printf(o, "%gpx", (double)s->margin[k].px); break;
  }
  case A_padding_top: case A_padding_right: case A_padding_bottom: case A_padding_left: {
    int k = prop == A_padding_top ? 0 : prop == A_padding_right ? 1 : prop == A_padding_bottom ? 2 : 3;
    wbuf_printf(o, "%gpx", (double)s->padding[k].px); break;
  }
  case A_text_align: { static const char *ta[] = { "start", "left", "right", "center", "justify", "end" }; wbuf_puts(o, ta[s->text_align]); break; }
  case A_z_index: if (s->z_auto) wbuf_puts(o, "auto"); else wbuf_printf(o, "%d", s->z_index); break;
  default: break;
  }
}
