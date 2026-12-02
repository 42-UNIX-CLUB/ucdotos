// SPDX-License-Identifier: GPL-2.0-or-later
/* Lexer and recursive-descent parser: source text (UTF-8) to a syntax tree.
 *
 * Errors do not unwind with longjmp (there is none): the first error is
 * recorded, the current token becomes end-of-input for good, and every loop
 * stops at end-of-input, so the parser returns quickly with a partial tree
 * that the caller throws away. */
#include "ast.h"
#include <stdio.h>
#include <stdlib.h>

#define MAX_DEPTH 300
/* backtracking keeps the arena: lookahead only lexes, but a new chunk must not be lost */
#define RESTORE(ps) do { arena *a_ = p->ar; *p = (ps); p->ar = a_; } while (0)

/* keywords, interned once per parse */
static const char *kw_names[] = {
  "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do",
  "else", "export", "extends", "finally", "for", "function", "if", "import", "in", "instanceof",
  "new", "return", "super", "switch", "this", "throw", "try", "typeof", "var", "void", "while",
  "with", "yield", "let", "static", "async", "await", "of", "get", "set", "null", "true", "false",
  "enum", "target", "constructor", "arguments", "eval", "use strict", "prototype"
};
enum {
  K_BREAK, K_CASE, K_CATCH, K_CLASS, K_CONST, K_CONTINUE, K_DEBUGGER, K_DEFAULT, K_DELETE, K_DO,
  K_ELSE, K_EXPORT, K_EXTENDS, K_FINALLY, K_FOR, K_FUNCTION, K_IF, K_IMPORT, K_IN, K_INSTANCEOF,
  K_NEW, K_RETURN, K_SUPER, K_SWITCH, K_THIS, K_THROW, K_TRY, K_TYPEOF, K_VAR, K_VOID, K_WHILE,
  K_WITH, K_YIELD, K_LET, K_STATIC, K_ASYNC, K_AWAIT, K_OF, K_GET, K_SET, K_NULL, K_TRUE, K_FALSE,
  K_ENUM, K_TARGET, K_CONSTRUCTOR, K_ARGUMENTS, K_EVAL, K_USESTRICT, K_PROTOTYPE, K__COUNT
};
static jatom KW[K__COUNT]; /* refreshed at the start of every parse */
#define RESERVED_LAST K_FALSE  /* K_BREAK..K_WITH, K_NULL..K_FALSE are reserved words */

static int is_reserved(jatom a) {
  for (int i = 0; i <= K_WITH; i++) if (KW[i] == a) return 1;
  return a == KW[K_NULL] || a == KW[K_TRUE] || a == KW[K_FALSE] || a == KW[K_ENUM];
}

void *pmalloc(parser *p, size_t n) {
  n = (n + 7) & ~(size_t)7;
  if (!p->ar || p->ar->used + n > p->ar->cap) {
    size_t cap = n > 65536 ? n : 65536;
    arena *a = malloc(sizeof(arena) + cap);
    if (!a) { fputs("libjs: out of memory\n", stderr); abort(); }
    a->next = p->ar; a->used = 0; a->cap = cap;
    p->ar = a;
  }
  void *r = p->ar->data + p->ar->used;
  p->ar->used += n;
  memset(r, 0, n);
  return r;
}

static void perr(parser *p, const char *fmt, ...) {
  if (p->failed) return;
  p->failed = 1;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p->err, p->errsz, fmt, ap);
  va_end(ap);
  p->errline = p->tline ? p->tline : p->line;
  p->tok = T_EOF;
}

/* ---- lexer ---- */

static int peekc(parser *p, size_t off) { return p->pos + off < p->len ? (unsigned char)p->src[p->pos + off] : -1; }

static uint32_t decode_at(parser *p, size_t i, int *len) {
  const unsigned char *s = (const unsigned char *)p->src;
  unsigned c = s[i];
  if (c < 0x80) { *len = 1; return c; }
  int n = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
  if (i + n > p->len) { *len = 1; return 0xfffd; }
  uint32_t cp = n == 2 ? c & 0x1f : n == 3 ? c & 0x0f : c & 0x07;
  for (int k = 1; k < n; k++) cp = (cp << 6) | (s[i + k] & 0x3f);
  *len = n;
  return cp;
}

static int is_ws_cp(uint32_t c) {
  return c == 9 || c == 11 || c == 12 || c == 32 || c == 0xa0 || c == 0xfeff || c == 0x1680 ||
         (c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x205f || c == 0x3000;
}
static int is_lt_cp(uint32_t c) { return c == 10 || c == 13 || c == 0x2028 || c == 0x2029; }
static int id_start(uint32_t c) { return (c | 32) >= 'a' && (c | 32) <= 'z' ? 1 : c == '$' || c == '_' || (c >= 0x80 && !is_ws_cp(c) && !is_lt_cp(c)); }
static int id_part(uint32_t c) { return id_start(c) || (c >= '0' && c <= '9') || c == 0x200c || c == 0x200d; }

static void skip_space(parser *p) {
  p->nl_before = 0;
  while (p->pos < p->len) {
    int c = (unsigned char)p->src[p->pos];
    if (c == '\n') { p->line++; p->pos++; p->nl_before = 1; continue; }
    if (c == '\r') { p->pos++; if (peekc(p, 0) != '\n') p->line++; p->nl_before = 1; continue; }
    if (c == ' ' || c == '\t' || c == 11 || c == 12) { p->pos++; continue; }
    if (c == '/' && peekc(p, 1) == '/') {
      while (p->pos < p->len && p->src[p->pos] != '\n' && p->src[p->pos] != '\r') p->pos++;
      continue;
    }
    if (c == '/' && peekc(p, 1) == '*') {
      p->pos += 2;
      for (;;) {
        if (p->pos >= p->len) { perr(p, "unterminated comment"); return; }
        if (p->src[p->pos] == '*' && peekc(p, 1) == '/') { p->pos += 2; break; }
        if (p->src[p->pos] == '\n') { p->line++; p->nl_before = 1; }
        p->pos++;
      }
      continue;
    }
    if (c >= 0x80) {
      int n; uint32_t cp = decode_at(p, p->pos, &n);
      if (is_ws_cp(cp)) { p->pos += n; continue; }
      if (is_lt_cp(cp)) { p->pos += n; p->line++; p->nl_before = 1; continue; }
    }
    break;
  }
}

typedef struct { uint16_t *b; size_t n, cap; } u16buf;
static void ub_put(u16buf *u, uint32_t c) {
  if (u->n + 2 > u->cap) { u->cap = u->cap ? u->cap * 2 : 64; u->b = realloc(u->b, u->cap * 2); }
  if (c > 0xffff) { c -= 0x10000; u->b[u->n++] = 0xd800 + (c >> 10); u->b[u->n++] = 0xdc00 + (c & 0x3ff); }
  else u->b[u->n++] = c;
}

static int hexv(int c) {
  if (c >= '0' && c <= '9') return c - '0';
  if ((c | 32) >= 'a' && (c | 32) <= 'f') return (c | 32) - 'a' + 10;
  return -1;
}

/* \u escape after the backslash and u: returns the code point or -1 */
static int32_t lex_uescape(parser *p) {
  if (peekc(p, 0) == '{') {
    p->pos++;
    uint32_t v = 0; int n = 0;
    while (hexv(peekc(p, 0)) >= 0) { v = v * 16 + hexv(peekc(p, 0)); p->pos++; n++; if (v > 0x10ffff) return -1; }
    if (peekc(p, 0) != '}' || !n) return -1;
    p->pos++;
    return v;
  }
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) { int h = hexv(peekc(p, 0)); if (h < 0) return -1; v = v * 16 + h; p->pos++; }
  return v;
}

static void lex_ident(parser *p) {
  u16buf u = {0};
  p->tesc = 0;
  while (p->pos < p->len) {
    int c = (unsigned char)p->src[p->pos];
    if (c == '\\' && peekc(p, 1) == 'u') {
      p->pos += 2;
      int32_t cp = lex_uescape(p);
      if (cp < 0) { perr(p, "invalid escape in identifier"); break; }
      ub_put(&u, cp); p->tesc = 1;
      continue;
    }
    int n; uint32_t cp = c < 0x80 ? (n = 1, (uint32_t)c) : decode_at(p, p->pos, &n);
    if (!id_part(cp)) break;
    ub_put(&u, cp);
    p->pos += n;
  }
  p->tatom = atom_u16(p->rt, u.b, u.n);
  free(u.b);
  p->tok = T_IDENT;
}

static void lex_number(parser *p) {
  size_t start = p->pos;
  int c = peekc(p, 0);
  char buf[400]; size_t bn = 0;
  if (c == '0' && ((peekc(p, 1) | 32) == 'x' || (peekc(p, 1) | 32) == 'o' || (peekc(p, 1) | 32) == 'b')) {
    int r = (peekc(p, 1) | 32) == 'x' ? 16 : (peekc(p, 1) | 32) == 'o' ? 8 : 2;
    p->pos += 2;
    double v = 0; int any = 0;
    for (;;) {
      int d = peekc(p, 0);
      if (d == '_') { p->pos++; continue; }
      int h = hexv(d);
      if (d >= 'g' || h < 0 || h >= r) break;
      v = v * r + h; any = 1; p->pos++;
    }
    if (!any) perr(p, "invalid number");
    p->tnum = v;
  } else if (c == '0' && peekc(p, 1) >= '0' && peekc(p, 1) <= '9') {
    /* legacy octal (or decimal when an 8 or 9 appears) */
    size_t q = p->pos + 1; int octal = 1;
    while (q < p->len && p->src[q] >= '0' && p->src[q] <= '9') { if (p->src[q] >= '8') octal = 0; q++; }
    double v = 0;
    for (size_t i = p->pos + 1; i < q; i++) v = v * (octal ? 8 : 10) + (p->src[i] - '0');
    p->pos = q;
    p->tnum = v;
  } else {
    while (p->pos < p->len) {
      int d = (unsigned char)p->src[p->pos];
      if ((d >= '0' && d <= '9') || d == '.') { if (bn < sizeof buf - 1) buf[bn++] = d; p->pos++; }
      else if (d == '_') p->pos++;
      else if ((d | 32) == 'e') {
        int e1 = peekc(p, 1);
        if ((e1 >= '0' && e1 <= '9') || ((e1 == '+' || e1 == '-') && peekc(p, 2) >= '0' && peekc(p, 2) <= '9')) {
          if (bn < sizeof buf - 2) { buf[bn++] = 'e'; buf[bn++] = e1; }
          p->pos += 2;
        } else break;
      } else break;
      if (d == '.' && memchr(buf, '.', bn - 1)) { p->pos--; bn--; break; }
    }
    buf[bn] = 0;
    p->tnum = js_strtod(buf, NULL);
  }
  if (peekc(p, 0) == 'n') { perr(p, "BigInt literals are not supported"); return; }
  if (p->pos < p->len && id_start((unsigned char)p->src[p->pos])) { perr(p, "identifier starts immediately after numeric literal"); return; }
  (void)start;
  p->tok = T_NUM;
}

