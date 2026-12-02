// SPDX-License-Identifier: GPL-2.0-or-later
/* HTML: bytes to a DOM tree, following the WHATWG HTML standard's parsing
 * chapter (section 13.2): a tokenizer and a tree builder with insertion
 * modes, the stack of open elements, the list of active formatting elements
 * (with the adoption agency algorithm) and foster parenting for tables.
 *
 * Simplifications, on purpose: template contents are ordinary children (and
 * hidden by the style sheet); the scripting flag is on, so <noscript> is raw
 * text; a document's encoding is decided once, before parsing (no restart). */
#include <stdlib.h>
#include <string.h>
#include "web.h"

/* ---------------------------------------------------------------- encodings */
static const unsigned short cp1252[32] = {
  0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
  0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };

static int enc_kind(const char *cs) {
  if (!cs) return 0;
  while (*cs == ' ' || *cs == '"' || *cs == '\'') cs++;
  char t[24]; int n = 0;
  while (*cs && *cs != '"' && *cs != '\'' && *cs != ';' && *cs != ' ' && n < 23) t[n++] = *cs++;
  t[n] = 0;
  if (wstrieq(t, "utf-8") || wstrieq(t, "utf8") || wstrieq(t, "unicode-1-1-utf-8")) return 1;
  if (wstrieq(t, "windows-1252") || wstrieq(t, "iso-8859-1") || wstrieq(t, "latin1") || wstrieq(t, "us-ascii") ||
      wstrieq(t, "ascii") || wstrieq(t, "iso8859-1") || wstrieq(t, "cp1252") || wstrieq(t, "l1") || wstrieq(t, "iso-8859-15")) return 2;
  if (wstrieq(t, "utf-16le") || wstrieq(t, "utf-16")) return 3;
  if (wstrieq(t, "utf-16be")) return 4;
  return 0;
}
/* Look for <meta charset> in the first 1024 bytes (a light version of the
 * standard's prescan). */
static int prescan(const char *b, int len) {
  if (len > 1024) len = 1024;
  for (int i = 0; i + 5 < len; i++) {
    if (b[i] != '<' || !wstrnieq(b + i + 1, "meta", 4)) continue;
    int end = i;
    while (end < len && b[end] != '>') end++;
    for (int k = i; k + 8 < end; k++)
      if (wstrnieq(b + k, "charset", 7)) {
        int p = k + 7;
        while (p < end && (b[p] == ' ' || b[p] == '=')) p++;
        char t[32]; int n = 0;
        while (p < end && n < 31 && b[p] != '>' && b[p] != '/') t[n++] = b[p++];
        t[n] = 0;
        int e = enc_kind(t);
        if (e) return e == 3 || e == 4 ? 1 : e;
      }
  }
  return 0;
}
char *html_decode(const char *bytes, int len, const char *charset, int *outlen) {
  const unsigned char *u = (const unsigned char *)bytes;
  int kind = 0, skip = 0;
  if (len >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) { kind = 1; skip = 3; }
  else if (len >= 2 && u[0] == 0xFF && u[1] == 0xFE) { kind = 3; skip = 2; }
  else if (len >= 2 && u[0] == 0xFE && u[1] == 0xFF) { kind = 4; skip = 2; }
  if (!kind) kind = enc_kind(charset);
  if (!kind) kind = prescan(bytes, len);
  if (!kind) { /* no label: UTF-8 if it decodes cleanly, else windows-1252 */
    kind = 1;
    const char *p = bytes, *e = bytes + len;
    int bad = 0, n = 0;
    while (p < e && n < 65536) { const char *q = p; if (wutf8_next(&p, e) == 0xFFFD && !(p - q == 3 && (unsigned char)q[0] == 0xEF)) bad++; n++; }
    if (bad) kind = 2;
  }
  wbuf o = {0};
  if (kind == 1) {
    /* copy, replacing invalid sequences, CR LF and lone CR with LF, NUL with U+FFFD */
    const char *p = bytes + skip, *e = bytes + len;
    while (p < e) {
      const char *s = p;
      while (p < e && (unsigned char)*p >= 0x20 && (unsigned char)*p < 0x80) p++;
      wbuf_put(&o, s, (int)(p - s));
      if (p >= e) break;
      unsigned char c = (unsigned char)*p;
      if (c == '\r') { wbuf_putc(&o, '\n'); p++; if (p < e && *p == '\n') p++; continue; }
      if (c == 0) { wbuf_utf8(&o, 0xFFFD); p++; continue; }
      if (c < 0x80) { wbuf_putc(&o, c); p++; continue; }
      const char *q = p;
      unsigned cp = wutf8_next(&p, e);
      if (cp == 0xFFFD && !(p - q == 3)) wbuf_utf8(&o, 0xFFFD); else wbuf_put(&o, q, (int)(p - q));
    }
  } else if (kind == 2) {
    for (int i = skip; i < len; i++) {
      unsigned c = u[i];
      if (c == '\r') { wbuf_putc(&o, '\n'); if (i + 1 < len && u[i + 1] == '\n') i++; continue; }
      if (c >= 0x80 && c < 0xA0) c = cp1252[c - 0x80];
      if (c == 0) c = 0xFFFD;
      wbuf_utf8(&o, c);
    }
  } else {
    int be = kind == 4;
    for (int i = skip; i + 1 < len; i += 2) {
      unsigned c = be ? (unsigned)(u[i] << 8 | u[i + 1]) : (unsigned)(u[i + 1] << 8 | u[i]);
      if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
        unsigned d = be ? (unsigned)(u[i + 2] << 8 | u[i + 3]) : (unsigned)(u[i + 3] << 8 | u[i + 2]);
        if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        else c = 0xFFFD;
      } else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
      if (c == '\r') { wbuf_putc(&o, '\n'); continue; }
      if (c == 0) c = 0xFFFD;
      wbuf_utf8(&o, c);
    }
  }
  *outlen = o.len;
  return wbuf_take(&o);
}

/* ---------------------------------------------------------------- tokenizer */
enum { TK_START = 1, TK_END, TK_TEXT, TK_COMMENT, TK_DOCTYPE, TK_EOF };
enum { TS_DATA = 0, TS_RCDATA, TS_RAWTEXT, TS_SCRIPT, TS_PLAINTEXT };

typedef struct {
  int type, tag, self_closing, force_quirks;
  char *name; int namelen;           /* the tag name as written, lowercased (also doctype name) */
  wattr *attrs; int nattrs, cattrs;
  wbuf text;                         /* text, comment data */
  int has_public, has_system;
  char *public_id, *system_id;
} token;

typedef struct {
  const char *s, *e, *p;
  int state;
  int last_start;                    /* atom of the last start tag, for the end of raw text */
  int foreign;                       /* the adjusted current node is SVG or MathML (CDATA is real) */
  token t;
} tokenizer;

static int is_alpha(int c) { return (c | 32) >= 'a' && (c | 32) <= 'z'; }
static int is_alnum(int c) { return is_alpha(c) || (c >= '0' && c <= '9'); }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

static void tok_reset(token *t) {
  for (int i = 0; i < t->nattrs; i++) free(t->attrs[i].value);
  t->nattrs = 0;
  t->text.len = 0;
  if (t->text.p) t->text.p[0] = 0;
  free(t->name); t->name = NULL; t->namelen = 0;
  free(t->public_id); free(t->system_id); t->public_id = t->system_id = NULL;
  t->has_public = t->has_system = 0;
  t->self_closing = t->force_quirks = 0;
  t->tag = 0;
}

/* Character references. p points after '&'. Appends the result and returns
 * the new position; when nothing matches, appends '&' and returns p. */
static const unsigned short c1fix[32] = {
  0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
  0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178 };
static const char *charref(const char *p, const char *e, wbuf *o, int in_attr) {
  if (p < e && *p == '#') {
    const char *q = p + 1;
    int hex = q < e && (*q | 32) == 'x';
    if (hex) q++;
    unsigned long v = 0; int digits = 0;
    while (q < e) {
      int c = (unsigned char)*q, d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (hex && (c | 32) >= 'a' && (c | 32) <= 'f') d = (c | 32) - 'a' + 10;
      else break;
      if (v < 0x110000) v = v * (hex ? 16 : 10) + (unsigned long)d;
      digits++; q++;
    }
    if (!digits) { wbuf_putc(o, '&'); return p; }
    if (q < e && *q == ';') q++;
    if (v == 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) v = 0xFFFD;
    else if (v >= 0x80 && v <= 0x9F && c1fix[v - 0x80]) v = c1fix[v - 0x80];
    wbuf_utf8(o, (unsigned)v);
    return q;
  }
  if (p >= e || !is_alnum((unsigned char)*p)) { wbuf_putc(o, '&'); return p; }
  unsigned cp[2]; int used = 0;
  int n = 0;
  while (p + n < e && n < 40 && is_alnum((unsigned char)p[n])) n++;
  if (p + n < e && p[n] == ';') n++;
  if (!html_entity(p, n, cp, &used)) { wbuf_putc(o, '&'); return p; }
  /* historical rule: in an attribute, a reference without ';' followed by
   * '=' or an alphanumeric is left alone */
  if (in_attr && p[used - 1] != ';' && p + used < e && (p[used] == '=' || is_alnum((unsigned char)p[used]))) {
    wbuf_putc(o, '&'); return p;
  }
  wbuf_utf8(o, cp[0]);
  if (cp[1]) wbuf_utf8(o, cp[1]);
  return p + used;
}

static void add_attr(token *t, const char *n, int nl) {
  int a = atom_lower(n, nl);
  for (int i = 0; i < t->nattrs; i++) if (t->attrs[i].name == a) { t->attrs[i].name = -1; return; } /* duplicate: dropped below */
  if (t->nattrs == t->cattrs) { t->cattrs = t->cattrs ? t->cattrs * 2 : 8; t->attrs = realloc(t->attrs, sizeof *t->attrs * (size_t)t->cattrs); }
  t->attrs[t->nattrs].name = a;
  t->attrs[t->nattrs].value = NULL;
  t->nattrs++;
}

/* A tag, from just after '<' (or "</"). Implements the tag name, attribute
 * name and value states. */
