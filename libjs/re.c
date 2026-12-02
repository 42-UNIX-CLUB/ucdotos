// SPDX-License-Identifier: GPL-2.0-or-later
/* Regular expressions: a compiler from pattern to a small program, and a
 * backtracking matcher that keeps its choice points on an explicit stack
 * (no C recursion, except one level per nested lookaround).
 *
 * Syntax: alternation, groups (capturing, non-capturing, named), greedy and
 * lazy quantifiers including {n,m}, classes with ranges and \d\w\s, anchors,
 * \b \B, backreferences (\1, \k<name>), lookahead and lookbehind, escapes
 * \n \r \t \v \f \0 \xHH \uHHHH \u{H} \cX. Flags: g i m s y u (u treats a
 * surrogate pair as one character in . and classes). */
#include "jsi.h"
#include <stdlib.h>
#include <stdio.h>

uint32_t js_upper_cp(uint32_t c);
uint32_t js_lower_cp(uint32_t c);

enum {
  R_CHAR, R_ANY, R_ANYNL, R_CLASS, R_SPLIT, R_JMP, R_SAVE, R_RESET, R_BOL, R_EOL, R_WORDB, R_NWORDB,
  R_BACKREF, R_LOOK, R_ACCEPT, R_MARK, R_CHK, R_MATCH
};

typedef struct { uint32_t lo, hi; } rrange;
typedef struct { rrange *r; int n, cap; int neg; } rclass;

typedef struct reprog {
  int32_t *code; int ncode;
  rclass *cls; int ncls;
  int ngroups;          /* including group 0 */
  int nregs;            /* loop marks */
  char **names;         /* group names, NULL where unnamed */
  int icase, multiline, dotall, unicode, global, sticky;
  int first_char;       /* literal first character, or -1 */
} reprog;

typedef struct { int32_t *c; int n, cap; } frag;

typedef struct {
  const uint16_t *s; uint32_t n, i;
  reprog *p;
  int group;            /* next capture number */
  int err; char *errbuf; size_t errsz;
  int total_groups;
  char **names;
} rparse;

static void fput(frag *f, int32_t v) {
  if (f->n == f->cap) { f->cap = f->cap ? f->cap * 2 : 16; f->c = realloc(f->c, f->cap * sizeof(int32_t)); }
  f->c[f->n++] = v;
}
static void fcat(frag *a, const frag *b) { for (int i = 0; i < b->n; i++) fput(a, b->c[i]); }
static void ffree(frag *f) { free(f->c); f->c = NULL; f->n = f->cap = 0; }

static int rerr(rparse *p, const char *m) {
  if (!p->err) { p->err = 1; snprintf(p->errbuf, p->errsz, "Invalid regular expression: %s", m); }
  return -1;
}

static int peek(rparse *p) { return p->i < p->n ? p->s[p->i] : -1; }

static int add_class(rparse *p, rclass *c) {
  reprog *r = p->p;
  r->cls = realloc(r->cls, (r->ncls + 1) * sizeof(rclass));
  r->cls[r->ncls] = *c;
  return r->ncls++;
}
static void cls_add(rclass *c, uint32_t lo, uint32_t hi) {
  if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 8; c->r = realloc(c->r, c->cap * sizeof(rrange)); }
  c->r[c->n].lo = lo; c->r[c->n].hi = hi; c->n++;
}
/* built-in classes as ranges; negated ones as the complement */
static void cls_builtin(rclass *c, int which) {
  int neg = which >= 'A' && which <= 'Z';
  rclass t = {0};
  switch (which | 32) {
  case 'd': cls_add(&t, '0', '9'); break;
  case 'w': cls_add(&t, '0', '9'); cls_add(&t, 'A', 'Z'); cls_add(&t, '_', '_'); cls_add(&t, 'a', 'z'); break;
  case 's':
    cls_add(&t, 9, 13); cls_add(&t, 32, 32); cls_add(&t, 0xa0, 0xa0); cls_add(&t, 0x1680, 0x1680);
    cls_add(&t, 0x2000, 0x200a); cls_add(&t, 0x2028, 0x2029); cls_add(&t, 0x202f, 0x202f); cls_add(&t, 0x205f, 0x205f);
    cls_add(&t, 0x3000, 0x3000); cls_add(&t, 0xfeff, 0xfeff);
    break;
  }
  if (!neg) { for (int i = 0; i < t.n; i++) cls_add(c, t.r[i].lo, t.r[i].hi); }
  else {
    uint32_t lo = 0;
    for (int i = 0; i < t.n; i++) { if (t.r[i].lo > lo) cls_add(c, lo, t.r[i].lo - 1); lo = t.r[i].hi + 1; }
    cls_add(c, lo, 0x10ffff);
  }
  free(t.r);
}