/* one escape after a backslash, in a string or template. Returns the code
 * point, -2 for a line continuation, -1 for an invalid escape. */
static int32_t lex_escape(parser *p, int in_template) {
  int c = peekc(p, 0);
  if (c < 0) return -1;
  p->pos++;
  switch (c) {
  case 'n': return '\n';
  case 't': return '\t';
  case 'r': return '\r';
  case 'b': return '\b';
  case 'f': return '\f';
  case 'v': return '\v';
  case '\r': if (peekc(p, 0) == '\n') p->pos++; p->line++; return -2;
  case '\n': p->line++; return -2;
  case 'x': {
    int a = hexv(peekc(p, 0)), b = hexv(peekc(p, 1));
    if (a < 0 || b < 0) return -1;
    p->pos += 2;
    return a * 16 + b;
  }
  case 'u': return lex_uescape(p);
  default:
    if (c >= '0' && c <= '7') {
      if (c == '0' && !(peekc(p, 0) >= '0' && peekc(p, 0) <= '9')) return 0;
      if (in_template) return -1;
      int v = c - '0';
      if (peekc(p, 0) >= '0' && peekc(p, 0) <= '7') { v = v * 8 + peekc(p, 0) - '0'; p->pos++;
        if (c <= '3' && peekc(p, 0) >= '0' && peekc(p, 0) <= '7') { v = v * 8 + peekc(p, 0) - '0'; p->pos++; } }
      return v;
    }
    if (c == '8' || c == '9') return in_template ? -1 : c;
    if (c >= 0x80) {
      p->pos--;
      int n; uint32_t cp = decode_at(p, p->pos, &n);
      p->pos += n;
      if (cp == 0x2028 || cp == 0x2029) return -2;
      return cp;
    }
    return c;
  }
}

static void lex_string(parser *p, int q) {
  u16buf u = {0};
  p->pos++;
  p->tesc = 0;
  for (;;) {
    if (p->pos >= p->len) { perr(p, "unterminated string"); break; }
    int c = (unsigned char)p->src[p->pos];
    if (c == q) { p->pos++; break; }
    if (c == '\n' || c == '\r') { perr(p, "unterminated string"); break; }
    if (c == '\\') {
      p->pos++; p->tesc = 1;
      int32_t e = lex_escape(p, 0);
      if (e == -1) { perr(p, "invalid escape sequence"); break; }
      if (e != -2) ub_put(&u, e);
      continue;
    }
    if (c < 0x80) { ub_put(&u, c); p->pos++; continue; }
    int n; uint32_t cp = decode_at(p, p->pos, &n);
    ub_put(&u, cp);
    p->pos += n;
  }
  p->tatom = atom_u16(p->rt, u.b, u.n);
  free(u.b);
  p->tok = T_STR;
}

/* A template chunk, starting after ` or }. Sets tatom (cooked, NULL when
 * an escape is invalid), traw, ttail. */
static void lex_template_chunk(parser *p) {
  u16buf u = {0}, r = {0};
  int bad = 0;
  for (;;) {
    if (p->pos >= p->len) { perr(p, "unterminated template literal"); break; }
    int c = (unsigned char)p->src[p->pos];
    if (c == '`') { p->pos++; p->ttail = 1; break; }
    if (c == '$' && peekc(p, 1) == '{') { p->pos += 2; p->ttail = 0; break; }
    if (c == '\\') {
      size_t s0 = p->pos;
      p->pos++;
      int32_t e = lex_escape(p, 1);
      for (size_t i = s0; i < p->pos; i++) {
        int ch = (unsigned char)p->src[i];
        if (ch == '\r') { ub_put(&r, '\n'); if (i + 1 < p->pos && p->src[i + 1] == '\n') i++; }
        else ub_put(&r, ch); /* raw keeps the escape's source (ASCII here) */
      }
      if (e == -1) bad = 1;
      else if (e != -2) ub_put(&u, e);
      continue;
    }
    if (c == '\r') { p->pos++; if (peekc(p, 0) == '\n') p->pos++; p->line++; ub_put(&u, '\n'); ub_put(&r, '\n'); continue; }
    if (c == '\n') p->line++;
    int n; uint32_t cp = c < 0x80 ? (n = 1, (uint32_t)c) : decode_at(p, p->pos, &n);
    ub_put(&u, cp); ub_put(&r, cp);
    p->pos += n;
  }
  p->tatom = bad ? NULL : atom_u16(p->rt, u.b, u.n);
  p->traw = str_u16(p->rt, r.b, r.n);
  free(u.b); free(r.b);
  p->tok = T_TEMPLATE;
}

static void next(parser *p) {
  if (p->failed) { p->tok = T_EOF; return; }
  p->prev_end = p->tend;
  p->prev_line = p->tline;
  skip_space(p);
  if (p->failed) return;
  p->tstart = p->pos;
  p->tline = p->line;
  if (p->pos >= p->len) { p->tok = T_EOF; p->tend = p->pos; return; }
  int c = (unsigned char)p->src[p->pos];
  int c1 = peekc(p, 1), c2 = peekc(p, 2), c3 = peekc(p, 3);
  int t = 0, n = 1;
  switch (c) {
  case '"': case '\'': lex_string(p, c); p->tend = p->pos; return;
  case '`': p->pos++; lex_template_chunk(p); p->tend = p->pos; return;
  case '#':
    if (p->pos == 0 && c1 == '!') { while (p->pos < p->len && p->src[p->pos] != '\n') p->pos++; next(p); return; }
    p->pos++;
    if (p->pos < p->len && id_start((unsigned char)p->src[p->pos])) {
      lex_ident(p);
      jstr *s = ATOM_STR(p->tatom);
      uint16_t buf[256]; uint32_t k = s->len < 255 ? s->len : 255;
      buf[0] = '#'; memcpy(buf + 1, s->p, 2 * k);
      p->tatom = atom_u16(p->rt, buf, k + 1);
      p->tok = T_PRIVATE; p->tend = p->pos; return;
    }
    perr(p, "unexpected character '#'"); return;
  case '{': case '}': case '(': case ')': case '[': case ']': case ';': case ',': case '~': case ':': t = c; break;
  case '.':
    if (c1 >= '0' && c1 <= '9') { lex_number(p); p->tend = p->pos; return; }
    if (c1 == '.' && c2 == '.') { t = T_ELLIPSIS; n = 3; } else t = '.';
    break;
  case '?':
    if (c1 == '?') { if (c2 == '=') { t = T_NULL_EQ; n = 3; } else { t = T_NULLISH; n = 2; } }
    else if (c1 == '.' && !(c2 >= '0' && c2 <= '9')) { t = T_OPTCHAIN; n = 2; }
    else t = '?';
    break;
  case '=':
    if (c1 == '=') { if (c2 == '=') { t = T_EQ3; n = 3; } else { t = T_EQ2; n = 2; } }
    else if (c1 == '>') { t = T_ARROW; n = 2; }
    else t = '=';
    break;
  case '!':
    if (c1 == '=') { if (c2 == '=') { t = T_NE2; n = 3; } else { t = T_NE; n = 2; } } else t = '!';
    break;
  case '<':
    if (c1 == '<') { if (c2 == '=') { t = T_SHL_EQ; n = 3; } else { t = T_SHL; n = 2; } }
    else if (c1 == '=') { t = T_LE; n = 2; } else t = '<';
    break;
  case '>':
    if (c1 == '>') {
      if (c2 == '>') { if (c3 == '=') { t = T_SHR_EQ; n = 4; } else { t = T_SHR; n = 3; } }
      else if (c2 == '=') { t = T_SAR_EQ; n = 3; } else { t = T_SAR; n = 2; }
    } else if (c1 == '=') { t = T_GE; n = 2; } else t = '>';
    break;
  case '&':
    if (c1 == '&') { if (c2 == '=') { t = T_LAND_EQ; n = 3; } else { t = T_LAND; n = 2; } }
    else if (c1 == '=') { t = T_AND_EQ; n = 2; } else t = '&';
    break;
  case '|':
    if (c1 == '|') { if (c2 == '=') { t = T_LOR_EQ; n = 3; } else { t = T_LOR; n = 2; } }
    else if (c1 == '=') { t = T_OR_EQ; n = 2; } else t = '|';
    break;
  case '^': if (c1 == '=') { t = T_XOR_EQ; n = 2; } else t = '^'; break;
  case '+': if (c1 == '+') { t = T_INC; n = 2; } else if (c1 == '=') { t = T_ADD_EQ; n = 2; } else t = '+'; break;
  case '-': if (c1 == '-') { t = T_DEC; n = 2; } else if (c1 == '=') { t = T_SUB_EQ; n = 2; } else t = '-'; break;
  case '*':
    if (c1 == '*') { if (c2 == '=') { t = T_EXP_EQ; n = 3; } else { t = T_EXP; n = 2; } }
    else if (c1 == '=') { t = T_MUL_EQ; n = 2; } else t = '*';
    break;
  case '/': if (c1 == '=') { t = T_DIV_EQ; n = 2; } else t = '/'; break;
  case '%': if (c1 == '=') { t = T_MOD_EQ; n = 2; } else t = '%'; break;
  default:
    if (c >= '0' && c <= '9') { lex_number(p); p->tend = p->pos; return; }
    {
      int len; uint32_t cp = c < 0x80 ? (len = 1, (uint32_t)c) : decode_at(p, p->pos, &len);
      if (id_start(cp) || c == '\\') { lex_ident(p); p->tend = p->pos; return; }
    }
    perr(p, "unexpected character '%c'", c >= 32 && c < 127 ? c : '?');
    return;
  }
  p->pos += n;
  p->tok = t;
  p->tend = p->pos;
}

