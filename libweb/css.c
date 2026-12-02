// SPDX-License-Identifier: GPL-2.0-or-later
/* CSS: text to a CSSOM. The tokenizer and parser follow CSS Syntax Level 3
 * (including its error recovery: a bad declaration is skipped up to the
 * next ';', a bad rule up to the end of its block). Selectors follow
 * Selectors Level 4 for everything this engine can match. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"

/* ---------------------------------------------------------------- tokenizer */
typedef struct { const char *p, *e; ctoken *t; int n, cap; } lexer;

static int is_ident_start(unsigned c) { return (c | 32) >= 'a' && (c | 32) <= 'z' ? 1 : c == '_' || c >= 0x80; }
static int is_ident_char(unsigned c) { return is_ident_start(c) || (c >= '0' && c <= '9') || c == '-'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_hex(int c) { return is_digit(c) || ((c | 32) >= 'a' && (c | 32) <= 'f'); }
static int css_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static ctoken *emit(lexer *L, int type) {
  if (L->n == L->cap) { L->cap = L->cap ? L->cap * 2 : 64; L->t = realloc(L->t, sizeof *L->t * (size_t)L->cap); }
  ctoken *t = &L->t[L->n++];
  memset(t, 0, sizeof *t);
  t->type = (unsigned char)type;
  return t;
}
static int valid_escape(const char *p, const char *e) { return p + 1 < e && p[0] == '\\' && p[1] != '\n'; }
static int starts_ident(const char *p, const char *e) {
  if (p >= e) return 0;
  if (*p == '-') {
    if (p + 1 < e && (is_ident_start((unsigned char)p[1]) || p[1] == '-')) return 1;
    return valid_escape(p + 1, e);
  }
  if (is_ident_start((unsigned char)*p)) return 1;
  return valid_escape(p, e);
}
static int starts_number(const char *p, const char *e) {
  if (p >= e) return 0;
  if (*p == '+' || *p == '-') { p++; if (p < e && is_digit(*p)) return 1; return p + 1 < e && *p == '.' && is_digit(p[1]); }
  if (*p == '.') return p + 1 < e && is_digit(p[1]);
  return is_digit(*p);
}
/* after '\': one escaped code point */
static const char *escape(const char *p, const char *e, wbuf *o) {
  if (p >= e) { wbuf_utf8(o, 0xFFFD); return p; }
  if (is_hex((unsigned char)*p)) {
    unsigned v = 0; int k = 0;
    while (p < e && k < 6 && is_hex((unsigned char)*p)) { int c = (unsigned char)*p++; v = v * 16 + (unsigned)(is_digit(c) ? c - '0' : (c | 32) - 'a' + 10); k++; }
    if (p < e && css_ws((unsigned char)*p)) p++;
    if (!v || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) v = 0xFFFD;
    wbuf_utf8(o, v);
    return p;
  }
  const char *s = p;
  wutf8_next(&p, e);
  wbuf_put(o, s, (int)(p - s));
  return p;
}
static const char *ident(const char *p, const char *e, wbuf *o) {
  while (p < e) {
    if (valid_escape(p, e)) { p = escape(p + 1, e, o); continue; }
    if (!is_ident_char((unsigned char)*p)) break;
    wbuf_putc(o, *p++);
  }
  return p;
}
static const char *number(const char *p, const char *e, float *v, int *is_int) {
  const char *s = p;
  *is_int = 1;
  if (p < e && (*p == '+' || *p == '-')) p++;
  while (p < e && is_digit(*p)) p++;
  if (p + 1 < e && *p == '.' && is_digit(p[1])) { *is_int = 0; p++; while (p < e && is_digit(*p)) p++; }
  if (p + 1 < e && (*p | 32) == 'e' && (is_digit(p[1]) || (p + 2 < e && (p[1] == '+' || p[1] == '-') && is_digit(p[2])))) {
    *is_int = 0; p += 2; while (p < e && is_digit(*p)) p++;
  }
  char t[64]; int n = (int)(p - s); if (n > 63) n = 63;
  memcpy(t, s, (size_t)n); t[n] = 0;
  *v = (float)strtod(t, NULL);
  return p;
}
static char *take(wbuf *b, int *n) { *n = b->len; return wbuf_take(b); }

int css_tokenize(const char *src, int len, ctoken **out) {
  lexer L = {src, src + len, NULL, 0, 0};
  const char *p = src, *e = src + len;
  while (p < e) {
    unsigned char c = (unsigned char)*p;
    if (c == '/' && p + 1 < e && p[1] == '*') {
      p += 2;
      while (p + 1 < e && !(p[0] == '*' && p[1] == '/')) p++;
      p = p + 1 < e ? p + 2 : e;
      continue;
    }
    if (css_ws(c)) { while (p < e && css_ws((unsigned char)*p)) p++; if (!L.n || L.t[L.n - 1].type != CT_WS) emit(&L, CT_WS); continue; }
    if (c == '"' || c == '\'') {
      p++;
      wbuf b = {0};
      int bad = 0;
      while (p < e && (unsigned char)*p != c) {
        if (*p == '\n') { bad = 1; break; }
        if (*p == '\\') {
          if (p + 1 >= e) { p++; break; }
          if (p[1] == '\n') { p += 2; continue; }
          p = escape(p + 1, e, &b);
          continue;
        }
        wbuf_putc(&b, *p++);
      }
      if (!bad && p < e) p++;
      ctoken *t = emit(&L, bad ? CT_BAD_STRING : CT_STRING);
      t->s = take(&b, &t->n);
      continue;
    }
    if (c == '#') {
      if (p + 1 < e && (is_ident_char((unsigned char)p[1]) || valid_escape(p + 1, e))) {
        ctoken *t = emit(&L, CT_HASH);
        t->hash_id = (unsigned char)starts_ident(p + 1, e);
        wbuf b = {0};
        p = ident(p + 1, e, &b);
        t = &L.t[L.n - 1];
        t->s = take(&b, &t->n);
        continue;
      }
    }
    if (starts_number(p, e)) {
      float v; int is_int;
      p = number(p, e, &v, &is_int);
      ctoken *t;
      if (starts_ident(p, e)) {
        wbuf b = {0};
        p = ident(p, e, &b);
        t = emit(&L, CT_DIMENSION);
        t->s = take(&b, &t->n);
      } else if (p < e && *p == '%') { p++; t = emit(&L, CT_PERCENT); }
      else t = emit(&L, CT_NUMBER);
      t->num = v; t->is_int = (unsigned char)is_int;
      continue;
    }
    if (c == '-' && p + 2 < e && p[1] == '-' && p[2] == '>') { p += 3; emit(&L, CT_CDC); continue; }
    if (c == '<' && p + 3 < e && p[1] == '!' && p[2] == '-' && p[3] == '-') { p += 4; emit(&L, CT_CDO); continue; }
    if (starts_ident(p, e)) {
      wbuf b = {0};
      p = ident(p, e, &b);
      if (p < e && *p == '(') {
        p++;
        if (b.len == 3 && wstrnieq(b.p, "url", 3)) {
          const char *q = p;
          while (q < e && css_ws((unsigned char)*q)) q++;
          if (q < e && *q != '"' && *q != '\'') {
            /* an unquoted url( ... ) */
            wbuf_free(&b);
            p = q;
            wbuf u = {0};
            int bad = 0;
            while (p < e && *p != ')') {
              if (css_ws((unsigned char)*p)) { while (p < e && css_ws((unsigned char)*p)) p++; if (p < e && *p != ')') bad = 1; continue; }
              if (*p == '\\') { p = escape(p + 1, e, &u); continue; }
              if (*p == '"' || *p == '\'' || *p == '(') bad = 1;
              wbuf_putc(&u, *p++);
            }
            if (p < e) p++;
            ctoken *t = emit(&L, bad ? CT_BAD_URL : CT_URL);
            t->s = take(&u, &t->n);
            continue;
          }
        }
        ctoken *t = emit(&L, CT_FUNCTION);
        t->s = take(&b, &t->n);
        continue;
      }
      ctoken *t = emit(&L, CT_IDENT);
      t->s = take(&b, &t->n);
      continue;
    }
    if (c == '@' && starts_ident(p + 1, e)) {
      wbuf b = {0};
      p = ident(p + 1, e, &b);
      ctoken *t = emit(&L, CT_AT);
      t->s = take(&b, &t->n);
      continue;
    }
    p++;
    switch (c) {
    case ':': emit(&L, CT_COLON); break;
    case ';': emit(&L, CT_SEMI); break;
    case ',': emit(&L, CT_COMMA); break;
    case '[': emit(&L, CT_LBRACKET); break;
    case ']': emit(&L, CT_RBRACKET); break;
    case '(': emit(&L, CT_LPAREN); break;
    case ')': emit(&L, CT_RPAREN); break;
    case '{': emit(&L, CT_LBRACE); break;
    case '}': emit(&L, CT_RBRACE); break;
    default: {
      p--;
      ctoken *t = emit(&L, CT_DELIM);
      t->delim = wutf8_next(&p, e);
    }
    }
  }
  emit(&L, CT_EOF);
  *out = L.t;
  return L.n;
}
void css_free_tokens(ctoken *t, int n) {
  for (int i = 0; i < n; i++) free(t[i].s);
  free(t);
}

/* ------------------------------------------------------------------ parsing */
typedef struct { ctoken *t; int n, i; } cursor;
static ctoken *peek(cursor *c) { return &c->t[c->i < c->n ? c->i : c->n - 1]; }
static ctoken *next(cursor *c) { ctoken *t = peek(c); if (c->i < c->n - 1) c->i++; return t; }
static void skip_ws(cursor *c) { while (peek(c)->type == CT_WS) next(c); }
static int closing(int t) { return t == CT_LBRACE ? CT_RBRACE : t == CT_LBRACKET ? CT_RBRACKET : CT_RPAREN; }
/* Skip one component value (a whole block or function when it opens one). */
static void skip_component(cursor *c) {
  ctoken *t = next(c);
  if (t->type == CT_LBRACE || t->type == CT_LBRACKET || t->type == CT_LPAREN || t->type == CT_FUNCTION) {
    int want = t->type == CT_FUNCTION ? CT_RPAREN : closing(t->type);
    while (peek(c)->type != CT_EOF && peek(c)->type != want) skip_component(c);
    next(c);
  }
}
static ctoken copy_token(const ctoken *t) {
  ctoken r = *t;
  if (t->s) r.s = wstrndup(t->s, t->n);
  return r;
}
static int tok_is_ident(const ctoken *t, const char *s) { return t->type == CT_IDENT && (int)strlen(s) == t->n && wstrnieq(t->s, s, t->n); }

/* Parse declarations up to the end of the block (or EOF). */
static int parse_decls(cursor *c, cdecl_ **out, int top) {
  cdecl_ *d = NULL; int n = 0, cap = 0;
  for (;;) {
    ctoken *t = peek(c);
    if (t->type == CT_EOF || (t->type == CT_RBRACE && !top)) break;
    if (t->type == CT_WS || t->type == CT_SEMI) { next(c); continue; }
    if (t->type == CT_RBRACE) { next(c); continue; }
    if (t->type != CT_IDENT) {   /* nested rules and junk: skip to the next ';' */
      while (peek(c)->type != CT_EOF && peek(c)->type != CT_SEMI && !(peek(c)->type == CT_RBRACE && !top)) skip_component(c);
      continue;
    }
    ctoken *name = next(c);
    skip_ws(c);
    if (peek(c)->type != CT_COLON) {
      while (peek(c)->type != CT_EOF && peek(c)->type != CT_SEMI && !(peek(c)->type == CT_RBRACE && !top)) skip_component(c);
      continue;
    }
    next(c);
    skip_ws(c);
    int start = c->i;
    while (peek(c)->type != CT_EOF && peek(c)->type != CT_SEMI && !(peek(c)->type == CT_RBRACE && !top)) skip_component(c);
    int end = c->i;
    while (end > start && c->t[end - 1].type == CT_WS) end--;
    int important = 0;
    /* "!important" at the end */
    int k = end;
    if (k > start && tok_is_ident(&c->t[k - 1], "important")) {
      int j = k - 1;
      while (j > start && c->t[j - 1].type == CT_WS) j--;
      if (j > start && c->t[j - 1].type == CT_DELIM && c->t[j - 1].delim == '!') { important = 1; end = j - 1; while (end > start && c->t[end - 1].type == CT_WS) end--; }
    }
    if (n == cap) { cap = cap ? cap * 2 : 8; d = realloc(d, sizeof *d * (size_t)cap); }
    cdecl_ *x = &d[n++];
    memset(x, 0, sizeof *x);
    x->important = (unsigned char)important;
    if (name->n > 2 && name->s[0] == '-' && name->s[1] == '-') { x->prop = -1; x->name = wstrndup(name->s, name->n); }
    else x->prop = atom_lower(name->s, name->n);
    x->nv = end - start;
    x->v = malloc(sizeof *x->v * (size_t)(x->nv ? x->nv : 1));
    for (int i = 0; i < x->nv; i++) x->v[i] = copy_token(&c->t[start + i]);
  }
  *out = d;
  return n;
}
void css_free_decls(cdecl_ *d, int n) {
  for (int i = 0; i < n; i++) { for (int k = 0; k < d[i].nv; k++) free(d[i].v[k].s); free(d[i].v); free(d[i].name); }
  free(d);
}
int css_parse_decls(const char *s, int len, cdecl_ **out) {
  ctoken *t; int n = css_tokenize(s, len, &t);
  cursor c = {t, n, 0};
  int r = parse_decls(&c, out, 1);
  css_free_tokens(t, n);
  return r;
}

/* ---------------------------------------------------------------- selectors */
static void free_sel(csel *s);
static int parse_selector_list(cursor *c, csel **out, int stop, int forgiving);

static int parse_nth(cursor *c, int *a, int *b) {
  /* an+b, odd, even, n, -n+3, 2n-1 ... read from the raw tokens */
  skip_ws(c);
  wbuf s = {0};
  while (peek(c)->type != CT_EOF && peek(c)->type != CT_RPAREN) {
    ctoken *t = next(c);
    if (tok_is_ident(t, "of")) { while (peek(c)->type != CT_EOF && peek(c)->type != CT_RPAREN) skip_component(c); break; }
    char num[32];
    switch (t->type) {
    case CT_IDENT: wbuf_put(&s, t->s, t->n); break;
    case CT_NUMBER: snprintf(num, sizeof num, "%s%d", t->num >= 0 && s.len && s.p[s.len - 1] != '+' && s.p[s.len - 1] != '-' ? "+" : "", (int)t->num); wbuf_puts(&s, num); break;
    case CT_DIMENSION: snprintf(num, sizeof num, "%d", (int)t->num); wbuf_puts(&s, num); wbuf_put(&s, t->s, t->n); break;
    case CT_DELIM: wbuf_putc(&s, (int)t->delim); break;
    default: break;
    }
  }
  char *p = s.p ? s.p : "";
  int ok = 1;
  if (wstrieq(p, "odd")) { *a = 2; *b = 1; }
  else if (wstrieq(p, "even")) { *a = 2; *b = 0; }
  else {
    char *n = strchr(p, 'n'); if (!n) n = strchr(p, 'N');
    if (!n) { *a = 0; *b = (int)strtol(p, NULL, 10); }
    else {
      if (n == p || (n == p + 1 && *p == '+')) *a = 1;
      else if (n == p + 1 && *p == '-') *a = -1;
      else *a = (int)strtol(p, NULL, 10);
      char *r = n + 1;
      *b = *r ? (int)strtol(r, NULL, 10) : 0;
    }
  }
  wbuf_free(&s);
  return ok;
}

static int pseudo_class(const char *s, int n) {
  static const struct { const char *name; int code; } pc[] = {
    {"first-child", PC_FIRST_CHILD}, {"last-child", PC_LAST_CHILD}, {"only-child", PC_ONLY_CHILD},
    {"first-of-type", PC_FIRST_OF_TYPE}, {"last-of-type", PC_LAST_OF_TYPE}, {"only-of-type", PC_ONLY_OF_TYPE},
    {"root", PC_ROOT}, {"empty", PC_EMPTY}, {"link", PC_LINK}, {"any-link", PC_LINK}, {"visited", PC_VISITED},
    {"hover", PC_HOVER}, {"active", PC_ACTIVE}, {"focus", PC_FOCUS}, {"focus-within", PC_FOCUS_WITHIN},
    {"focus-visible", PC_FOCUS_VISIBLE}, {"checked", PC_CHECKED}, {"disabled", PC_DISABLED}, {"enabled", PC_ENABLED},
    {"required", PC_REQUIRED}, {"optional", PC_OPTIONAL}, {"placeholder-shown", PC_PLACEHOLDER_SHOWN},
    {"target", PC_TARGET}, {"defined", PC_ENABLED}, {"scope", PC_ROOT},
  };
  for (unsigned i = 0; i < sizeof pc / sizeof *pc; i++) if ((int)strlen(pc[i].name) == n && wstrnieq(pc[i].name, s, n)) return pc[i].code;
  return 0;
}

/* One complex selector, up to ',' or the stop token. Returns 0 on a syntax error. */
static int parse_complex(cursor *c, csel *out, int stop) {
  memset(out, 0, sizeof *out);
  int capc = 0;
  int comb = COMB_NONE;
  skip_ws(c);
  for (;;) {
    /* a compound */
    csimple *ss = NULL; int nss = 0, capss = 0;
    int any = 0;
    for (;;) {
      ctoken *t = peek(c);
      csimple x;
      memset(&x, 0, sizeof x);
      if (t->type == CT_IDENT && !any) { next(c); x.kind = SS_TAG; x.name = atom_lower(t->s, t->n); }
      else if (t->type == CT_DELIM && t->delim == '*' && !any) { next(c); any = 1; continue; }
      else if (t->type == CT_DELIM && t->delim == '|') { next(c); continue; }   /* namespaces: ignored */
      else if (t->type == CT_HASH) { next(c); x.kind = SS_ID; x.name = atom(t->s, t->n); }
      else if (t->type == CT_DELIM && t->delim == '.') {
        next(c);
        if (peek(c)->type != CT_IDENT) goto bad;
        ctoken *id = next(c);
        x.kind = SS_CLASS; x.name = atom(id->s, id->n);
      } else if (t->type == CT_LBRACKET) {
        next(c); skip_ws(c);
        if (peek(c)->type != CT_IDENT) goto bad;
        ctoken *an = next(c);
        x.kind = SS_ATTR; x.name = atom_lower(an->s, an->n); x.op = AM_EXISTS;
        skip_ws(c);
        ctoken *o = peek(c);
        if (o->type == CT_DELIM) {
          int ch = (int)o->delim;
          next(c);
          if (ch == '=') x.op = AM_EQ;
          else {
            if (peek(c)->type != CT_DELIM || peek(c)->delim != '=') goto bad;
            next(c);
            x.op = ch == '~' ? AM_INCLUDES : ch == '|' ? AM_DASH : ch == '^' ? AM_PREFIX : ch == '$' ? AM_SUFFIX : ch == '*' ? AM_SUBSTR : 0;
            if (!x.op) goto bad;
          }
          skip_ws(c);
          ctoken *v = next(c);
          if (v->type != CT_IDENT && v->type != CT_STRING) goto bad;
          x.value = wstrndup(v->s, v->n);
          skip_ws(c);
          if (tok_is_ident(peek(c), "i")) { next(c); x.icase = 1; skip_ws(c); }
          else if (tok_is_ident(peek(c), "s")) { next(c); skip_ws(c); }
        }
        if (peek(c)->type != CT_RBRACKET) { free(x.value); goto bad; }
        next(c);
      } else if (t->type == CT_COLON) {
        next(c);
        int elem = 0;
        if (peek(c)->type == CT_COLON) { next(c); elem = 1; }
        ctoken *pn = next(c);
        if (pn->type == CT_IDENT) {
          if (elem || tok_is_ident(pn, "before") || tok_is_ident(pn, "after") || tok_is_ident(pn, "first-line") || tok_is_ident(pn, "first-letter")) {
            x.kind = SS_PSEUDO_ELEM;
            x.pe = tok_is_ident(pn, "before") ? PE_BEFORE : tok_is_ident(pn, "after") ? PE_AFTER : PE_OTHER;
          } else {
            x.kind = SS_PSEUDO;
            x.name = pseudo_class(pn->s, pn->n);
            if (!x.name) x.name = PC_NEVER;   /* unknown pseudo-class: matches nothing */
          }
        } else if (pn->type == CT_FUNCTION) {
          x.kind = elem ? SS_PSEUDO_ELEM : SS_PSEUDO;
          const char *f = pn->s; int fn = pn->n;
          if (elem) { x.pe = PE_OTHER; while (peek(c)->type != CT_EOF && peek(c)->type != CT_RPAREN) skip_component(c); next(c); }
          else if ((fn == 9 && wstrnieq(f, "nth-child", 9)) || (fn == 14 && wstrnieq(f, "nth-last-child", 14)) ||
                   (fn == 11 && wstrnieq(f, "nth-of-type", 11)) || (fn == 16 && wstrnieq(f, "nth-last-of-type", 16))) {
            x.name = fn == 9 ? PC_NTH_CHILD : fn == 14 ? PC_NTH_LAST_CHILD : fn == 11 ? PC_NTH_OF_TYPE : PC_NTH_LAST_OF_TYPE;
            parse_nth(c, &x.a, &x.b);
            if (peek(c)->type != CT_RPAREN) goto bad;
            next(c);
          } else if ((fn == 3 && wstrnieq(f, "not", 3)) || (fn == 2 && wstrnieq(f, "is", 2)) || (fn == 5 && wstrnieq(f, "where", 5)) ||
                     (fn == 3 && wstrnieq(f, "has", 3)) || (fn == 7 && wstrnieq(f, "matches", 7)) || (fn == 3 && wstrnieq(f, "any", 3))) {
            x.name = (fn == 3 && wstrnieq(f, "not", 3)) ? PC_NOT : (fn == 5) ? PC_WHERE : (fn == 3 && wstrnieq(f, "has", 3)) ? PC_HAS : PC_IS;
            x.nargs = parse_selector_list(c, &x.args, CT_RPAREN, x.name != PC_NOT);
            if (peek(c)->type != CT_RPAREN) { css_free_selectors(x.args, x.nargs); goto bad; }
            next(c);
          } else if (fn == 4 && wstrnieq(f, "lang", 4)) {
            x.name = PC_LANG;
            skip_ws(c);
            ctoken *v = next(c);
            if (v->type == CT_IDENT || v->type == CT_STRING) x.value = wstrndup(v->s, v->n);
            while (peek(c)->type != CT_EOF && peek(c)->type != CT_RPAREN) skip_component(c);
            next(c);
          } else {
            x.name = PC_NEVER;
            while (peek(c)->type != CT_EOF && peek(c)->type != CT_RPAREN) skip_component(c);
            next(c);
          }
        } else goto bad;
      } else break;
      any = 1;
      if (nss == capss) { capss = capss ? capss * 2 : 4; ss = realloc(ss, sizeof *ss * (size_t)capss); }
      ss[nss++] = x;
      continue;
bad:
      for (int i = 0; i < nss; i++) { free(ss[i].value); css_free_selectors(ss[i].args, ss[i].nargs); }
      free(ss);
      free_sel(out);
      return 0;
    }
    if (!any) { free(ss); free_sel(out); return 0; }
    if (out->n == capc) { capc = capc ? capc * 2 : 4; out->c = realloc(out->c, sizeof *out->c * (size_t)capc); }
    out->c[out->n].s = ss; out->c[out->n].n = nss; out->c[out->n].comb = comb;
    out->n++;
    /* a combinator, or the end */
    int ws = peek(c)->type == CT_WS;
    skip_ws(c);
    ctoken *t = peek(c);
    if (t->type == CT_EOF || t->type == CT_COMMA || t->type == stop || t->type == CT_LBRACE) break;
    if (t->type == CT_DELIM && (t->delim == '>' || t->delim == '+' || t->delim == '~')) {
      comb = t->delim == '>' ? COMB_CHILD : t->delim == '+' ? COMB_ADJ : COMB_SIB;
      next(c); skip_ws(c);
    } else if (ws) comb = COMB_DESC;
    else { free_sel(out); return 0; }
  }
  /* specificity: (ids, classes, types) packed in one integer */
  unsigned a = 0, b = 0, cc = 0;
  for (int i = 0; i < out->n; i++)
    for (int k = 0; k < out->c[i].n; k++) {
      csimple *x = &out->c[i].s[k];
      if (x->kind == SS_ID) a++;
      else if (x->kind == SS_CLASS || x->kind == SS_ATTR) b++;
      else if (x->kind == SS_TAG || x->kind == SS_PSEUDO_ELEM) cc++;
      else if (x->kind == SS_PSEUDO) {
        if (x->name == PC_WHERE) continue;
        if (x->name == PC_NOT || x->name == PC_IS || x->name == PC_HAS) {
          unsigned best = 0;
          for (int j = 0; j < x->nargs; j++) if (x->args[j].spec > best) best = x->args[j].spec;
          a += best >> 20; b += (best >> 10) & 1023; cc += best & 1023;
        } else b++;
      }
      if (x->kind == SS_PSEUDO_ELEM && x->pe != PE_OTHER) out->pe = x->pe;
      else if (x->kind == SS_PSEUDO_ELEM) out->pe = PE_OTHER;
    }
  out->spec = (a > 1023 ? 1023 : a) << 20 | (b > 1023 ? 1023 : b) << 10 | (cc > 1023 ? 1023 : cc);
  return 1;
}
static void free_sel(csel *s) {
  for (int i = 0; i < s->n; i++) {
    for (int k = 0; k < s->c[i].n; k++) { free(s->c[i].s[k].value); css_free_selectors(s->c[i].s[k].args, s->c[i].s[k].nargs); }
    free(s->c[i].s);
  }
  free(s->c);
  s->c = NULL; s->n = 0;
}
void css_free_selectors(csel *s, int n) {
  if (!s) return;
  for (int i = 0; i < n; i++) free_sel(&s[i]);
  free(s);
}
/* A selector list. Forgiving lists (:is, :where) drop bad entries; a
 * normal list fails as a whole (returns -1). */
static int parse_selector_list(cursor *c, csel **out, int stop, int forgiving) {
  csel *v = NULL; int n = 0, cap = 0, bad = 0;
  for (;;) {
    csel s;
    int save = c->i;
    if (parse_complex(c, &s, stop)) {
      if (n == cap) { cap = cap ? cap * 2 : 4; v = realloc(v, sizeof *v * (size_t)cap); }
      v[n++] = s;
    } else {
      bad = 1;
      c->i = save;
      /* skip this entry */
      while (peek(c)->type != CT_EOF && peek(c)->type != CT_COMMA && peek(c)->type != stop && peek(c)->type != CT_LBRACE) skip_component(c);
    }
    skip_ws(c);
    if (peek(c)->type == CT_COMMA) { next(c); continue; }
    break;
  }
  if (bad && !forgiving) { css_free_selectors(v, n); *out = NULL; return -1; }
  *out = v;
  return n;
}
int css_parse_selectors(const char *s, int len, csel **out) {
  ctoken *t; int n = css_tokenize(s, len, &t);
  cursor c = {t, n, 0};
  int r = parse_selector_list(&c, out, CT_EOF, 0);
  if (r >= 0 && peek(&c)->type != CT_EOF) { css_free_selectors(*out, r); *out = NULL; r = -1; }
  css_free_tokens(t, n);
  return r;
}

/* ---------------------------------------------------------------- matching */
static const wnode *prev_elem(const wnode *e) { for (e = e->prev; e; e = e->prev) if (e->type == N_ELEM) return e; return NULL; }
static const wnode *next_elem(const wnode *e) { for (e = e->next; e; e = e->next) if (e->type == N_ELEM) return e; return NULL; }
/* An element's 1-based position among its element siblings (type: among
 * those with its tag), and how many there are. Matching visits siblings in
 * order, so the last answer usually gives the next one at once; counting
 * from scratch every time made :nth-child quadratic in the sibling count.
 * dom_epoch says whether the remembered answers still hold. */
static unsigned pos_epoch = ~0u;
static const wnode *pos_node[2]; static int pos_idx[2];
static const wnode *cnt_parent[2]; static int cnt_tag[2], cnt_n[2];
static void pos_check(void) {
  if (pos_epoch == dom_epoch) return;
  pos_epoch = dom_epoch;
  pos_node[0] = pos_node[1] = cnt_parent[0] = cnt_parent[1] = NULL;
}
static int sibling_index(const wnode *e, int type) {
  pos_check();
  const wnode *s = prev_elem(e);
  if (type) while (s && s->tag != e->tag) s = prev_elem(s);
  int idx;
  if (s && s == pos_node[type]) idx = pos_idx[type] + 1;
  else { idx = 1; for (; s; s = prev_elem(s)) if (!type || s->tag == e->tag) idx++; }
  pos_node[type] = e; pos_idx[type] = idx;
  return idx;
}
static int sibling_count(const wnode *e, int type) {
  pos_check();
  const wnode *p = e->parent;
  if (p && p == cnt_parent[type] && (!type || cnt_tag[type] == e->tag)) return cnt_n[type];
  int n = 0;
  if (!p) n = 1;
  else for (const wnode *c = p->first; c; c = c->next) if (c->type == N_ELEM && (!type || c->tag == e->tag)) n++;
  cnt_parent[type] = p; cnt_tag[type] = e->tag; cnt_n[type] = n;
  return n;
}
static int nth_ok(int a, int b, int idx) {   /* idx is 1-based */
  if (!a) return idx == b;
  int d = idx - b;
  return d % a == 0 && d / a >= 0;
}
static int attr_match(const csimple *x, const wnode *e) {
  const char *v = dom_attr(e, x->name);
  if (!v) return 0;
  if (x->op == AM_EXISTS) return 1;
  const char *w = x->value;
  int vl = (int)strlen(v), wl = (int)strlen(w);
  int (*eqn)(const char *, const char *, int) = x->icase ? wstrnieq : NULL;
#define EQN(a, b, n) (eqn ? eqn(a, b, n) : !memcmp(a, b, (size_t)(n)))
  switch (x->op) {
  case AM_EQ: return vl == wl && EQN(v, w, vl);
  case AM_PREFIX: return wl && vl >= wl && EQN(v, w, wl);
  case AM_SUFFIX: return wl && vl >= wl && EQN(v + vl - wl, w, wl);
  case AM_SUBSTR:
    if (!wl) return 0;
    for (int i = 0; i + wl <= vl; i++) if (EQN(v + i, w, wl)) return 1;
    return 0;
  case AM_DASH: return (vl == wl && EQN(v, w, vl)) || (vl > wl && EQN(v, w, wl) && v[wl] == '-');
  case AM_INCLUDES:
    if (!wl) return 0;
    for (int i = 0; i < vl;) {
      while (i < vl && css_ws((unsigned char)v[i])) i++;
      int s = i;
      while (i < vl && !css_ws((unsigned char)v[i])) i++;
      if (i - s == wl && EQN(v + s, w, wl)) return 1;
    }
    return 0;
  }
#undef EQN
  return 0;
}
static int is_link(const wnode *e) { return (e->tag == A_a || e->tag == A_area || e->tag == A_link) && dom_attr(e, A_href); }
static int is_disabled(const wnode *e) {
  if (!(e->tag == A_input || e->tag == A_button || e->tag == A_select || e->tag == A_textarea || e->tag == A_option || e->tag == A_fieldset || e->tag == A_optgroup)) return 0;
  return dom_attr(e, A_disabled) != NULL;
}
static int match_compound(const ccompound *c, const wnode *e);
static int match_complex(const csel *s, int upto, const wnode *e);

static int match_simple(const csimple *x, const wnode *e) {
  switch (x->kind) {
  case SS_TAG: return e->ns == NS_HTML ? e->tag == x->name : wstrieq(web_atom_str(e->tag), web_atom_str(x->name));
  case SS_ID: return e->id_atom == x->name;
  case SS_CLASS: return dom_has_class(e, x->name);
  case SS_ATTR: return attr_match(x, e);
  case SS_PSEUDO_ELEM: return 1;   /* the cascade decides which box gets it */
  case SS_PSEUDO: {
    const wnode *p = e->parent;
    switch (x->name) {
    case PC_FIRST_CHILD: return !prev_elem(e);
    case PC_LAST_CHILD: return !next_elem(e);
    case PC_ONLY_CHILD: return !prev_elem(e) && !next_elem(e);
    case PC_NTH_CHILD: case PC_NTH_LAST_CHILD: case PC_NTH_OF_TYPE: case PC_NTH_LAST_OF_TYPE:
    case PC_FIRST_OF_TYPE: case PC_LAST_OF_TYPE: case PC_ONLY_OF_TYPE: {
      int type = x->name == PC_NTH_OF_TYPE || x->name == PC_NTH_LAST_OF_TYPE || x->name == PC_FIRST_OF_TYPE || x->name == PC_LAST_OF_TYPE || x->name == PC_ONLY_OF_TYPE;
      int last = x->name == PC_NTH_LAST_CHILD || x->name == PC_NTH_LAST_OF_TYPE || x->name == PC_LAST_OF_TYPE;
      int before = sibling_index(e, type), after = 1;
      if (x->name == PC_FIRST_OF_TYPE) return before == 1;
      if (last || x->name == PC_ONLY_OF_TYPE) after = sibling_count(e, type) - before + 1;
      if (x->name == PC_LAST_OF_TYPE) return after == 1;
      if (x->name == PC_ONLY_OF_TYPE) return before == 1 && after == 1;
      return nth_ok(x->a, x->b, last ? after : before);
    }
    case PC_NOT:
      for (int i = 0; i < x->nargs; i++) if (match_complex(&x->args[i], x->args[i].n - 1, e)) return 0;
      return 1;
    case PC_IS: case PC_WHERE:
      for (int i = 0; i < x->nargs; i++) if (match_complex(&x->args[i], x->args[i].n - 1, e)) return 1;
      return 0;
    case PC_HAS: {
      /* descendants only (":has(> x)" and siblings are treated the same) */
      const wnode *n = e->first;
      while (n) {
        if (n->type == N_ELEM) for (int i = 0; i < x->nargs; i++) if (match_complex(&x->args[i], x->args[i].n - 1, n)) return 1;
        if (n->first) { n = n->first; continue; }
        while (n && n != e && !n->next) n = n->parent;
        if (!n || n == e) break;
        n = n->next;
      }
      return 0;
    }
    case PC_ROOT: return p && p->type == N_DOC;
    case PC_EMPTY:
      for (const wnode *c = e->first; c; c = c->next) if (c->type == N_ELEM || (c->type == N_TEXT && c->len)) return 0;
      return 1;
    case PC_LINK: return is_link(e);
    case PC_VISITED: return 0;
    case PC_HOVER: return (e->state & ST_HOVER) != 0;
    case PC_ACTIVE: return (e->state & ST_ACTIVE) != 0;
    case PC_FOCUS: case PC_FOCUS_VISIBLE: return (e->state & ST_FOCUS) != 0;
    case PC_FOCUS_WITHIN: {
      const wnode *f = e->doc ? e->doc->focus : NULL;
      for (; f; f = f->parent) if (f == e) return 1;
      return 0;
    }
    case PC_CHECKED: return (e->state & ST_CHECKED) != 0 || (e->tag == A_option && dom_attr(e, A_selected));
    case PC_DISABLED: return is_disabled(e);
    case PC_ENABLED: return (e->tag == A_input || e->tag == A_button || e->tag == A_select || e->tag == A_textarea) && !is_disabled(e);
    case PC_REQUIRED: return dom_attr(e, atom("required", 8)) != NULL;
    case PC_OPTIONAL: return (e->tag == A_input || e->tag == A_select || e->tag == A_textarea) && !dom_attr(e, atom("required", 8));
    case PC_PLACEHOLDER_SHOWN: return dom_attr(e, A_placeholder) && (!e->form_value || !*e->form_value);
    case PC_LANG: {
      for (const wnode *n = e; n; n = n->parent) {
        const char *l = n->type == N_ELEM ? dom_attr(n, A_lang) : NULL;
        if (l) { int k = (int)strlen(x->value ? x->value : ""); return wstrnieq(l, x->value ? x->value : "", k) && (l[k] == 0 || l[k] == '-'); }
      }
      return 0;
    }
    case PC_TARGET: case PC_NEVER: default: return 0;
    }
  }
  }
  return 0;
}
static int match_compound(const ccompound *c, const wnode *e) {
  for (int i = 0; i < c->n; i++) if (!match_simple(&c->s[i], e)) return 0;
  return 1;
}
/* Does compound `upto` (and everything left of it) match element e? */
static int match_complex(const csel *s, int upto, const wnode *e) {
  if (!match_compound(&s->c[upto], e)) return 0;
  if (upto == 0) return 1;
  int comb = s->c[upto].comb;
  switch (comb) {
  case COMB_CHILD: {
    const wnode *p = e->parent;
    return p && p->type == N_ELEM && match_complex(s, upto - 1, p);
  }
  case COMB_DESC:
    for (const wnode *p = e->parent; p && p->type == N_ELEM; p = p->parent) if (match_complex(s, upto - 1, p)) return 1;
    return 0;
  case COMB_ADJ: {
    const wnode *p = prev_elem(e);
    return p && match_complex(s, upto - 1, p);
  }
  case COMB_SIB:
    for (const wnode *p = prev_elem(e); p; p = prev_elem(p)) if (match_complex(s, upto - 1, p)) return 1;
    return 0;
  }
  return 0;
}
int css_match(const csel *s, const wnode *e) {
  if (!s->n || e->type != N_ELEM) return 0;
  return match_complex(s, s->n - 1, e);
}

/* ------------------------------------------------------------- style sheets */
static char *tokens_text(ctoken *t, int a, int b);
static int parse_rules(cursor *c, crule **out, int top);

static int parse_at(cursor *c, crule *r) {
  ctoken *at = next(c);
  int start = c->i;
  while (peek(c)->type != CT_EOF && peek(c)->type != CT_SEMI && peek(c)->type != CT_LBRACE) skip_component(c);
  int end = c->i;
  memset(r, 0, sizeof *r);
  const char *n = at->s; int nl = at->n;
  if (nl == 5 && wstrnieq(n, "media", 5)) r->type = CR_MEDIA;
  else if (nl == 8 && wstrnieq(n, "supports", 8)) r->type = CR_SUPPORTS;
  else if (nl == 6 && wstrnieq(n, "import", 6)) r->type = CR_IMPORT;
  else if (nl == 9 && wstrnieq(n, "font-face", 9)) r->type = CR_FONT_FACE;
  else if ((nl == 5 && wstrnieq(n, "layer", 5)) || (nl == 9 && wstrnieq(n, "container", 9))) r->type = CR_MEDIA;  /* treated as always true */
  else r->type = CR_OTHER;
  if (r->type == CR_IMPORT) {
    for (int i = start; i < end; i++)
      if (c->t[i].type == CT_URL || c->t[i].type == CT_STRING) { r->prelude = wstrndup(c->t[i].s, c->t[i].n); break; }
      else if (c->t[i].type == CT_FUNCTION && c->t[i].n == 3 && wstrnieq(c->t[i].s, "url", 3) && i + 1 < end && c->t[i + 1].type == CT_STRING) { r->prelude = wstrndup(c->t[i + 1].s, c->t[i + 1].n); break; }
  } else if ((nl == 5 && wstrnieq(n, "layer", 5)) || (nl == 9 && wstrnieq(n, "container", 9))) r->prelude = calloc(1, 1);
  else r->prelude = tokens_text(c->t, start, end);
  if (peek(c)->type == CT_SEMI) { next(c); return r->type == CR_IMPORT; }
  if (peek(c)->type != CT_LBRACE) return r->type == CR_IMPORT;
  next(c);
  if (r->type == CR_MEDIA || r->type == CR_SUPPORTS) r->nkids = parse_rules(c, &r->kids, 0);
  else if (r->type == CR_FONT_FACE) r->ndecl = parse_decls(c, &r->decl, 0);
  else while (peek(c)->type != CT_EOF && peek(c)->type != CT_RBRACE) skip_component(c);
  next(c);  /* '}' */
  return 1;
}
static int parse_rules(cursor *c, crule **out, int top) {
  crule *v = NULL; int n = 0, cap = 0;
  for (;;) {
    ctoken *t = peek(c);
    if (t->type == CT_EOF) break;
    if (t->type == CT_RBRACE) { if (top) { next(c); continue; } break; }
    if (t->type == CT_WS || (top && (t->type == CT_CDO || t->type == CT_CDC))) { next(c); continue; }
    crule r;
    if (t->type == CT_AT) {
      if (!parse_at(c, &r)) { free(r.prelude); continue; }
    } else {
      memset(&r, 0, sizeof r);
      r.type = CR_STYLE;
      int start = c->i;
      int ns = parse_selector_list(c, &r.sel, CT_LBRACE, 0);
      /* find the block even when the selector was bad */
      c->i = start;
      while (peek(c)->type != CT_EOF && peek(c)->type != CT_LBRACE) skip_component(c);
      if (peek(c)->type != CT_LBRACE) { css_free_selectors(r.sel, ns > 0 ? ns : 0); break; }
      next(c);
      r.ndecl = parse_decls(c, &r.decl, 0);
      next(c);  /* '}' */
      if (ns <= 0) { css_free_decls(r.decl, r.ndecl); continue; }
      r.nsel = ns;
    }
    if (n == cap) { cap = cap ? cap * 2 : 16; v = realloc(v, sizeof *v * (size_t)cap); }
    v[n++] = r;
  }
  *out = v;
  return n;
}
static char *tokens_text(ctoken *t, int a, int b) {
  wbuf o = {0};
  for (int i = a; i < b; i++) {
    ctoken *x = &t[i];
    switch (x->type) {
    case CT_WS: if (o.len) wbuf_putc(&o, ' '); break;
    case CT_IDENT: wbuf_put(&o, x->s, x->n); break;
    case CT_FUNCTION: wbuf_put(&o, x->s, x->n); wbuf_putc(&o, '('); break;
    case CT_NUMBER: wbuf_printf(&o, "%g", (double)x->num); break;
    case CT_PERCENT: wbuf_printf(&o, "%g%%", (double)x->num); break;
    case CT_DIMENSION: wbuf_printf(&o, "%g", (double)x->num); wbuf_put(&o, x->s, x->n); break;
    case CT_STRING: wbuf_putc(&o, '"'); wbuf_put(&o, x->s, x->n); wbuf_putc(&o, '"'); break;
    case CT_COLON: wbuf_putc(&o, ':'); break;
    case CT_COMMA: wbuf_putc(&o, ','); break;
    case CT_LPAREN: wbuf_putc(&o, '('); break;
    case CT_RPAREN: wbuf_putc(&o, ')'); break;
    case CT_DELIM: wbuf_utf8(&o, x->delim); break;
    case CT_HASH: wbuf_putc(&o, '#'); wbuf_put(&o, x->s, x->n); break;
    default: break;
    }
  }
  while (o.len && o.p[o.len - 1] == ' ') o.p[--o.len] = 0;
  return wbuf_take(&o);
}
wsheet *css_parse(const char *s, int len, const char *url) {
  ctoken *t; int n = css_tokenize(s, len, &t);
  cursor c = {t, n, 0};
  wsheet *sh = calloc(1, sizeof *sh);
  sh->nrules = parse_rules(&c, &sh->rules, 1);
  sh->url = url ? wstrndup(url, (int)strlen(url)) : NULL;
  sh->origin = 1;
  css_free_tokens(t, n);
  return sh;
}
static void free_rules(crule *r, int n) {
  for (int i = 0; i < n; i++) {
    css_free_selectors(r[i].sel, r[i].nsel);
    css_free_decls(r[i].decl, r[i].ndecl);
    free(r[i].prelude);
    free_rules(r[i].kids, r[i].nkids);
  }
  free(r);
}
void css_free(wsheet *sh) {
  if (!sh) return;
  free_rules(sh->rules, sh->nrules);
  free(sh->url);
  free(sh);
}

/* ------------------------------------------------------------------- dump */
void css_dump_selector(const csel *s, wbuf *o) {
  static const char *pcn[] = { "", "first-child", "last-child", "only-child", "nth-child", "nth-last-child",
    "nth-of-type", "nth-last-of-type", "first-of-type", "last-of-type", "only-of-type", "not", "is", "where", "has",
    "root", "empty", "link", "visited", "hover", "active", "focus", "focus-within", "focus-visible", "checked",
    "disabled", "enabled", "required", "optional", "placeholder-shown", "target", "lang", "(unknown)" };
  static const char *ops[] = { "", "", "=", "~=", "|=", "^=", "$=", "*=" };
  for (int i = 0; i < s->n; i++) {
    const ccompound *c = &s->c[i];
    if (i) wbuf_puts(o, c->comb == COMB_CHILD ? " > " : c->comb == COMB_ADJ ? " + " : c->comb == COMB_SIB ? " ~ " : " ");
    if (!c->n) wbuf_putc(o, '*');
    for (int k = 0; k < c->n; k++) {
      const csimple *x = &c->s[k];
      switch (x->kind) {
      case SS_TAG: wbuf_puts(o, web_atom_str(x->name)); break;
      case SS_ID: wbuf_putc(o, '#'); wbuf_puts(o, web_atom_str(x->name)); break;
      case SS_CLASS: wbuf_putc(o, '.'); wbuf_puts(o, web_atom_str(x->name)); break;
      case SS_ATTR:
        wbuf_putc(o, '['); wbuf_puts(o, web_atom_str(x->name));
        if (x->op != AM_EXISTS) wbuf_printf(o, "%s\"%s\"%s", ops[x->op], x->value, x->icase ? " i" : "");
        wbuf_putc(o, ']');
        break;
      case SS_PSEUDO_ELEM: wbuf_puts(o, x->pe == PE_BEFORE ? "::before" : x->pe == PE_AFTER ? "::after" : "::(other)"); break;
      case SS_PSEUDO:
        wbuf_putc(o, ':'); wbuf_puts(o, pcn[x->name]);
        if (x->name >= PC_NTH_CHILD && x->name <= PC_NTH_LAST_OF_TYPE) wbuf_printf(o, "(%dn%+d)", x->a, x->b);
        if (x->nargs) {
          wbuf_putc(o, '(');
          for (int j = 0; j < x->nargs; j++) { if (j) wbuf_puts(o, ", "); css_dump_selector(&x->args[j], o); }
          wbuf_putc(o, ')');
        }
        if (x->name == PC_LANG) wbuf_printf(o, "(%s)", x->value ? x->value : "");
        break;
      }
    }
  }
}
static void dump_rules(const crule *r, int n, wbuf *o, int depth) {
  for (int i = 0; i < n; i++) {
    for (int k = 0; k < depth; k++) wbuf_puts(o, "  ");
    if (r[i].type == CR_STYLE) {
      for (int k = 0; k < r[i].nsel; k++) {
        if (k) wbuf_puts(o, ", ");
        css_dump_selector(&r[i].sel[k], o);
        unsigned sp = r[i].sel[k].spec;
        wbuf_printf(o, " [%u,%u,%u]", sp >> 20, (sp >> 10) & 1023, sp & 1023);
      }
      wbuf_puts(o, " {\n");
      for (int k = 0; k < r[i].ndecl; k++) {
        const cdecl_ *d = &r[i].decl[k];
        for (int j = 0; j <= depth; j++) wbuf_puts(o, "  ");
        char *v = tokens_text(d->v, 0, d->nv);
        wbuf_printf(o, "%s: %s%s\n", d->name ? d->name : web_atom_str(d->prop), v, d->important ? " !important" : "");
        free(v);
      }
      for (int k = 0; k < depth; k++) wbuf_puts(o, "  ");
      wbuf_puts(o, "}\n");
    } else {
      static const char *names[] = { "", "", "@media", "@import", "@font-face", "@supports", "@(other)" };
      wbuf_printf(o, "%s %s", names[r[i].type], r[i].prelude ? r[i].prelude : "");
      if (r[i].type == CR_MEDIA || r[i].type == CR_SUPPORTS) {
        wbuf_puts(o, " {\n");
        dump_rules(r[i].kids, r[i].nkids, o, depth + 1);
        for (int k = 0; k < depth; k++) wbuf_puts(o, "  ");
        wbuf_puts(o, "}");
      }
      wbuf_putc(o, '\n');
    }
  }
}
void css_dump(const wsheet *sh, wbuf *o) { dump_rules(sh->rules, sh->nrules, o, 0); }