static int hexv(int c) { if (c >= '0' && c <= '9') return c - '0'; c |= 32; if (c >= 'a' && c <= 'f') return c - 'a' + 10; return -1; }

/* read one character, honoring surrogate pairs in unicode mode */
static uint32_t read_char(rparse *p) {
  uint32_t c = p->s[p->i++];
  if (p->p->unicode && c >= 0xd800 && c <= 0xdbff && p->i < p->n && p->s[p->i] >= 0xdc00 && p->s[p->i] <= 0xdfff)
    c = 0x10000 + ((c - 0xd800) << 10) + (p->s[p->i++] - 0xdc00);
  return c;
}

/* an escape after the backslash, as a character; -2 if it is a class escape (stored in *cls), -1 on error */
static int32_t parse_escape_char(rparse *p, int in_class, int *cls) {
  if (p->i >= p->n) return rerr(p, "\\ at end of pattern");
  int c = p->s[p->i++];
  switch (c) {
  case 'd': case 'D': case 'w': case 'W': case 's': case 'S': *cls = c; return -2;
  case 'n': return '\n';
  case 'r': return '\r';
  case 't': return '\t';
  case 'v': return '\v';
  case 'f': return '\f';
  case 'b': if (in_class) return '\b'; break;
  case '0':
    if (!(peek(p) >= '0' && peek(p) <= '9')) return 0;
    if (p->p->unicode) return rerr(p, "invalid decimal escape");
    { int v = 0; p->i--; for (int k = 0; k < 3 && peek(p) >= '0' && peek(p) <= '7'; k++) v = v * 8 + (p->s[p->i++] - '0'); return v; }
  case 'x': {
    int a = hexv(peek(p)), b = p->i + 1 < p->n ? hexv(p->s[p->i + 1]) : -1;
    if (a < 0 || b < 0) { if (p->p->unicode) return rerr(p, "invalid escape"); return 'x'; }
    p->i += 2;
    return a * 16 + b;
  }
  case 'u': {
    if (peek(p) == '{' && p->p->unicode) {
      p->i++;
      uint32_t v = 0; int n = 0;
      while (hexv(peek(p)) >= 0) { v = v * 16 + hexv(p->s[p->i++]); n++; if (v > 0x10ffff) return rerr(p, "invalid Unicode escape"); }
      if (peek(p) != '}' || !n) return rerr(p, "invalid Unicode escape");
      p->i++;
      return v;
    }
    if (p->i + 4 <= p->n) {
      uint32_t v = 0; int ok = 1;
      for (int k = 0; k < 4; k++) { int h = hexv(p->s[p->i + k]); if (h < 0) { ok = 0; break; } v = v * 16 + h; }
      if (ok) {
        p->i += 4;
        if (p->p->unicode && v >= 0xd800 && v <= 0xdbff && p->i + 6 <= p->n && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
          uint32_t w = 0; int ok2 = 1;
          for (int k = 0; k < 4; k++) { int h = hexv(p->s[p->i + 2 + k]); if (h < 0) { ok2 = 0; break; } w = w * 16 + h; }
          if (ok2 && w >= 0xdc00 && w <= 0xdfff) { p->i += 6; return 0x10000 + ((v - 0xd800) << 10) + (w - 0xdc00); }
        }
        return v;
      }
    }
    if (p->p->unicode) return rerr(p, "invalid Unicode escape");
    return 'u';
  }
  case 'c': {
    int l = peek(p);
    if ((l | 32) >= 'a' && (l | 32) <= 'z') { p->i++; return l % 32; }
    if (in_class && ((l >= '0' && l <= '9') || l == '_')) { p->i++; return l % 32; }
    p->i--;
    return '\\';
  }
  default:
    if (c >= '1' && c <= '9' && in_class) {
      if (p->p->unicode) return rerr(p, "invalid class escape");
      int v = c - '0';
      if (c <= '7') { while (peek(p) >= '0' && peek(p) <= '7' && v < 32) v = v * 8 + (p->s[p->i++] - '0'); return v; }
      return c;
    }
    if (p->p->unicode && !(c == '^' || c == '$' || c == '\\' || c == '.' || c == '*' || c == '+' || c == '?' || c == '(' ||
                           c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == '|' || c == '/' || (c == '-' && in_class)))
      return rerr(p, "invalid escape");
    if (c >= 0xd800 && c <= 0xdbff && p->p->unicode && p->i < p->n && p->s[p->i] >= 0xdc00 && p->s[p->i] <= 0xdfff)
      return 0x10000 + ((c - 0xd800) << 10) + (p->s[p->i++] - 0xdc00);
    return c;
  }
  return c;
}