/* Re-read the current '/' or '/=' token as a regular expression literal. */
static void lex_regexp(parser *p, node *n) {
  p->pos = p->tstart + 1;
  int in_class = 0;
  size_t start = p->pos;
  for (;;) {
    if (p->pos >= p->len || p->src[p->pos] == '\n' || p->src[p->pos] == '\r') { perr(p, "unterminated regular expression"); return; }
    int c = (unsigned char)p->src[p->pos];
    if (c == '\\') { p->pos += 2; continue; }
    if (c == '[') in_class = 1;
    else if (c == ']') in_class = 0;
    else if (c == '/' && !in_class) break;
    p->pos++;
  }
  jstr *src = str_utf8(p->rt, p->src + start, p->pos - start);
  p->pos++;
  size_t fs = p->pos;
  while (p->pos < p->len && id_part((unsigned char)p->src[p->pos])) p->pos++;
  n->atom = atom_str(p->rt, src);
  n->raw = str_utf8(p->rt, p->src + fs, p->pos - fs);
  p->tend = p->pos;
  next(p);
}

/* ---- helpers ---- */

static node *mk(parser *p, int k) {
  node *n = pmalloc(p, sizeof(node));
  n->k = k;
  n->line = p->tline;
  n->pos = (int)p->tstart;
  return n;
}

static int is_kw(parser *p, int k) { return p->tok == T_IDENT && p->tatom == KW[k] && !p->tesc; }
static int accept(parser *p, int t) { if (p->tok == t) { next(p); return 1; } return 0; }
static int accept_kw(parser *p, int k) { if (is_kw(p, k)) { next(p); return 1; } return 0; }

static const char *tokname(parser *p) {
  static char buf[64];
  if (p->tok == T_EOF) return "end of input";
  if (p->tok == T_IDENT) {
    char *s = str_to_utf8(p->rt, ATOM_STR(p->tatom), NULL);
    snprintf(buf, sizeof buf, "'%s'", s ? s : "?");
    free(s);
    return buf;
  }
  if (p->tok == T_NUM) return "number";
  if (p->tok == T_STR) return "string";
  if (p->tok == T_TEMPLATE) return "template";
  size_t n = p->tend - p->tstart;
  if (n > 8) n = 8;
  snprintf(buf, sizeof buf, "'%.*s'", (int)n, p->src + p->tstart);
  return buf;
}

static void expect(parser *p, int t) {
  if (p->tok == t) { next(p); return; }
  char want[8];
  if (t < 256) { want[0] = t; want[1] = 0; } else strcpy(want, "token");
  perr(p, "unexpected %s, expected '%s'", tokname(p), want);
}

static void semicolon(parser *p) {
  if (p->tok == ';') { next(p); return; }
  if (p->tok == '}' || p->tok == T_EOF || p->nl_before) return;
  perr(p, "unexpected %s", tokname(p));
}

static jatom ident_name(parser *p) {
  /* any identifier including reserved words (after '.' and as property keys) */
  if (p->tok != T_IDENT) { perr(p, "unexpected %s, expected a name", tokname(p)); return KW[K_NULL]; }
  jatom a = p->tatom;
  next(p);
  return a;
}

static jatom binding_ident(parser *p) {
  if (p->tok != T_IDENT) { perr(p, "unexpected %s, expected an identifier", tokname(p)); return KW[K_NULL]; }
  jatom a = p->tatom;
  if (is_reserved(a) && !p->tesc) { perr(p, "unexpected reserved word %s", tokname(p)); return a; }
  if ((a == KW[K_YIELD] && p->in_gen) || (a == KW[K_AWAIT] && p->in_async)) { perr(p, "unexpected %s", tokname(p)); return a; }
  next(p);
  return a;
}

static node *append(node **head, node **tail, node *n) {
  if (!*head) *head = n; else (*tail)->next = n;
  *tail = n;
  return n;
}

/* ---- scopes and declarations ---- */

static scope *push_scope(parser *p, int kind) {
  scope *s = pmalloc(p, sizeof(scope));
  s->parent = p->sc;
  s->fn = p->fn;
  s->kind = kind;
  p->sc = s;
  return s;
}
static void pop_scope(parser *p) { p->sc = p->sc->parent; }

static var *find_in(scope *s, jatom name) {
  for (var *v = s->vars; v; v = v->next) if (v->name == name) return v;
  return NULL;
}

static var *add_var(parser *p, scope *s, jatom name, int kind, int pos) {
  var *v = pmalloc(p, sizeof(var));
  v->name = name; v->kind = kind; v->pos = pos; v->sc = s; v->slot = -1;
  if (s->last) s->last->next = v; else s->vars = v;
  s->last = v;
  return v;
}

static var *declare(parser *p, jatom name, int kind, int pos) {
  scope *s = p->sc;
  if (kind == VK_VAR) {
    /* var goes to the function (or script) scope; check lexical clashes on the way */
    for (scope *t = s; t; t = t->parent) {
      var *v = find_in(t, name);
      if (v && (v->kind == VK_LET || v->kind == VK_CONST || v->kind == VK_CLASS)) { perr(p, "redeclaration of '%s'", "identifier"); return v; }
      if (t->kind == SC_FUNC || t->kind == SC_SCRIPT) {
        if (v) { if (v->kind == VK_HIDDEN) { v->kind = VK_VAR; v->fdecl = NULL; } return v; }
        return add_var(p, t, name, kind, pos);
      }
    }
    return add_var(p, s, name, kind, pos);
  }
  var *v = find_in(s, name);
  if (v && v->kind == VK_HIDDEN) { v->kind = kind; v->fdecl = NULL; return v; } /* shadows a function expression's own name */
  if (v) {
    int lex_new = kind == VK_LET || kind == VK_CONST || kind == VK_CLASS;
    int lex_old = v->kind == VK_LET || v->kind == VK_CONST || v->kind == VK_CLASS;
    if (kind == VK_FUNC && (v->kind == VK_FUNC || v->kind == VK_VAR || v->kind == VK_PARAM)) { v->kind = v->kind == VK_PARAM ? VK_PARAM : VK_FUNC; return v; }
    if (kind == VK_PARAM && v->kind == VK_PARAM) return v;
    if (lex_new || lex_old) {
      char *nm = str_to_utf8(p->rt, ATOM_STR(name), NULL);
      perr(p, "Identifier '%s' has already been declared", nm ? nm : "");
      free(nm);
    }
    return v;
  }
  return add_var(p, s, name, kind, pos);
}

/* ---- expressions ---- */

static node *parse_assign(parser *p, int no_in);
static node *parse_expr(parser *p, int no_in);
static node *parse_unary(parser *p);
static node *parse_lhs(parser *p, int allow_call);
static node *parse_statement(parser *p);
static node *parse_function(parser *p, int flags, int is_decl, int is_expr_stmt);
static node *parse_class(parser *p, int is_decl);
static node *parse_binding_target(parser *p, int kind);
static node *to_pattern(parser *p, node *n, int binding);
static void declare_pattern(parser *p, node *pat, int kind);
static node *parse_stmt_list(parser *p, int end_tok, int top);

static node *parse_template(parser *p, node *tag) {
  node *t = mk(p, N_TEMPLATE);
  node *sh = NULL, *st = NULL, *eh = NULL, *et = NULL;
  for (;;) {
    node *s = mk(p, N_STR);
    s->atom = p->tatom;   /* NULL if the cooked value is invalid */
    s->raw = p->traw;
    if (!s->atom && !tag) { perr(p, "invalid escape in template literal"); return t; }
    append(&sh, &st, s);
    if (p->ttail) { next(p); break; }
    next(p);
    node *e = parse_expr(p, 0);
    append(&eh, &et, e);
    if (p->tok != '}') { perr(p, "unexpected %s in template literal", tokname(p)); return t; }
    p->pos = p->tend;
    lex_template_chunk(p);
    p->tend = p->pos;
    if (p->failed) return t;
  }
  t->a = sh; t->b = eh;
  if (tag) {
    node *n = mk(p, N_TAGGED);
    n->a = tag; n->b = t;
    n->line = tag->line;
    return n;
  }
  return t;
}

static node *parse_property_key(parser *p, node *prop) {
  node *k;
  if (p->tok == '[') {
    next(p);
    k = parse_assign(p, 0);
    expect(p, ']');
    prop->fl |= NF_COMPUTED;
    return k;
  }
  k = mk(p, N_STR);
  if (p->tok == T_IDENT || p->tok == T_STR) { k->atom = p->tatom; next(p); }
  else if (p->tok == T_NUM) {
    jstr *s = num_to_str(p->rt, p->tnum);
    k->atom = atom_str(p->rt, s);
    next(p);
  } else if (p->tok == T_PRIVATE) { k->k = N_IDENT; k->atom = p->tatom; next(p); prop->fl |= NF_COMPUTED; k->op = 1; /* private */ }
  else perr(p, "unexpected %s, expected a property name", tokname(p));
  return k;
}

/* method body after its key: params and body */
static node *parse_method(parser *p, int flags, jatom name) {
  node *f = parse_function(p, flags | FI_METHOD, 0, 0);
  if (f->fn && !f->fn->name) f->fn->name = name;
  return f;
}

