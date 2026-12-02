// SPDX-License-Identifier: GPL-2.0-or-later
/* JSON.parse and JSON.stringify. */
#include "jsi.h"
#include <math.h>
#include <stdlib.h>
#include <stdio.h>

#define JSON_DEPTH 512

typedef struct { js_rt *rt; const uint16_t *s; uint32_t n, i; int depth; int err; } jp;

static int jerr(jp *p, const char *m) {
  if (!p->err) {
    p->err = 1;
    if (p->i < p->n) throw_err(p->rt, E_SYNTAX, "%s in JSON at position %u", m, p->i);
    else throw_err(p->rt, E_SYNTAX, "Unexpected end of JSON input");
  }
  return -1;
}

static void jws(jp *p) {
  while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' || p->s[p->i] == '\n' || p->s[p->i] == '\r')) p->i++;
}

static int jhex(int c) { if (c >= '0' && c <= '9') return c - '0'; c |= 32; if (c >= 'a' && c <= 'f') return c - 'a' + 10; return -1; }

static jstr *jstring(jp *p) {
  p->i++; /* " */
  uint32_t start = p->i;
  /* fast path: no escapes */
  while (p->i < p->n && p->s[p->i] != '"' && p->s[p->i] != '\\' && p->s[p->i] >= 0x20) p->i++;
  if (p->i < p->n && p->s[p->i] == '"') { jstr *r = str_u16(p->rt, p->s + start, p->i - start); p->i++; return r; }
  sb b; sb_init(&b);
  sb_u16(&b, p->s + start, p->i - start);
  for (;;) {
    if (p->i >= p->n) { sb_free(&b); jerr(p, "Unterminated string"); return NULL; }
    uint16_t c = p->s[p->i];
    if (c == '"') { p->i++; break; }
    if (c < 0x20) { sb_free(&b); jerr(p, "Bad control character in string literal"); return NULL; }
    if (c != '\\') { sb_unit(&b, c); p->i++; continue; }
    if (++p->i >= p->n) { sb_free(&b); jerr(p, "Bad escaped character"); return NULL; }
    c = p->s[p->i++];
    switch (c) {
    case '"': sb_unit(&b, '"'); break;
    case '\\': sb_unit(&b, '\\'); break;
    case '/': sb_unit(&b, '/'); break;
    case 'b': sb_unit(&b, '\b'); break;
    case 'f': sb_unit(&b, '\f'); break;
    case 'n': sb_unit(&b, '\n'); break;
    case 'r': sb_unit(&b, '\r'); break;
    case 't': sb_unit(&b, '\t'); break;
    case 'u': {
      if (p->i + 4 > p->n) { sb_free(&b); jerr(p, "Bad Unicode escape"); return NULL; }
      uint32_t v = 0;
      for (int k = 0; k < 4; k++) { int h = jhex(p->s[p->i + k]); if (h < 0) { sb_free(&b); jerr(p, "Bad Unicode escape"); return NULL; } v = v * 16 + h; }
      p->i += 4;
      sb_unit(&b, v);
      break;
    }
    default: p->i--; sb_free(&b); jerr(p, "Bad escaped character"); return NULL;
    }
  }
  return sb_done(p->rt, &b);
}