static int parse_class(rparse *p, frag *f) {
  rclass c = {0};
  p->i++; /* [ */
  if (peek(p) == '^') { c.neg = 1; p->i++; }
  for (;;) {
    if (p->i >= p->n) { free(c.r); return rerr(p, "missing ]"); }
    if (peek(p) == ']') { p->i++; break; }
    int32_t lo;
    int bi = 0;
    if (peek(p) == '\\') { p->i++; lo = parse_escape_char(p, 1, &bi); if (lo == -1) { free(c.r); return -1; } }
    else lo = read_char(p);
    if (lo == -2) { cls_builtin(&c, bi); continue; }
    if (peek(p) == '-' && p->i + 1 < p->n && p->s[p->i + 1] != ']') {
      p->i++;
      int32_t hi;
      int bi2 = 0;
      if (peek(p) == '\\') { p->i++; hi = parse_escape_char(p, 1, &bi2); if (hi == -1) { free(c.r); return -1; } }
      else hi = read_char(p);
      if (hi == -2) {
        if (p->p->unicode) { free(c.r); return rerr(p, "invalid character class"); }
        cls_add(&c, lo, lo); cls_add(&c, '-', '-'); cls_builtin(&c, bi2);
        continue;
      }
      if (hi < lo) { free(c.r); return rerr(p, "range out of order in character class"); }
      cls_add(&c, lo, hi);
    } else cls_add(&c, lo, lo);
  }
  fput(f, R_CLASS);
  fput(f, add_class(p, &c));
  return 0;
}

static int parse_alt(rparse *p, frag *out);

static int nullable_frag(const frag *f) {
  /* conservative: a fragment made only of zero-width instructions, or one that can skip everything */
  for (int i = 0; i < f->n; ) {
    switch (f->c[i]) {
    case R_CHAR: case R_ANY: case R_ANYNL: case R_CLASS: return 0;
    case R_SPLIT: return 1;
    case R_SAVE: case R_MARK: case R_CHK: case R_BACKREF: case R_JMP: i += 2; break;
    case R_RESET: i += 3; break;
    case R_LOOK: i += f->c[i + 2] + 3; break;
    default: i += 1;
    }
  }
  return 1;
}