static node *parse_object(parser *p) {
  node *o = mk(p, N_OBJECT);
  node *h = NULL, *t = NULL;
  next(p);
  while (p->tok != '}' && p->tok != T_EOF) {
    node *pr = mk(p, N_PROP);
    if (p->tok == T_ELLIPSIS) {
      next(p);
      pr->op = PK_SPREAD;
      pr->b = parse_assign(p, 0);
      append(&h, &t, pr);
      if (!accept(p, ',')) break;
      continue;
    }
    int is_async = 0, is_gen = 0, acc = 0;
    if (is_kw(p, K_ASYNC)) {
      size_t save = p->pos; int sl = p->line; parser ps = *p;
      next(p);
      if (p->tok == ',' || p->tok == ':' || p->tok == '(' || p->tok == '}' || p->tok == '=' || p->nl_before) { RESTORE(ps); p->pos = save; p->line = sl; }
      else is_async = 1;
    }
    if (p->tok == '*') { next(p); is_gen = 1; }
    if (!is_async && !is_gen && (is_kw(p, K_GET) || is_kw(p, K_SET))) {
      int which = is_kw(p, K_GET) ? PK_GET : PK_SET;
      parser ps = *p;
      next(p);
      if (p->tok == ',' || p->tok == ':' || p->tok == '(' || p->tok == '}' || p->tok == '=') RESTORE(ps);
      else acc = which;
    }
    jatom keyname = (p->tok == T_IDENT || p->tok == T_STR) ? p->tatom : NULL;
    int key_is_ident = p->tok == T_IDENT;
    int ident_reserved = key_is_ident && is_reserved(p->tatom);
    int kline = p->tline, kpos = (int)p->tstart;
    pr->a = parse_property_key(p, pr);
    if (acc) {
      pr->op = acc;
      pr->b = parse_method(p, acc == PK_GET ? FI_GETTER : FI_SETTER, keyname);
    } else if (p->tok == '(' || is_async || is_gen) {
      pr->op = PK_METHOD;
      pr->b = parse_method(p, (is_async ? FI_ASYNC : 0) | (is_gen ? FI_GEN : 0), keyname);
    } else if (p->tok == ':') {
      next(p);
      pr->op = PK_INIT;
      pr->b = parse_assign(p, 0);
      if (!(pr->fl & NF_COMPUTED) && pr->a->atom == p->rt->a___proto__) pr->op = PK_PROTO;
    } else if (key_is_ident && !(pr->fl & NF_COMPUTED)) {
      if (ident_reserved) { perr(p, "unexpected reserved word"); break; }
      pr->op = PK_SHORTHAND;
      node *id = mk(p, N_IDENT);
      id->atom = keyname; id->line = kline; id->pos = kpos;
      if (p->tok == '=') {
        next(p);
        node *d = mk(p, N_DEFAULT);
        d->a = id;
        d->b = parse_assign(p, 0);
        pr->b = d;
        pr->fl |= NF_COVERINIT;
      } else pr->b = id;
    } else {
      perr(p, "unexpected %s in object literal", tokname(p));
      break;
    }
    append(&h, &t, pr);
    if (!accept(p, ',')) break;
  }
  expect(p, '}');
  o->a = h;
  return o;
}

static node *parse_array(parser *p) {
  node *a = mk(p, N_ARRAY);
  node *h = NULL, *t = NULL;
  next(p);
  while (p->tok != ']' && p->tok != T_EOF) {
    if (p->tok == ',') { next(p); append(&h, &t, mk(p, N_HOLE)); continue; }
    node *e;
    if (p->tok == T_ELLIPSIS) { e = mk(p, N_SPREAD); next(p); e->a = parse_assign(p, 0); }
    else e = parse_assign(p, 0);
    append(&h, &t, e);
    if (p->tok != ']') expect(p, ',');
  }
  expect(p, ']');
  a->a = h;
  return a;
}

/* Arrow function after its parameter list was read as an expression (or as
 * a single identifier). params is the cover expression, or NULL for (). */
static node *parse_arrow_body(parser *p, node *params_cover, int is_async, int start_pos, int start_line) {
  node *f = mk(p, N_FUNC);
  f->pos = start_pos; f->line = start_line;
  funcinfo *fi = pmalloc(p, sizeof(funcinfo));
  fi->flags = FI_ARROW | (is_async ? FI_ASYNC : 0);
  fi->parent = p->fn;
  fi->src_start = start_pos;
  fi->line = start_line;
  fi->strict = p->fn ? p->fn->strict : 0;
  f->fn = fi;
  funcinfo *ofn = p->fn; scope *osc = p->sc;
  int og = p->in_gen, oa = p->in_async;
  p->fn = fi;
  fi->sc = push_scope(p, SC_FUNC);
  fi->sc->fn = fi;
  p->in_gen = 0; p->in_async = is_async;
  /* params: the cover expression becomes a list of patterns */
  node *h = NULL, *t = NULL;
  int simple = 1, len = 0, seen_default = 0;
  node *items = NULL;
  if (params_cover) {
    if (params_cover->k == N_SEQ && !(params_cover->fl & NF_PAREN && 0)) items = params_cover->a;
    else items = params_cover;
  }
  for (node *it = items; it; ) {
    node *nx = (params_cover && params_cover->k == N_SEQ) ? it->next : NULL;
    it->next = NULL;
    node *pat;
    if (it->k == N_SPREAD) { pat = mk(p, N_REST); pat->a = to_pattern(p, it->a, 1); simple = 0; seen_default = 1; }
    else pat = to_pattern(p, it, 1);
    if (pat->k != N_IDENT) simple = 0;
    if (pat->k == N_DEFAULT || pat->k == N_REST) seen_default = 1;
    if (!seen_default) len++;
    declare_pattern(p, pat, VK_PARAM);
    append(&h, &t, pat);
    fi->nparams++;
    it = nx;
  }
  fi->params = h;
  fi->length = len;
  fi->simple_params = simple;
  if (p->tok == '{') {
    next(p);
    fi->body = parse_stmt_list(p, '}', 0);
    fi->src_end = (int)p->tend;
    expect(p, '}');
  } else {
    fi->flags |= FI_EXPRBODY;
    node *e = parse_assign(p, 0);
    node *r = mk(p, N_RETURN);
    r->a = e; r->line = e->line;
    fi->body = r;
    fi->src_end = (int)p->prev_end;
  }
  p->fn = ofn; p->sc = osc; p->in_gen = og; p->in_async = oa;
  return f;
}

static node *parse_primary(parser *p) {
  node *n;
  int t = p->tok;
  if (++p->depth > MAX_DEPTH) { perr(p, "expression nested too deeply"); return mk(p, N_NULL); }
  switch (t) {
  case T_NUM: n = mk(p, N_NUM); n->num = p->tnum; next(p); break;
  case T_STR: n = mk(p, N_STR); n->atom = p->tatom; next(p); break;
  case T_TEMPLATE: n = parse_template(p, NULL); break;
  case '(': {
    int sp = (int)p->tstart, sl = p->tline;
    next(p);
    if (p->tok == ')') {
      next(p);
      if (p->tok != T_ARROW || p->nl_before) { perr(p, "unexpected ')'"); n = mk(p, N_NULL); break; }
      next(p);
      n = parse_arrow_body(p, NULL, 0, sp, sl);
      break;
    }
    /* parenthesized expression, possibly an arrow's parameters */
    node *h = NULL, *tl = NULL; int count = 0, has_rest = 0;
    for (;;) {
      node *e;
      if (p->tok == T_ELLIPSIS) { e = mk(p, N_SPREAD); next(p); e->a = parse_binding_target(p, 0); has_rest = 1; }
      else e = parse_assign(p, 0);
      append(&h, &tl, e); count++;
      if (p->tok != ',') break;
      next(p);
      if (p->tok == ')' ) break; /* trailing comma: only valid for arrow params */
    }
    expect(p, ')');
    if (p->tok == T_ARROW && !p->nl_before) {
      next(p);
      node *cover;
      if (count == 1 && !has_rest) cover = h;
      else { cover = mk(p, N_SEQ); cover->a = h; }
      if (count == 1 && !has_rest) { cover->next = NULL; }
      if (count == 1 && has_rest) { cover = mk(p, N_SEQ); cover->a = h; }
      n = parse_arrow_body(p, cover, 0, sp, sl);
      break;
    }
    if (has_rest) { perr(p, "unexpected '...'"); n = mk(p, N_NULL); break; }
    if (count == 1) { n = h; n->fl |= NF_PAREN; }
    else { n = mk(p, N_SEQ); n->a = h; n->fl |= NF_PAREN; n->line = h->line; }
    break;
  }
  case '[': n = parse_array(p); break;
  case '{': n = parse_object(p); break;
  case '/': case T_DIV_EQ: n = mk(p, N_REGEXP); lex_regexp(p, n); break;
  case T_IDENT: {
    jatom a = p->tatom;
    int sp = (int)p->tstart, sl = p->tline;
    if (!p->tesc) {
      if (a == KW[K_FUNCTION]) { n = parse_function(p, 0, 0, 0); break; }
      if (a == KW[K_CLASS]) { n = parse_class(p, 0); break; }
      if (a == KW[K_THIS]) { n = mk(p, N_THIS); next(p); break; }
      if (a == KW[K_NULL]) { n = mk(p, N_NULL); next(p); break; }
      if (a == KW[K_TRUE]) { n = mk(p, N_TRUE); next(p); break; }
      if (a == KW[K_FALSE]) { n = mk(p, N_FALSE); next(p); break; }
      if (a == KW[K_SUPER]) { n = mk(p, N_SUPER); next(p); if (p->tok != '(' && p->tok != '.' && p->tok != '[') perr(p, "'super' keyword unexpected here"); break; }
      if (a == KW[K_NEW]) {
        n = mk(p, N_NEW);
        next(p);
        if (p->tok == '.') {
          next(p);
          if (!is_kw(p, K_TARGET)) { perr(p, "unexpected %s after new.", tokname(p)); break; }
          next(p);
          n->k = N_NEWTARGET;
          break;
        }
        n->a = parse_lhs(p, 0);
        if (p->tok == '(') {
          next(p);
          node *h = NULL, *tl = NULL;
          while (p->tok != ')' && p->tok != T_EOF) {
            node *e;
            if (p->tok == T_ELLIPSIS) { e = mk(p, N_SPREAD); next(p); e->a = parse_assign(p, 0); }
            else e = parse_assign(p, 0);
            append(&h, &tl, e);
            if (p->tok != ')') expect(p, ',');
          }
          expect(p, ')');
          n->b = h;
        }
        break;
      }
      if (a == KW[K_ASYNC]) {
        parser ps = *p;
        next(p);
        if (is_kw(p, K_FUNCTION) && !p->nl_before) { n = parse_function(p, FI_ASYNC, 0, 0); n->pos = sp; if (n->fn) n->fn->src_start = sp; break; }
        if (p->tok == T_IDENT && !p->nl_before) {
          /* async x => ... */
          jatom pa = binding_ident(p);
          if (p->tok != T_ARROW) { perr(p, "unexpected identifier after async"); n = mk(p, N_NULL); break; }
          next(p);
          node *id = mk(p, N_IDENT); id->atom = pa;
          n = parse_arrow_body(p, id, 1, sp, sl);
          break;
        }
        if (p->tok == '(' && !p->nl_before) {
          /* async (...) => ... or a call of something named async */
          next(p);
          node *h = NULL, *tl = NULL;
          while (p->tok != ')' && p->tok != T_EOF) {
            node *e;
            if (p->tok == T_ELLIPSIS) { e = mk(p, N_SPREAD); next(p); e->a = parse_assign(p, 0); }
            else e = parse_assign(p, 0);
            append(&h, &tl, e);
            if (p->tok != ')') expect(p, ',');
          }
          expect(p, ')');
          if (p->tok == T_ARROW && !p->nl_before) {
            next(p);
            node *cover = mk(p, N_SEQ); cover->a = h;
            if (!h) cover = NULL;
            n = parse_arrow_body(p, cover, 1, sp, sl);
            break;
          }
          node *callee = mk(p, N_IDENT); callee->atom = a; callee->line = sl; callee->pos = sp;
          n = mk(p, N_CALL); n->a = callee; n->b = h; n->line = sl;
          break;
        }
        RESTORE(ps);
      }
    }
    if (is_reserved(a) && !p->tesc) { perr(p, "unexpected %s", tokname(p)); n = mk(p, N_NULL); break; }
    n = mk(p, N_IDENT);
    n->atom = a;
    next(p);
    if (p->tok == T_ARROW && !p->nl_before) {
      next(p);
      n = parse_arrow_body(p, n, 0, sp, sl);
    }
    break;
  }
  case T_PRIVATE: {
    /* #x in obj */
    n = mk(p, N_IDENT); n->atom = p->tatom; n->op = 1;
    next(p);
    if (!is_kw(p, K_IN)) perr(p, "unexpected private name");
    break;
  }
  default:
    perr(p, "unexpected %s", tokname(p));
    n = mk(p, N_NULL);
  }
  p->depth--;
  return n;
}