static void read_tag(tokenizer *z, int end) {
  token *t = &z->t;
  const char *p = z->p, *e = z->e;
  const char *n0 = p;
  while (p < e && !is_space((unsigned char)*p) && *p != '/' && *p != '>') p++;
  t->type = end ? TK_END : TK_START;
  t->namelen = (int)(p - n0);
  t->name = malloc((size_t)t->namelen + 1);
  for (int i = 0; i < t->namelen; i++) { int c = (unsigned char)n0[i]; t->name[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
  t->name[t->namelen] = 0;
  t->tag = atom(t->name, t->namelen);
  for (;;) {
    while (p < e && (is_space((unsigned char)*p) || *p == '/')) {
      if (*p == '/' && p + 1 < e && p[1] == '>') { t->self_closing = 1; p++; break; }
      p++;
    }
    if (p >= e) { t->type = TK_EOF; z->p = e; return; }   /* EOF in a tag: dropped */
    if (*p == '>') { p++; break; }
    /* attribute name (a leading '=' belongs to the name) */
    const char *a0 = p;
    if (*p == '=') p++;
    while (p < e && !is_space((unsigned char)*p) && *p != '/' && *p != '>' && *p != '=') p++;
    int idx = t->nattrs;
    add_attr(t, a0, (int)(p - a0));
    int keep = t->nattrs > idx;
    while (p < e && is_space((unsigned char)*p)) p++;
    wbuf v = {0};
    if (p < e && *p == '=') {
      p++;
      while (p < e && is_space((unsigned char)*p)) p++;
      if (p < e && (*p == '"' || *p == '\'')) {
        char q = *p++;
        while (p < e && *p != q) {
          if (*p == '&') p = charref(p + 1, e, &v, 1);
          else { const char *s = p; while (p < e && *p != q && *p != '&') p++; wbuf_put(&v, s, (int)(p - s)); }
        }
        if (p < e) p++;
      } else {
        while (p < e && !is_space((unsigned char)*p) && *p != '>') {
          if (*p == '&') p = charref(p + 1, e, &v, 1);
          else wbuf_putc(&v, *p++);
        }
      }
    }
    if (keep) t->attrs[idx].value = wbuf_take(&v); else wbuf_free(&v);
  }
  /* drop duplicates marked with -1 */
  int k = 0;
  for (int i = 0; i < t->nattrs; i++) {
    if (t->attrs[i].name < 0) { free(t->attrs[i].value); continue; }
    if (!t->attrs[i].value) t->attrs[i].value = calloc(1, 1);
    t->attrs[k++] = t->attrs[i];
  }
  t->nattrs = k;
  if (end) { for (int i = 0; i < t->nattrs; i++) free(t->attrs[i].value); t->nattrs = 0; }
  z->p = p;
}

static void read_comment(tokenizer *z, const char *p) {
  token *t = &z->t;
  const char *e = z->e;
  t->type = TK_COMMENT;
  /* "<!-->" and "<!--->" are empty comments */
  if (p < e && *p == '>') { z->p = p + 1; return; }
  if (p + 1 < e && p[0] == '-' && p[1] == '>') { z->p = p + 2; return; }
  const char *s = p;
  while (p < e) {
    if (p + 2 < e + 0 && p[0] == '-' && p + 1 < e && p[1] == '-') {
      if (p + 2 < e && p[2] == '>') { wbuf_put(&t->text, s, (int)(p - s)); z->p = p + 3; return; }
      if (p + 3 < e && p[2] == '!' && p[3] == '>') { wbuf_put(&t->text, s, (int)(p - s)); z->p = p + 4; return; }
    }
    p++;
  }
  /* end of input inside a comment: dashes that may have started "-->" are not data */
  const char *f = e;
  if (f - s >= 2 && f[-1] == '-' && f[-2] == '-') f -= 2;
  else if (f - s >= 1 && f[-1] == '-') f -= 1;
  wbuf_put(&t->text, s, (int)(f - s));
  z->p = e;
}

static char *quoted_id(const char **pp, const char *e) {
  const char *p = *pp;
  while (p < e && is_space((unsigned char)*p)) p++;
  if (p >= e || (*p != '"' && *p != '\'')) { *pp = p; return NULL; }
  char q = *p++;
  const char *s = p;
  while (p < e && *p != q && *p != '>') p++;
  char *r = wstrndup(s, (int)(p - s));
  if (p < e && *p == q) p++;
  *pp = p;
  return r;
}
static void read_doctype(tokenizer *z, const char *p) {
  token *t = &z->t;
  const char *e = z->e;
  t->type = TK_DOCTYPE;
  while (p < e && is_space((unsigned char)*p)) p++;
  const char *s = p;
  while (p < e && !is_space((unsigned char)*p) && *p != '>') p++;
  t->namelen = (int)(p - s);
  t->name = malloc((size_t)t->namelen + 1);
  for (int i = 0; i < t->namelen; i++) { int c = (unsigned char)s[i]; t->name[i] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }
  t->name[t->namelen] = 0;
  if (!t->namelen) t->force_quirks = 1;
  while (p < e && is_space((unsigned char)*p)) p++;
  if (p + 6 <= e && wstrnieq(p, "public", 6)) {
    p += 6;
    t->public_id = quoted_id(&p, e);
    t->has_public = t->public_id != NULL;
    if (!t->public_id) t->force_quirks = 1;
    char *sid = t->public_id ? quoted_id(&p, e) : NULL;
    if (sid) { t->has_system = 1; t->system_id = sid; }
  } else if (p + 6 <= e && wstrnieq(p, "system", 6)) {
    p += 6;
    t->system_id = quoted_id(&p, e);
    t->has_system = t->system_id != NULL;
    if (!t->system_id) t->force_quirks = 1;
  } else if (p < e && *p != '>') t->force_quirks = 1;
  while (p < e && *p != '>') p++;
  if (p >= e) t->force_quirks = 1; else p++;
  z->p = p;
}

/* The next token. Text comes in runs. */
static void next_token(tokenizer *z) {
  token *t = &z->t;
  tok_reset(t);
  const char *p = z->p, *e = z->e;
  if (p >= e) { t->type = TK_EOF; return; }
  if (z->state == TS_PLAINTEXT) { t->type = TK_TEXT; wbuf_put(&t->text, p, (int)(e - p)); z->p = e; return; }
  if (z->state != TS_DATA) {
    /* RCDATA, RAWTEXT and script data end at "</name" + space, '/' or '>' */
    const char *name = web_atom_str(z->last_start);
    int nl = (int)strlen(name);
    const char *s = p;
    int esc = 0;   /* script data: 1 escaped ("<!--" seen), 2 double escaped ("<script" inside that) */
    for (;;) {
      while (p < e && *p != '<' && !(*p == '&' && z->state == TS_RCDATA) && !(esc && *p == '-')) p++;
      if (p >= e) break;
      if (*p == '-') {   /* only when escaped: "-->" leaves the escape */
        if (p + 2 < e && p[1] == '-' && p[2] == '>') { esc = 0; p += 3; } else p++;
        continue;
      }
      if (z->state == TS_SCRIPT && *p == '<') {
        if (!esc && p + 3 < e && p[1] == '!' && p[2] == '-' && p[3] == '-') { esc = 1; p += 4; while (p < e && *p == '-') { if (p + 1 < e && p[1] == '>') break; p++; } continue; }
        if (esc == 1 && p + 7 < e && wstrnieq(p + 1, "script", 6) && (is_space((unsigned char)p[7]) || p[7] == '/' || p[7] == '>')) { esc = 2; p += 7; continue; }
        if (esc == 2 && p + 8 < e && p[1] == '/' && wstrnieq(p + 2, "script", 6) && (is_space((unsigned char)p[8]) || p[8] == '/' || p[8] == '>')) { esc = 1; p += 8; continue; }
        if (esc == 2) { p++; continue; }
      }
      if (*p == '&') {
        wbuf_put(&t->text, s, (int)(p - s));
        p = charref(p + 1, e, &t->text, 0);
        s = p;
        continue;
      }
      if (p + 2 + nl < e && p[1] == '/' && wstrnieq(p + 2, name, nl) &&
          (is_space((unsigned char)p[2 + nl]) || p[2 + nl] == '/' || p[2 + nl] == '>')) break;
      p++;
    }
    wbuf_put(&t->text, s, (int)(p - s));
    if (t->text.len) { t->type = TK_TEXT; z->p = p; return; }
    if (p >= e) { t->type = TK_EOF; z->p = e; return; }
    z->state = TS_DATA;
    z->p = p + 2;
    read_tag(z, 1);
    return;
  }
  if (*p != '<') {
    t->type = TK_TEXT;
    const char *s = p;
    while (p < e && *p != '<') {
      if (*p == '&') {
        wbuf_put(&t->text, s, (int)(p - s));
        p = charref(p + 1, e, &t->text, 0);
        s = p;
      } else p++;
    }
    wbuf_put(&t->text, s, (int)(p - s));
    z->p = p;
    return;
  }
  /* '<' */
  const char *q = p + 1;
  if (q < e && is_alpha((unsigned char)*q)) { z->p = q; read_tag(z, 0); return; }
  if (q < e && *q == '/') {
    q++;
    if (q < e && is_alpha((unsigned char)*q)) { z->p = q; read_tag(z, 1); return; }
    if (q >= e) { t->type = TK_TEXT; wbuf_puts(&t->text, "</"); z->p = e; return; }
    if (q < e && *q == '>') { z->p = q + 1; next_token(z); return; }   /* "</>" is ignored */
    /* bogus comment up to '>' */
    const char *s = q;
    while (q < e && *q != '>') q++;
    t->type = TK_COMMENT; wbuf_put(&t->text, s, (int)(q - s));
    z->p = q < e ? q + 1 : e;
    return;
  }
  if (q < e && *q == '!') {
    q++;
    if (q + 1 < e && q[0] == '-' && q[1] == '-') { read_comment(z, q + 2); return; }
    if (q + 7 <= e && wstrnieq(q, "doctype", 7)) { read_doctype(z, q + 7); return; }
    if (q + 7 <= e && !memcmp(q, "[CDATA[", 7)) {
      if (z->foreign) {   /* real CDATA: text up to "]]>" */
        const char *s = q + 7, *f = s;
        while (f + 2 < e && !(f[0] == ']' && f[1] == ']' && f[2] == '>')) f++;
        if (f + 2 >= e) f = e;
        t->type = TK_TEXT; wbuf_put(&t->text, s, (int)(f - s));
        z->p = f < e ? f + 3 : e;
        if (!t->text.len) { next_token(z); }
        return;
      }
      /* outside foreign content: a bogus comment up to '>' */
    }
    const char *s = q;
    while (q < e && *q != '>') q++;
    t->type = TK_COMMENT; wbuf_put(&t->text, s, (int)(q - s));
    z->p = q < e ? q + 1 : e;
    return;
  }
  if (q < e && *q == '?') {
    const char *s = q;
    while (q < e && *q != '>') q++;
    t->type = TK_COMMENT; wbuf_put(&t->text, s, (int)(q - s));
    z->p = q < e ? q + 1 : e;
    return;
  }
  t->type = TK_TEXT; wbuf_putc(&t->text, '<');
  z->p = p + 1;
}

/* ------------------------------------------------------------- tree builder */
enum { IM_INITIAL, IM_BEFORE_HTML, IM_BEFORE_HEAD, IM_IN_HEAD, IM_AFTER_HEAD, IM_IN_BODY, IM_TEXT,
       IM_IN_TABLE, IM_IN_TABLE_TEXT, IM_IN_CAPTION, IM_IN_COLGROUP, IM_IN_TBODY, IM_IN_ROW, IM_IN_CELL,
       IM_IN_SELECT, IM_IN_SELECT_IN_TABLE, IM_AFTER_BODY, IM_IN_FRAMESET, IM_AFTER_FRAMESET,
       IM_AFTER_AFTER_BODY, IM_AFTER_AFTER_FRAMESET };

#define MARKER ((wnode *)1)
typedef struct {
  wdoc *doc;
  tokenizer z;
  int mode, orig_mode;
  wnode **stack; int ns, cs;
  wnode **orphans; int norphans, corphans; /* subtrees taken out of the tree (<frameset> drops the body), freed at the end */
  int open[A__COUNT];                     /* open HTML elements per tag: "in scope" for a tag with none open is a quick no */
  wnode **afe; int nafe, cafe;            /* active formatting elements (MARKER = a scope marker) */
  wnode *head, *form;
  int frameset_ok, foster, stopped;
  wbuf table_text; int table_text_nonspace;
  wnode *context;                         /* fragment parsing */
  int ignore_lf;                          /* a newline right after <pre>, <listing>, <textarea> is dropped */
} parser;

static wnode *cur(parser *P) { return P->ns ? P->stack[P->ns - 1] : NULL; }
static int cur_is(parser *P, int tag) { wnode *c = cur(P); return c && c->ns == NS_HTML && c->tag == tag; }
/* Every change to the stack goes through these, which keep P->open right.
 * Without the counts, each block start tag walked the whole stack looking
 * for an open <p>, so deep nesting parsed in quadratic time. */
static void count_open(parser *P, wnode *n, int d) {
  if (d > 0) n->state |= ST_OPEN; else n->state &= (unsigned char)~ST_OPEN;
  if (n->type == N_ELEM && n->ns == NS_HTML && n->tag >= 0 && n->tag < A__COUNT) P->open[n->tag] += d;
}
static void push(parser *P, wnode *n) {
  if (P->ns == P->cs) { P->cs = P->cs ? P->cs * 2 : 64; P->stack = realloc(P->stack, sizeof *P->stack * (size_t)P->cs); }
  P->stack[P->ns++] = n;
  count_open(P, n, 1);
}
static wnode *pop(parser *P) {
  if (!P->ns) return NULL;
  wnode *n = P->stack[--P->ns];
  count_open(P, n, -1);
  return n;
}
static int none_open(const parser *P, int tag) { return tag >= 0 && tag < A__COUNT && !P->open[tag]; }
static int html_is(const wnode *n, int tag) { return n && n->type == N_ELEM && n->ns == NS_HTML && n->tag == tag; }

static int is_special(const wnode *n) {
  if (n->ns == NS_SVG) return n->tag == A_foreignObject || n->tag == A_desc || n->tag == A_title;
  if (n->ns == NS_MATHML) return n->tag == A_mi || n->tag == A_mo || n->tag == A_mn || n->tag == A_ms || n->tag == A_mtext || n->tag == A_annotation_xml;
  switch (n->tag) {
  case A_address: case A_applet: case A_area: case A_article: case A_aside: case A_base: case A_basefont:
  case A_bgsound: case A_blockquote: case A_body: case A_br: case A_button: case A_caption: case A_center:
  case A_col: case A_colgroup: case A_dd: case A_details: case A_dir: case A_div: case A_dl: case A_dt:
  case A_embed: case A_fieldset: case A_figcaption: case A_figure: case A_footer: case A_form: case A_frame:
  case A_frameset: case A_h1: case A_h2: case A_h3: case A_h4: case A_h5: case A_h6: case A_head:
  case A_header: case A_hgroup: case A_hr: case A_html: case A_iframe: case A_img: case A_input:
  case A_keygen: case A_li: case A_link: case A_listing: case A_main: case A_marquee: case A_menu:
  case A_meta: case A_nav: case A_noembed: case A_noframes: case A_noscript: case A_object: case A_ol:
  case A_p: case A_param: case A_plaintext: case A_pre: case A_script: case A_search: case A_section:
  case A_select: case A_source: case A_style: case A_summary: case A_table: case A_tbody: case A_td:
  case A_template_: case A_textarea: case A_tfoot: case A_th: case A_thead: case A_title: case A_tr:
  case A_track: case A_ul: case A_wbr: case A_xmp: return 1;
  }
  return 0;
}
static int is_heading(int t) { return t == A_h1 || t == A_h2 || t == A_h3 || t == A_h4 || t == A_h5 || t == A_h6; }

/* "has an element in scope" and its variants */
enum { SC_DEFAULT, SC_LIST, SC_BUTTON, SC_TABLE, SC_SELECT };
static int scope_stop(const wnode *n, int kind) {
  if (kind == SC_SELECT) return !(html_is(n, A_optgroup) || html_is(n, A_option));
  if (n->ns == NS_HTML) {
    switch (n->tag) {
    case A_html: case A_table: case A_template_: return 1;
    case A_applet: case A_caption: case A_td: case A_th: case A_marquee: case A_object: return kind != SC_TABLE;
    case A_ol: case A_ul: return kind == SC_LIST;
    case A_button: return kind == SC_BUTTON;
    }
    return 0;
  }
  if (kind == SC_TABLE) return 0;
  if (n->ns == NS_MATHML) return n->tag == A_mi || n->tag == A_mo || n->tag == A_mn || n->tag == A_ms || n->tag == A_mtext || n->tag == A_annotation_xml;
  return n->tag == A_foreignObject || n->tag == A_desc || n->tag == A_title;
}
static int in_scope(parser *P, int tag, int kind) {
  if (none_open(P, tag)) return 0;
  for (int i = P->ns - 1; i >= 0; i--) {
    wnode *n = P->stack[i];
    if (html_is(n, tag)) return 1;
    if (scope_stop(n, kind)) return 0;
  }
  return 0;
}
static int heading_in_scope(parser *P) {
  for (int i = P->ns - 1; i >= 0; i--) {
    wnode *n = P->stack[i];
    if (n->ns == NS_HTML && is_heading(n->tag)) return 1;
    if (scope_stop(n, SC_DEFAULT)) return 0;
  }
  return 0;
}
static int node_in_scope(parser *P, wnode *x) {
  for (int i = P->ns - 1; i >= 0; i--) {
    if (P->stack[i] == x) return 1;
    if (scope_stop(P->stack[i], SC_DEFAULT)) return 0;
  }
  return 0;
}
static int on_stack(parser *P, wnode *x) { (void)P; return (x->state & ST_OPEN) != 0; }   /* O(1): a formatting element can sit deep in the stack */
static void remove_from_stack(parser *P, wnode *x) {
  for (int i = 0; i < P->ns; i++) if (P->stack[i] == x) { memmove(P->stack + i, P->stack + i + 1, sizeof *P->stack * (size_t)(P->ns - i - 1)); P->ns--; count_open(P, x, -1); return; }
}
static int open_index(parser *P, int tag) { if (none_open(P, tag)) return -1; for (int i = P->ns - 1; i >= 0; i--) if (html_is(P->stack[i], tag)) return i; return -1; }
static void pop_until(parser *P, int tag) { int i = open_index(P, tag); if (i >= 0) while (P->ns > i) pop(P); }
static void pop_until_heading(parser *P) { while (P->ns) { wnode *n = pop(P); if (n->ns == NS_HTML && is_heading(n->tag)) return; } }

static void implied_end(parser *P, int except) {
  for (;;) {
    wnode *c = cur(P);
    if (!c || c->ns != NS_HTML || c->tag == except) return;
    switch (c->tag) {
    case A_dd: case A_dt: case A_li: case A_optgroup: case A_option: case A_p: case A_rb: case A_rp:
    case A_rt: case A_rtc: pop(P); continue;
    }
    return;
  }
}
static void implied_end_all(parser *P) {
  for (;;) {
    wnode *c = cur(P);
    if (!c || c->ns != NS_HTML) return;
    switch (c->tag) {
    case A_caption: case A_colgroup: case A_dd: case A_dt: case A_li: case A_optgroup: case A_option:
    case A_p: case A_rb: case A_rp: case A_rt: case A_rtc: case A_tbody: case A_td: case A_tfoot:
    case A_th: case A_thead: case A_tr: pop(P); continue;
    }
    return;
  }
}
static void close_p(parser *P) { implied_end(P, A_p); pop_until(P, A_p); }

/* Where a node goes: normally the current node; with foster parenting on and
 * the current node a table part, before the table. */
static void insertion_place(parser *P, wnode **parent, wnode **before) {
  wnode *target = cur(P);
  *before = NULL;
  if (P->foster && target && target->ns == NS_HTML &&
      (target->tag == A_table || target->tag == A_tbody || target->tag == A_tfoot || target->tag == A_thead || target->tag == A_tr)) {
    for (int i = P->ns - 1; i >= 0; i--) {
      if (html_is(P->stack[i], A_template_)) { *parent = P->stack[i]; return; }
      if (html_is(P->stack[i], A_table)) {
        wnode *t = P->stack[i];
        if (t->parent) { *parent = t->parent; *before = t; return; }
        *parent = P->stack[i - 1];
        return;
      }
    }
    *parent = P->stack[0];
    return;
  }
  *parent = target;
}
static void insert_text(parser *P, const char *s, int n) {
  if (n <= 0) return;
  wnode *parent, *before;
  insertion_place(P, &parent, &before);
  if (!parent || parent->type == N_DOC) return;
  wnode *prev = before ? before->prev : parent->last;
  if (prev && prev->type == N_TEXT) {
    prev->data = realloc(prev->data, (size_t)prev->len + (size_t)n + 1);
    memcpy(prev->data + prev->len, s, (size_t)n);
    prev->len += n;
    prev->data[prev->len] = 0;
    return;
  }
  dom_insert_before(parent, dom_text(P->doc, s, n), before);
}
static void insert_comment(parser *P, const char *s, int n, wnode *where) {
  wnode *c = dom_new(P->doc, N_COMMENT);
  c->data = wstrndup(s, n); c->len = n;
  if (where) { dom_append(where, c); return; }
  wnode *parent, *before;
  insertion_place(P, &parent, &before);
  dom_insert_before(parent, c, before);
}

/* SVG tag and attribute names that keep their case */
static int svg_tag_fix(int tag) {
  static const char *names[] = { "altGlyph", "altGlyphDef", "altGlyphItem", "animateColor", "animateMotion",
    "animateTransform", "clipPath", "feBlend", "feColorMatrix", "feComponentTransfer", "feComposite",
    "feConvolveMatrix", "feDiffuseLighting", "feDisplacementMap", "feDistantLight", "feDropShadow", "feFlood",
    "feFuncA", "feFuncB", "feFuncG", "feFuncR", "feGaussianBlur", "feImage", "feMerge", "feMergeNode",
    "feMorphology", "feOffset", "fePointLight", "feSpecularLighting", "feSpotLight", "feTile", "feTurbulence",
    "foreignObject", "glyphRef", "linearGradient", "radialGradient", "textPath" };
  const char *s = web_atom_str(tag);
  for (unsigned i = 0; i < sizeof names / sizeof *names; i++) if (wstrieq(s, names[i])) return atom(names[i], (int)strlen(names[i]));
  return tag;
}
static int svg_attr_fix(int name) {
  static const char *names[] = { "attributeName", "attributeType", "baseFrequency", "baseProfile", "calcMode",
    "clipPathUnits", "diffuseConstant", "edgeMode", "filterUnits", "glyphRef", "gradientTransform",
    "gradientUnits", "kernelMatrix", "kernelUnitLength", "keyPoints", "keySplines", "keyTimes", "lengthAdjust",
    "limitingConeAngle", "markerHeight", "markerUnits", "markerWidth", "maskContentUnits", "maskUnits",
    "numOctaves", "pathLength", "patternContentUnits", "patternTransform", "patternUnits", "pointsAtX",
    "pointsAtY", "pointsAtZ", "preserveAlpha", "preserveAspectRatio", "primitiveUnits", "refX", "refY",
    "repeatCount", "repeatDur", "requiredExtensions", "requiredFeatures", "specularConstant",
    "specularExponent", "spreadMethod", "startOffset", "stdDeviation", "stitchTiles", "surfaceScale",
    "systemLanguage", "tableValues", "targetX", "targetY", "textLength", "viewBox", "viewTarget",
    "xChannelSelector", "yChannelSelector", "zoomAndPan" };
  const char *s = web_atom_str(name);
  for (unsigned i = 0; i < sizeof names / sizeof *names; i++) if (wstrieq(s, names[i])) return atom(names[i], (int)strlen(names[i]));
  return name;
}
static wnode *create_element(parser *P, token *t, int ns) {
  int tag = t->tag;
  if (ns == NS_SVG) tag = svg_tag_fix(tag);
  wnode *e = dom_element(P->doc, tag, ns);
  for (int i = 0; i < t->nattrs; i++) {
    int name = t->attrs[i].name;
    if (ns == NS_SVG) name = svg_attr_fix(name);
    else if (ns == NS_MATHML && wstrieq(web_atom_str(name), "definitionurl")) name = atom("definitionURL", 13);
    dom_set_attr(e, name, t->attrs[i].value, -1);
  }
  return e;
}
static wnode *insert_element(parser *P, token *t, int ns) {
  wnode *e = create_element(P, t, ns);
  wnode *parent, *before;
  insertion_place(P, &parent, &before);
  dom_insert_before(parent, e, before);
  push(P, e);
  if (ns == NS_HTML && t->tag == A_form && !P->form) P->form = e;
  return e;
}
static wnode *insert_html(parser *P, int tag) {
  token t = {0};
  t.tag = tag;
  return insert_element(P, &t, NS_HTML);
}

/* the list of active formatting elements */
static void afe_push(parser *P, wnode *e) {
  /* Noah's Ark: at most three equal elements after the last marker */
  int same = 0, first = -1;
  for (int i = P->nafe - 1; i >= 0 && P->afe[i] != MARKER; i--) {
    wnode *x = P->afe[i];
    if (x->tag != e->tag || x->ns != e->ns || x->nattrs != e->nattrs) continue;
    int eq = 1;
    for (int k = 0; k < e->nattrs && eq; k++) {
      const char *v = dom_attr(x, e->attrs[k].name);
      if (!v || strcmp(v, e->attrs[k].value)) eq = 0;
    }
    if (eq) { same++; first = i; }
  }
  if (same >= 3) { memmove(P->afe + first, P->afe + first + 1, sizeof *P->afe * (size_t)(P->nafe - first - 1)); P->nafe--; }
  if (P->nafe == P->cafe) { P->cafe = P->cafe ? P->cafe * 2 : 32; P->afe = realloc(P->afe, sizeof *P->afe * (size_t)P->cafe); }
  P->afe[P->nafe++] = e;
}
static void afe_marker(parser *P) {
  if (P->nafe == P->cafe) { P->cafe = P->cafe ? P->cafe * 2 : 32; P->afe = realloc(P->afe, sizeof *P->afe * (size_t)P->cafe); }
  P->afe[P->nafe++] = MARKER;
}
static void afe_clear_to_marker(parser *P) { while (P->nafe) if (P->afe[--P->nafe] == MARKER) return; }
static int afe_index(parser *P, wnode *e) { for (int i = P->nafe - 1; i >= 0; i--) if (P->afe[i] == e) return i; return -1; }
static void afe_remove(parser *P, wnode *e) {
  int i = afe_index(P, e);
  if (i >= 0) { memmove(P->afe + i, P->afe + i + 1, sizeof *P->afe * (size_t)(P->nafe - i - 1)); P->nafe--; }
}
static wnode *clone_element(parser *P, wnode *e) {
  wnode *c = dom_element(P->doc, e->tag, e->ns);
  for (int i = 0; i < e->nattrs; i++) dom_set_attr(c, e->attrs[i].name, e->attrs[i].value, -1);
  return c;
}
static void reconstruct_afe(parser *P) {
  if (!P->nafe) return;
  int i = P->nafe - 1;
  if (P->afe[i] == MARKER || on_stack(P, P->afe[i])) return;
  while (i > 0 && P->afe[i - 1] != MARKER && !on_stack(P, P->afe[i - 1])) i--;
  for (; i < P->nafe; i++) {
    wnode *c = clone_element(P, P->afe[i]);
    wnode *parent, *before;
    insertion_place(P, &parent, &before);
    dom_insert_before(parent, c, before);
    push(P, c);
    P->afe[i] = c;
  }
}

/* The adoption agency algorithm (13.2.6.4.7, "any other end tag" for
 * formatting elements). Returns 0 when the caller should treat the token as
 * "any other end tag". */
static void any_other_end(parser *P, int tag);
static int adoption(parser *P, int tag) {
  wnode *c = cur(P);
  if (html_is(c, tag) && afe_index(P, c) < 0) { pop(P); return 1; }
  for (int outer = 0; outer < 8; outer++) {
    wnode *fe = NULL;
    for (int i = P->nafe - 1; i >= 0 && P->afe[i] != MARKER; i--) if (P->afe[i]->tag == tag && P->afe[i]->ns == NS_HTML) { fe = P->afe[i]; break; }
    if (!fe) return 0;
    if (!on_stack(P, fe)) { afe_remove(P, fe); return 1; }
    if (!node_in_scope(P, fe)) return 1;
    int fi = 0;
    while (P->stack[fi] != fe) fi++;
    wnode *furthest = NULL; int fbi = -1;
    for (int i = fi + 1; i < P->ns; i++) if (is_special(P->stack[i])) { furthest = P->stack[i]; fbi = i; break; }
    if (!furthest) {
      while (P->ns > fi) pop(P);
      afe_remove(P, fe);
      return 1;
    }
    wnode *common = P->stack[fi - 1];
    int bookmark = afe_index(P, fe);
    wnode *node = furthest, *last = furthest;
    int ni = fbi;
    for (int inner = 1;; inner++) {
      ni--;
      node = P->stack[ni];
      if (node == fe) break;
      int ai = afe_index(P, node);
      if (inner > 3 && ai >= 0) { afe_remove(P, node); if (ai < bookmark) bookmark--; ai = -1; }
      if (ai < 0) { remove_from_stack(P, node); continue; }
      wnode *nc = clone_element(P, node);
      P->afe[ai] = nc;
      count_open(P, node, -1); P->stack[ni] = nc; count_open(P, nc, 1);
      node = nc;
      if (last == furthest) bookmark = ai + 1;
      dom_append(node, last);
      last = node;
    }
    /* insert last into common, with foster parenting if common is a table part */
    if (common->ns == NS_HTML && (common->tag == A_table || common->tag == A_tbody || common->tag == A_tfoot || common->tag == A_thead || common->tag == A_tr)) {
      int save = P->foster; P->foster = 1;
      /* insertion_place reads the current node; place it as if common were current */
      int ci = 0; while (ci < P->ns && P->stack[ci] != common) ci++;
      int keep = P->ns; P->ns = ci + 1;
      wnode *parent, *before;
      insertion_place(P, &parent, &before);
      P->ns = keep;
      dom_insert_before(parent, last, before);
      P->foster = save;
    } else dom_append(common, last);
    wnode *ne = clone_element(P, fe);
    while (furthest->first) dom_append(ne, furthest->first);
    dom_append(furthest, ne);
    int fai = afe_index(P, fe);
    afe_remove(P, fe);
    if (fai < bookmark) bookmark--;
    if (bookmark > P->nafe) bookmark = P->nafe;
    if (P->nafe == P->cafe) { P->cafe *= 2; P->afe = realloc(P->afe, sizeof *P->afe * (size_t)P->cafe); }
    memmove(P->afe + bookmark + 1, P->afe + bookmark, sizeof *P->afe * (size_t)(P->nafe - bookmark));
    P->afe[bookmark] = ne; P->nafe++;
    remove_from_stack(P, fe);
    for (int i = 0; i < P->ns; i++) if (P->stack[i] == furthest) {
      if (P->ns == P->cs) { P->cs *= 2; P->stack = realloc(P->stack, sizeof *P->stack * (size_t)P->cs); }
      memmove(P->stack + i + 2, P->stack + i + 1, sizeof *P->stack * (size_t)(P->ns - i - 1));
      P->stack[i + 1] = ne; P->ns++; count_open(P, ne, 1);
      break;
    }
  }
  return 1;
}
static void any_other_end(parser *P, int tag) {
  for (int i = P->ns - 1; i >= 0; i--) {
    wnode *n = P->stack[i];
    if (html_is(n, tag)) {
      implied_end(P, tag);
      while (P->ns > i) pop(P);
      return;
    }
    if (is_special(n)) return;
  }
}

static void reset_mode(parser *P) {
  for (int i = P->ns - 1; i >= 0; i--) {
    wnode *n = P->stack[i];
    int last = i == 0;
    if (last && P->context) n = P->context;
    if (n->ns != NS_HTML) { if (last) { P->mode = IM_IN_BODY; return; } continue; }
    switch (n->tag) {
    case A_select:
      for (int k = i - 1; k > 0; k--) {
        if (html_is(P->stack[k], A_template_)) break;
        if (html_is(P->stack[k], A_table)) { P->mode = IM_IN_SELECT_IN_TABLE; return; }
      }
      P->mode = IM_IN_SELECT; return;
    case A_td: case A_th: if (!last) { P->mode = IM_IN_CELL; return; } break;
    case A_tr: P->mode = IM_IN_ROW; return;
    case A_tbody: case A_thead: case A_tfoot: P->mode = IM_IN_TBODY; return;
    case A_caption: P->mode = IM_IN_CAPTION; return;
    case A_colgroup: P->mode = IM_IN_COLGROUP; return;
    case A_table: P->mode = IM_IN_TABLE; return;
    case A_template_: P->mode = IM_IN_BODY; return;
    case A_head: if (!last) { P->mode = IM_IN_HEAD; return; } break;
    case A_body: P->mode = IM_IN_BODY; return;
    case A_frameset: P->mode = IM_IN_FRAMESET; return;
    case A_html: P->mode = P->head ? IM_AFTER_HEAD : IM_BEFORE_HEAD; return;
    }
    if (last) { P->mode = IM_IN_BODY; return; }
  }
  P->mode = IM_IN_BODY;
}

static int quirks_public(const char *id) {
  static const char *pre[] = { "+//silmaril//dtd html pro v0r11 19970101//", "-//as//dtd html 3.0 aswedit + extensions//",
    "-//advasoft ltd//dtd html 3.0 aswedit + extensions//", "-//ietf//dtd html 2.0", "-//ietf//dtd html 3",
    "-//ietf//dtd html level", "-//ietf//dtd html strict", "-//ietf//dtd html//", "-//metrius//dtd metrius presentational//",
    "-//microsoft//dtd internet explorer", "-//netscape comm. corp.//dtd", "-//o'reilly and associates//dtd html",
    "-//softquad", "-//spyglass//dtd html 2.0 extended//", "-//sq//dtd html 2.0 hotmetal + extensions//",
    "-//sun microsystems corp.//dtd hotjava", "-//w3c//dtd html 3", "-//w3c//dtd html 4.0 frameset//",
    "-//w3c//dtd html 4.0 transitional//", "-//w3c//dtd w3 html//", "-//w3o//dtd w3 html", "-//webtechs//dtd mozilla html" };
  for (unsigned i = 0; i < sizeof pre / sizeof *pre; i++) if (wstrnieq(id, pre[i], (int)strlen(pre[i]))) return 1;
  return 0;
}

static void process(parser *P, token *t);
static void process_rules(parser *P, int mode, token *t);
/* "Process the token using the rules for" another mode: the current mode stays. */
static void process_in(parser *P, int mode, token *t) { process_rules(P, mode, t); }

/* Split off leading whitespace of a text token: returns its length. */
static int lead_ws(const token *t) { int i = 0; while (i < t->text.len && is_space((unsigned char)t->text.p[i])) i++; return i; }

static void switch_tokenizer(parser *P, int state, int tag) { P->z.state = state; P->z.last_start = tag; }

static void generic_raw(parser *P, token *t, int state) {
  insert_element(P, t, NS_HTML);
  switch_tokenizer(P, state, t->tag);
  P->orig_mode = P->mode;
  P->mode = IM_TEXT;
}

static int in_head_start(parser *P, token *t) {
  switch (t->tag) {
  case A_base: case A_basefont: case A_bgsound: case A_link: case A_meta:
    insert_element(P, t, NS_HTML); pop(P);
    if (t->tag == A_base && !P->doc->base) { const char *h = NULL; for (int i = 0; i < t->nattrs; i++) if (t->attrs[i].name == A_href) h = t->attrs[i].value; if (h) P->doc->base = url_resolve(P->doc->url ? P->doc->url : "", h); }
    return 1;
  case A_title: generic_raw(P, t, TS_RCDATA); return 1;
  case A_noscript: case A_noframes: case A_style: generic_raw(P, t, TS_RAWTEXT); return 1;
  case A_script: generic_raw(P, t, TS_SCRIPT); return 1;
  case A_template_: insert_element(P, t, NS_HTML); afe_marker(P); P->frameset_ok = 0; P->mode = IM_IN_BODY; return 1;
  }
  return 0;
}

static void end_template(parser *P) {
  if (open_index(P, A_template_) < 0) return;
  implied_end_all(P); pop_until(P, A_template_); afe_clear_to_marker(P); reset_mode(P);
}
static void close_cell(parser *P) {
  implied_end(P, 0);
  while (P->ns) { wnode *n = pop(P); if (html_is(n, A_td) || html_is(n, A_th)) break; }
  afe_clear_to_marker(P);
  P->mode = IM_IN_ROW;
}
static void clear_to_table_context(parser *P, int kind) {
  for (;;) {
    wnode *c = cur(P);
    if (!c || c->ns != NS_HTML) { if (!c) return; pop(P); continue; }
    if (c->tag == A_html || c->tag == A_template_) return;
    if (kind == 0 && c->tag == A_table) return;
    if (kind == 1 && (c->tag == A_tbody || c->tag == A_tfoot || c->tag == A_thead)) return;
    if (kind == 2 && c->tag == A_tr) return;
    pop(P);
  }
}

static int foreign_breakout(token *t) {
  switch (t->tag) {
  case A_b: case A_big: case A_blockquote: case A_body: case A_br: case A_center: case A_code: case A_dd:
  case A_div: case A_dl: case A_dt: case A_em: case A_embed: case A_h1: case A_h2: case A_h3: case A_h4:
  case A_h5: case A_h6: case A_head: case A_hr: case A_i: case A_img: case A_li: case A_listing: case A_menu:
  case A_meta: case A_nobr: case A_ol: case A_p: case A_pre: case A_ruby: case A_s: case A_small: case A_span:
  case A_strong: case A_strike: case A_sub: case A_sup: case A_table: case A_tt: case A_u: case A_ul: case A_var:
    return 1;
  case A_font:
    for (int i = 0; i < t->nattrs; i++) if (t->attrs[i].name == A_color || t->attrs[i].name == A_face || t->attrs[i].name == A_size) return 1;
  }
  return 0;
}

static void in_body(parser *P, token *t);

static void in_table_anything_else(parser *P, token *t) {
  P->foster = 1;
  in_body(P, t);
  P->foster = 0;
}

static void in_body(parser *P, token *t) {
  if (t->type == TK_TEXT) {
    const char *s = t->text.p; int n = t->text.len;
    if (P->ignore_lf) { P->ignore_lf = 0; if (n && s[0] == '\n') { s++; n--; } }
    if (!n) return;
    reconstruct_afe(P);
    insert_text(P, s, n);
    for (int i = 0; i < n; i++) if (!is_space((unsigned char)s[i])) { P->frameset_ok = 0; break; }
    return;
  }
  P->ignore_lf = 0;
  if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
  if (t->type == TK_DOCTYPE) return;
  if (t->type == TK_EOF) { P->stopped = 1; return; }
  int tag = t->tag;
  if (t->type == TK_START) {
    switch (tag) {
    case A_html:
      for (int i = 0; i < t->nattrs; i++) if (!dom_attr(P->stack[0], t->attrs[i].name)) dom_set_attr(P->stack[0], t->attrs[i].name, t->attrs[i].value, -1);
      return;
    case A_base: case A_basefont: case A_bgsound: case A_link: case A_meta: case A_noframes: case A_script:
    case A_style: case A_template_: case A_title:
      in_head_start(P, t); return;
    case A_body:
      if (P->ns < 2 || !html_is(P->stack[1], A_body)) return;
      P->frameset_ok = 0;
      for (int i = 0; i < t->nattrs; i++) if (!dom_attr(P->stack[1], t->attrs[i].name)) dom_set_attr(P->stack[1], t->attrs[i].name, t->attrs[i].value, -1);
      return;
    case A_frameset:
      if (!P->frameset_ok || P->ns < 2 || !html_is(P->stack[1], A_body)) return;
      dom_remove(P->stack[1]);
      /* the list of active formatting elements may still point into it: free it when the parse ends */
      if (P->norphans == P->corphans) { P->corphans = P->corphans ? P->corphans * 2 : 4; P->orphans = realloc(P->orphans, sizeof *P->orphans * (size_t)P->corphans); if (!P->orphans) abort(); }
      P->orphans[P->norphans++] = P->stack[1];
      while (P->ns > 1) pop(P);
      insert_element(P, t, NS_HTML);
      P->mode = IM_IN_FRAMESET;
      return;
    case A_address: case A_article: case A_aside: case A_blockquote: case A_center: case A_details:
    case A_dialog: case A_dir: case A_div: case A_dl: case A_fieldset: case A_figcaption: case A_figure:
    case A_footer: case A_header: case A_hgroup: case A_main: case A_menu: case A_nav: case A_ol: case A_p:
    case A_search: case A_section: case A_summary: case A_ul:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      return;
    case A_h1: case A_h2: case A_h3: case A_h4: case A_h5: case A_h6:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      if (cur(P) && cur(P)->ns == NS_HTML && is_heading(cur(P)->tag)) pop(P);
      insert_element(P, t, NS_HTML);
      return;
    case A_pre: case A_listing:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      P->ignore_lf = 1;
      P->frameset_ok = 0;
      return;
    case A_form:
      if (P->form) return;
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      return;
    case A_li: case A_dd: case A_dt:
      P->frameset_ok = 0;
      for (int i = P->ns - 1; i >= 0; i--) {
        wnode *n = P->stack[i];
        if (tag == A_li ? html_is(n, A_li) : (html_is(n, A_dd) || html_is(n, A_dt))) {
          implied_end(P, n->tag);
          pop_until(P, n->tag);
          break;
        }
        if (is_special(n) && !html_is(n, A_address) && !html_is(n, A_div) && !html_is(n, A_p)) break;
      }
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      return;
    case A_plaintext:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      P->z.state = TS_PLAINTEXT;
      return;
    case A_button:
      if (in_scope(P, A_button, SC_DEFAULT)) { implied_end(P, 0); pop_until(P, A_button); }
      reconstruct_afe(P);
      insert_element(P, t, NS_HTML);
      P->frameset_ok = 0;
      return;
    case A_a:
      for (int i = P->nafe - 1; i >= 0 && P->afe[i] != MARKER; i--)
        if (html_is(P->afe[i], A_a)) {
          wnode *old = P->afe[i];
          adoption(P, A_a);
          afe_remove(P, old);
          remove_from_stack(P, old);
          break;
        }
      reconstruct_afe(P);
      afe_push(P, insert_element(P, t, NS_HTML));
      return;
    case A_b: case A_big: case A_code: case A_em: case A_font: case A_i: case A_s: case A_small:
    case A_strike: case A_strong: case A_tt: case A_u:
      reconstruct_afe(P);
      afe_push(P, insert_element(P, t, NS_HTML));
      return;
    case A_nobr:
      reconstruct_afe(P);
      if (in_scope(P, A_nobr, SC_DEFAULT)) { adoption(P, A_nobr); reconstruct_afe(P); }
      afe_push(P, insert_element(P, t, NS_HTML));
      return;
    case A_applet: case A_marquee: case A_object:
      reconstruct_afe(P);
      insert_element(P, t, NS_HTML);
      afe_marker(P);
      P->frameset_ok = 0;
      return;
    case A_table:
      if (!P->doc->quirks && in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML);
      P->frameset_ok = 0;
      P->mode = IM_IN_TABLE;
      return;
    case A_area: case A_br: case A_embed: case A_img: case A_keygen: case A_wbr: case A_input: {
      reconstruct_afe(P);
      insert_element(P, t, NS_HTML); pop(P);
      int hidden = 0;
      if (tag == A_input) for (int i = 0; i < t->nattrs; i++) if (t->attrs[i].name == A_type && wstrieq(t->attrs[i].value, "hidden")) hidden = 1;
      if (!hidden) P->frameset_ok = 0;
      return;
    }
    case A_param: case A_source: case A_track:
      insert_element(P, t, NS_HTML); pop(P);
      return;
    case A_hr:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      insert_element(P, t, NS_HTML); pop(P);
      P->frameset_ok = 0;
      return;
    case A_image:
      t->tag = A_img; in_body(P, t); return;
    case A_textarea:
      insert_element(P, t, NS_HTML);
      P->ignore_lf = 1;
      switch_tokenizer(P, TS_RCDATA, A_textarea);
      P->orig_mode = P->mode;
      P->frameset_ok = 0;
      P->mode = IM_TEXT;
      return;
    case A_xmp:
      if (in_scope(P, A_p, SC_BUTTON)) close_p(P);
      reconstruct_afe(P);
      P->frameset_ok = 0;
      generic_raw(P, t, TS_RAWTEXT);
      return;
    case A_iframe: P->frameset_ok = 0; generic_raw(P, t, TS_RAWTEXT); return;
    case A_noembed: case A_noscript: generic_raw(P, t, TS_RAWTEXT); return;
    case A_select:
      reconstruct_afe(P);
      insert_element(P, t, NS_HTML);
      P->frameset_ok = 0;
      P->mode = (P->mode == IM_IN_TABLE || P->mode == IM_IN_CAPTION || P->mode == IM_IN_TBODY || P->mode == IM_IN_ROW || P->mode == IM_IN_CELL) ? IM_IN_SELECT_IN_TABLE : IM_IN_SELECT;
      return;
    case A_optgroup: case A_option:
      if (cur_is(P, A_option)) pop(P);
      reconstruct_afe(P);
      insert_element(P, t, NS_HTML);
      return;
    case A_rb: case A_rtc:
      if (in_scope(P, A_ruby, SC_DEFAULT)) implied_end(P, 0);
      insert_element(P, t, NS_HTML);
      return;
    case A_rp: case A_rt:
      if (in_scope(P, A_ruby, SC_DEFAULT)) implied_end(P, A_rtc);
      insert_element(P, t, NS_HTML);
      return;
    case A_math: case A_svg:
      reconstruct_afe(P);
      insert_element(P, t, tag == A_svg ? NS_SVG : NS_MATHML);
      if (t->self_closing) pop(P);
      return;
    case A_caption: case A_col: case A_colgroup: case A_frame: case A_head: case A_tbody: case A_td:
    case A_tfoot: case A_th: case A_thead: case A_tr:
      return;
    }
    reconstruct_afe(P);
    insert_element(P, t, NS_HTML);
    return;
  }
  /* end tags */
  switch (tag) {
  case A_template_: end_template(P); return;
  case A_body: case A_html:
    if (!in_scope(P, A_body, SC_DEFAULT)) return;
    P->mode = IM_AFTER_BODY;
    if (tag == A_html) process(P, t);
    return;
  case A_address: case A_article: case A_aside: case A_blockquote: case A_button: case A_center:
  case A_details: case A_dialog: case A_dir: case A_div: case A_dl: case A_fieldset: case A_figcaption:
  case A_figure: case A_footer: case A_header: case A_hgroup: case A_listing: case A_main: case A_menu:
  case A_nav: case A_ol: case A_pre: case A_search: case A_section: case A_summary: case A_ul:
    if (!in_scope(P, tag, SC_DEFAULT)) return;
    implied_end(P, 0);
    pop_until(P, tag);
    return;
  case A_form: {
    wnode *node = P->form;
    P->form = NULL;
    if (!node || !node_in_scope(P, node)) return;
    implied_end(P, 0);
    remove_from_stack(P, node);
    return;
  }
  case A_p:
    if (!in_scope(P, A_p, SC_BUTTON)) insert_html(P, A_p);
    close_p(P);
    return;
  case A_li:
    if (!in_scope(P, A_li, SC_LIST)) return;
    implied_end(P, A_li); pop_until(P, A_li);
    return;
  case A_dd: case A_dt:
    if (!in_scope(P, tag, SC_DEFAULT)) return;
    implied_end(P, tag); pop_until(P, tag);
    return;
  case A_h1: case A_h2: case A_h3: case A_h4: case A_h5: case A_h6:
    if (!heading_in_scope(P)) return;
    implied_end(P, 0); pop_until_heading(P);
    return;
  case A_a: case A_b: case A_big: case A_code: case A_em: case A_font: case A_i: case A_nobr: case A_s:
  case A_small: case A_strike: case A_strong: case A_tt: case A_u:
    if (!adoption(P, tag)) any_other_end(P, tag);
    return;
  case A_applet: case A_marquee: case A_object:
    if (!in_scope(P, tag, SC_DEFAULT)) return;
    implied_end(P, 0); pop_until(P, tag); afe_clear_to_marker(P);
    return;
  case A_br:
    t->type = TK_START; t->nattrs = 0;
    in_body(P, t);
    return;
  }
  any_other_end(P, tag);
}

static void process_mode(parser *P, token *t);
static int integration_point(const wnode *n) {
  if (n->ns == NS_HTML) return 1;
  if (n->ns == NS_SVG) return n->tag == A_foreignObject || n->tag == A_desc || n->tag == A_title;
  if (n->tag == A_mi || n->tag == A_mo || n->tag == A_mn || n->tag == A_ms || n->tag == A_mtext) return 1;
  const char *enc = n->tag == A_annotation_xml ? dom_attr(n, A_encoding) : NULL;
  return enc && (wstrieq(enc, "text/html") || wstrieq(enc, "application/xhtml+xml"));
}
static void process(parser *P, token *t) {
  /* foreign content: SVG and MathML */
  wnode *c = cur(P);
  if (P->context && P->ns == 1) c = P->context;   /* the adjusted current node of a fragment */
  if (c && c->ns != NS_HTML && t->type != TK_EOF) {
    int html_point = (c->ns == NS_SVG && (c->tag == A_foreignObject || c->tag == A_desc || c->tag == A_title)) ||
                     (c->ns == NS_MATHML && c->tag == A_annotation_xml && dom_attr(c, A_encoding) &&
                      (wstrieq(dom_attr(c, A_encoding), "text/html") || wstrieq(dom_attr(c, A_encoding), "application/xhtml+xml")));
    int text_point = c->ns == NS_MATHML && (c->tag == A_mi || c->tag == A_mo || c->tag == A_mn || c->tag == A_ms || c->tag == A_mtext);
    int html_rules = 0;
    if (text_point && t->type == TK_START && !wstrieq(t->name ? t->name : "", "mglyph") && !wstrieq(t->name ? t->name : "", "malignmark")) html_rules = 1;
    if (text_point && t->type == TK_TEXT) html_rules = 1;
    if (c->ns == NS_MATHML && c->tag == A_annotation_xml && t->type == TK_START && t->tag == A_svg) html_rules = 1;
    if (html_point && (t->type == TK_START || t->type == TK_TEXT)) html_rules = 1;
    if (!html_rules) {
      if (t->type == TK_TEXT) { insert_text(P, t->text.p, t->text.len); for (int i = 0; i < t->text.len; i++) if (!is_space((unsigned char)t->text.p[i])) P->frameset_ok = 0; return; }
      if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
      if (t->type == TK_DOCTYPE) return;
      if (t->type == TK_START) {
        if (foreign_breakout(t)) {
          while (P->ns > 1 && !integration_point(cur(P))) pop(P);
          process_mode(P, t);
          return;
        }
        int ns = c->ns;
        if (P->context && P->ns == 1) ns = P->context->ns;
        insert_element(P, t, ns);
        if (t->self_closing) pop(P);
        return;
      }
      if (t->type == TK_END) {
        if (t->tag == A_br || t->tag == A_p) { while (P->ns > 1 && !integration_point(cur(P))) pop(P); process_mode(P, t); return; }
        for (int i = P->ns - 1; i > 0; i--) {
          wnode *n = P->stack[i];
          if (n->ns == NS_HTML) break;
          if (wstrieq(web_atom_str(n->tag), web_atom_str(t->tag))) { while (P->ns > i) pop(P); return; }
        }
        /* fall through to the HTML rules */
      }
    }
  }
  process_mode(P, t);
}
static void process_mode(parser *P, token *t) { process_rules(P, P->mode, t); }
static void process_rules(parser *P, int mode, token *t) {
  switch (mode) {
  case IM_INITIAL:
    if (t->type == TK_TEXT) { int w = lead_ws(t); if (w == t->text.len) return; }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, P->doc->root); return; }
    if (t->type == TK_DOCTYPE) {
      wnode *d = dom_new(P->doc, N_DOCTYPE);
      wbuf b = {0};
      wbuf_put(&b, t->name, t->namelen);
      if (t->has_public || t->has_system) {
        wbuf_printf(&b, " \"%s\" \"%s\"", t->public_id ? t->public_id : "", t->system_id ? t->system_id : "");
      }
      d->len = b.len; d->data = wbuf_take(&b);
      dom_append(P->doc->root, d);
      if (t->force_quirks || strcmp(t->name ? t->name : "", "html") ||
          (t->public_id && quirks_public(t->public_id)) ||
          (t->system_id && wstrieq(t->system_id, "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd")) ||
          (!t->has_system && t->public_id && (wstrnieq(t->public_id, "-//w3c//dtd html 4.01 frameset//", 32) || wstrnieq(t->public_id, "-//w3c//dtd html 4.01 transitional//", 36))))
        P->doc->quirks = 1;
      P->mode = IM_BEFORE_HTML;
      return;
    }
    P->doc->quirks = 1;
    P->mode = IM_BEFORE_HTML;
    process(P, t);
    return;
  case IM_BEFORE_HTML:
    if (t->type == TK_DOCTYPE) return;
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, P->doc->root); return; }
    if (t->type == TK_TEXT) {
      int w = lead_ws(t);
      if (w == t->text.len) return;
      memmove(t->text.p, t->text.p + w, (size_t)(t->text.len - w)); t->text.len -= w;
    }
    if (t->type == TK_START && t->tag == A_html) {
      wnode *h = create_element(P, t, NS_HTML);
      dom_append(P->doc->root, h); push(P, h);
      P->mode = IM_BEFORE_HEAD;
      return;
    }
    if (t->type == TK_END && t->tag != A_head && t->tag != A_body && t->tag != A_html && t->tag != A_br) return;
    { wnode *h = dom_element(P->doc, A_html, NS_HTML); dom_append(P->doc->root, h); push(P, h); }
    P->mode = IM_BEFORE_HEAD;
    process(P, t);
    return;
  case IM_BEFORE_HEAD:
    if (t->type == TK_TEXT) {
      int w = lead_ws(t);
      if (w == t->text.len) return;
      memmove(t->text.p, t->text.p + w, (size_t)(t->text.len - w)); t->text.len -= w;
    }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    if (t->type == TK_DOCTYPE) return;
    if (t->type == TK_START && t->tag == A_html) { in_body(P, t); return; }
    if (t->type == TK_START && t->tag == A_head) { P->head = insert_element(P, t, NS_HTML); P->mode = IM_IN_HEAD; return; }
    if (t->type == TK_END && t->tag != A_head && t->tag != A_body && t->tag != A_html && t->tag != A_br) return;
    P->head = insert_html(P, A_head);
    P->mode = IM_IN_HEAD;
    process(P, t);
    return;
  case IM_IN_HEAD:
    if (t->type == TK_TEXT) {
      int w = lead_ws(t);
      insert_text(P, t->text.p, w);
      if (w == t->text.len) return;
      memmove(t->text.p, t->text.p + w, (size_t)(t->text.len - w)); t->text.len -= w;
    } else if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    else if (t->type == TK_DOCTYPE) return;
    else if (t->type == TK_START) {
      if (t->tag == A_html) { in_body(P, t); return; }
      if (in_head_start(P, t)) return;
      if (t->tag == A_head) return;
    } else if (t->type == TK_END) {
      if (t->tag == A_head) { pop(P); P->mode = IM_AFTER_HEAD; return; }
      if (t->tag == A_template_) { end_template(P); return; }
      if (t->tag != A_body && t->tag != A_html && t->tag != A_br) return;
    }
    pop(P);
    P->mode = IM_AFTER_HEAD;
    process(P, t);
    return;
  case IM_AFTER_HEAD:
    if (t->type == TK_TEXT) {
      int w = lead_ws(t);
      insert_text(P, t->text.p, w);
      if (w == t->text.len) return;
      memmove(t->text.p, t->text.p + w, (size_t)(t->text.len - w)); t->text.len -= w;
    } else if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    else if (t->type == TK_DOCTYPE) return;
    else if (t->type == TK_START) {
      if (t->tag == A_html) { in_body(P, t); return; }
      if (t->tag == A_body) { insert_element(P, t, NS_HTML); P->frameset_ok = 0; P->mode = IM_IN_BODY; return; }
      if (t->tag == A_frameset) { insert_element(P, t, NS_HTML); P->mode = IM_IN_FRAMESET; return; }
      switch (t->tag) {
      case A_base: case A_basefont: case A_bgsound: case A_link: case A_meta: case A_noframes: case A_script:
      case A_style: case A_template_: case A_title:
        if (P->head) push(P, P->head);
        in_head_start(P, t);
        if (P->head) remove_from_stack(P, P->head);
        return;
      case A_head: return;
      }
    } else if (t->type == TK_END) {
      if (t->tag == A_template_) { end_template(P); return; }
      if (t->tag != A_body && t->tag != A_html && t->tag != A_br) return;
    }
    insert_html(P, A_body);
    P->mode = IM_IN_BODY;
    process(P, t);
    return;
  case IM_IN_BODY: in_body(P, t); return;
  case IM_TEXT:
    if (t->type == TK_TEXT) {
      const char *s = t->text.p; int n = t->text.len;
      if (P->ignore_lf) { P->ignore_lf = 0; if (n && s[0] == '\n') { s++; n--; } }
      insert_text(P, s, n);
      return;
    }
    P->ignore_lf = 0;
    if (t->type == TK_EOF) { pop(P); P->mode = P->orig_mode; process(P, t); return; }
    if (t->type == TK_END) { pop(P); P->mode = P->orig_mode; }
    return;
  case IM_IN_TABLE:
    if (t->type == TK_TEXT && cur(P) && cur(P)->ns == NS_HTML &&
        (cur(P)->tag == A_table || cur(P)->tag == A_tbody || cur(P)->tag == A_tfoot || cur(P)->tag == A_thead || cur(P)->tag == A_tr || cur(P)->tag == A_template_)) {
      P->table_text.len = 0; P->table_text_nonspace = 0;
      P->orig_mode = P->mode;
      P->mode = IM_IN_TABLE_TEXT;
      process(P, t);
      return;
    }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    if (t->type == TK_DOCTYPE) return;
    if (t->type == TK_START) {
      switch (t->tag) {
      case A_caption: clear_to_table_context(P, 0); afe_marker(P); insert_element(P, t, NS_HTML); P->mode = IM_IN_CAPTION; return;
      case A_colgroup: clear_to_table_context(P, 0); insert_element(P, t, NS_HTML); P->mode = IM_IN_COLGROUP; return;
      case A_col: clear_to_table_context(P, 0); insert_html(P, A_colgroup); P->mode = IM_IN_COLGROUP; process(P, t); return;
      case A_tbody: case A_tfoot: case A_thead: clear_to_table_context(P, 0); insert_element(P, t, NS_HTML); P->mode = IM_IN_TBODY; return;
      case A_td: case A_th: case A_tr: clear_to_table_context(P, 0); insert_html(P, A_tbody); P->mode = IM_IN_TBODY; process(P, t); return;
      case A_table:
        if (!in_scope(P, A_table, SC_TABLE)) return;
        pop_until(P, A_table); reset_mode(P); process(P, t);
        return;
      case A_style: case A_script: case A_template_: in_head_start(P, t); return;
      case A_input: {
        int hidden = 0;
        for (int i = 0; i < t->nattrs; i++) if (t->attrs[i].name == A_type && wstrieq(t->attrs[i].value, "hidden")) hidden = 1;
        if (hidden) { insert_element(P, t, NS_HTML); pop(P); return; }
        break;
      }
      case A_form:
        if (P->form) return;
        P->form = insert_element(P, t, NS_HTML); pop(P);
        return;
      }
    } else if (t->type == TK_END) {
      switch (t->tag) {
      case A_table:
        if (!in_scope(P, A_table, SC_TABLE)) return;
        pop_until(P, A_table); reset_mode(P);
        return;
      case A_body: case A_caption: case A_col: case A_colgroup: case A_html: case A_tbody: case A_td:
      case A_tfoot: case A_th: case A_thead: case A_tr: return;
      case A_template_: end_template(P); return;
      }
    } else if (t->type == TK_EOF) { in_body(P, t); return; }
    in_table_anything_else(P, t);
    return;
  case IM_IN_TABLE_TEXT:
    if (t->type == TK_TEXT) {
      wbuf_put(&P->table_text, t->text.p, t->text.len);
      for (int i = 0; i < t->text.len; i++) if (!is_space((unsigned char)t->text.p[i])) P->table_text_nonspace = 1;
      return;
    }
    if (P->table_text.len) {
      if (P->table_text_nonspace) {
        token tt = {0};
        tt.type = TK_TEXT;
        wbuf_put(&tt.text, P->table_text.p, P->table_text.len);
        P->foster = 1; in_body(P, &tt); P->foster = 0;
        wbuf_free(&tt.text);
      } else insert_text(P, P->table_text.p, P->table_text.len);
      P->table_text.len = 0;
    }
    P->mode = P->orig_mode;
    process(P, t);
    return;
  case IM_IN_CAPTION:
    if ((t->type == TK_END && t->tag == A_caption) ||
        (t->type == TK_START && (t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_tbody || t->tag == A_td || t->tag == A_tfoot || t->tag == A_th || t->tag == A_thead || t->tag == A_tr)) ||
        (t->type == TK_END && t->tag == A_table)) {
      if (!in_scope(P, A_caption, SC_TABLE)) return;
      implied_end(P, 0); pop_until(P, A_caption); afe_clear_to_marker(P);
      P->mode = IM_IN_TABLE;
      if (!(t->type == TK_END && t->tag == A_caption)) process(P, t);
      return;
    }
    if (t->type == TK_END && (t->tag == A_body || t->tag == A_col || t->tag == A_colgroup || t->tag == A_html || t->tag == A_tbody || t->tag == A_td || t->tag == A_tfoot || t->tag == A_th || t->tag == A_thead || t->tag == A_tr)) return;
    in_body(P, t);
    return;
  case IM_IN_COLGROUP:
    if (t->type == TK_TEXT) {
      int w = lead_ws(t);
      insert_text(P, t->text.p, w);
      if (w == t->text.len) return;
      memmove(t->text.p, t->text.p + w, (size_t)(t->text.len - w)); t->text.len -= w;
    } else if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    else if (t->type == TK_DOCTYPE) return;
    else if (t->type == TK_START && t->tag == A_html) { in_body(P, t); return; }
    else if (t->type == TK_START && t->tag == A_col) { insert_element(P, t, NS_HTML); pop(P); return; }
    else if (t->type == TK_END && t->tag == A_colgroup) { if (cur_is(P, A_colgroup)) { pop(P); P->mode = IM_IN_TABLE; } return; }
    else if (t->type == TK_END && t->tag == A_col) return;
    else if (t->type == TK_EOF) { in_body(P, t); return; }
    if (!cur_is(P, A_colgroup)) return;
    pop(P); P->mode = IM_IN_TABLE; process(P, t);
    return;
  case IM_IN_TBODY:
    if (t->type == TK_START && t->tag == A_tr) { clear_to_table_context(P, 1); insert_element(P, t, NS_HTML); P->mode = IM_IN_ROW; return; }
    if (t->type == TK_START && (t->tag == A_th || t->tag == A_td)) { clear_to_table_context(P, 1); insert_html(P, A_tr); P->mode = IM_IN_ROW; process(P, t); return; }
    if (t->type == TK_END && (t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead)) {
      if (!in_scope(P, t->tag, SC_TABLE)) return;
      clear_to_table_context(P, 1); pop(P); P->mode = IM_IN_TABLE;
      return;
    }
    if ((t->type == TK_START && (t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead)) ||
        (t->type == TK_END && t->tag == A_table)) {
      if (!in_scope(P, A_tbody, SC_TABLE) && !in_scope(P, A_thead, SC_TABLE) && !in_scope(P, A_tfoot, SC_TABLE)) return;
      clear_to_table_context(P, 1); pop(P); P->mode = IM_IN_TABLE; process(P, t);
      return;
    }
    if (t->type == TK_END && (t->tag == A_body || t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_html || t->tag == A_td || t->tag == A_th || t->tag == A_tr)) return;
    process_in(P, IM_IN_TABLE, t);
    return;
  case IM_IN_ROW:
    if (t->type == TK_START && (t->tag == A_th || t->tag == A_td)) {
      clear_to_table_context(P, 2); insert_element(P, t, NS_HTML); P->mode = IM_IN_CELL; afe_marker(P);
      return;
    }
    if (t->type == TK_END && t->tag == A_tr) {
      if (!in_scope(P, A_tr, SC_TABLE)) return;
      clear_to_table_context(P, 2); pop(P); P->mode = IM_IN_TBODY;
      return;
    }
    if ((t->type == TK_START && (t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead || t->tag == A_tr)) ||
        (t->type == TK_END && t->tag == A_table)) {
      if (!in_scope(P, A_tr, SC_TABLE)) return;
      clear_to_table_context(P, 2); pop(P); P->mode = IM_IN_TBODY; process(P, t);
      return;
    }
    if (t->type == TK_END && (t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead)) {
      if (!in_scope(P, t->tag, SC_TABLE) || !in_scope(P, A_tr, SC_TABLE)) return;
      clear_to_table_context(P, 2); pop(P); P->mode = IM_IN_TBODY; process(P, t);
      return;
    }
    if (t->type == TK_END && (t->tag == A_body || t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_html || t->tag == A_td || t->tag == A_th)) return;
    process_in(P, IM_IN_TABLE, t);
    return;
  case IM_IN_CELL:
    if (t->type == TK_END && (t->tag == A_td || t->tag == A_th)) {
      if (!in_scope(P, t->tag, SC_TABLE)) return;
      implied_end(P, 0); pop_until(P, t->tag); afe_clear_to_marker(P); P->mode = IM_IN_ROW;
      return;
    }
    if (t->type == TK_START && (t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_tbody || t->tag == A_td || t->tag == A_tfoot || t->tag == A_th || t->tag == A_thead || t->tag == A_tr)) {
      if (!in_scope(P, A_td, SC_TABLE) && !in_scope(P, A_th, SC_TABLE)) return;
      close_cell(P); process(P, t);
      return;
    }
    if (t->type == TK_END && (t->tag == A_body || t->tag == A_caption || t->tag == A_col || t->tag == A_colgroup || t->tag == A_html)) return;
    if (t->type == TK_END && (t->tag == A_table || t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead || t->tag == A_tr)) {
      if (!in_scope(P, t->tag, SC_TABLE)) return;
      close_cell(P); process(P, t);
      return;
    }
    in_body(P, t);
    return;
  case IM_IN_SELECT: case IM_IN_SELECT_IN_TABLE:
    if (mode == IM_IN_SELECT_IN_TABLE) {
      int table_tag = t->tag == A_caption || t->tag == A_table || t->tag == A_tbody || t->tag == A_tfoot || t->tag == A_thead || t->tag == A_tr || t->tag == A_td || t->tag == A_th;
      if (t->type == TK_START && table_tag) { pop_until(P, A_select); reset_mode(P); process(P, t); return; }
      if (t->type == TK_END && table_tag) { if (!in_scope(P, t->tag, SC_TABLE)) return; pop_until(P, A_select); reset_mode(P); process(P, t); return; }
    }
    if (t->type == TK_TEXT) { insert_text(P, t->text.p, t->text.len); return; }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    if (t->type == TK_DOCTYPE) return;
    if (t->type == TK_EOF) { in_body(P, t); return; }
    if (t->type == TK_START) {
      switch (t->tag) {
      case A_html: in_body(P, t); return;
      case A_option: if (cur_is(P, A_option)) pop(P); insert_element(P, t, NS_HTML); return;
      case A_optgroup: if (cur_is(P, A_option)) pop(P); if (cur_is(P, A_optgroup)) pop(P); insert_element(P, t, NS_HTML); return;
      case A_hr: if (cur_is(P, A_option)) pop(P); if (cur_is(P, A_optgroup)) pop(P); insert_element(P, t, NS_HTML); pop(P); return;
      case A_select: if (!in_scope(P, A_select, SC_SELECT)) return; pop_until(P, A_select); reset_mode(P); return;
      case A_input: case A_keygen: case A_textarea:
        if (!in_scope(P, A_select, SC_SELECT)) return;
        pop_until(P, A_select); reset_mode(P); process(P, t);
        return;
      case A_script: case A_template_: in_head_start(P, t); return;
      }
      return;
    }
    if (t->type == TK_END) {
      switch (t->tag) {
      case A_optgroup:
        if (cur_is(P, A_option) && P->ns > 1 && html_is(P->stack[P->ns - 2], A_optgroup)) pop(P);
        if (cur_is(P, A_optgroup)) pop(P);
        return;
      case A_option: if (cur_is(P, A_option)) pop(P); return;
      case A_select: if (!in_scope(P, A_select, SC_SELECT)) return; pop_until(P, A_select); reset_mode(P); return;
      case A_template_: end_template(P); return;
      }
    }
    return;
  case IM_AFTER_BODY:
    if (t->type == TK_TEXT && lead_ws(t) == t->text.len) { in_body(P, t); return; }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, P->stack[0]); return; }
    if (t->type == TK_DOCTYPE) return;
    if (t->type == TK_START && t->tag == A_html) { in_body(P, t); return; }
    if (t->type == TK_END && t->tag == A_html) { P->mode = IM_AFTER_AFTER_BODY; return; }
    if (t->type == TK_EOF) { P->stopped = 1; return; }
    P->mode = IM_IN_BODY; process(P, t);
    return;
  case IM_IN_FRAMESET:
    if (t->type == TK_TEXT) {
      wbuf ws = {0};
      for (int i = 0; i < t->text.len; i++) if (is_space((unsigned char)t->text.p[i])) wbuf_putc(&ws, t->text.p[i]);
      insert_text(P, ws.p, ws.len); wbuf_free(&ws);
      return;
    }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    if (t->type == TK_START) {
      if (t->tag == A_html) { in_body(P, t); return; }
      if (t->tag == A_frameset) { insert_element(P, t, NS_HTML); return; }
      if (t->tag == A_frame) { insert_element(P, t, NS_HTML); pop(P); return; }
      if (t->tag == A_noframes) { in_head_start(P, t); return; }
    }
    if (t->type == TK_END && t->tag == A_frameset) {
      if (P->ns > 1) pop(P);
      if (!cur_is(P, A_frameset)) P->mode = IM_AFTER_FRAMESET;
      return;
    }
    if (t->type == TK_EOF) P->stopped = 1;
    return;
  case IM_AFTER_FRAMESET:
    if (t->type == TK_TEXT) { process_in(P, IM_IN_FRAMESET, t); return; }
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, NULL); return; }
    if (t->type == TK_START && t->tag == A_html) { in_body(P, t); return; }
    if (t->type == TK_START && t->tag == A_noframes) { in_head_start(P, t); return; }
    if (t->type == TK_END && t->tag == A_html) { P->mode = IM_AFTER_AFTER_FRAMESET; return; }
    if (t->type == TK_EOF) P->stopped = 1;
    return;
  case IM_AFTER_AFTER_BODY: case IM_AFTER_AFTER_FRAMESET:
    if (t->type == TK_COMMENT) { insert_comment(P, t->text.p, t->text.len, P->doc->root); return; }
    if (t->type == TK_DOCTYPE || (t->type == TK_TEXT && lead_ws(t) == t->text.len) || (t->type == TK_START && t->tag == A_html)) { in_body(P, t); return; }
    if (t->type == TK_EOF) { P->stopped = 1; return; }
    if (P->mode == IM_AFTER_AFTER_FRAMESET) { if (t->type == TK_START && t->tag == A_noframes) in_head_start(P, t); return; }
    P->mode = IM_IN_BODY; process(P, t);
    return;
  }
}