static int jvalue(jp *p, jsval *out) {
  js_rt *rt = p->rt;
  jws(p);
  if (p->i >= p->n) return jerr(p, "Unexpected end");
  uint16_t c = p->s[p->i];
  if (c == '{') {
    if (++p->depth > JSON_DEPTH) return jerr(p, "Too deeply nested");
    p->i++;
    jobj *o = obj_new(rt);
    *out = V_OBJ(o);
    jws(p);
    if (p->i < p->n && p->s[p->i] == '}') { p->i++; p->depth--; return 0; }
    for (;;) {
      jws(p);
      if (p->i >= p->n || p->s[p->i] != '"') return jerr(p, "Expected property name");
      jstr *k = jstring(p);
      if (!k) return -1;
      jws(p);
      if (p->i >= p->n || p->s[p->i] != ':') return jerr(p, "Expected ':' after property name");
      p->i++;
      jsval v;
      if (jvalue(p, &v) < 0) return -1;
      def_elem(rt, o, V_STR(k), v, P_DEFAULT);
      jws(p);
      if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
      if (p->i < p->n && p->s[p->i] == '}') { p->i++; break; }
      return jerr(p, "Expected ',' or '}' after property value");
    }
    p->depth--;
    return 0;
  }
  if (c == '[') {
    if (++p->depth > JSON_DEPTH) return jerr(p, "Too deeply nested");
    p->i++;
    jobj *a = arr_new(rt, 0);
    *out = V_OBJ(a);
    jws(p);
    if (p->i < p->n && p->s[p->i] == ']') { p->i++; p->depth--; return 0; }
    for (;;) {
      jsval v;
      if (jvalue(p, &v) < 0) return -1;
      arr_push(rt, a, v);
      jws(p);
      if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
      if (p->i < p->n && p->s[p->i] == ']') { p->i++; break; }
      return jerr(p, "Expected ',' or ']' after array element");
    }
    p->depth--;
    return 0;
  }
  if (c == '"') { jstr *s = jstring(p); if (!s) return -1; *out = V_STR(s); return 0; }
  if (c == '-' || (c >= '0' && c <= '9')) {
    char buf[400]; uint32_t k = 0, st = p->i;
    if (p->s[p->i] == '-') buf[k++] = p->s[p->i++];
    if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return jerr(p, "No number after minus sign");
    if (p->s[p->i] == '0') { buf[k++] = '0'; p->i++; }
    else while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') { if (k < 380) buf[k++] = p->s[p->i]; p->i++; }
    if (p->i < p->n && p->s[p->i] == '.') {
      buf[k++] = '.'; p->i++;
      if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return jerr(p, "Unterminated fractional number");
      while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') { if (k < 380) buf[k++] = p->s[p->i]; p->i++; }
    }
    if (p->i < p->n && (p->s[p->i] | 32) == 'e') {
      buf[k++] = 'e'; p->i++;
      if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) buf[k++] = p->s[p->i++];
      if (p->i >= p->n || p->s[p->i] < '0' || p->s[p->i] > '9') return jerr(p, "Exponent part is missing a number");
      while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') { if (k < 395) buf[k++] = p->s[p->i]; p->i++; }
    }
    buf[k] = 0;
    (void)st;
    *out = V_NUM(js_strtod(buf, NULL));
    return 0;
  }
  static const struct { const char *w; jsval v; } lits[] = { { "true", V_TRUE }, { "false", V_FALSE }, { "null", V_NULL } };
  for (int k = 0; k < 3; k++) {
    size_t l = strlen(lits[k].w);
    if (p->i + l <= p->n) {
      size_t j = 0;
      while (j < l && p->s[p->i + j] == (uint16_t)lits[k].w[j]) j++;
      if (j == l) { p->i += l; *out = lits[k].v; return 0; }
    }
  }
  return jerr(p, "Unexpected token");
}

static int revive(js_rt *rt, jsval holder, jsval key, jsval reviver, jsval *out, int depth) {
  if (depth > JSON_DEPTH) return THROW_RANGE("Maximum call stack size exceeded");
  jsval v;
  if (get_elem(rt, holder, key, &v) < 0) return -1;
  if (V_ISOBJ(v)) {
    uint32_t m = TMP_MARK(rt);
    tmp_push(rt, v);
    jobj *keys;
    if (O(v)->cls == JC_ARRAY) {
      uint32_t n = O(v)->u.arr.len;
      for (uint32_t i = 0; i < n; i++) {
        jsval nv;
        if (revive(rt, v, V_NUM(i), reviver, &nv, depth + 1) < 0) { TMP_RESET(rt, m); return -1; }
        if (nv == V_UNDEF) { int r; del_elem(rt, v, V_NUM(i), &r); }
        else def_elem(rt, O(v), V_NUM(i), nv, P_DEFAULT);
      }
    } else {
      if (get_own_keys(rt, O(v), 1 | 4, &keys) < 0) { TMP_RESET(rt, m); return -1; }
      tmp_push(rt, V_OBJ(keys));
      for (uint32_t i = 0; i < keys->u.arr.len; i++) {
        jsval nv, k = keys->u.arr.v[i];
        if (revive(rt, v, k, reviver, &nv, depth + 1) < 0) { TMP_RESET(rt, m); return -1; }
        if (nv == V_UNDEF) { int r; del_elem(rt, v, k, &r); }
        else def_elem(rt, O(v), k, nv, P_DEFAULT);
      }
    }
    TMP_RESET(rt, m);
  }
  jsval ks = V_ISNUM(key) ? V_STR(num_to_str(rt, v_num(key))) : key;
  jsval args[2] = { ks, v };
  return vm_call(rt, reviver, holder, 2, args, out);
}