static int parse_atom(rparse *p, frag *f) {
  int c = peek(p);
  switch (c) {
  case '^': p->i++; fput(f, R_BOL); return 1;
  case '$': p->i++; fput(f, R_EOL); return 1;
  case '.': p->i++; fput(f, p->p->dotall ? R_ANYNL : R_ANY); return 0;
  case '[': return parse_class(p, f) < 0 ? -1 : 0;
  case '(': {
    p->i++;
    if (peek(p) == '?') {
      p->i++;
      int k = peek(p);
      if (k == ':') {
        p->i++;
        if (parse_alt(p, f) < 0) return -1;
        if (peek(p) != ')') return rerr(p, "unterminated group");
        p->i++;
        return 0;
      }
      int kind = -1;
      if (k == '=') { kind = 0; p->i++; }
      else if (k == '!') { kind = 1; p->i++; }
      else if (k == '<' && p->i + 1 < p->n && (p->s[p->i + 1] == '=' || p->s[p->i + 1] == '!')) { kind = p->s[p->i + 1] == '=' ? 2 : 3; p->i += 2; }
      if (kind >= 0) {
        frag sub = {0};
        if (parse_alt(p, &sub) < 0) { ffree(&sub); return -1; }
        if (peek(p) != ')') { ffree(&sub); return rerr(p, "unterminated group"); }
        p->i++;
        fput(&sub, R_ACCEPT);
        fput(f, R_LOOK); fput(f, kind); fput(f, sub.n);
        fcat(f, &sub);
        ffree(&sub);
        return kind < 2 ? 2 : 1; /* lookaheads may be quantified in legacy mode */
      }
      if (k == '<') {
        p->i++;
        uint32_t st = p->i;
        while (p->i < p->n && p->s[p->i] != '>') p->i++;
        if (p->i >= p->n || p->i == st) return rerr(p, "invalid capture group name");
        p->i++;
        /* fall through to a capturing group; the name was recorded by the prescan */
      } else return rerr(p, "invalid group");
    }
    int g = p->group++;
    fput(f, R_SAVE); fput(f, 2 * g);
    if (parse_alt(p, f) < 0) return -1;
    if (peek(p) != ')') return rerr(p, "unterminated group");
    p->i++;
    fput(f, R_SAVE); fput(f, 2 * g + 1);
    return 0;
  }
  case '\\': {
    p->i++;
    int k = peek(p);
    if (k == 'b' || k == 'B') { p->i++; fput(f, k == 'b' ? R_WORDB : R_NWORDB); return 1; }
    if (k >= '1' && k <= '9') {
      uint32_t save = p->i;
      int v = 0;
      while (peek(p) >= '0' && peek(p) <= '9' && v < 10000) v = v * 10 + (p->s[p->i++] - '0');
      if (v < p->total_groups) { fput(f, R_BACKREF); fput(f, v); return 0; }
      if (p->p->unicode) return rerr(p, "invalid escape");
      p->i = save;
      /* legacy: octal escape or the digit itself */
      if (k <= '7') { int o = 0; for (int n = 0; n < 3 && peek(p) >= '0' && peek(p) <= '7'; n++) o = o * 8 + (p->s[p->i++] - '0'); fput(f, R_CHAR); fput(f, o); return 0; }
      p->i++;
      fput(f, R_CHAR); fput(f, k);
      return 0;
    }
    if (k == 'k' && p->i + 1 < p->n && p->s[p->i + 1] == '<' && p->names) {
      p->i += 2;
      uint32_t st = p->i;
      while (p->i < p->n && p->s[p->i] != '>') p->i++;
      if (p->i >= p->n) return rerr(p, "invalid named reference");
      int found = -1;
      for (int g = 1; g < p->total_groups; g++) {
        const char *nm = p->names[g];
        if (!nm || strlen(nm) != p->i - st) continue;
        int ok = 1;
        for (uint32_t j = 0; j < p->i - st; j++) if ((uint16_t)(unsigned char)nm[j] != p->s[st + j]) { ok = 0; break; }
        if (ok) { found = g; break; }
      }
      p->i++;
      if (found < 0) return rerr(p, "invalid named capture referenced");
      fput(f, R_BACKREF); fput(f, found);
      return 0;
    }
    int bi = 0;
    int32_t ch = parse_escape_char(p, 0, &bi);
    if (ch == -1) return -1;
    if (ch == -2) {
      rclass cc = {0};
      cls_builtin(&cc, bi);
      fput(f, R_CLASS); fput(f, add_class(p, &cc));
      return 0;
    }
    fput(f, R_CHAR); fput(f, ch);
    return 0;
  }
  case '*': case '+': case '?': return rerr(p, "nothing to repeat");
  case '{':
    if (p->p->unicode) return rerr(p, "lone quantifier brackets");
    p->i++; fput(f, R_CHAR); fput(f, '{'); return 0;
  case ')': return rerr(p, "unmatched ')'");
  case ']': case '}':
    if (p->p->unicode) return rerr(p, "lone quantifier brackets");
    p->i++; fput(f, R_CHAR); fput(f, c); return 0;
  default: {
    uint32_t ch = read_char(p);
    fput(f, R_CHAR); fput(f, ch);
    return 0;
  }
  }
}

/* {n,m}: returns 1 and fills min/max (max -1 for infinity) when a valid quantifier follows */
static int parse_braces(rparse *p, int *mn, int *mx) {
  uint32_t i = p->i + 1;
  if (i >= p->n || p->s[i] < '0' || p->s[i] > '9') return 0;
  long a = 0, b;
  while (i < p->n && p->s[i] >= '0' && p->s[i] <= '9') { if (a < 100000) a = a * 10 + (p->s[i] - '0'); i++; }
  b = a;
  if (i < p->n && p->s[i] == ',') {
    i++;
    if (i < p->n && p->s[i] >= '0' && p->s[i] <= '9') { b = 0; while (i < p->n && p->s[i] >= '0' && p->s[i] <= '9') { if (b < 100000) b = b * 10 + (p->s[i] - '0'); i++; } }
    else b = -1;
  }
  if (i >= p->n || p->s[i] != '}') return 0;
  p->i = i + 1;
  *mn = (int)a; *mx = (int)b;
  return 1;
}

/* group numbers inside a fragment, to reset captures per iteration */
static void group_span(const frag *f, int *lo, int *hi) {
  *lo = 1 << 30; *hi = -1;
  for (int i = 0; i < f->n; ) {
    int op = f->c[i];
    if (op == R_SAVE) { int g = f->c[i + 1] / 2; if (g < *lo) *lo = g; if (g > *hi) *hi = g; i += 2; }
    else if (op == R_CHAR || op == R_CLASS || op == R_SPLIT || op == R_JMP || op == R_BACKREF || op == R_MARK || op == R_CHK) i += 2;
    else if (op == R_RESET) i += 3;
    else if (op == R_LOOK) i += 3;
    else i += 1;
  }
}