static void run(parser *P) {
  while (!P->stopped) {
    wnode *c = cur(P);
    if (P->context && P->ns == 1) c = P->context;
    P->z.foreign = c && c->ns != NS_HTML;
    next_token(&P->z);
    token *t = &P->z.t;
    if (t->type == TK_START && dom_is_void(t->tag)) t->self_closing = 0;
    process(P, t);
    if (t->type == TK_EOF) break;
  }
}
static void parser_free(parser *P) {
  for (int i = 0; i < P->ns; i++) P->stack[i]->state &= (unsigned char)~ST_OPEN;
  tok_reset(&P->z.t);
  free(P->z.t.attrs);
  wbuf_free(&P->z.t.text);
  free(P->stack);
  free(P->afe);
  wbuf_free(&P->table_text);
  for (int i = 0; i < P->norphans; i++) dom_free(P->orphans[i]);
  free(P->orphans);
}

wdoc *html_parse(const char *bytes, int len, const char *url, const char *charset) {
  int n;
  char *s = html_decode(bytes, len, charset, &n);
  wdoc *d = calloc(1, sizeof *d);
  d->url = url ? wstrndup(url, (int)strlen(url)) : NULL;
  d->root = dom_new(d, N_DOC);
  parser P = {0};
  P.doc = d;
  P.z.s = P.z.p = s; P.z.e = s + n;
  P.frameset_ok = 1;
  run(&P);
  /* the document always has html, head and body */
  wnode *html = dom_find_tag(d->root, A_html);
  if (!html) { html = dom_element(d, A_html, NS_HTML); dom_append(d->root, html); }
  if (!dom_find_tag(html, A_head)) dom_insert_before(html, dom_element(d, A_head, NS_HTML), html->first);
  if (!dom_find_tag(html, A_body) && !dom_find_tag(html, A_frameset)) dom_append(html, dom_element(d, A_body, NS_HTML));
  wnode *title = dom_find_tag(html, A_title);
  if (title) {
    wbuf b = {0};
    dom_text_content(title, &b);
    /* strip and collapse white space */
    wbuf o = {0};
    int sp = 0;
    for (int i = 0; i < b.len; i++) {
      if (is_space((unsigned char)b.p[i])) { sp = o.len > 0; continue; }
      if (sp) wbuf_putc(&o, ' ');
      sp = 0;
      wbuf_putc(&o, b.p[i]);
    }
    d->title = wbuf_take(&o);
    wbuf_free(&b);
  }
  parser_free(&P);
  free(s);
  return d;
}

void html_parse_fragment(wnode *parent, const char *s, int len) {
  wdoc *d = parent->doc;
  wnode *root = dom_element(d, A_html, NS_HTML);
  parser P = {0};
  P.doc = d;
  P.z.s = P.z.p = s; P.z.e = s + len;
  P.frameset_ok = 0;
  P.context = parent;
  push(&P, root);
  if (parent->ns == NS_HTML) {
    switch (parent->tag) {
    case A_title: case A_textarea: P.z.state = TS_RCDATA; P.z.last_start = parent->tag; break;
    case A_style: case A_xmp: case A_iframe: case A_noembed: case A_noframes: case A_noscript: P.z.state = TS_RAWTEXT; P.z.last_start = parent->tag; break;
    case A_script: P.z.state = TS_SCRIPT; P.z.last_start = parent->tag; break;
    case A_plaintext: P.z.state = TS_PLAINTEXT; break;
    }
  }
  for (wnode *f = parent; f; f = f->parent) if (html_is(f, A_form)) { P.form = f; break; }
  reset_mode(&P);
  run(&P);
  while (root->first) dom_append(parent, root->first);
  parser_free(&P);   /* first: it clears marks on the stack, which holds root */
  dom_free(root);
}