NATIVE(json_parse) {
  jstr *s = to_string(rt, A(0));
  if (!s) return -1;
  s = str_flat(rt, s);
  tmp_push(rt, V_STR(s));
  jp p = { rt, s->p, s->len, 0, 0, 0 };
  jsval v;
  int e = jvalue(&p, &v);
  if (!e) { jws(&p); if (p.i < p.n) e = jerr(&p, "Unexpected non-whitespace character after JSON"); }
  tmp_pop(rt, 1);
  if (e < 0) return -1;
  if (obj_is_callable(A(1))) {
    jobj *root = obj_new(rt);
    obj_add(rt, root, rt->a_empty, v, P_DEFAULT);
    tmp_push(rt, V_OBJ(root));
    e = revive(rt, V_OBJ(root), V_STR(ATOM_STR(rt->a_empty)), A(1), ret, 0);
    tmp_pop(rt, 1);
    return e;
  }
  *ret = v;
  return 0;
}

/* ---- stringify ---- */

typedef struct {
  js_rt *rt; sb out;
  jsval replacer; jobj *plist;
  jstr *gap; jstr *indent;
  jobj *stack[JSON_DEPTH]; int depth;
} js_t;

static void quote(js_rt *rt, sb *b, jstr *s) {
  s = str_flat(rt, s);
  sb_unit(b, '"');
  for (uint32_t i = 0; i < s->len; i++) {
    uint16_t c = s->p[i];
    switch (c) {
    case '"': sb_ascii(b, "\\\""); break;
    case '\\': sb_ascii(b, "\\\\"); break;
    case '\b': sb_ascii(b, "\\b"); break;
    case '\f': sb_ascii(b, "\\f"); break;
    case '\n': sb_ascii(b, "\\n"); break;
    case '\r': sb_ascii(b, "\\r"); break;
    case '\t': sb_ascii(b, "\\t"); break;
    default:
      if (c < 0x20) { char h[8]; snprintf(h, sizeof h, "\\u%04x", c); sb_ascii(b, h); }
      else if (c >= 0xd800 && c <= 0xdfff) {
        int pair = c <= 0xdbff && i + 1 < s->len && s->p[i + 1] >= 0xdc00 && s->p[i + 1] <= 0xdfff;
        if (pair) { sb_unit(b, c); sb_unit(b, s->p[++i]); }
        else { char h[8]; snprintf(h, sizeof h, "\\u%04x", c); sb_ascii(b, h); }
      } else sb_unit(b, c);
    }
  }
  sb_unit(b, '"');
}

static void newline(js_t *j) {
  if (!j->gap) return;
  sb_unit(&j->out, '\n');
  for (int i = 0; i < j->depth; i++) sb_str(j->rt, &j->out, j->gap);
}