static int emit_quant(rparse *p, frag *out, frag *atom, int mn, int mx, int lazy) {
  int lo, hi;
  group_span(atom, &lo, &hi);
  frag body = {0};
  if (hi >= lo) { fput(&body, R_RESET); fput(&body, 2 * lo); fput(&body, 2 * hi + 2); }
  fcat(&body, atom);
  int nullable = nullable_frag(atom);
  if ((long)body.n * (mn + (mx < 0 ? 1 : mx - mn)) > 200000) { ffree(&body); return rerr(p, "regular expression too large"); }
  for (int i = 0; i < mn; i++) fcat(out, &body);
  if (mx < 0) {
    /* L: SPLIT body, end ; body ; JMP L */
    int r = nullable ? p->p->nregs++ : -1;
    int blen = body.n + (r >= 0 ? 4 : 0);
    (void)blen;
    /* SPLIT a b: offsets relative to the SPLIT instruction's start */
    int at = out->n;
    fput(out, R_SPLIT); fput(out, 0); fput(out, 0);
    if (r >= 0) { fput(out, R_MARK); fput(out, r); }
    fcat(out, &body);
    if (r >= 0) { fput(out, R_CHK); fput(out, r); }
    int j = out->n;
    fput(out, R_JMP); fput(out, at - j);
    int end = out->n;
    out->c[at + 1] = lazy ? end - at : 3;
    out->c[at + 2] = lazy ? 3 : end - at;
  } else {
    for (int i = mn; i < mx; i++) {
      int at = out->n;
      fput(out, R_SPLIT); fput(out, 0); fput(out, 0);
      fcat(out, &body);
      /* each optional copy may skip all the remaining ones */
      out->c[at + 1] = 3;
      out->c[at + 2] = -1; /* patched below */
    }
    int end = out->n;
    for (int i = 0; i < end; ) {
      if (out->c[i] == R_SPLIT && out->c[i + 2] == -1) {
        out->c[i + 2] = end - i;
        if (lazy) { int t = out->c[i + 1]; out->c[i + 1] = out->c[i + 2]; out->c[i + 2] = t; }
        i += 3;
        continue;
      }
      int op = out->c[i];
      if (op == R_SPLIT) i += 3;
      else if (op == R_CHAR || op == R_CLASS || op == R_JMP || op == R_SAVE || op == R_BACKREF || op == R_MARK || op == R_CHK) i += 2;
      else if (op == R_RESET) i += 3;
      else if (op == R_LOOK) i += 3;
      else i += 1;
    }
  }
  ffree(&body);
  return 0;
}

static int parse_seq(rparse *p, frag *out) {
  while (p->i < p->n && peek(p) != '|' && peek(p) != ')') {
    frag atom = {0};
    int kind = parse_atom(p, &atom);
    if (kind < 0) { ffree(&atom); return -1; }
    int c = peek(p), mn = -1, mx = -1;
    if (c == '*') { mn = 0; mx = -1; p->i++; }
    else if (c == '+') { mn = 1; mx = -1; p->i++; }
    else if (c == '?') { mn = 0; mx = 1; p->i++; }
    else if (c == '{' && parse_braces(p, &mn, &mx)) {
      if (mx >= 0 && mx < mn) { ffree(&atom); return rerr(p, "numbers out of order in {} quantifier"); }
    } else mn = -1;
    if (mn >= 0) {
      if (kind == 1 || (kind == 2 && p->p->unicode)) { ffree(&atom); return rerr(p, "nothing to repeat"); }
      int lazy = 0;
      if (peek(p) == '?') { lazy = 1; p->i++; }
      if (emit_quant(p, out, &atom, mn, mx, lazy) < 0) { ffree(&atom); return -1; }
    } else fcat(out, &atom);
    ffree(&atom);
  }
  return 0;
}