static node *parse_args(parser *p) {
  node *h = NULL, *t = NULL;
  next(p); /* ( */
  while (p->tok != ')' && p->tok != T_EOF) {
    node *e;
    if (p->tok == T_ELLIPSIS) { e = mk(p, N_SPREAD); next(p); e->a = parse_assign(p, 0); }
    else e = parse_assign(p, 0);
    append(&h, &t, e);
    if (p->tok != ')') expect(p, ',');
  }
  expect(p, ')');
  return h;
}

/* member accesses, calls, optional chains */
static node *parse_lhs(parser *p, int allow_call) {
  node *n = parse_primary(p);
  int in_chain = 0;
  for (;;) {
    int line = p->tline;
    if (p->tok == '.') {
      next(p);
      node *m = mk(p, N_MEMBER);
      m->a = n;
      if (p->tok == T_PRIVATE) { m->k = N_INDEX; node *k = mk(p, N_IDENT); k->atom = p->tatom; k->op = 1; next(p); m->b = k; }
      else m->atom = ident_name(p);
      m->line = line;
      n = m;
    } else if (p->tok == T_OPTCHAIN) {
      if (!allow_call) { perr(p, "invalid optional chain in new expression"); break; }
      next(p);
      in_chain = 1;
      node *m;
      if (p->tok == '(') { m = mk(p, N_CALL); m->a = n; m->b = parse_args(p); }
      else if (p->tok == '[') { next(p); m = mk(p, N_INDEX); m->a = n; m->b = parse_expr(p, 0); expect(p, ']'); }
      else if (p->tok == T_PRIVATE) { m = mk(p, N_INDEX); m->a = n; node *k = mk(p, N_IDENT); k->atom = p->tatom; k->op = 1; next(p); m->b = k; }
      else { m = mk(p, N_MEMBER); m->a = n; m->atom = ident_name(p); }
      m->fl |= NF_OPTIONAL;
      m->line = line;
      n = m;
    } else if (p->tok == '[') {
      next(p);
      node *m = mk(p, N_INDEX);
      m->a = n;
      m->b = parse_expr(p, 0);
      expect(p, ']');
      m->line = line;
      n = m;
    } else if (p->tok == '(' && allow_call) {
      node *c = mk(p, N_CALL);
      c->a = n;
      c->b = parse_args(p);
      c->line = line;
      n = c;
    } else if (p->tok == T_TEMPLATE) {
      if (in_chain) { perr(p, "tagged template in optional chain"); break; }
      n = parse_template(p, n);
    } else break;
  }
  if (in_chain) {
    node *c = mk(p, N_OPTCHAIN);
    c->a = n;
    c->line = n->line;
    n = c;
  }
  return n;
}

static node *parse_postfix(parser *p) {
  node *n = parse_lhs(p, 1);
  if ((p->tok == T_INC || p->tok == T_DEC) && !p->nl_before) {
    if (n->k != N_IDENT && n->k != N_MEMBER && n->k != N_INDEX) { perr(p, "invalid left-hand side in postfix operation"); return n; }
    node *u = mk(p, N_UPDATE);
    u->op = p->tok; u->a = n;
    next(p);
    return u;
  }
  return n;
}

static node *parse_unary(parser *p) {
  int t = p->tok;
  if (++p->depth > MAX_DEPTH) { perr(p, "expression nested too deeply"); return mk(p, N_NULL); }
  node *n;
  if (t == '!' || t == '~' || t == '+' || t == '-' || is_kw(p, K_TYPEOF) || is_kw(p, K_VOID) || is_kw(p, K_DELETE)) {
    n = mk(p, N_UNARY);
    n->op = t == T_IDENT ? (is_kw(p, K_TYPEOF) ? 't' : is_kw(p, K_VOID) ? 'v' : 'd') : t;
    next(p);
    n->a = parse_unary(p);
    if (n->op == 'd' && n->a->k == N_IDENT && p->fn && p->fn->strict) perr(p, "delete of an unqualified identifier in strict mode");
  } else if (t == T_INC || t == T_DEC) {
    n = mk(p, N_UPDATE);
    n->op = t; n->fl |= NF_PREFIX;
    next(p);
    n->a = parse_unary(p);
    if (n->a->k != N_IDENT && n->a->k != N_MEMBER && n->a->k != N_INDEX) perr(p, "invalid left-hand side in prefix operation");
  } else if (is_kw(p, K_AWAIT) && p->in_async) {
    n = mk(p, N_AWAIT);
    next(p);
    n->a = parse_unary(p);
  } else {
    n = parse_postfix(p);
  }
  if (p->tok == T_EXP) {
    if ((n->k == N_UNARY || n->k == N_AWAIT) && !(n->fl & NF_PAREN)) { perr(p, "unparenthesized unary expression before '**'"); p->depth--; return n; }
    node *b = mk(p, N_BINARY);
    b->op = T_EXP; b->a = n;
    b->line = n->line;
    next(p);
    b->b = parse_unary(p); /* right associative */
    n = b;
  }
  p->depth--;
  return n;
}

static int binprec(parser *p, int no_in, int *op) {
  int t = p->tok;
  *op = t;
  switch (t) {
  case T_NULLISH: return 1;
  case T_LOR: return 2;
  case T_LAND: return 3;
  case '|': return 4;
  case '^': return 5;
  case '&': return 6;
  case T_EQ2: case T_NE: case T_EQ3: case T_NE2: return 7;
  case '<': case '>': case T_LE: case T_GE: return 8;
  case T_SHL: case T_SAR: case T_SHR: return 9;
  case '+': case '-': return 10;
  case '*': case '/': case '%': return 11;
  case T_IDENT:
    if (p->tesc) return 0;
    if (p->tatom == KW[K_INSTANCEOF]) { *op = 'i'; return 8; }
    if (p->tatom == KW[K_IN] && !no_in) { *op = 'n'; return 8; }
    return 0;
  }
  return 0;
}

static node *parse_binary(parser *p, int minprec, int no_in) {
  node *l = parse_unary(p);
  for (;;) {
    int op, prec = binprec(p, no_in, &op);
    if (!prec || prec < minprec) break;
    int line = p->tline;
    next(p);
    node *r = parse_binary(p, prec + 1, no_in);
    node *b = mk(p, (op == T_LAND || op == T_LOR || op == T_NULLISH) ? N_LOGICAL : N_BINARY);
    b->op = op; b->a = l; b->b = r; b->line = line;
    l = b;
  }
  return l;
}

static node *parse_cond(parser *p, int no_in) {
  node *c = parse_binary(p, 1, no_in);
  if (p->tok == '?') {
    node *n = mk(p, N_COND);
    n->line = c->line;
    next(p);
    n->a = c;
    n->b = parse_assign(p, 0);
    expect(p, ':');
    n->c = parse_assign(p, no_in);
    return n;
  }
  return c;
}

static int is_assign_op(int t) {
  return t == '=' || t == T_ADD_EQ || t == T_SUB_EQ || t == T_MUL_EQ || t == T_DIV_EQ || t == T_MOD_EQ ||
         t == T_EXP_EQ || t == T_SHL_EQ || t == T_SAR_EQ || t == T_SHR_EQ || t == T_AND_EQ || t == T_OR_EQ ||
         t == T_XOR_EQ || t == T_LAND_EQ || t == T_LOR_EQ || t == T_NULL_EQ;
}

