// SPDX-License-Identifier: GPL-2.0-or-later
/* Fonts: three families (serif, sans-serif, monospace) in four faces each,
 * the Liberation fonts, which have the same metrics as Times New Roman,
 * Arial and Courier New, so pages designed for those keep their line
 * breaks. A face is read the first time it is used (the files are remote
 * files: fetched on first open). Text is measured with fractional advances
 * from the font units; glyphs are drawn at whole-pixel pen positions. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"
#include "ui.h"
#include "theme.h"

#define FONT_DIR "/usr/share/fonts/liberation/"

struct wface {
  ttf_font f;
  unsigned char *data;
  int ok;
  float adv_cache[128];   /* advances of ASCII glyphs in font units */
  int glyph_cache[128];
};

static const char *files[3][4] = {
  { "LiberationSerif-Regular.ttf", "LiberationSerif-Bold.ttf", "LiberationSerif-Italic.ttf", "LiberationSerif-BoldItalic.ttf" },
  { "LiberationSans-Regular.ttf", "LiberationSans-Bold.ttf", "LiberationSans-Italic.ttf", "LiberationSans-BoldItalic.ttf" },
  { "LiberationMono-Regular.ttf", "LiberationMono-Bold.ttf", "LiberationMono-Italic.ttf", "LiberationMono-BoldItalic.ttf" },
};
static wface faces[3][4];
static int tried[3][4];

static wface *face_get(int family, int bold, int italic) {
  int k = (bold ? 1 : 0) | (italic ? 2 : 0);
  wface *f = &faces[family][k];
  if (tried[family][k]) {
    if (f->ok) return f;
    /* fall back: regular of the family, then any face that loaded */
    if (k && faces[family][0].ok) return &faces[family][0];
    for (int a = 0; a < 3; a++) for (int b = 0; b < 4; b++) if (faces[a][b].ok) return &faces[a][b];
    return NULL;
  }
  tried[family][k] = 1;
  char path[128];
  strcpy(path, FONT_DIR);
  strcat(path, files[family][k]);
  unsigned n;
  unsigned char *d = ui_read_file(path, &n);
  if (!d) {
    /* no Liberation fonts in this image: the theme's monospace font */
    static const char *alt[] = { "/usr/share/fonts/FiraCode-Regular.ttf", "/usr/share/fonts/FiraCode-Bold.ttf" };
    d = ui_read_file(alt[bold ? 1 : 0], &n);
  }
  if (d && ttf_open(&f->f, d, n) == 0) {
    f->data = d;
    f->ok = 1;
    for (int c = 0; c < 128; c++) {
      f->glyph_cache[c] = ttf_glyph_index(&f->f, (unsigned)c);
      f->adv_cache[c] = (float)ttf_glyph_advance_units(&f->f, f->glyph_cache[c]);
    }
    return f;
  }
  free(d);
  return face_get(family, bold, italic);
}

/* A small table of (face, size) pairs, each with its glyph cache. */
#define MAX_FONTS 96
static wfont fonts[MAX_FONTS];
static int nfonts, next_evict;
static unsigned generation = 1;   /* bumped when an entry is reused: cached pointers become stale */

wfont *font_get(int family, int weight, int italic, float px) {
  if (family < 0 || family > 2) family = FF_SERIF;
  if (px < 1) px = 1;
  px = roundf(px * 4) / 4;   /* quarter pixels: fewer caches */
  wface *face = face_get(family, weight >= 600, italic);
  if (!face) return NULL;
  for (int i = 0; i < nfonts; i++) if (fonts[i].face == face && fonts[i].px == px) return &fonts[i];
  wfont *f;
  if (nfonts < MAX_FONTS) f = &fonts[nfonts++];
  else {
    /* replace the oldest entry; layout keeps wfont pointers, so a page with more
     * than MAX_FONTS sizes re-lays out with the cache rebuilt (rare) */
    f = &fonts[next_evict];
    next_evict = (next_evict + 1) % MAX_FONTS;
    ttf_cache_free(f->cache);
    generation++;
  }
  memset(f, 0, sizeof *f);
  f->face = face;
  f->px = px;
  f->scale = ttf_scale(&face->f, px);
  f->ascent = face->f.ascender * f->scale;
  f->descent = -face->f.descender * f->scale;
  f->line_gap = face->f.line_gap * f->scale;
  f->cache = ttf_cache_new_ex(&face->f, px, 256, 0);
  return f;
}

wfont *font_for(wstyle *s) {
  if (s->font_cache && s->font_gen == generation) return s->font_cache;
  s->font_cache = font_get(s->font_family, s->font_weight, s->font_italic, s->font_size);
  s->font_gen = generation;
  return s->font_cache;
}