static int parse_alt(rparse *p, frag *out) {
  frag first = {0};
  if (parse_seq(p, &first) < 0) { ffree(&first); return -1; }
  if (peek(p) != '|') { fcat(out, &first); ffree(&first); return 0; }
  /* a|b|c: SPLIT a, rest ; a ; JMP end ; rest... */
  frag alts[256]; int na = 0;
  alts[na++] = first;
  while (peek(p) == '|') {
    p->i++;
    if (na >= 256) { for (int i = 0; i < na; i++) ffree(&alts[i]); return rerr(p, "too many alternatives"); }
    frag a = {0};
    if (parse_seq(p, &a) < 0) { ffree(&a); for (int i = 0; i < na; i++) ffree(&alts[i]); return -1; }
    alts[na++] = a;
  }
  int total = 0;
  for (int i = 0; i < na; i++) total += alts[i].n + (i < na - 1 ? 5 : 0);
  int start = out->n;
  for (int i = 0; i < na; i++) {
    if (i < na - 1) {
      int at = out->n;
      fput(out, R_SPLIT); fput(out, 3); fput(out, 3 + alts[i].n + 2);
      fcat(out, &alts[i]);
      fput(out, R_JMP); fput(out, 0);
      out->c[out->n - 1] = (start + total) - (out->n - 2);
      (void)at;
    } else fcat(out, &alts[i]);
    ffree(&alts[i]);
  }
  return 0;
}

/* count groups and collect names before parsing */
static void prescan(rparse *p) {
  int groups = 1, in_class = 0;
  p->names = NULL;
  char **names = calloc(1, sizeof(char *));
  for (uint32_t i = 0; i < p->n; i++) {
    uint16_t c = p->s[i];
    if (c == '\\') { i++; continue; }
    if (in_class) { if (c == ']') in_class = 0; continue; }
    if (c == '[') { in_class = 1; continue; }
    if (c != '(') continue;
    if (i + 1 < p->n && p->s[i + 1] == '?') {
      if (i + 2 < p->n && p->s[i + 2] == '<' && i + 3 < p->n && p->s[i + 3] != '=' && p->s[i + 3] != '!') {
        uint32_t st = i + 3, e = st;
        while (e < p->n && p->s[e] != '>') e++;
        names = realloc(names, (groups + 1) * sizeof(char *));
        char *nm = malloc(e - st + 1);
        for (uint32_t k = st; k < e; k++) nm[k - st] = p->s[k] < 128 ? (char)p->s[k] : '?';
        nm[e - st] = 0;
        names[groups] = nm;
        groups++;
      }
      continue;
    }
    names = realloc(names, (groups + 1) * sizeof(char *));
    names[groups] = NULL;
    groups++;
  }
  names[0] = NULL;
  p->total_groups = groups;
  p->names = names;
}

void re_free(void *prog) {
  reprog *r = prog;
  if (!r) return;
  free(r->code);
  for (int i = 0; i < r->ncls; i++) free(r->cls[i].r);
  free(r->cls);
  if (r->names) { for (int i = 0; i < r->ngroups; i++) free(r->names[i]); free(r->names); }
  free(r);
}

void *re_compile(js_rt *rt, jstr *src, jstr *flags, char *err, size_t errsz) {
  src = str_flat(rt, src);
  flags = str_flat(rt, flags);
  reprog *r = calloc(1, sizeof(reprog));
  for (uint32_t i = 0; i < flags->len; i++) {
    int *f = NULL;
    switch (flags->p[i]) {
    case 'g': f = &r->global; break;
    case 'i': f = &r->icase; break;
    case 'm': f = &r->multiline; break;
    case 's': f = &r->dotall; break;
    case 'u': f = &r->unicode; break;
    case 'y': f = &r->sticky; break;
    case 'd': { static int dummy; dummy = 0; f = &dummy; break; }
    }
    if (!f || (*f && flags->p[i] != 'd')) { snprintf(err, errsz, "Invalid regular expression flags"); free(r); return NULL; }
    *f = 1;
  }
  rparse p = { src->p, src->len, 0, r, 1, 0, err, errsz, 0, NULL };
  prescan(&p);
  frag f = {0};
  fput(&f, R_SAVE); fput(&f, 0);
  if (parse_alt(&p, &f) < 0 || (p.i < p.n && !p.err && rerr(&p, "unmatched ')'") < 0)) {
    ffree(&f);
    r->ngroups = p.total_groups;
    r->names = p.names;
    re_free(r);
    return NULL;
  }
  fput(&f, R_SAVE); fput(&f, 1);
  fput(&f, R_MATCH);
  r->code = f.c; r->ncode = f.n;
  r->ngroups = p.total_groups;
  r->names = p.names;
  r->first_char = -1;
  if (r->ncode > 2 && r->code[2] == R_CHAR && !r->icase && r->code[3] < 0x10000) r->first_char = r->code[3];
  return r;
}

int re_ncaps(void *prog) { return ((reprog *)prog)->ngroups; }
const char *re_group_name(void *prog, int i) { reprog *r = prog; return r->names ? r->names[i] : NULL; }
int re_flag(void *prog, char f) {
  reprog *r = prog;
  switch (f) { case 'g': return r->global; case 'i': return r->icase; case 'm': return r->multiline; case 's': return r->dotall; case 'u': return r->unicode; case 'y': return r->sticky; }
  return 0;
}