static node *parse_yield(parser *p) {
  node *n = mk(p, N_YIELD);
  next(p);
  if (p->tok == '*' && !p->nl_before) { next(p); n->fl |= NF_DELEGATE; n->a = parse_assign(p, 0); return n; }
  if (p->nl_before || p->tok == ')' || p->tok == ']' || p->tok == '}' || p->tok == ',' || p->tok == ';' ||
      p->tok == ':' || p->tok == T_EOF || (p->tok == T_IDENT && p->tatom == KW[K_IN])) return n;
  n->a = parse_assign(p, 0);
  return n;
}

static node *parse_assign(parser *p, int no_in) {
  if (p->in_gen && is_kw(p, K_YIELD)) return parse_yield(p);
  node *l = parse_cond(p, no_in);
  if (is_assign_op(p->tok)) {
    int op = p->tok, line = p->tline;
    node *target = l;
    if (op == '=' && (l->k == N_ARRAY || l->k == N_OBJECT) && !(l->fl & NF_PAREN)) target = to_pattern(p, l, 0);
    else if (l->k != N_IDENT && l->k != N_MEMBER && l->k != N_INDEX) { perr(p, "invalid assignment target"); return l; }
    next(p);
    node *n = mk(p, N_ASSIGN);
    n->op = op; n->a = target; n->line = line;
    n->b = parse_assign(p, no_in);
    /* name anonymous functions after the variable: f = function() {} */
    if (target->k == N_IDENT && n->b->k == N_FUNC && n->b->fn && !n->b->fn->name && op == '=') n->b->fn->name = target->atom;
    if (target->k == N_IDENT && n->b->k == N_CLASS && !n->b->atom && op == '=') n->b->raw = ATOM_STR(target->atom);
    return n;
  }
  return l;
}

static node *parse_expr(parser *p, int no_in) {
  node *e = parse_assign(p, no_in);
  if (p->tok != ',') return e;
  node *s = mk(p, N_SEQ);
  s->line = e->line;
  node *h = NULL, *t = NULL;
  append(&h, &t, e);
  while (accept(p, ',')) append(&h, &t, parse_assign(p, no_in));
  s->a = h;
  return s;
}

/* ---- patterns ---- */

/* Turn an expression parsed with the cover grammar into a pattern. */
static node *to_pattern(parser *p, node *n, int binding) {
  switch (n->k) {
  case N_IDENT:
    if (n->op == 1) { perr(p, "invalid destructuring target"); return n; }
    return n;
  case N_MEMBER: case N_INDEX:
    if (binding) perr(p, "invalid destructuring target");
    return n;
  case N_ASSIGN:
    if (n->op != '=') { perr(p, "invalid destructuring target"); return n; }
    { node *d = mk(p, N_DEFAULT); d->line = n->line; d->a = to_pattern(p, n->a, binding); d->b = n->b;
      if (d->a->k == N_IDENT && d->b->k == N_FUNC && d->b->fn && !d->b->fn->name) d->b->fn->name = d->a->atom;
      return d; }
  case N_DEFAULT:
    n->a = to_pattern(p, n->a, binding);
    return n;
  case N_ARRPAT: case N_OBJPAT: return n;
  case N_ARRAY: {
    node *r = mk(p, N_ARRPAT);
    r->line = n->line;
    node *h = NULL, *t = NULL;
    for (node *e = n->a; e; ) {
      node *nx = e->next;
      e->next = NULL;
      node *q;
      if (e->k == N_HOLE) q = e;
      else if (e->k == N_SPREAD) {
        if (nx) { perr(p, "rest element must be last"); return r; }
        q = mk(p, N_REST); q->a = to_pattern(p, e->a, binding);
      } else q = to_pattern(p, e, binding);
      append(&h, &t, q);
      e = nx;
    }
    r->a = h;
    return r;
  }
  case N_OBJECT: {
    node *r = mk(p, N_OBJPAT);
    r->line = n->line;
    node *h = NULL, *t = NULL;
    for (node *pr = n->a; pr; ) {
      node *nx = pr->next;
      pr->next = NULL;
      if (pr->op == PK_SPREAD) {
        if (nx) { perr(p, "rest element must be last"); return r; }
        node *q = mk(p, N_REST); q->a = to_pattern(p, pr->b, binding);
        append(&h, &t, q);
      } else if (pr->op == PK_INIT || pr->op == PK_SHORTHAND || pr->op == PK_PROTO) {
        pr->op = PK_INIT;
        pr->b = to_pattern(p, pr->b, binding);
        pr->fl &= ~NF_COVERINIT;
        append(&h, &t, pr);
      } else { perr(p, "invalid destructuring target"); return r; }
      pr = nx;
    }
    r->a = h;
    return r;
  }
  case N_PAREN: return to_pattern(p, n->a, binding);
  default:
    perr(p, "invalid destructuring target");
    return n;
  }
}

static void declare_pattern(parser *p, node *pat, int kind) {
  switch (pat->k) {
  case N_IDENT:
    if (kind != VK_VAR && kind != VK_PARAM && (pat->atom == KW[K_LET])) { perr(p, "let is disallowed as a lexically bound name"); return; }
    declare(p, pat->atom, kind, pat->pos);
    break;
  case N_DEFAULT: declare_pattern(p, pat->a, kind); break;
  case N_REST: declare_pattern(p, pat->a, kind); break;
  case N_ARRPAT: for (node *e = pat->a; e; e = e->next) if (e->k != N_HOLE) declare_pattern(p, e, kind); break;
  case N_OBJPAT: for (node *e = pat->a; e; e = e->next) declare_pattern(p, e->k == N_REST ? e : e->b, kind); break;
  default: perr(p, "invalid binding pattern");
  }
}

/* identifier or destructuring pattern, with an optional default when kind is 0 */
static node *parse_binding_target(parser *p, int kind) {
  node *n;
  if (p->tok == '[' || p->tok == '{') {
    node *e = p->tok == '[' ? parse_array(p) : parse_object(p);
    n = to_pattern(p, e, 1);
  } else {
    n = mk(p, N_IDENT);
    n->atom = binding_ident(p);
  }
  if (kind) declare_pattern(p, n, kind);
  return n;
}

/* ---- functions and classes ---- */

static int has_use_strict(parser *p, node *body) {
  for (node *s = body; s; s = s->next) {
    if (s->k != N_EXPR || s->a->k != N_STR) return 0;
    if (s->a->atom == KW[K_USESTRICT] && !(s->a->fl & NF_PAREN)) return 1;
  }
  return 0;
}

static node *parse_function(parser *p, int flags, int is_decl, int is_expr_stmt) {
  node *f = mk(p, is_decl ? N_FUNCDECL : N_FUNC);
  funcinfo *fi = pmalloc(p, sizeof(funcinfo));
  f->fn = fi;
  fi->src_start = (int)p->tstart;
  fi->line = p->tline;
  fi->parent = p->fn;
  fi->strict = p->fn ? p->fn->strict : 0;
  if (!(flags & FI_METHOD)) {
    next(p); /* function */
    if (p->tok == '*') { flags |= FI_GEN; next(p); }
    if (p->tok == T_IDENT) {
      if (is_decl) fi->name = binding_ident(p);
      else {
        /* the name of a function expression is bound inside it; yield/await rules follow the function itself */
        int og = p->in_gen, oa = p->in_async;
        p->in_gen = (flags & FI_GEN) != 0; p->in_async = (flags & FI_ASYNC) != 0;
        fi->name = binding_ident(p);
        p->in_gen = og; p->in_async = oa;
      }
    } else if (is_decl) { perr(p, "function statement requires a name"); return f; }
  }
  (void)is_expr_stmt;
  fi->flags = flags;
  if (is_decl && fi->name) {
    var *v = declare(p, fi->name, VK_FUNC, f->pos);
    if (v) v->fdecl = f;
    /* sloppy mode (web compatibility): a function declared in a block is also
     * a var of the enclosing function, unless a lexical name is in the way */
    if (v && p->sc->kind != SC_FUNC && p->sc->kind != SC_SCRIPT && !(p->fn && p->fn->strict)) {
      int clash = 0;
      scope *t = p->sc->parent;
      for (; t; t = t->parent) {
        var *w = find_in(t, fi->name);
        if (w && w->kind != VK_VAR && w->kind != VK_FUNC && w->kind != VK_PARAM && w->kind != VK_HIDDEN) { clash = 1; break; }
        if (t->kind == SC_FUNC || t->kind == SC_SCRIPT) break;
      }
      if (!clash && t) {
        var *fv = find_in(t, fi->name);
        if (!fv) fv = add_var(p, t, fi->name, VK_VAR, f->pos);
        if (fv->kind == VK_VAR || fv->kind == VK_FUNC || fv->kind == VK_PARAM) v->annexb = fv;
      }
    }
  }
  funcinfo *ofn = p->fn; scope *osc = p->sc;
  int og = p->in_gen, oa = p->in_async;
  p->fn = fi;
  fi->sc = push_scope(p, SC_FUNC);
  fi->sc->fn = fi;
  p->in_gen = (flags & FI_GEN) != 0;
  p->in_async = (flags & FI_ASYNC) != 0;
  if (!is_decl && fi->name && !(flags & FI_METHOD)) {
    /* the expression's own name, visible inside, below the parameters */
    var *v = add_var(p, fi->sc, fi->name, VK_CLASSNAME, f->pos);
    v->kind = VK_HIDDEN; /* marked: function self-name */
    v->fdecl = f;
  }
  expect(p, '(');
  node *h = NULL, *t = NULL;
  int simple = 1, len = 0, seen_default = 0;
  while (p->tok != ')' && p->tok != T_EOF) {
    node *pat;
    if (p->tok == T_ELLIPSIS) {
      next(p);
      pat = mk(p, N_REST);
      pat->a = parse_binding_target(p, 0);
      simple = 0; seen_default = 1;
    } else {
      pat = parse_binding_target(p, 0);
      if (p->tok == '=') {
        next(p);
        node *d = mk(p, N_DEFAULT);
        d->a = pat;
        d->b = parse_assign(p, 0);
        pat = d;
        seen_default = 1;
      }
    }
    if (pat->k != N_IDENT) simple = 0;
    if (!seen_default) len++;
    declare_pattern(p, pat, VK_PARAM);
    append(&h, &t, pat);
    fi->nparams++;
    if (pat->k == N_REST) break;
    if (p->tok != ')') expect(p, ',');
  }
  expect(p, ')');
  fi->params = h;
  fi->length = len;
  fi->simple_params = simple;
  if ((flags & FI_GETTER) && fi->nparams) perr(p, "getter must not have parameters");
  if ((flags & FI_SETTER) && fi->nparams != 1) perr(p, "setter must have exactly one parameter");
  expect(p, '{');
  fi->body = parse_stmt_list(p, '}', 0);
  if (has_use_strict(p, fi->body)) fi->strict = 1;
  fi->src_end = (int)p->tend;
  expect(p, '}');
  p->fn = ofn; p->sc = osc; p->in_gen = og; p->in_async = oa;
  return f;
}