/* writes the value of holder[key]; *wrote = 0 when it is undefined */
static int ser(js_t *j, jsval holder, jsval key, jsval v, int *wrote) {
  js_rt *rt = j->rt;
  uint32_t m = TMP_MARK(rt);
  if (V_ISOBJ(v)) {
    jsval tj;
    if (get_prop(rt, v, rt->a_toJSON, &tj) < 0) return -1;
    if (obj_is_callable(tj)) {
      jsval ks = V_ISNUM(key) ? V_STR(num_to_str(rt, v_num(key))) : key;
      if (vm_call(rt, tj, v, 1, &ks, &v) < 0) return -1;
      tmp_push(rt, v);
    }
  }
  if (j->replacer != V_UNDEF) {
    jsval ks = V_ISNUM(key) ? V_STR(num_to_str(rt, v_num(key))) : key;
    jsval args[2] = { ks, v };
    if (vm_call(rt, j->replacer, holder, 2, args, &v) < 0) { TMP_RESET(rt, m); return -1; }
    tmp_push(rt, v);
  }
  if (V_ISOBJ(v)) {
    jobj *o = O(v);
    if (o->cls == JC_NUMBER) { double d; if (to_number(rt, v, &d) < 0) { TMP_RESET(rt, m); return -1; } v = V_NUM(d); }
    else if (o->cls == JC_STRING) { jstr *s = to_string(rt, v); if (!s) { TMP_RESET(rt, m); return -1; } v = V_STR(s); }
    else if (o->cls == JC_BOOLEAN) v = o->u.prim.v;
  }
  *wrote = 1;
  if (v == V_NULL) { sb_ascii(&j->out, "null"); TMP_RESET(rt, m); return 0; }
  if (v == V_TRUE) { sb_ascii(&j->out, "true"); TMP_RESET(rt, m); return 0; }
  if (v == V_FALSE) { sb_ascii(&j->out, "false"); TMP_RESET(rt, m); return 0; }
  if (V_ISSTR(v)) { quote(rt, &j->out, S(v)); TMP_RESET(rt, m); return 0; }
  if (V_ISNUM(v)) {
    double d = v_num(v);
    if (isfinite(d)) sb_str(rt, &j->out, num_to_str(rt, d)); else sb_ascii(&j->out, "null");
    TMP_RESET(rt, m);
    return 0;
  }
  if (!V_ISOBJ(v) || obj_is_callable(v)) { *wrote = 0; TMP_RESET(rt, m); return 0; }
  jobj *o = O(v);
  for (int i = 0; i < j->depth; i++) if (j->stack[i] == o) { TMP_RESET(rt, m); return THROW_TYPE("Converting circular structure to JSON"); }
  if (j->depth >= JSON_DEPTH) { TMP_RESET(rt, m); return THROW_RANGE("Maximum call stack size exceeded"); }
  j->stack[j->depth++] = o;
  tmp_push(rt, v);
  if (o->cls == JC_ARRAY) {
    sb_unit(&j->out, '[');
    uint32_t n = o->u.arr.len;
    for (uint32_t i = 0; i < n; i++) {
      if (i) sb_unit(&j->out, ',');
      newline(j);
      jsval e;
      if (get_index(rt, v, i, &e) < 0) goto fail;
      int w = 0;
      if (ser(j, v, V_NUM(i), e, &w) < 0) goto fail;
      if (!w) sb_ascii(&j->out, "null");
    }
    j->depth--;
    if (n) newline(j);
    sb_unit(&j->out, ']');
  } else {
    jobj *keys;
    if (j->plist) keys = j->plist;
    else { if (get_own_keys(rt, o, 1 | 4, &keys) < 0) goto fail; }
    tmp_push(rt, V_OBJ(keys));
    sb_unit(&j->out, '{');
    int any = 0;
    for (uint32_t i = 0; i < keys->u.arr.len; i++) {
      jsval k = keys->u.arr.v[i], e;
      if (get_elem(rt, v, k, &e) < 0) goto fail;
      size_t mark = j->out.n;
      if (any) sb_unit(&j->out, ',');
      newline(j);
      quote(rt, &j->out, S(k));
      sb_unit(&j->out, ':');
      if (j->gap) sb_unit(&j->out, ' ');
      int w = 0;
      if (ser(j, v, k, e, &w) < 0) goto fail;
      if (!w) j->out.n = mark; else any = 1;
    }
    j->depth--;
    if (any) newline(j);
    sb_unit(&j->out, '}');
  }
  TMP_RESET(rt, m);
  return 0;
fail:
  TMP_RESET(rt, m);
  return -1;
}