/* ---- matching ---- */

typedef struct { int32_t pc; int32_t pos; int32_t reg; int32_t old; } bt; /* reg < 0: choice point */

typedef struct {
  reprog *r;
  const uint16_t *s; uint32_t n;
  int32_t *caps;   /* 2 * ngroups */
  int32_t *regs;   /* loop marks */
  bt *stk; uint32_t nstk, capstk;
  long steps;
} mctx;

static int is_word(const uint16_t *s, uint32_t n, int32_t i) {
  if (i < 0 || (uint32_t)i >= n) return 0;
  uint16_t c = s[i];
  return ((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '_';
}
static int is_lt(uint32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }

static uint32_t canon(uint32_t c) {
  uint32_t u = js_upper_cp(c);
  if (c >= 128 && u < 128) return c; /* do not map non-ASCII to ASCII */
  return u;
}

static int class_has(rclass *c, uint32_t ch, int icase) {
  int in = 0;
  for (int i = 0; i < c->n && !in; i++) if (ch >= c->r[i].lo && ch <= c->r[i].hi) in = 1;
  if (!in && icase) {
    uint32_t a = js_upper_cp(ch), b = js_lower_cp(ch);
    for (int i = 0; i < c->n && !in; i++)
      if ((a >= c->r[i].lo && a <= c->r[i].hi) || (b >= c->r[i].lo && b <= c->r[i].hi)) in = 1;
  }
  return in != c->neg;
}

static int push(mctx *m, int32_t pc, int32_t pos, int32_t reg, int32_t old) {
  if (m->nstk == m->capstk) {
    uint32_t nc = m->capstk ? m->capstk * 2 : 256;
    if (nc > (1u << 24)) return -1;
    bt *ns = realloc(m->stk, nc * sizeof(bt));
    if (!ns) return -1;
    m->stk = ns; m->capstk = nc;
  }
  bt *b = &m->stk[m->nstk++];
  b->pc = pc; b->pos = pos; b->reg = reg; b->old = old;
  return 0;
}

#define MAX_STEPS 200000000L

/* run code from pc at pos; for lookbehind, target >= 0 requires ending there.
 * Returns 1 matched (end position in *endpos), 0 no match, -1 error. */
static int run(mctx *m, int32_t pc, int32_t pos, int32_t target, int32_t *endpos) {
  uint32_t base = m->nstk;
  const int32_t *code = m->r->code;
  const uint16_t *s = m->s;
  int32_t n = (int32_t)m->n;
  int icase = m->r->icase, uni = m->r->unicode;
  for (;;) {
    if (++m->steps > MAX_STEPS) return -1;
    switch (code[pc]) {
    case R_CHAR: {
      if (pos >= n) goto fail;
      uint32_t c = s[pos], want = code[pc + 1];
      int len = 1;
      if (want > 0xffff) {
        if (pos + 1 >= n || c != 0xd800 + ((want - 0x10000) >> 10) || s[pos + 1] != 0xdc00 + ((want - 0x10000) & 0x3ff)) goto fail;
        pos += 2; pc += 2; break;
      }
      if (c != want && !(icase && canon(c) == canon(want))) goto fail;
      pos += len; pc += 2;
      break;
    }
    case R_ANY: case R_ANYNL: {
      if (pos >= n) goto fail;
      uint32_t c = s[pos];
      if (code[pc] == R_ANY && is_lt(c)) goto fail;
      pos++;
      if (uni && c >= 0xd800 && c <= 0xdbff && pos < n && s[pos] >= 0xdc00 && s[pos] <= 0xdfff) pos++;
      pc++;
      break;
    }
    case R_CLASS: {
      if (pos >= n) goto fail;
      uint32_t c = s[pos];
      int len = 1;
      if (uni && c >= 0xd800 && c <= 0xdbff && pos + 1 < n && s[pos + 1] >= 0xdc00 && s[pos + 1] <= 0xdfff) {
        c = 0x10000 + ((c - 0xd800) << 10) + (s[pos + 1] - 0xdc00);
        len = 2;
      }
      if (!class_has(&m->r->cls[code[pc + 1]], c, icase)) goto fail;
      pos += len; pc += 2;
      break;
    }
    case R_SPLIT:
      if (push(m, pc + code[pc + 2], pos, -1, 0) < 0) return -1;
      pc += code[pc + 1];
      break;
    case R_JMP: pc += code[pc + 1]; break;
    case R_SAVE: {
      int k = code[pc + 1];
      if (push(m, 0, 0, k, m->caps[k]) < 0) return -1;
      m->caps[k] = pos;
      pc += 2;
      break;
    }
    case R_RESET:
      for (int k = code[pc + 1]; k < code[pc + 2]; k++) {
        if (m->caps[k] != -1) { if (push(m, 0, 0, k, m->caps[k]) < 0) return -1; m->caps[k] = -1; }
      }
      pc += 3;
      break;
    case R_MARK: {
      int k = code[pc + 1];
      if (push(m, 0, 0, 100000 + k, m->regs[k]) < 0) return -1;
      m->regs[k] = pos;
      pc += 2;
      break;
    }
    case R_CHK:
      if (m->regs[code[pc + 1]] == pos) goto fail;
      pc += 2;
      break;
    case R_BOL:
      if (pos == 0 || (m->r->multiline && is_lt(s[pos - 1]))) { pc++; break; }
      goto fail;
    case R_EOL:
      if (pos == n || (m->r->multiline && is_lt(s[pos]))) { pc++; break; }
      goto fail;
    case R_WORDB: case R_NWORDB: {
      int b = is_word(s, n, pos - 1) != is_word(s, n, pos);
      if (b != (code[pc] == R_WORDB)) goto fail;
      pc++;
      break;
    }
    case R_BACKREF: {
      int g = code[pc + 1];
      int32_t a = m->caps[2 * g], e = m->caps[2 * g + 1];
      if (a < 0 || e < 0) { pc += 2; break; }
      int32_t len = e - a;
      if (pos + len > n) goto fail;
      for (int32_t k = 0; k < len; k++) {
        uint32_t x = s[a + k], y = s[pos + k];
        if (x != y && !(icase && canon(x) == canon(y))) goto fail;
      }
      pos += len; pc += 2;
      break;
    }
    case R_LOOK: {
      int kind = code[pc + 1], len = code[pc + 2];
      int32_t sub = pc + 3, after = pc + 3 + len;
      int32_t ep, r = 0;
      if (kind < 2) r = run(m, sub, pos, -1, &ep);
      else {
        for (int32_t k = pos; k >= 0; k--) {
          r = run(m, sub, k, pos, &ep);
          if (r != 0) break;
        }
      }
      if (r < 0) return -1;
      int ok = (kind == 0 || kind == 2) ? r == 1 : r == 0;
      if (!ok) goto fail;
      pc = after;
      break;
    }
    case R_ACCEPT:
      if (target >= 0 && pos != target) goto fail;
      /* keep capture changes; drop choice points of this sub-match */
      {
        uint32_t j = base;
        for (uint32_t i = base; i < m->nstk; i++) if (m->stk[i].reg >= 0) m->stk[j++] = m->stk[i];
        m->nstk = j;
      }
      *endpos = pos;
      return 1;
    case R_MATCH:
      *endpos = pos;
      return 1;
    }
    continue;
  fail:
    for (;;) {
      if (m->nstk == base) return 0;
      bt *b = &m->stk[--m->nstk];
      if (b->reg < 0) { pc = b->pc; pos = b->pos; break; }
      if (b->reg >= 100000) m->regs[b->reg - 100000] = b->old;
      else m->caps[b->reg] = b->old;
    }
  }
}

int re_exec(void *prog, const uint16_t *s, uint32_t len, uint32_t start, int32_t *caps) {
  reprog *r = prog;
  mctx m = { r, s, len, caps, NULL, NULL, 0, 0, 0 };
  int32_t regs_buf[16];
  m.regs = r->nregs <= 16 ? regs_buf : malloc(r->nregs * sizeof(int32_t));
  int result = 0;
  for (uint32_t st = start; st <= len; st++) {
    if (r->first_char >= 0 && !r->sticky) {
      while (st < len && s[st] != r->first_char) st++;
      if (st >= len) break;
    }
    for (int i = 0; i < 2 * r->ngroups; i++) caps[i] = -1;
    for (int i = 0; i < r->nregs; i++) m.regs[i] = -2;
    m.nstk = 0;
    int32_t ep;
    int rr = run(&m, 0, (int32_t)st, -1, &ep);
    if (rr < 0) { result = -1; break; }
    if (rr == 1) { result = 1; break; }
    if (r->sticky) break;
    /* in unicode mode do not start inside a surrogate pair */
    if (r->unicode && st + 1 < len && s[st] >= 0xd800 && s[st] <= 0xdbff && s[st + 1] >= 0xdc00 && s[st + 1] <= 0xdfff) st++;
  }
  free(m.stk);
  if (m.regs != regs_buf) free(m.regs);
  return result;
}