static node *parse_class(parser *p, int is_decl) {
  node *c = mk(p, is_decl ? N_CLASSDECL : N_CLASS);
  int start = (int)p->tstart, line = p->tline;
  next(p); /* class */
  if (p->tok == T_IDENT && !is_kw(p, K_EXTENDS)) {
    c->atom = binding_ident(p);
    if (is_decl) declare(p, c->atom, VK_CLASS, c->pos);
  } else if (is_decl) { perr(p, "class statement requires a name"); return c; }
  c->sc = push_scope(p, SC_CLASS);
  if (c->atom) add_var(p, c->sc, c->atom, VK_CLASSNAME, c->pos);
  if (accept_kw(p, K_EXTENDS)) c->a = parse_lhs(p, 1);
  expect(p, '{');
  node *h = NULL, *t = NULL;
  node *fh = NULL, *ft = NULL; /* instance fields */
  funcinfo *ctor = NULL;
  while (p->tok != '}' && p->tok != T_EOF) {
    if (accept(p, ';')) continue;
    node *m = mk(p, N_PROP);
    int is_static = 0, is_async = 0, is_gen = 0, acc = 0;
    if (is_kw(p, K_STATIC)) {
      parser ps = *p;
      next(p);
      if (p->tok == '(' || p->tok == '=' || p->tok == ';' || p->tok == '}') RESTORE(ps);
      else is_static = 1;
      if (is_static && p->tok == '{') {
        /* static initialization block: a method run once with this = the class */
        m->op = PK_FIELD; m->fl |= NF_STATIC;
        node *f = mk(p, N_FUNC);
        funcinfo *fi = pmalloc(p, sizeof(funcinfo));
        fi->flags = FI_METHOD | FI_STATICINIT; fi->parent = p->fn; fi->strict = 1;
        fi->src_start = (int)p->tstart; fi->line = p->tline;
        f->fn = fi;
        funcinfo *ofn = p->fn; scope *osc = p->sc; int og = p->in_gen, oa = p->in_async;
        p->fn = fi; fi->sc = push_scope(p, SC_FUNC); fi->sc->fn = fi; p->in_gen = 0; p->in_async = 0;
        next(p);
        fi->body = parse_stmt_list(p, '}', 0);
        fi->src_end = (int)p->tend;
        expect(p, '}');
        p->fn = ofn; p->sc = osc; p->in_gen = og; p->in_async = oa;
        m->b = f; m->a = NULL; m->d = f; /* d marks a static block */
        append(&h, &t, m);
        continue;
      }
    }
    if (is_kw(p, K_ASYNC)) {
      parser ps = *p;
      next(p);
      if (p->tok == '(' || p->tok == '=' || p->tok == ';' || p->tok == '}' || p->nl_before) RESTORE(ps);
      else is_async = 1;
    }
    if (p->tok == '*') { next(p); is_gen = 1; }
    if (!is_async && !is_gen && (is_kw(p, K_GET) || is_kw(p, K_SET))) {
      int which = is_kw(p, K_GET) ? PK_GET : PK_SET;
      parser ps = *p;
      next(p);
      if (p->tok == '(' || p->tok == '=' || p->tok == ';' || p->tok == '}') RESTORE(ps);
      else acc = which;
    }
    jatom keyname = (p->tok == T_IDENT || p->tok == T_STR || p->tok == T_PRIVATE) ? p->tatom : NULL;
    int is_ctor_key = p->tok == T_IDENT && p->tatom == KW[K_CONSTRUCTOR] && !is_static;
    if (p->tok == T_STR && p->tatom == KW[K_CONSTRUCTOR] && !is_static) is_ctor_key = 1;
    m->a = parse_property_key(p, m);
    if (m->a->k == N_IDENT && m->a->op == 1) {
      /* a private name: a hidden constant in the class scope holds its symbol */
      var *pv = find_in(c->sc, m->a->atom);
      if (!pv) add_var(p, c->sc, m->a->atom, VK_CONST, m->a->pos);
      else if (!acc) { perr(p, "duplicate private name"); break; }
    }
    if (is_static) m->fl |= NF_STATIC;
    if (p->tok == '(') {
      if (is_ctor_key && !acc && !is_gen && !is_async) {
        if (ctor) { perr(p, "a class may only have one constructor"); break; }
        node *f = parse_function(p, FI_METHOD | FI_CTOR | (c->a ? FI_DERIVED : 0), 0, 0);
        ctor = f->fn;
        ctor->name = c->atom;
        ctor->strict = 1;
        continue;
      }
      m->op = acc ? acc : PK_METHOD;
      int ostrict = p->fn ? p->fn->strict : 0;
      node *f = parse_method(p, (acc == PK_GET ? FI_GETTER : acc == PK_SET ? FI_SETTER : 0) | (is_async ? FI_ASYNC : 0) | (is_gen ? FI_GEN : 0), keyname);
      f->fn->strict = 1;
      (void)ostrict;
      m->b = f;
      append(&h, &t, m);
    } else {
      /* field: name = value; */
      if (acc || is_gen || is_async) { perr(p, "unexpected %s in class body", tokname(p)); break; }
      m->op = PK_FIELD;
      if (p->tok == '=') {
        next(p);
        /* the initializer runs as part of a method: give it a function of its own */
        node *f = mk(p, N_FUNC);
        funcinfo *fi = pmalloc(p, sizeof(funcinfo));
        fi->flags = FI_METHOD | FI_FIELDINIT | FI_EXPRBODY; fi->parent = p->fn; fi->strict = 1;
        fi->src_start = (int)p->tstart; fi->line = p->tline;
        f->fn = fi;
        funcinfo *ofn = p->fn; scope *osc = p->sc; int og = p->in_gen, oa = p->in_async;
        p->fn = fi; fi->sc = push_scope(p, SC_FUNC); fi->sc->fn = fi; p->in_gen = 0; p->in_async = 0;
        node *e = parse_assign(p, 0);
        if (e->k == N_FUNC && e->fn && !e->fn->name && keyname) e->fn->name = keyname;
        node *r = mk(p, N_RETURN); r->a = e;
        fi->body = r;
        fi->src_end = (int)p->prev_end;
        p->fn = ofn; p->sc = osc; p->in_gen = og; p->in_async = oa;
        m->b = f;
      }
      semicolon(p);
      if (is_static) append(&h, &t, m);
      else append(&fh, &ft, m);
    }
  }
  if (!p->failed && p->tok != '}') perr(p, "unexpected %s in class body", tokname(p));
  int end = (int)p->tend;
  expect(p, '}');
  if (!ctor) {
    ctor = pmalloc(p, sizeof(funcinfo));
    ctor->flags = FI_METHOD | FI_CTOR | FI_DEFAULTCTOR | (c->a ? FI_DERIVED : 0);
    ctor->name = c->atom;
    ctor->parent = p->fn;
    ctor->strict = 1;
    ctor->line = line;
    funcinfo *ofn = p->fn;
    p->fn = ctor;
    ctor->sc = push_scope(p, SC_FUNC);
    ctor->sc->fn = ctor;
    pop_scope(p);
    p->fn = ofn;
  }
  ctor->src_start = start;
  ctor->src_end = end;
  ctor->fields = fh;
  c->fn = ctor;
  c->b = h;
  pop_scope(p);
  return c;
}

/* ---- statements ---- */

static node *parse_var(parser *p, int kind, int no_in, int in_for) {
  node *v = mk(p, N_VAR);
  v->op = kind;
  node *h = NULL, *t = NULL;
  do {
    node *d = mk(p, N_DECL);
    d->a = parse_binding_target(p, kind);
    if (p->tok == '=') {
      next(p);
      d->b = parse_assign(p, no_in);
      if (d->a->k == N_IDENT && d->b->k == N_FUNC && d->b->fn && !d->b->fn->name) d->b->fn->name = d->a->atom;
      if (d->a->k == N_IDENT && d->b->k == N_CLASS && !d->b->atom) d->b->raw = ATOM_STR(d->a->atom);
    } else if (!in_for) {
      if (kind == VK_CONST) perr(p, "missing initializer in const declaration");
      else if (d->a->k != N_IDENT) perr(p, "missing initializer in destructuring declaration");
    }
    append(&h, &t, d);
  } while (accept(p, ','));
  v->a = h;
  return v;
}

static int is_let_decl(parser *p) {
  if (!is_kw(p, K_LET)) return 0;
  /* let followed by an identifier, [ or { starts a declaration */
  parser ps = *p;
  next(p);
  int r = p->tok == '[' || p->tok == '{' || (p->tok == T_IDENT && !(p->tatom == KW[K_IN] || p->tatom == KW[K_INSTANCEOF] || (p->tatom == KW[K_OF] && 0)));
  RESTORE(ps);
  return r;
}

static node *parse_block(parser *p) {
  node *b = mk(p, N_BLOCK);
  expect(p, '{');
  b->sc = push_scope(p, SC_BLOCK);
  b->a = parse_stmt_list(p, '}', 0);
  pop_scope(p);
  expect(p, '}');
  return b;
}