int json_stringify_val(js_rt *rt, jsval v, jstr **out) {
  js_t *j = calloc(1, sizeof(js_t));
  j->rt = rt; j->replacer = V_UNDEF;
  sb_init(&j->out);
  jobj *root = obj_new(rt);
  obj_add(rt, root, rt->a_empty, v, P_DEFAULT);
  tmp_push(rt, V_OBJ(root));
  int w = 0;
  int e = ser(j, V_OBJ(root), V_STR(ATOM_STR(rt->a_empty)), v, &w);
  tmp_pop(rt, 1);
  if (e < 0 || !w) { sb_free(&j->out); free(j); *out = NULL; return e; }
  *out = sb_done(rt, &j->out);
  free(j);
  return 0;
}

NATIVE(json_stringify) {
  js_t *j = calloc(1, sizeof(js_t));
  j->rt = rt; j->replacer = V_UNDEF;
  sb_init(&j->out);
  uint32_t m = TMP_MARK(rt);
  jsval rep = A(1), space = A(2);
  if (obj_is_callable(rep)) j->replacer = rep;
  else if (V_ISOBJ(rep) && O(rep)->cls == JC_ARRAY) {
    jobj *pl = arr_new(rt, 0);
    tmp_push(rt, V_OBJ(pl));
    for (uint32_t i = 0; i < O(rep)->u.arr.len; i++) {
      jsval e;
      if (get_index(rt, rep, i, &e) < 0) goto fail;
      jstr *s = NULL;
      if (V_ISSTR(e)) s = S(e);
      else if (V_ISNUM(e) || (V_ISOBJ(e) && (O(e)->cls == JC_NUMBER || O(e)->cls == JC_STRING))) { s = to_string(rt, e); if (!s) goto fail; }
      if (!s) continue;
      int dup = 0;
      for (uint32_t k = 0; k < pl->u.arr.len; k++) if (str_eq(rt, S(pl->u.arr.v[k]), s)) dup = 1;
      if (!dup) arr_push(rt, pl, V_STR(s));
    }
    j->plist = pl;
  }
  if (V_ISOBJ(space)) {
    if (O(space)->cls == JC_NUMBER) { double d; if (to_number(rt, space, &d) < 0) goto fail; space = V_NUM(d); }
    else if (O(space)->cls == JC_STRING) { jstr *s = to_string(rt, space); if (!s) goto fail; space = V_STR(s); }
  }
  if (V_ISNUM(space)) {
    double d = v_num(space);
    int n = d >= 10 ? 10 : d >= 1 ? (int)d : 0;
    if (n) { char sp[11]; memset(sp, ' ', n); j->gap = str_ascii(rt, sp, n); }
  } else if (V_ISSTR(space) && S(space)->len) {
    j->gap = str_sub(rt, S(space), 0, S(space)->len > 10 ? 10 : S(space)->len);
  }
  if (j->gap) tmp_push(rt, V_STR(j->gap));
  jobj *root = obj_new(rt);
  obj_add(rt, root, rt->a_empty, A(0), P_DEFAULT);
  tmp_push(rt, V_OBJ(root));
  int w = 0;
  if (ser(j, V_OBJ(root), V_STR(ATOM_STR(rt->a_empty)), A(0), &w) < 0) goto fail;
  TMP_RESET(rt, m);
  if (j->out.oom) { sb_free(&j->out); free(j); return THROW_RANGE("Invalid string length"); }
  if (!w) { sb_free(&j->out); *ret = V_UNDEF; }
  else *ret = V_STR(sb_done(rt, &j->out));
  free(j);
  return 0;
fail:
  TMP_RESET(rt, m);
  sb_free(&j->out);
  free(j);
  return -1;
}

void init_json(js_rt *rt) {
  jobj *j = obj_new(rt);
  define_native(rt, j, "parse", json_parse, 2);
  define_native(rt, j, "stringify", json_stringify, 3);
  obj_def(rt, j, &rt->s_toStringTag->h, V_STR(str_cstr(rt, "JSON")), P_C);
  define_val(rt, rt->global, "JSON", V_OBJ(j), P_HIDDEN);
}