static float advance(wfont *f, unsigned cp) {
  if (cp < 128) return f->face->adv_cache[cp] * f->scale;
  return ttf_glyph_advance_units(&f->face->f, ttf_glyph_index(&f->face->f, cp)) * f->scale;
}

float font_width(wfont *f, const char *s, int n, float ls, float ws) {
  if (!f) return n * 8.0f;
  float w = 0;
  const char *p = s, *e = s + n;
  while (p < e) {
    unsigned char c = (unsigned char)*p;
    unsigned cp;
    if (c < 0x80) { cp = c; p++; } else cp = wutf8_next(&p, e);
    w += advance(f, cp) + ls;
    if (cp == ' ') w += ws;
  }
  return w;
}

float font_draw(gfx_surface *g, wfont *f, float x, float baseline, const char *s, int n, unsigned color, float ls, float ws) {
  if (!f) return x;
  const char *p = s, *e = s + n;
  int by = (int)lroundf(baseline);
  while (p < e) {
    unsigned char c = (unsigned char)*p;
    unsigned cp;
    int gi;
    if (c < 0x80) { cp = c; p++; gi = f->face->glyph_cache[cp]; } else { cp = wutf8_next(&p, e); gi = ttf_glyph_index(&f->face->f, cp); }
    float adv = (cp < 128 ? f->face->adv_cache[cp] : (float)ttf_glyph_advance_units(&f->face->f, gi)) * f->scale;
    if (cp != ' ' && cp != 0xA0 && cp >= 32) {
      const ttf_glyph *gl = ttf_cache_get_glyph(f->cache, gi);
      if (gl) gfx_glyph(g, (int)lroundf(x), by, gl, color);
    }
    x += adv + ls;
    if (cp == ' ') x += ws;
  }
  return x;
}

/* The first family in the list that maps to one of ours. Unknown names
 * fall through to the next; the default is serif, as in other browsers. */
int font_family_from_list(const char *list) {
  if (!list) return FF_SERIF;
  const char *p = list;
  while (*p) {
    while (*p == ' ' || *p == ',' || *p == '"' || *p == '\'') p++;
    const char *s = p;
    while (*p && *p != ',') p++;
    int n = (int)(p - s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '"' || s[n - 1] == '\'')) n--;
    char name[64]; int k = n < 63 ? n : 63;
    for (int i = 0; i < k; i++) name[i] = (char)(s[i] >= 'A' && s[i] <= 'Z' ? s[i] + 32 : s[i]);
    name[k] = 0;
    if (!*name) continue;
    static const char *mono[] = { "monospace", "courier", "courier new", "consolas", "menlo", "monaco", "ui-monospace",
      "sfmono-regular", "sf mono", "liberation mono", "dejavu sans mono", "lucida console", "source code pro",
      "fira code", "fira mono", "jetbrains mono", "roboto mono", "ubuntu mono", "cascadia code", "andale mono", "monofur" };
    static const char *sans[] = { "sans-serif", "arial", "helvetica", "helvetica neue", "system-ui", "-apple-system",
      "blinkmacsystemfont", "segoe ui", "roboto", "inter", "liberation sans", "verdana", "tahoma", "trebuchet ms",
      "open sans", "noto sans", "ubuntu", "cantarell", "lato", "montserrat", "source sans pro", "ui-sans-serif",
      "geneva", "lucida grande", "dejavu sans", "calibri", "oxygen", "fira sans", "pt sans", "nunito", "poppins",
      "apple color emoji", "segoe ui emoji", "arimo", "gill sans", "optima", "futura", "avenir", "avenir next" };
    static const char *serif[] = { "serif", "times", "times new roman", "georgia", "liberation serif", "cambria",
      "garamond", "palatino", "book antiqua", "ui-serif", "noto serif", "dejavu serif", "baskerville", "charter",
      "tinos", "merriweather", "playfair display", "pt serif", "source serif pro", "iowan old style" };
    for (unsigned i = 0; i < sizeof mono / sizeof *mono; i++) if (!strcmp(name, mono[i])) return FF_MONO;
    for (unsigned i = 0; i < sizeof sans / sizeof *sans; i++) if (!strcmp(name, sans[i])) return FF_SANS;
    for (unsigned i = 0; i < sizeof serif / sizeof *serif; i++) if (!strcmp(name, serif[i])) return FF_SERIF;
    /* a name we have never heard of: guess from words in it */
    if (strstr(name, "mono") || strstr(name, "code")) return FF_MONO;
    if (strstr(name, "sans") || strstr(name, "grotesk") || strstr(name, "gothic")) return FF_SANS;
    if (strstr(name, "serif")) return FF_SERIF;
  }
  return FF_SERIF;
}