static node *parse_for(parser *p) {
  int line = p->tline;
  next(p);
  int is_await = 0;
  if (is_kw(p, K_AWAIT)) { if (!p->in_async) { perr(p, "for await is only valid in async functions"); return mk(p, N_EMPTY); } next(p); is_await = 1; }
  expect(p, '(');
  scope *sc = push_scope(p, SC_FOR);
  node *init = NULL;
  int decl_kind = 0;
  if (p->tok == ';') { }
  else if (is_kw(p, K_VAR)) { next(p); init = parse_var(p, VK_VAR, 1, 1); decl_kind = VK_VAR; }
  else if (is_kw(p, K_CONST)) { next(p); init = parse_var(p, VK_CONST, 1, 1); decl_kind = VK_CONST; }
  else if (is_let_decl(p)) { next(p); init = parse_var(p, VK_LET, 1, 1); decl_kind = VK_LET; }
  else init = parse_expr(p, 1);
  node *n;
  if ((is_kw(p, K_OF) && !(init && init->k == N_IDENT && init->atom == KW[K_ASYNC] && !decl_kind)) || is_kw(p, K_IN)) {
    int of = is_kw(p, K_OF);
    next(p);
    n = mk(p, of ? N_FOROF : N_FORIN);
    if (is_await) { if (!of) perr(p, "for await requires of"); n->fl |= NF_AWAIT; }
    if (decl_kind) {
      if (init->a->next) perr(p, "only one variable may be declared in a for-%s loop", of ? "of" : "in");
      if (init->a->b) perr(p, "for-%s loop variable may not have an initializer", of ? "of" : "in");
      n->a = init;
    } else {
      if (init->k == N_ARRAY || init->k == N_OBJECT) init = to_pattern(p, init, 0);
      else if (init->k != N_IDENT && init->k != N_MEMBER && init->k != N_INDEX) perr(p, "invalid left-hand side in for loop");
      n->a = init;
    }
    n->b = of ? parse_assign(p, 0) : parse_expr(p, 0);
    expect(p, ')');
  } else {
    if (is_await) perr(p, "for await requires of");
    if (decl_kind == VK_CONST || (init && init->k == N_VAR && decl_kind)) {
      for (node *d = init->a; d; d = d->next)
        if (!d->b && (decl_kind == VK_CONST || d->a->k != N_IDENT)) perr(p, "missing initializer in declaration");
    }
    n = mk(p, N_FOR);
    n->a = init;
    expect(p, ';');
    if (p->tok != ';') n->b = parse_expr(p, 0);
    expect(p, ';');
    if (p->tok != ')') n->c = parse_expr(p, 0);
    expect(p, ')');
  }
  n->line = line;
  n->d = parse_statement(p);
  n->sc = sc;
  pop_scope(p);
  return n;
}

static node *parse_statement(parser *p) {
  if (++p->depth > MAX_DEPTH) { perr(p, "statements nested too deeply"); return mk(p, N_EMPTY); }
  node *n = NULL;
  int line = p->tline;
  if (p->tok == '{') n = parse_block(p);
  else if (p->tok == ';') { n = mk(p, N_EMPTY); next(p); }
  else if (p->tok == T_IDENT && !p->tesc) {
    jatom a = p->tatom;
    if (a == KW[K_VAR]) { next(p); n = parse_var(p, VK_VAR, 0, 0); semicolon(p); }
    else if (a == KW[K_CONST]) { next(p); n = parse_var(p, VK_CONST, 0, 0); semicolon(p); }
    else if (is_let_decl(p)) { next(p); n = parse_var(p, VK_LET, 0, 0); semicolon(p); }
    else if (a == KW[K_FUNCTION]) n = parse_function(p, 0, 1, 0);
    else if (a == KW[K_ASYNC]) {
      parser ps = *p;
      next(p);
      if (is_kw(p, K_FUNCTION) && !p->nl_before) { int sp = (int)ps.tstart; n = parse_function(p, FI_ASYNC, 1, 0); if (n->fn) n->fn->src_start = sp; }
      else { RESTORE(ps); n = mk(p, N_EXPR); n->a = parse_expr(p, 0); semicolon(p); }
    }
    else if (a == KW[K_CLASS]) n = parse_class(p, 1);
    else if (a == KW[K_IF]) {
      n = mk(p, N_IF); next(p);
      expect(p, '('); n->a = parse_expr(p, 0); expect(p, ')');
      n->b = parse_statement(p);
      if (accept_kw(p, K_ELSE)) n->c = parse_statement(p);
    }
    else if (a == KW[K_FOR]) n = parse_for(p);
    else if (a == KW[K_WHILE]) {
      n = mk(p, N_WHILE); next(p);
      expect(p, '('); n->a = parse_expr(p, 0); expect(p, ')');
      n->b = parse_statement(p);
    }
    else if (a == KW[K_DO]) {
      n = mk(p, N_DOWHILE); next(p);
      n->b = parse_statement(p);
      if (!accept_kw(p, K_WHILE)) perr(p, "expected while after do body");
      expect(p, '('); n->a = parse_expr(p, 0); expect(p, ')');
      accept(p, ';');
    }
    else if (a == KW[K_RETURN]) {
      if (!p->in_func) perr(p, "illegal return statement");
      n = mk(p, N_RETURN); next(p);
      if (p->tok != ';' && p->tok != '}' && p->tok != T_EOF && !p->nl_before) n->a = parse_expr(p, 0);
      semicolon(p);
    }
    else if (a == KW[K_BREAK] || a == KW[K_CONTINUE]) {
      n = mk(p, a == KW[K_BREAK] ? N_BREAK : N_CONTINUE); next(p);
      if (p->tok == T_IDENT && !p->nl_before && !is_reserved(p->tatom)) { n->atom = p->tatom; next(p); }
      semicolon(p);
    }
    else if (a == KW[K_THROW]) {
      n = mk(p, N_THROW); next(p);
      if (p->nl_before) perr(p, "illegal newline after throw");
      n->a = parse_expr(p, 0);
      semicolon(p);
    }
    else if (a == KW[K_TRY]) {
      n = mk(p, N_TRY); next(p);
      n->a = parse_block(p);
      if (accept_kw(p, K_CATCH)) {
        node *cc = mk(p, N_BLOCK);
        cc->sc = push_scope(p, SC_CATCH);
        if (accept(p, '(')) { cc->b = parse_binding_target(p, VK_CATCH); expect(p, ')'); }
        cc->a = parse_block(p);
        pop_scope(p);
        n->b = cc;
      }
      if (accept_kw(p, K_FINALLY)) n->c = parse_block(p);
      if (!n->b && !n->c) perr(p, "missing catch or finally after try");
    }
    else if (a == KW[K_SWITCH]) {
      n = mk(p, N_SWITCH); next(p);
      expect(p, '('); n->a = parse_expr(p, 0); expect(p, ')');
      expect(p, '{');
      n->sc = push_scope(p, SC_SWITCH);
      node *h = NULL, *t = NULL; int seen_default = 0;
      while (p->tok != '}' && p->tok != T_EOF) {
        node *c = mk(p, N_CASE);
        if (accept_kw(p, K_CASE)) c->a = parse_expr(p, 0);
        else if (accept_kw(p, K_DEFAULT)) { if (seen_default++) perr(p, "more than one default clause in switch"); }
        else { perr(p, "unexpected %s in switch", tokname(p)); break; }
        expect(p, ':');
        node *sh = NULL, *st = NULL;
        while (p->tok != '}' && p->tok != T_EOF && !is_kw(p, K_CASE) && !is_kw(p, K_DEFAULT)) append(&sh, &st, parse_statement(p));
        c->b = sh;
        append(&h, &t, c);
      }
      pop_scope(p);
      expect(p, '}');
      n->b = h;
    }
    else if (a == KW[K_DEBUGGER]) { n = mk(p, N_DEBUGGER); next(p); semicolon(p); }
    else if (a == KW[K_WITH]) { perr(p, "with statements are not supported"); n = mk(p, N_EMPTY); }
    else if (a == KW[K_IMPORT] || a == KW[K_EXPORT]) {
      parser ps = *p;
      next(p);
      if (a == KW[K_IMPORT] && (p->tok == '(' || p->tok == '.')) { RESTORE(ps); n = mk(p, N_EXPR); n->a = parse_expr(p, 0); semicolon(p); }
      else { perr(p, "modules (import and export) are not supported"); n = mk(p, N_EMPTY); }
    }
    else {
      /* label? */
      parser ps = *p;
      next(p);
      if (p->tok == ':' && !is_reserved(a)) {
        next(p);
        n = mk(p, N_LABEL);
        n->atom = a;
        n->a = parse_statement(p);
      } else {
        RESTORE(ps);
        n = mk(p, N_EXPR);
        n->a = parse_expr(p, 0);
        semicolon(p);
      }
    }
  } else {
    n = mk(p, N_EXPR);
    n->a = parse_expr(p, 0);
    semicolon(p);
  }
  if (n) n->line = line;
  p->depth--;
  return n;
}

static node *parse_stmt_list(parser *p, int end_tok, int top) {
  node *h = NULL, *t = NULL;
  int ostrict = p->fn ? p->fn->strict : 0;
  int prologue = 1;
  int oin = p->in_func;
  if (!top) p->in_func = 1;
  while (p->tok != end_tok && p->tok != T_EOF) {
    node *s = parse_statement(p);
    if (prologue) {
      if (s->k == N_EXPR && s->a->k == N_STR && !(s->a->fl & NF_PAREN)) {
        if (s->a->atom == KW[K_USESTRICT] && p->fn) p->fn->strict = 1;
      } else prologue = 0;
    }
    append(&h, &t, s);
  }
  p->in_func = oin;
  (void)ostrict;
  return h;
}

node *parse_script(parser *p) {
  for (int i = 0; i < K__COUNT; i++) KW[i] = atom_cstr(p->rt, kw_names[i]);
  funcinfo *fi = pmalloc(p, sizeof(funcinfo));
  fi->flags = FI_TOP;
  fi->src_start = 0;
  fi->src_end = (int)p->len;
  fi->line = 1;
  p->fn = fi;
  p->line = 1;
  fi->sc = push_scope(p, SC_SCRIPT);
  fi->sc->fn = fi;
  next(p);
  fi->body = parse_stmt_list(p, T_EOF, 1);
  node *f = mk(p, N_FUNC);
  f->fn = fi;
  return f;
}
