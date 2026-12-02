// SPDX-License-Identifier: GPL-2.0-or-later
/* From syntax tree to bytecode.
 *
 * Two passes over the tree. The resolve pass binds every identifier to its
 * declaration, marks variables that inner functions use (those live in a
 * heap environment, the others in frame slots) and decides which references
 * need a temporal-dead-zone check. The code pass then emits stack-machine
 * bytecode per function. Global names (top-level var, let, const and
 * unresolved identifiers) are looked up by name with an inline cache. */
#include "ast.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

/* ================= resolve pass ================= */

typedef struct rctx { js_rt *rt; parser *p; funcinfo *fn; scope *sc; int force_capture; } rctx;

static int is_lexical(var *v) { return v->kind == VK_LET || v->kind == VK_CONST || v->kind == VK_CLASS || v->kind == VK_CLASSNAME; }

static var *rlookup(rctx *r, jatom name) {
  for (scope *s = r->sc; s; s = s->parent) {
    for (var *v = s->vars; v; v = v->next) if (v->name == name) {
      if (s->kind != SC_SCRIPT && (s->fn != r->fn || r->force_capture)) v->captured = 1;
      return v;
    }
    if (name == r->rt->a_arguments && s->kind == SC_FUNC && s->fn && !(s->fn->flags & (FI_ARROW | FI_TOP | FI_FIELDINIT | FI_STATICINIT))) {
      funcinfo *f = s->fn;
      var *v = pmalloc(r->p, sizeof(var));
      v->name = name; v->kind = VK_VAR; v->sc = s; v->slot = -1; v->inited = 1;
      v->next = s->vars; s->vars = v;
      if (!s->last) s->last = v;
      f->argvar = v;
      if (s->fn != r->fn) v->captured = 1;
      return v;
    }
  }
  return NULL;
}

static void resolve(rctx *r, node *n);

static void resolve_list(rctx *r, node *n) { for (; n; n = n->next) resolve(r, n); }

static void resolve_ref(rctx *r, node *n) {
  var *v = rlookup(r, n->atom);
  n->v = v;
  if (v && is_lexical(v) && v->sc->kind != SC_SCRIPT) {
    if (v->sc->fn != r->fn || !v->inited || v->sc->kind == SC_SWITCH || r->force_capture) { n->fl |= NF_TDZ; v->tdz = 1; }
  }
}

/* identifiers in a declaration pattern: bindings, then marked initialized */
static void resolve_decl_pattern(rctx *r, node *pat) {
  switch (pat->k) {
  case N_IDENT: { var *v = rlookup(r, pat->atom); pat->v = v; if (v) v->inited = 1; break; }
  case N_DEFAULT: resolve(r, pat->b); resolve_decl_pattern(r, pat->a); break;
  case N_REST: resolve_decl_pattern(r, pat->a); break;
  case N_ARRPAT: for (node *e = pat->a; e; e = e->next) if (e->k != N_HOLE) resolve_decl_pattern(r, e); break;
  case N_OBJPAT:
    for (node *e = pat->a; e; e = e->next) {
      if (e->k == N_REST) resolve_decl_pattern(r, e);
      else { if (e->fl & NF_COMPUTED) resolve(r, e->a); resolve_decl_pattern(r, e->b); }
    }
    break;
  }
}

static void resolve_func(rctx *r, funcinfo *fi) {
  funcinfo *ofn = r->fn; scope *osc = r->sc;
  int ofc = r->force_capture;
  fi->sc->parent = r->sc;
  r->fn = fi; r->sc = fi->sc; r->force_capture = 0;
  for (var *v = fi->sc->vars; v; v = v->next) if (v->kind == VK_PARAM || v->kind == VK_FUNC || v->kind == VK_VAR || v->kind == VK_HIDDEN) v->inited = 1;
  for (node *pn = fi->params; pn; pn = pn->next) resolve_decl_pattern(r, pn);
  if (fi->flags & FI_EXPRBODY) resolve(r, fi->body);
  else resolve_list(r, fi->body);
  r->fn = ofn; r->sc = osc; r->force_capture = ofc;
}

static void enter_scope(rctx *r, scope *s) {
  if (!s) return;
  s->parent = r->sc;
  r->sc = s;
  for (var *v = s->vars; v; v = v->next) if (v->kind == VK_FUNC) v->inited = 1;
}

static void resolve_class(rctx *r, node *n) {
  scope *osc = r->sc;
  enter_scope(r, n->sc);
  if (n->a) resolve(r, n->a);
  /* private names and the class's own name are used from methods: keep them in an env */
  for (var *v = n->sc->vars; v; v = v->next) if (v->kind == VK_CONST) { v->captured = 1; v->inited = 1; }
  for (node *m = n->b; m; m = m->next) {
    if (m->a && (m->fl & NF_COMPUTED)) resolve(r, m->a);
    if (m->b) resolve(r, m->b);
  }
  /* instance fields run inside a synthesized method: everything they use is captured */
  for (node *m = n->fn->fields; m; m = m->next) {
    if (m->a && (m->fl & NF_COMPUTED)) { int o = r->force_capture; r->force_capture = 1; resolve(r, m->a); r->force_capture = o; }
    if (m->b) resolve(r, m->b);
  }
  resolve_func(r, n->fn);
  for (var *v = n->sc->vars; v; v = v->next) if (v->kind == VK_CLASSNAME) v->inited = 1;
  r->sc = osc;
}

static void resolve(rctx *r, node *n) {
  if (!n) return;
  switch (n->k) {
  case N_IDENT: resolve_ref(r, n); break;
  case N_NUM: case N_STR: case N_REGEXP: case N_THIS: case N_SUPER: case N_NEWTARGET: case N_NULL:
  case N_TRUE: case N_FALSE: case N_HOLE: case N_EMPTY: case N_DEBUGGER: case N_BREAK: case N_CONTINUE:
    break;
  case N_TEMPLATE: resolve_list(r, n->b); break;
  case N_TAGGED: resolve(r, n->a); resolve(r, n->b); break;
  case N_ARRAY: case N_SEQ: case N_ARRPAT: resolve_list(r, n->a); break;
  case N_OBJECT: case N_OBJPAT:
    for (node *pr = n->a; pr; pr = pr->next) {
      if (pr->k == N_REST) { resolve(r, pr->a); continue; }
      if (pr->fl & NF_COMPUTED) resolve(r, pr->a);
      resolve(r, pr->b);
    }
    break;
  case N_FUNC: resolve_func(r, n->fn); break;
  case N_FUNCDECL: resolve_func(r, n->fn); break;
  case N_CLASS: resolve_class(r, n); break;
  case N_CLASSDECL: {
    resolve_class(r, n);
    var *v = rlookup(r, n->atom);
    n->v = v;
    if (v) v->inited = 1;
    break;
  }
  case N_MEMBER: resolve(r, n->a); break;
  case N_UNARY: case N_UPDATE: case N_SPREAD: case N_YIELD: case N_AWAIT: case N_OPTCHAIN: case N_EXPR:
  case N_RETURN: case N_THROW: case N_REST: case N_PAREN:
    resolve(r, n->a); break;
  case N_DEFAULT: resolve(r, n->b); resolve(r, n->a); break;
  case N_INDEX: case N_BINARY: case N_LOGICAL: case N_ASSIGN: case N_WHILE: case N_DOWHILE:
    resolve(r, n->a); resolve(r, n->b); break;
  case N_CALL: case N_NEW: resolve(r, n->a); resolve_list(r, n->b); break;
  case N_COND: case N_IF: resolve(r, n->a); resolve(r, n->b); resolve(r, n->c); break;
  case N_VAR:
    for (node *d = n->a; d; d = d->next) { resolve(r, d->b); resolve_decl_pattern(r, d->a); }
    break;
  case N_BLOCK: {
    scope *osc = r->sc;
    enter_scope(r, n->sc);
    if (n->b) resolve_decl_pattern(r, n->b); /* catch parameter */
    if (n->sc && n->sc->kind == SC_CATCH) resolve(r, n->a);
    else resolve_list(r, n->a);
    r->sc = osc;
    break;
  }
  case N_FOR: {
    scope *osc = r->sc;
    enter_scope(r, n->sc);
    resolve(r, n->a); resolve(r, n->b); resolve(r, n->c); resolve(r, n->d);
    r->sc = osc;
    break;
  }
  case N_FORIN: case N_FOROF: {
    scope *osc = r->sc;
    enter_scope(r, n->sc);
    resolve(r, n->b);
    if (n->a->k == N_VAR) resolve_decl_pattern(r, n->a->a->a);
    else resolve(r, n->a);
    resolve(r, n->d);
    r->sc = osc;
    break;
  }
  case N_TRY: resolve(r, n->a); resolve(r, n->b); resolve(r, n->c); break;
  case N_SWITCH: {
    resolve(r, n->a);
    scope *osc = r->sc;
    enter_scope(r, n->sc);
    for (node *c = n->b; c; c = c->next) { resolve(r, c->a); resolve_list(r, c->b); }
    r->sc = osc;
    break;
  }
  case N_LABEL: resolve(r, n->a); break;
  case N_PROP: if (n->fl & NF_COMPUTED) resolve(r, n->a); resolve(r, n->b); break;
  default: break;
  }
}

/* ================= code pass ================= */

enum { CX_LOOP = 1, CX_LABEL, CX_SWITCH, CX_TRY, CX_FINALLY, CX_ENV, CX_FOROF, CX_FORIN };

typedef struct ctx {
  int kind;
  jatom label;          /* loops: own label set (up to a few) */
  jatom labels[4]; int nlabels;
  int brk, cont;        /* labels */
  node *fin;            /* CX_FINALLY: the finally block */
  int sp;               /* stack depth at entry */
} ctx;

typedef struct lbl { int pos; int *patch; int npatch, cap; } lbl;

typedef struct cfunc {
  struct cfunc *parent;
  js_rt *rt; parser *p;
  funcinfo *fi;
  uint8_t *code; uint32_t n, cap;
  jsval *consts; uint32_t nconsts, constcap;
  uint32_t nics;
  uint32_t *lines; uint32_t nlines, linecap; int lastline;
  int sp, maxsp;
  int nlocals;
  scope *sc;
  ctx ctxs[128]; int nctx;
  lbl *labels; int nlabels, labelcap;
  int result_slot;      /* top level: completion value */
  int chain_sp[32]; int chain_lbl[32]; int nchain;
  jatom pending_labels[4]; int npending;
  int failed;
  int last_op_pos, last_op_end, last_label_pos; /* peephole state */
  int prev_op_pos, prev_op_end;
  int getloc_at;      /* position of the last plain GETLOC emitted */
} cfunc;

static void cerr(cfunc *c, int line, const char *fmt, ...) {
  parser *p = c->p;
  if (p->failed) return;
  p->failed = 1;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p->err, p->errsz, fmt, ap);
  va_end(ap);
  p->errline = line;
}

static void emit_byte(cfunc *c, uint8_t b) {
  if (c->n == c->cap) {
    c->cap = c->cap ? c->cap * 2 : 256;
    c->code = realloc(c->code, c->cap);
  }
  c->code[c->n++] = b;
}
static void emit_u16(cfunc *c, uint32_t v) { emit_byte(c, v & 0xff); emit_byte(c, (v >> 8) & 0xff); }
static void emit_u32(cfunc *c, uint32_t v) { emit_u16(c, v & 0xffff); emit_u16(c, v >> 16); }

static void adj(cfunc *c, int d) {
  c->sp += d;
  if (c->sp > c->maxsp) c->maxsp = c->sp;
}
/* the last instruction emitted, for peephole fusion; a label placed at the
 * current position forbids fusing across it */
static void rec(cfunc *c, int start) {
  c->prev_op_pos = c->last_op_pos; c->prev_op_end = c->last_op_end;
  c->last_op_pos = start; c->last_op_end = c->n;
}
static int rd16c(cfunc *c, int at) { return c->code[at] | (c->code[at + 1] << 8); }
static int last_is(cfunc *c, int o) {
  return c->last_op_end == (int)c->n && c->last_label_pos != (int)c->n && c->n > 0 && c->code[c->last_op_pos] == o;
}
static void op(cfunc *c, int o, int d) { int st = c->n; emit_byte(c, o); adj(c, d); rec(c, st); }
static void op16(cfunc *c, int o, uint32_t a, int d) { int st = c->n; emit_byte(c, o); emit_u16(c, a); adj(c, d); rec(c, st); }

static void mark_line(cfunc *c, int line) {
  if (line <= 0 || line == c->lastline) return;
  c->lastline = line;
  if (c->nlines == c->linecap) {
    c->linecap = c->linecap ? c->linecap * 2 : 32;
    c->lines = realloc(c->lines, c->linecap * 2 * sizeof(uint32_t));
  }
  c->lines[2 * c->nlines] = c->n;
  c->lines[2 * c->nlines + 1] = line;
  c->nlines++;
}

static int add_const(cfunc *c, jsval v) {
  if (!V_ISNUM(v) || 1) {
    uint32_t lim = c->nconsts < 512 ? 0 : c->nconsts - 512;
    for (uint32_t i = c->nconsts; i-- > lim;) {
      if (c->consts[i] == v) return i;
    }
  }
  if (c->nconsts == c->constcap) {
    c->constcap = c->constcap ? c->constcap * 2 : 16;
    c->consts = realloc(c->consts, c->constcap * sizeof(jsval));
  }
  c->consts[c->nconsts] = v;
  if (c->nconsts >= 65535) cerr(c, c->lastline, "too many constants in one function");
  return c->nconsts++;
}
static int katom(cfunc *c, jatom a) { return add_const(c, atom_val(a)); }

static int new_label(cfunc *c) {
  if (c->nlabels == c->labelcap) {
    c->labelcap = c->labelcap ? c->labelcap * 2 : 32;
    c->labels = realloc(c->labels, c->labelcap * sizeof(lbl));
  }
  lbl *l = &c->labels[c->nlabels];
  l->pos = -1; l->patch = NULL; l->npatch = l->cap = 0;
  return c->nlabels++;
}
static void place(cfunc *c, int l) { c->labels[l].pos = c->n; c->last_label_pos = c->n; }
static void emit_target(cfunc *c, int l) {
  lbl *x = &c->labels[l];
  if (x->npatch == x->cap) { x->cap = x->cap ? x->cap * 2 : 4; x->patch = realloc(x->patch, x->cap * sizeof(int)); }
  x->patch[x->npatch++] = c->n;
  emit_u32(c, 0);
}
static int fused_branch(int cmp, int jt) {
  switch (cmp) {
  case OP_LT: return jt ? OP_JLT : OP_JNLT;
  case OP_LE: return jt ? OP_JLE : OP_JNLE;
  case OP_GT: return jt ? OP_JGT : OP_JNGT;
  case OP_GE: return jt ? OP_JGE : OP_JNGE;
  case OP_SEQ: return jt ? OP_JSEQ : OP_JSNE;
  case OP_SNE: return jt ? OP_JSNE : OP_JSEQ;
  case OP_EQ: return jt ? OP_JEQ : OP_JNE;
  case OP_NE: return jt ? OP_JNE : OP_JEQ;
  }
  return -1;
}
static void jump(cfunc *c, int o, int l, int d) {
  if (o == OP_JT || o == OP_JF) {
    if (last_is(c, OP_NOT)) { c->n = c->last_op_pos; o = o == OP_JT ? OP_JF : OP_JT; }
    int f = c->last_op_end == (int)c->n && c->last_label_pos != (int)c->n && c->n > 0 ? fused_branch(c->code[c->last_op_pos], o == OP_JT) : -1;
    if (f >= OP_JLT && f <= OP_JNGE && c->prev_op_end == c->last_op_pos && c->last_label_pos <= c->prev_op_pos) {
      /* the compare's operands: two locals, or a local and a number */
      int cmp_at = c->last_op_pos, p = c->prev_op_pos, kind = f - OP_JLT;
      int pop = c->code[p];
      if (pop == OP_GETLOC2) {
        int a = rd16c(c, p + 1), b = rd16c(c, p + 3);
        c->n = p;
        int st = c->n;
        emit_byte(c, OP_JCMPLL); emit_byte(c, kind); emit_u16(c, a); emit_u16(c, b); emit_target(c, l); adj(c, d);
        rec(c, st);
        return;
      }
      (void)cmp_at;
      if (pop == OP_INT8 || pop == OP_INT32 || pop == OP_CONST) {
        /* the instruction before the constant must be a GETLOC right before it */
        double k = 0; int ok = 1;
        if (pop == OP_INT8) k = (int8_t)c->code[p + 1];
        else if (pop == OP_INT32) { int32_t v; memcpy(&v, c->code + p + 1, 4); k = v; }
        else { jsval cv = c->consts[rd16c(c, p + 1)]; if (V_ISNUM(cv)) k = v_num(cv); else ok = 0; }
        int gl = p - 3;
        if (ok && gl >= 0 && c->code[gl] == OP_GETLOC && c->last_label_pos <= gl && c->getloc_at == gl) {
          int slot = rd16c(c, gl + 1);
          c->n = gl;
          int st = c->n;
          int ki = add_const(c, V_NUM(k));
          emit_byte(c, OP_JCMPLK); emit_byte(c, kind); emit_u16(c, slot); emit_u16(c, ki); emit_target(c, l); adj(c, d);
          rec(c, st);
          return;
        }
      }
    }
    if (f >= 0) {
      c->n = c->last_op_pos;
      int st = c->n;
      emit_byte(c, f); emit_target(c, l); adj(c, d);
      rec(c, st);
      return;
    }
  }
  int st = c->n;
  emit_byte(c, o); emit_target(c, l); adj(c, d);
  rec(c, st);
}

static void patch_labels(cfunc *c) {
  for (int i = 0; i < c->nlabels; i++) {
    lbl *x = &c->labels[i];
    for (int k = 0; k < x->npatch; k++) {
      int at = x->patch[k];
      int32_t rel = x->pos - (at + 4);
      uint32_t u = (uint32_t)rel;
      c->code[at] = u & 0xff; c->code[at + 1] = (u >> 8) & 0xff; c->code[at + 2] = (u >> 16) & 0xff; c->code[at + 3] = u >> 24;
    }
    free(x->patch);
  }
}

static int new_ic(cfunc *c) { return c->nics++; }

/* obj.name, with obj on the stack; GETLOC or THIS right before fuse into one instruction */
static void emit_getfield(cfunc *c, int o, jatom name) {
  int d = o == OP_GETFIELD ? 0 : 1;
  if (last_is(c, OP_GETLOC) && c->n - c->last_op_pos == 3) {
    int slot = rd16c(c, c->last_op_pos + 1);
    c->n = c->last_op_pos;
    int st = c->n;
    emit_byte(c, o == OP_GETFIELD ? OP_GETLOCF : OP_GETLOCF2); emit_u16(c, slot); emit_u16(c, katom(c, name)); emit_u16(c, new_ic(c));
    adj(c, d);
    rec(c, st);
    return;
  }
  if (o == OP_GETFIELD && last_is(c, OP_THIS) && c->n - c->last_op_pos == 1) {
    c->n = c->last_op_pos;
    int st = c->n;
    emit_byte(c, OP_GETTHISF); emit_u16(c, katom(c, name)); emit_u16(c, new_ic(c));
    rec(c, st);
    return;
  }
  int st = c->n;
  emit_byte(c, o); emit_u16(c, katom(c, name)); emit_u16(c, new_ic(c));
  adj(c, d);
  rec(c, st);
}
static int new_local(cfunc *c) { if (c->nlocals >= 65000) cerr(c, c->lastline, "too many local variables"); return c->nlocals++; }

static void cexpr(cfunc *c, node *n);
static void cstmt(cfunc *c, node *n);
static void cstmts(cfunc *c, node *n);
static void cexpr_void(cfunc *c, node *e);
static funcbc *compile_func(cfunc *parent, funcinfo *fi);
static void bind_pattern(cfunc *c, node *pat, int mode);
static void push_ctx(cfunc *c, int kind) {
  if (c->nctx >= 128) { cerr(c, c->lastline, "statements nested too deeply"); c->nctx = 127; }
  ctx *x = &c->ctxs[c->nctx++];
  memset(x, 0, sizeof *x);
  x->kind = kind;
  x->sp = c->sp;
}

/* ---- variable access ---- */

/* hops from the current scope to v's scope through scopes that have an env */
static int env_depth(cfunc *c, var *v) {
  int d = 0;
  for (scope *s = c->sc; s && s != v->sc; s = s->parent) if (s->has_env) d++;
  return d;
}

static int is_global_var(var *v) { return !v || v->sc->kind == SC_SCRIPT; }

static void emit_get_var(cfunc *c, jatom name, var *v, int check) {
  if (is_global_var(v)) {
    emit_byte(c, OP_GETGLOBAL); emit_u16(c, katom(c, name)); emit_u16(c, new_ic(c)); adj(c, 1);
    return;
  }
  if (v->captured) {
    int d = env_depth(c, v);
    emit_byte(c, check ? OP_GETENVC : OP_GETENV); emit_byte(c, d); emit_u16(c, v->slot);
    if (check) emit_u16(c, katom(c, name));
  } else if (!check) {
    if (last_is(c, OP_GETLOC) && c->n - c->last_op_pos == 3) {
      /* two locals in a row: one instruction */
      int a = c->code[c->last_op_pos + 1] | (c->code[c->last_op_pos + 2] << 8);
      c->n = c->last_op_pos;
      int st = c->n;
      emit_byte(c, OP_GETLOC2); emit_u16(c, a); emit_u16(c, v->slot);
      adj(c, 1);
      rec(c, st);
      return;
    }
    int st = c->n;
    emit_byte(c, OP_GETLOC); emit_u16(c, v->slot);
    adj(c, 1);
    rec(c, st);
    c->getloc_at = st;
    return;
  } else {
    emit_byte(c, OP_GETLOCC); emit_u16(c, v->slot); emit_u16(c, katom(c, name));
  }
  adj(c, 1);
}

static int fn_strict(cfunc *c) { return c->fi->strict || (c->fi->flags & (FI_METHOD | FI_CTOR)); }

/* mode: 0 assignment (keep value on stack), 1 declaration init (pop),
 * 2 assignment and pop */
static void emit_set_var(cfunc *c, jatom name, var *v, int mode, int line) {
  int keep = mode == 0;
  if (is_global_var(v)) {
    if (mode == 1 && v && (v->kind == VK_LET || v->kind == VK_CONST || v->kind == VK_CLASS)) {
      op16(c, OP_INITLEX, katom(c, name), -1);
      return;
    }
    emit_byte(c, OP_SETGLOBAL); emit_u16(c, katom(c, name)); emit_u16(c, new_ic(c)); emit_byte(c, fn_strict(c));
    if (!keep) op(c, OP_POP, -1);
    return;
  }
  if (mode != 1) {
    if (v->kind == VK_CONST || v->kind == VK_CLASSNAME) {
      /* TDZ first, then the error */
      if (v->tdz) {
        if (v->captured) { emit_byte(c, OP_CHKENV); emit_byte(c, env_depth(c, v)); emit_u16(c, v->slot); emit_u16(c, katom(c, name)); }
        else { emit_byte(c, OP_CHKLOC); emit_u16(c, v->slot); emit_u16(c, katom(c, name)); }
      }
      emit_byte(c, OP_THROWERR); emit_byte(c, E_TYPE); emit_u16(c, add_const(c, V_STR(str_cstr(c->rt, "Assignment to constant variable."))));
      if (!keep) op(c, OP_POP, -1);
      return;
    }
    if (v->kind == VK_HIDDEN && v->fdecl) { /* a function expression's own name: read-only */
      if (fn_strict(c)) { emit_byte(c, OP_THROWERR); emit_byte(c, E_TYPE); emit_u16(c, add_const(c, V_STR(str_cstr(c->rt, "Assignment to constant variable.")))); }
      if (!keep) op(c, OP_POP, -1);
      return;
    }
  }
  int check = mode != 1 && is_lexical(v) && v->tdz;
  (void)line;
  if (v->captured) {
    int d = env_depth(c, v);
    if (check) { emit_byte(c, OP_SETENVC); emit_byte(c, d); emit_u16(c, v->slot); emit_u16(c, katom(c, name)); if (!keep) op(c, OP_POP, -1); return; }
    emit_byte(c, keep ? OP_SETENV : OP_PUTENV); emit_byte(c, d); emit_u16(c, v->slot);
  } else {
    if (check) { emit_byte(c, OP_SETLOCC); emit_u16(c, v->slot); emit_u16(c, katom(c, name)); if (!keep) op(c, OP_POP, -1); return; }
    emit_byte(c, keep ? OP_SETLOC : OP_PUTLOC); emit_u16(c, v->slot);
  }
  if (!keep) adj(c, -1);
}

/* ---- scopes ---- */

static void assign_scope_slots(cfunc *c, scope *s) {
  s->nenv = 0;
  s->has_env = 0;
  for (var *v = s->vars; v; v = v->next) {
    if (s->kind == SC_SCRIPT) continue;
    if (v->captured) { v->slot = s->nenv++; s->has_env = 1; }
  }
  for (var *v = s->vars; v; v = v->next) {
    if (s->kind == SC_SCRIPT || v->captured) continue;
    if (v->kind == VK_PARAM && v->slot >= 0 && s->kind == SC_FUNC) continue; /* simple param: already in its slot */
    v->slot = new_local(c);
  }
}

static void hoist_functions(cfunc *c, scope *s) {
  for (var *v = s->vars; v; v = v->next) {
    if (v->kind != VK_FUNC || !v->fdecl) continue;
    funcbc *fb = compile_func(c, v->fdecl->fn);
    if (!fb) return;
    op16(c, OP_CLOSURE, add_const(c, V_P(fb)), 1);
    if (v->annexb) { op(c, OP_DUP, 1); emit_set_var(c, v->name, v->annexb, 2, 0); }
    if (s->kind == SC_SCRIPT) op16(c, OP_DEFFUNC, katom(c, v->name), -1);
    else emit_set_var(c, v->name, v, 1, 0);
  }
}

/* entering a block-like scope: slots, env, TDZ holes, hoisted functions */
static void enter_block(cfunc *c, scope *s) {
  if (!s) return;
  assign_scope_slots(c, s);
  c->sc = s;
  if (s->has_env) { op16(c, OP_PUSHENV, s->nenv, 0); push_ctx(c, CX_ENV); }
  for (var *v = s->vars; v; v = v->next) {
    if (!is_lexical(v)) continue;
    if (v->captured) { op(c, OP_HOLE, 1); emit_byte(c, OP_PUTENV); emit_byte(c, 0); emit_u16(c, v->slot); adj(c, -1); }
    else if (v->tdz) { op(c, OP_HOLE, 1); emit_byte(c, OP_PUTLOC); emit_u16(c, v->slot); adj(c, -1); }
  }
  hoist_functions(c, s);
}

static void leave_block(cfunc *c, scope *s, scope *outer) {
  if (!s) return;
  if (s->has_env) { op(c, OP_POPENV, 0); c->nctx--; }
  c->sc = outer;
}

/* ---- jumps out of statements ---- */

static void inline_finally(cfunc *c, int upto);

/* unwind contexts above index `target` (exclusive); `exiting` includes the target itself for break of for-of/in */
static void unwind_to(cfunc *c, int target, int include_target_iter) {
  for (int i = c->nctx - 1; i > target; i--) {
    ctx *x = &c->ctxs[i];
    switch (x->kind) {
    case CX_ENV: op(c, OP_POPENV, 0); break;
    case CX_TRY: op(c, OP_ENDTRY, 0); break;
    case CX_FINALLY: op(c, OP_ENDTRY, 0); inline_finally(c, i); break;
    case CX_FOROF: op(c, OP_ITERCLOSE, 0); break;
    case CX_FORIN: op(c, OP_POP, 0); break;
    }
  }
  if (include_target_iter && target >= 0) {
    ctx *x = &c->ctxs[target];
    if (x->kind == CX_FOROF) op(c, OP_ITERCLOSE, 0);
    else if (x->kind == CX_FORIN) op(c, OP_POP, 0);
  }
}

/* compile the finally block of context i with the contexts above it hidden */
static void inline_finally(cfunc *c, int i) {
  int saved = c->nctx;
  ctx save[128];
  memcpy(save, c->ctxs, saved * sizeof(ctx));
  c->nctx = i;
  int sp = c->sp;
  cstmt(c, c->ctxs[i].fin);
  c->sp = sp;
  memcpy(c->ctxs, save, saved * sizeof(ctx));
  c->nctx = saved;
}

static int has_label(ctx *x, jatom l) {
  for (int i = 0; i < x->nlabels; i++) if (x->labels[i] == l) return 1;
  return 0;
}

static void cbreak(cfunc *c, node *n, int is_continue) {
  for (int i = c->nctx - 1; i >= 0; i--) {
    ctx *x = &c->ctxs[i];
    int match;
    if (is_continue) match = x->kind == CX_LOOP && (!n->atom || has_label(x, n->atom));
    else if (n->atom) match = (x->kind == CX_LOOP || x->kind == CX_LABEL || x->kind == CX_SWITCH) && has_label(x, n->atom);
    else match = x->kind == CX_LOOP || x->kind == CX_SWITCH;
    if (!match) continue;
    int sp = c->sp;
    if (is_continue) {
      unwind_to(c, i, 0);
      jump(c, OP_JMP, x->cont, 0);
    } else {
      /* a loop's iterator context sits just inside the loop context */
      unwind_to(c, i, 0);
      jump(c, OP_JMP, x->brk, 0);
    }
    c->sp = sp;
    return;
  }
  cerr(c, n->line, is_continue ? "illegal continue statement" : "illegal break statement");
}

/* ---- expressions ---- */

static void cnum(cfunc *c, double d) {
  int32_t i;
  if (d_i32(d, &i) && !(d == 0 && signbit(d))) {
    int st = c->n;
    if (i >= -128 && i <= 127) { emit_byte(c, OP_INT8); emit_byte(c, (uint8_t)(int8_t)i); adj(c, 1); rec(c, st); return; }
    emit_byte(c, OP_INT32); emit_u32(c, (uint32_t)i); adj(c, 1);
    rec(c, st);
    return;
  }
  op16(c, OP_CONST, add_const(c, V_NUM(d)), 1);
}

static jstr *describe(cfunc *c, node *n, int depth) {
  js_rt *rt = c->rt;
  if (depth > 3) return str_cstr(rt, "...");
  switch (n->k) {
  case N_IDENT: return ATOM_STR(n->atom);
  case N_THIS: return str_cstr(rt, "this");
  case N_SUPER: return str_cstr(rt, "super");
  case N_MEMBER: {
    jstr *a = describe(c, n->a, depth + 1);
    a = str_concat(rt, a, str_cstr(rt, (n->fl & NF_OPTIONAL) ? "?." : "."));
    return str_flat(rt, str_concat(rt, a, ATOM_STR(n->atom)));
  }
  case N_INDEX: return str_flat(rt, str_concat(rt, describe(c, n->a, depth + 1), str_cstr(rt, "[...]")));
  case N_CALL: return str_flat(rt, str_concat(rt, describe(c, n->a, depth + 1), str_cstr(rt, "(...)")));
  case N_PAREN: return describe(c, n->a, depth);
  case N_OPTCHAIN: return describe(c, n->a, depth);
  default: return str_cstr(rt, "expression");
  }
}

static int has_spread(node *list) { for (; list; list = list->next) if (list->k == N_SPREAD) return 1; return 0; }
static int count_list(node *l) { int n = 0; for (; l; l = l->next) n++; return n; }

/* arguments as an array (for spread calls) */
static void cargs_array(cfunc *c, node *args) {
  emit_byte(c, OP_ARRAY); emit_u16(c, 0); adj(c, 1);
  for (node *a = args; a; a = a->next) {
    if (a->k == N_SPREAD) { cexpr(c, a->a); op(c, OP_ARRSPREAD, -1); }
    else { cexpr(c, a); op(c, OP_ARRPUSH, -1); }
  }
}

static void copt_check(cfunc *c, int extra) {
  if (!c->nchain) { cerr(c, c->lastline, "internal error: optional chain"); return; }
  emit_byte(c, OP_JNUL); emit_byte(c, extra); emit_target(c, c->chain_lbl[c->nchain - 1]);
}

static void ccall(cfunc *c, node *n) {
  node *f = n->a;
  int argc = count_list(n->b), spread = has_spread(n->b);
  mark_line(c, n->line);
  if (f->k == N_SUPER) {
    if (spread) { cargs_array(c, n->b); op(c, OP_SUPERCALLARR, 0); }
    else { for (node *a = n->b; a; a = a->next) cexpr(c, a); op16(c, OP_SUPERCALL, argc, 1 - argc); }
    return;
  }
  jstr *name = describe(c, f, 0);
  int namek = add_const(c, V_STR(name));
  while (f->k == N_PAREN) f = f->a;
  if (f->k == N_MEMBER && f->a->k == N_SUPER) {
    op16(c, OP_CONST, katom(c, f->atom), 1);
    op(c, OP_GETSUPER, 0);
    op(c, OP_THIS, 1);
  } else if (f->k == N_INDEX && f->a->k == N_SUPER) {
    cexpr(c, f->b);
    op(c, OP_GETSUPER, 0);
    op(c, OP_THIS, 1);
  } else if (f->k == N_MEMBER) {
    cexpr(c, f->a);
    if (f->fl & NF_OPTIONAL) copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1);
    emit_getfield(c, OP_GETFIELD2, f->atom);
  } else if (f->k == N_INDEX) {
    cexpr(c, f->a);
    if (f->fl & NF_OPTIONAL) copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1);
    if (f->b->k == N_IDENT && f->b->op == 1) emit_get_var(c, f->b->atom, f->b->v, 0);
    else cexpr(c, f->b);
    op(c, OP_GETELEM2, 0);
  } else {
    cexpr(c, f);
    if (n->fl & NF_OPTIONAL) { copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1); }
    op(c, OP_UNDEF, 1);
    goto args;
  }
  if (n->fl & NF_OPTIONAL) {
    op(c, OP_SWAP, 0);
    copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1);
    op(c, OP_SWAP, 0);
  }
args:
  if (spread) {
    cargs_array(c, n->b);
    op16(c, OP_CALLARR, namek, -2);
  } else {
    for (node *a = n->b; a; a = a->next) cexpr(c, a);
    emit_byte(c, OP_CALL); emit_u16(c, argc); emit_u16(c, namek); adj(c, -argc - 1);
  }
}

static void cfunc_expr(cfunc *c, node *n, jatom name_hint) {
  funcinfo *fi = n->fn;
  if (!fi->name && name_hint) fi->name = name_hint;
  funcbc *fb = compile_func(c, fi);
  if (!fb) return;
  op16(c, OP_CLOSURE, add_const(c, V_P(fb)), 1);
}

static void cclass(cfunc *c, node *n, jatom name_hint);

static void cobject(cfunc *c, node *n) {
  int nprops = 0;
  for (node *pr = n->a; pr; pr = pr->next) if (pr->op == PK_INIT || pr->op == PK_SHORTHAND) nprops++;
  { int st = c->n; emit_byte(c, OP_OBJECT); emit_byte(c, nprops > 255 ? 255 : nprops); adj(c, 1); rec(c, st); } /* slots to reserve */
  for (node *pr = n->a; pr; pr = pr->next) {
    if (pr->fl & NF_COVERINIT) { cerr(c, pr->line, "invalid shorthand property initializer"); return; }
    switch (pr->op) {
    case PK_SPREAD: cexpr(c, pr->b); op(c, OP_SPREADOBJ, -1); break;
    case PK_PROTO: cexpr(c, pr->b); op(c, OP_SETPROTO, -1); break;
    case PK_INIT: case PK_SHORTHAND:
      if (pr->fl & NF_COMPUTED) {
        cexpr(c, pr->a); op(c, OP_TOKEY, 0);
        if (pr->b->k == N_FUNC) cfunc_expr(c, pr->b, NULL); else cexpr(c, pr->b);
        op(c, OP_DEFELEM, -2);
      } else {
        if (pr->b->k == N_FUNC) cfunc_expr(c, pr->b, pr->a->atom);
        else if (pr->b->k == N_CLASS) cclass(c, pr->b, pr->a->atom);
        else cexpr(c, pr->b);
        { int st = c->n; emit_byte(c, OP_DEFFIELD); emit_u16(c, katom(c, pr->a->atom)); emit_u16(c, new_ic(c)); adj(c, -1); rec(c, st); }
      }
      break;
    case PK_METHOD: case PK_GET: case PK_SET:
      if (pr->fl & NF_COMPUTED) { cexpr(c, pr->a); op(c, OP_TOKEY, 0); }
      else op16(c, OP_CONST, katom(c, pr->a->atom), 1);
      cfunc_expr(c, pr->b, (pr->fl & NF_COMPUTED) ? NULL : pr->a->atom);
      emit_byte(c, OP_DEFMETHOD); emit_byte(c, (pr->op == PK_GET ? 1 : pr->op == PK_SET ? 2 : 0) | 0x10); adj(c, -2);
      break;
    }
  }
}

static void ctemplate(cfunc *c, node *n) {
  node *s = n->a, *e = n->b;
  op16(c, OP_CONST, katom(c, s->atom), 1);
  for (s = s->next; e; e = e->next, s = s ? s->next : NULL) {
    cexpr(c, e);
    op(c, OP_TOSTR, 0);
    op(c, OP_ADD, -1);
    if (s && ATOM_STR(s->atom)->len) { op16(c, OP_CONST, katom(c, s->atom), 1); op(c, OP_ADD, -1); }
  }
}

/* the frozen array of cooked strings with its raw property, made once per site */
static jobj *template_object(cfunc *c, node *t) {
  js_rt *rt = c->rt;
  int n = count_list(t->a);
  jobj *cooked = arr_new(rt, n), *raw = arr_new(rt, n);
  for (node *s = t->a; s; s = s->next) {
    arr_push(rt, cooked, s->atom ? atom_val(s->atom) : V_UNDEF);
    arr_push(rt, raw, V_STR(s->raw));
  }
  raw->of = (raw->of & ~OF_EXT) | OF_FROZENARR | OF_SEALARR;
  obj_add(rt, cooked, rt->a_raw, V_OBJ(raw), 0);
  cooked->of = (cooked->of & ~OF_EXT) | OF_FROZENARR | OF_SEALARR;
  return cooked;
}

static void ctagged(cfunc *c, node *n) {
  node *f = n->a;
  mark_line(c, n->line);
  int namek = add_const(c, V_STR(describe(c, f, 0)));
  if (f->k == N_MEMBER) {
    cexpr(c, f->a);
    emit_byte(c, OP_GETFIELD2); emit_u16(c, katom(c, f->atom)); emit_u16(c, new_ic(c)); adj(c, 1);
  } else if (f->k == N_INDEX) {
    cexpr(c, f->a); cexpr(c, f->b); op(c, OP_GETELEM2, 0);
  } else { cexpr(c, f); op(c, OP_UNDEF, 1); }
  jobj *tobj = template_object(c, n->b);
  op16(c, OP_CONST, add_const(c, V_OBJ(tobj)), 1);
  int argc = 1;
  for (node *e = n->b->b; e; e = e->next) { cexpr(c, e); argc++; }
  emit_byte(c, OP_CALL); emit_u16(c, argc); emit_u16(c, namek); adj(c, -argc - 1);
}

static void cupdate(cfunc *c, node *n, int want_old) {
  node *t = n->a;
  int o = n->op == T_INC ? OP_INC : OP_DEC;
  int postfix = !(n->fl & NF_PREFIX) && want_old;
  while (t->k == N_PAREN) t = t->a;
  if (t->k == N_IDENT) {
    emit_get_var(c, t->atom, t->v, (t->fl & NF_TDZ) != 0);
    if (postfix) { op(c, OP_TONUMERIC, 0); op(c, OP_DUP, 1); op(c, o, 0); emit_set_var(c, t->atom, t->v, 2, n->line); }
    else { op(c, o, 0); emit_set_var(c, t->atom, t->v, 0, n->line); }
  } else if (t->k == N_MEMBER) {
    cexpr(c, t->a);
    op(c, OP_DUP, 1);
    emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c));
    if (postfix) {
      op(c, OP_TONUMERIC, 0); op(c, OP_DUP, 1); op(c, OP_ROT3R, 0); op(c, o, 0);
      emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
      op(c, OP_POP, -1);
    } else {
      op(c, o, 0);
      emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
    }
  } else if (t->k == N_INDEX) {
    cexpr(c, t->a);
    if (t->b->k == N_IDENT && t->b->op == 1) emit_get_var(c, t->b->atom, t->b->v, 0); else cexpr(c, t->b);
    op(c, OP_DUP2, 2);
    op(c, OP_GETELEM, -1);
    if (postfix) {
      op(c, OP_TONUMERIC, 0); op(c, OP_DUP, 1); op(c, OP_ROT4L, 0); op(c, o, 0);
      op(c, OP_SETELEM, -2); op(c, OP_POP, -1);
    } else {
      op(c, o, 0);
      op(c, OP_SETELEM, -2);
    }
  } else cerr(c, n->line, "invalid update target");
}

static int binop_code(int t) {
  switch (t) {
  case '+': return OP_ADD; case '-': return OP_SUB; case '*': return OP_MUL; case '/': return OP_DIV;
  case '%': return OP_MOD; case T_EXP: return OP_EXP; case '&': return OP_BAND; case '|': return OP_BOR;
  case '^': return OP_BXOR; case T_SHL: return OP_SHL; case T_SAR: return OP_SAR; case T_SHR: return OP_SHR;
  case T_EQ2: return OP_EQ; case T_NE: return OP_NE; case T_EQ3: return OP_SEQ; case T_NE2: return OP_SNE;
  case '<': return OP_LT; case T_LE: return OP_LE; case '>': return OP_GT; case T_GE: return OP_GE;
  case 'i': return OP_INSTANCEOF; case 'n': return OP_IN;
  case T_ADD_EQ: return OP_ADD; case T_SUB_EQ: return OP_SUB; case T_MUL_EQ: return OP_MUL; case T_DIV_EQ: return OP_DIV;
  case T_MOD_EQ: return OP_MOD; case T_EXP_EQ: return OP_EXP; case T_SHL_EQ: return OP_SHL; case T_SAR_EQ: return OP_SAR;
  case T_SHR_EQ: return OP_SHR; case T_AND_EQ: return OP_BAND; case T_OR_EQ: return OP_BOR; case T_XOR_EQ: return OP_BXOR;
  }
  return OP_NOP;
}

static void cassign(cfunc *c, node *n) {
  node *t = n->a;
  while (t->k == N_PAREN) t = t->a;
  int o = n->op;
  if (o == '=') {
    if (t->k == N_IDENT) {
      if (n->b->k == N_FUNC) cfunc_expr(c, n->b, t->atom);
      else if (n->b->k == N_CLASS) cclass(c, n->b, t->atom);
      else cexpr(c, n->b);
      emit_set_var(c, t->atom, t->v, 0, n->line);
    } else if (t->k == N_MEMBER) {
      if (t->a->k == N_SUPER) {
        op16(c, OP_CONST, katom(c, t->atom), 1);
        cexpr(c, n->b);
        op(c, OP_SETSUPER, -1);
        return;
      }
      cexpr(c, t->a);
      cexpr(c, n->b);
      mark_line(c, n->line);
      emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
    } else if (t->k == N_INDEX) {
      if (t->a->k == N_SUPER) { cexpr(c, t->b); cexpr(c, n->b); op(c, OP_SETSUPER, -1); return; }
      cexpr(c, t->a);
      if (t->b->k == N_IDENT && t->b->op == 1) emit_get_var(c, t->b->atom, t->b->v, 0); else cexpr(c, t->b);
      cexpr(c, n->b);
      mark_line(c, n->line);
      op(c, OP_SETELEM, -2);
    } else if (t->k == N_ARRPAT || t->k == N_OBJPAT) {
      cexpr(c, n->b);
      op(c, OP_DUP, 1);
      bind_pattern(c, t, 2);
    } else cerr(c, n->line, "invalid assignment target");
    return;
  }
  if (o == T_LAND_EQ || o == T_LOR_EQ || o == T_NULL_EQ) {
    int jop = o == T_LAND_EQ ? OP_JFK : o == T_LOR_EQ ? OP_JTK : OP_JNNK;
    int lend = new_label(c);
    if (t->k == N_IDENT) {
      emit_get_var(c, t->atom, t->v, (t->fl & NF_TDZ) != 0);
      jump(c, jop, lend, -1);
      if (n->b->k == N_FUNC) cfunc_expr(c, n->b, t->atom); else cexpr(c, n->b);
      emit_set_var(c, t->atom, t->v, 0, n->line);
      place(c, lend);
    } else if (t->k == N_MEMBER || t->k == N_INDEX) {
      int lskip = new_label(c);
      cexpr(c, t->a);
      if (t->k == N_MEMBER) {
        op(c, OP_DUP, 1);
        emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c));
        jump(c, jop, lskip, -1);
        cexpr(c, n->b);
        emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
      } else {
        cexpr(c, t->b);
        op(c, OP_DUP2, 2);
        op(c, OP_GETELEM, -1);
        jump(c, jop, lskip, -1);
        cexpr(c, n->b);
        op(c, OP_SETELEM, -2);
        /* stack: [v] ; the skip path has [obj key old] */
      }
      jump(c, OP_JMP, lend, 0);
      place(c, lskip);
      if (t->k == N_MEMBER) { /* [obj old] */ c->sp += 1; op(c, OP_SWAP, 0); op(c, OP_POP, -1); }
      else { /* [obj key old] */ c->sp += 2; op(c, OP_ROT3R, 0); op(c, OP_POP, -1); op(c, OP_POP, -1); }
      place(c, lend);
    } else cerr(c, n->line, "invalid assignment target");
    return;
  }
  int bop = binop_code(o);
  if (t->k == N_IDENT) {
    emit_get_var(c, t->atom, t->v, (t->fl & NF_TDZ) != 0);
    cexpr(c, n->b);
    op(c, bop, -1);
    emit_set_var(c, t->atom, t->v, 0, n->line);
  } else if (t->k == N_MEMBER) {
    cexpr(c, t->a);
    op(c, OP_DUP, 1);
    emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c));
    cexpr(c, n->b);
    op(c, bop, -1);
    emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
  } else if (t->k == N_INDEX) {
    cexpr(c, t->a);
    if (t->b->k == N_IDENT && t->b->op == 1) emit_get_var(c, t->b->atom, t->b->v, 0); else cexpr(c, t->b);
    op(c, OP_DUP2, 2);
    op(c, OP_GETELEM, -1);
    cexpr(c, n->b);
    op(c, bop, -1);
    op(c, OP_SETELEM, -2);
  } else cerr(c, n->line, "invalid assignment target");
}

/* ---- destructuring ----
 * The value is on top of the stack and is consumed. mode 1 initializes
 * declarations, mode 2 assigns to existing targets. */
static void bind_target(cfunc *c, node *t, int mode) {
  while (t->k == N_PAREN) t = t->a;
  switch (t->k) {
  case N_IDENT: emit_set_var(c, t->atom, t->v, mode == 1 ? 1 : 2, t->line); break;
  case N_MEMBER:
    cexpr(c, t->a); op(c, OP_SWAP, 0);
    emit_byte(c, OP_SETFIELD); emit_u16(c, katom(c, t->atom)); emit_u16(c, new_ic(c)); adj(c, -1);
    op(c, OP_POP, -1);
    break;
  case N_INDEX:
    cexpr(c, t->a);
    if (t->b->k == N_IDENT && t->b->op == 1) emit_get_var(c, t->b->atom, t->b->v, 0); else cexpr(c, t->b);
    op(c, OP_ROT3L, 0);
    op(c, OP_SETELEM, -2);
    op(c, OP_POP, -1);
    break;
  default: bind_pattern(c, t, mode);
  }
}

static void bind_pattern(cfunc *c, node *pat, int mode) {
  switch (pat->k) {
  case N_IDENT: case N_MEMBER: case N_INDEX: case N_PAREN: bind_target(c, pat, mode); break;
  case N_DEFAULT: {
    int l = new_label(c);
    jump(c, OP_JNOTUNDEF, l, 0);
    op(c, OP_POP, -1);
    node *t = pat->a; while (t->k == N_PAREN) t = t->a;
    if (pat->b->k == N_FUNC && t->k == N_IDENT) cfunc_expr(c, pat->b, t->atom);
    else if (pat->b->k == N_CLASS && t->k == N_IDENT) cclass(c, pat->b, t->atom);
    else cexpr(c, pat->b);
    place(c, l);
    bind_pattern(c, pat->a, mode);
    break;
  }
  case N_ARRPAT: {
    op(c, OP_GETITER, 1);
    for (node *e = pat->a; e; e = e->next) {
      if (e->k == N_HOLE) { op(c, OP_ITERVAL, 1); op(c, OP_POP, -1); continue; }
      if (e->k == N_REST) { op(c, OP_ITERREST, 1); bind_pattern(c, e->a, mode); continue; }
      op(c, OP_ITERVAL, 1);
      bind_pattern(c, e, mode);
    }
    op(c, OP_ITERCLOSE, -2);
    break;
  }
  case N_OBJPAT: {
    op(c, OP_TOOBJ, 0);
    int nkeys = 0;
    int keyslots[64];
    int has_rest = 0;
    for (node *e = pat->a; e; e = e->next) if (e->k == N_REST) has_rest = 1;
    for (node *e = pat->a; e; e = e->next) {
      if (e->k == N_REST) {
        op(c, OP_DUP, 1);
        for (int i = 0; i < nkeys; i++) {
          if (keyslots[i] >= 0x10000) op16(c, OP_CONST, keyslots[i] - 0x10000, 1);
          else { emit_byte(c, OP_GETLOC); emit_u16(c, keyslots[i]); adj(c, 1); }
        }
        op16(c, OP_OBJREST, nkeys, -nkeys);
        bind_pattern(c, e->a, mode);
        continue;
      }
      op(c, OP_DUP, 1);
      if (e->fl & NF_COMPUTED) {
        cexpr(c, e->a);
        op(c, OP_TOKEY, 0);
        if (has_rest && nkeys < 64) {
          int s = new_local(c);
          emit_byte(c, OP_SETLOC); emit_u16(c, s);
          keyslots[nkeys++] = s;
        }
        op(c, OP_GETELEM, -1);
      } else {
        if (has_rest && nkeys < 64) keyslots[nkeys++] = 0x10000 + katom(c, e->a->atom);
        emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, e->a->atom)); emit_u16(c, new_ic(c));
      }
      bind_pattern(c, e->b, mode);
    }
    op(c, OP_POP, -1);
    break;
  }
  default: cerr(c, pat->line, "invalid destructuring target");
  }
}

static void cexpr(cfunc *c, node *n) {
  switch (n->k) {
  case N_NUM: cnum(c, n->num); break;
  case N_STR: op16(c, OP_CONST, katom(c, n->atom), 1); break;
  case N_TEMPLATE: ctemplate(c, n); break;
  case N_TAGGED: ctagged(c, n); break;
  case N_REGEXP:
    emit_byte(c, OP_REGEXP); emit_u16(c, katom(c, n->atom)); emit_u16(c, add_const(c, V_STR(n->raw))); adj(c, 1);
    break;
  case N_IDENT:
    if (n->op == 1 && !n->v) { cerr(c, n->line, "undeclared private name"); break; }
    if (!n->v && n->atom == c->rt->a_undefined) { op(c, OP_UNDEF, 1); break; }
    emit_get_var(c, n->atom, n->v, (n->fl & NF_TDZ) != 0);
    break;
  case N_THIS: op(c, OP_THIS, 1); break;
  case N_NEWTARGET: op(c, OP_NEWTARGET, 1); break;
  case N_NULL: op(c, OP_NULL, 1); break;
  case N_TRUE: op(c, OP_TRUE, 1); break;
  case N_FALSE: op(c, OP_FALSE, 1); break;
  case N_PAREN: cexpr(c, n->a); break;
  case N_ARRAY: {
    if (!has_spread(n->a)) {
      int cnt = 0;
      for (node *e = n->a; e; e = e->next) { if (e->k == N_HOLE) op(c, OP_HOLE, 1); else cexpr(c, e); cnt++; }
      emit_byte(c, OP_ARRAY); emit_u16(c, cnt); adj(c, 1 - cnt);
    } else {
      emit_byte(c, OP_ARRAY); emit_u16(c, 0); adj(c, 1);
      for (node *e = n->a; e; e = e->next) {
        if (e->k == N_HOLE) op(c, OP_ARRHOLE, 0);
        else if (e->k == N_SPREAD) { cexpr(c, e->a); op(c, OP_ARRSPREAD, -1); }
        else { cexpr(c, e); op(c, OP_ARRPUSH, -1); }
      }
    }
    break;
  }
  case N_OBJECT: cobject(c, n); break;
  case N_FUNC: cfunc_expr(c, n, NULL); break;
  case N_CLASS: cclass(c, n, NULL); break;
  case N_UNARY: {
    switch (n->op) {
    case '!': cexpr(c, n->a); op(c, OP_NOT, 0); break;
    case '-':
      if (n->a->k == N_NUM) { cnum(c, -n->a->num); break; }
      cexpr(c, n->a); op(c, OP_NEG, 0); break;
    case '+': cexpr(c, n->a); op(c, OP_PLUS, 0); break;
    case '~': cexpr(c, n->a); op(c, OP_BITNOT, 0); break;
    case 'v': cexpr(c, n->a); op(c, OP_POP, -1); op(c, OP_UNDEF, 1); break;
    case 't':
      if (n->a->k == N_IDENT && is_global_var(n->a->v) && !(n->a->v && n->a->v->sc->kind == SC_SCRIPT && is_lexical(n->a->v))) {
        op16(c, OP_TYPEOFGLOBAL, katom(c, n->a->atom), 1);
      } else { cexpr(c, n->a); op(c, OP_TYPEOF, 0); }
      break;
    case 'd': {
      node *t = n->a;
      while (t->k == N_PAREN) t = t->a;
      if (t->k == N_MEMBER) { cexpr(c, t->a); op16(c, OP_DELFIELD, katom(c, t->atom), 0); }
      else if (t->k == N_INDEX) { cexpr(c, t->a); cexpr(c, t->b); op(c, OP_DELELEM, -1); }
      else if (t->k == N_IDENT) op(c, is_global_var(t->v) && !t->v ? OP_TRUE : OP_FALSE, 1);
      else { cexpr(c, t); op(c, OP_POP, -1); op(c, OP_TRUE, 1); }
      break;
    }
    }
    break;
  }
  case N_UPDATE: cupdate(c, n, 1); break;
  case N_BINARY: {
    if (n->a->k == N_IDENT && n->a->op == 1) emit_get_var(c, n->a->atom, n->a->v, 0);
    else cexpr(c, n->a);
    cexpr(c, n->b);
    mark_line(c, n->line);
    op(c, binop_code(n->op), -1);
    break;
  }
  case N_LOGICAL: {
    int l = new_label(c);
    cexpr(c, n->a);
    jump(c, n->op == T_LAND ? OP_JFK : n->op == T_LOR ? OP_JTK : OP_JNNK, l, -1);
    cexpr(c, n->b);
    place(c, l);
    break;
  }
  case N_ASSIGN: cassign(c, n); break;
  case N_COND: {
    int le = new_label(c), lend = new_label(c);
    cexpr(c, n->a);
    jump(c, OP_JF, le, -1);
    cexpr(c, n->b);
    jump(c, OP_JMP, lend, 0);
    c->sp--;
    place(c, le);
    cexpr(c, n->c);
    place(c, lend);
    break;
  }
  case N_CALL: ccall(c, n); break;
  case N_NEW: {
    mark_line(c, n->line);
    cexpr(c, n->a);
    op(c, OP_DUP, 1); /* the this slot, holding new.target until the call */
    if (has_spread(n->b)) { cargs_array(c, n->b); op(c, OP_NEWARR, -2); }
    else {
      int argc = count_list(n->b);
      for (node *a = n->b; a; a = a->next) cexpr(c, a);
      op16(c, OP_NEW, argc, -argc - 1);
    }
    break;
  }
  case N_MEMBER:
    if (n->a->k == N_SUPER) { op16(c, OP_CONST, katom(c, n->atom), 1); op(c, OP_GETSUPER, 0); break; }
    cexpr(c, n->a);
    if (n->fl & NF_OPTIONAL) copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1);
    mark_line(c, n->line);
    if (n->atom == c->rt->a_length) op(c, OP_GETLENGTH, 0);
    else emit_getfield(c, OP_GETFIELD, n->atom);
    break;
  case N_INDEX:
    if (n->a->k == N_SUPER) { cexpr(c, n->b); op(c, OP_GETSUPER, 0); break; }
    cexpr(c, n->a);
    if (n->fl & NF_OPTIONAL) copt_check(c, c->sp - c->chain_sp[c->nchain - 1] - 1);
    if (n->b->k == N_IDENT && n->b->op == 1) emit_get_var(c, n->b->atom, n->b->v, 0);
    else cexpr(c, n->b);
    mark_line(c, n->line);
    if (last_is(c, OP_GETLOC2) && c->n - c->last_op_pos == 5) {
      c->code[c->last_op_pos] = OP_GETELEMLL; /* same operands, one value pushed */
      adj(c, -1);
      c->last_op_end = -1;
    } else op(c, OP_GETELEM, -1);
    break;
  case N_OPTCHAIN: {
    if (c->nchain >= 32) { cerr(c, n->line, "optional chains nested too deeply"); break; }
    int l = new_label(c);
    c->chain_sp[c->nchain] = c->sp;
    c->chain_lbl[c->nchain] = l;
    c->nchain++;
    cexpr(c, n->a);
    c->nchain--;
    place(c, l);
    break;
  }
  case N_SEQ:
    for (node *e = n->a; e; e = e->next) { cexpr(c, e); if (e->next) op(c, OP_POP, -1); }
    break;
  case N_YIELD:
    if (n->a) cexpr(c, n->a); else op(c, OP_UNDEF, 1);
    if (n->fl & NF_DELEGATE) {
      /* [iterable] -> [it next recv]; YIELDSTAR loops until the inner iterator is done */
      int lloop = new_label(c), ldone = new_label(c);
      op(c, OP_GETITER, 1);
      op(c, OP_UNDEF, 1);
      place(c, lloop);
      jump(c, OP_YIELDSTAR, ldone, 0);
      jump(c, OP_JMP, lloop, 0);
      place(c, ldone);
      op(c, OP_ROT3R, 0);
      op(c, OP_POP, -1);
      op(c, OP_POP, -1);
    } else op(c, OP_YIELD, 0);
    break;
  case N_AWAIT: cexpr(c, n->a); op(c, OP_AWAIT, 0); break;
  case N_SPREAD: cerr(c, n->line, "unexpected spread"); break;
  case N_SUPER: cerr(c, n->line, "'super' keyword unexpected here"); break;
  case N_ARRPAT: case N_OBJPAT: cerr(c, n->line, "invalid destructuring assignment"); break;
  default: cerr(c, n->line, "unexpected expression");
  }
}

/* ---- classes ---- */

static funcbc *compile_fieldinit(cfunc *c, node *cls);

static void cclass(cfunc *c, node *n, jatom name_hint) {
  scope *outer = c->sc;
  if (!n->atom && name_hint && !n->fn->name) n->fn->name = name_hint;
  if (!n->atom && n->raw && !n->fn->name) n->fn->name = atom_str(c->rt, n->raw);
  enter_block(c, n->sc);
  /* private names: a fresh symbol each time the class is evaluated */
  for (var *v = n->sc->vars; v; v = v->next) {
    if (v->kind != VK_CONST) continue;
    op16(c, OP_CONST, katom(c, v->name), 1);
    op(c, OP_NEWSYM, 0);
    emit_set_var(c, v->name, v, 1, n->line);
  }
  if (n->a) cexpr(c, n->a); else op(c, OP_HOLE, 1);
  funcbc *ctor = compile_func(c, n->fn);
  if (!ctor) return;
  op16(c, OP_CLOSURE, add_const(c, V_P(ctor)), 1);
  emit_byte(c, OP_CLASS); emit_byte(c, n->a ? 1 : 0); /* [heritage ctor] -> [ctor proto] */
  for (node *m = n->b; m; m = m->next) {
    int is_static = (m->fl & NF_STATIC) != 0;
    if (is_static) op(c, OP_SWAP, 0);
    if (m->op == PK_FIELD) {
      /* static field or block: [proto ctor] */
      if (m->d) { op(c, OP_HOLE, 1); }
      else if (m->fl & NF_COMPUTED) {
        if (m->a->k == N_IDENT && m->a->op == 1) emit_get_var(c, m->a->atom, m->a->v, 0);
        else { cexpr(c, m->a); op(c, OP_TOKEY, 0); }
      } else op16(c, OP_CONST, katom(c, m->a->atom), 1);
      if (m->b) {
        cfunc_expr(c, m->b, NULL);
        emit_byte(c, OP_DEFMETHOD); emit_byte(c, 3); adj(c, -2);
      } else { op(c, OP_UNDEF, 1); op(c, OP_DEFELEM, -2); }
    } else {
      if (m->fl & NF_COMPUTED) {
        if (m->a->k == N_IDENT && m->a->op == 1) emit_get_var(c, m->a->atom, m->a->v, 0);
        else { cexpr(c, m->a); op(c, OP_TOKEY, 0); }
      } else op16(c, OP_CONST, katom(c, m->a->atom), 1);
      cfunc_expr(c, m->b, (m->fl & NF_COMPUTED) ? NULL : m->a->atom);
      emit_byte(c, OP_DEFMETHOD); emit_byte(c, m->op == PK_GET ? 1 : m->op == PK_SET ? 2 : 0); adj(c, -2);
    }
    if (is_static) op(c, OP_SWAP, 0);
  }
  if (n->fn->fields) {
    funcbc *fi = compile_fieldinit(c, n);
    if (!fi) return;
    op16(c, OP_CLOSURE, add_const(c, V_P(fi)), 1);
    op(c, OP_SETFIELDINIT, -1);
  }
  op(c, OP_POP, -1);
  /* the inner binding of the class name */
  for (var *v = n->sc->vars; v; v = v->next) {
    if (v->kind == VK_CLASSNAME) { op(c, OP_DUP, 1); emit_set_var(c, v->name, v, 1, n->line); }
  }
  leave_block(c, n->sc, outer);
}

/* ---- statements ---- */

static void cvar(cfunc *c, node *n) {
  for (node *d = n->a; d; d = d->next) {
    mark_line(c, d->line);
    if (d->b) {
      node *t = d->a;
      if (d->b->k == N_FUNC && t->k == N_IDENT) cfunc_expr(c, d->b, t->atom);
      else if (d->b->k == N_CLASS && t->k == N_IDENT) cclass(c, d->b, t->atom);
      else cexpr(c, d->b);
      bind_pattern(c, d->a, 1);
    } else if (n->op != VK_VAR) {
      op(c, OP_UNDEF, 1);
      bind_pattern(c, d->a, 1);
    }
  }
}

static void take_labels(cfunc *c, ctx *x) {
  for (int i = 0; i < c->npending && x->nlabels < 4; i++) x->labels[x->nlabels++] = c->pending_labels[i];
  c->npending = 0;
}

static void cloop_body(cfunc *c, node *body) { cstmt(c, body); }

static void cfor(cfunc *c, node *n) {
  scope *outer = c->sc;
  jatom labels[4]; int nl = c->npending;
  memcpy(labels, c->pending_labels, sizeof labels);
  c->npending = 0;
  enter_block(c, n->sc);
  if (n->a) {
    if (n->a->k == N_VAR) cvar(c, n->a);
    else cexpr_void(c, n->a);
  }
  int lbody = new_label(c), lcont = new_label(c), ltest = new_label(c), lbrk = new_label(c);
  int per_iter = n->sc && n->sc->has_env;
  push_ctx(c, CX_LOOP);
  ctx *x = &c->ctxs[c->nctx - 1];
  memcpy(x->labels, labels, sizeof labels); x->nlabels = nl;
  x->brk = lbrk; x->cont = lcont;
  if (n->b) jump(c, OP_JMP, ltest, 0);
  place(c, lbody);
  cloop_body(c, n->d);
  place(c, lcont);
  if (per_iter) op(c, OP_COPYENV, 0);
  if (n->c) { mark_line(c, n->c->line); cexpr_void(c, n->c); }
  place(c, ltest);
  if (n->b) { mark_line(c, n->b->line); cexpr(c, n->b); jump(c, OP_JT, lbody, -1); }
  else jump(c, OP_JMP, lbody, 0);
  place(c, lbrk);
  c->nctx--;
  leave_block(c, n->sc, outer);
}

static void cforinof(cfunc *c, node *n) {
  scope *outer = c->sc;
  int is_of = n->k == N_FOROF, is_await = (n->fl & NF_AWAIT) != 0;
  jatom labels[4]; int nl = c->npending;
  memcpy(labels, c->pending_labels, sizeof labels);
  c->npending = 0;
  /* the right side is evaluated with the loop's lexical names in TDZ; we evaluate it outside */
  assign_scope_slots(c, n->sc);
  cexpr(c, n->b);
  int lcont = new_label(c), lend = new_label(c), lbrk = new_label(c);
  if (is_of) op(c, is_await ? OP_GETASYNCITER : OP_GETITER, 1);
  else op(c, OP_FORIN, 0);
  push_ctx(c, is_of ? CX_FOROF : CX_FORIN);
  push_ctx(c, CX_LOOP);
  ctx *x = &c->ctxs[c->nctx - 1];
  memcpy(x->labels, labels, sizeof labels); x->nlabels = nl;
  x->brk = lbrk; x->cont = lcont;
  place(c, lcont);
  if (is_await) {
    /* [it next] -> call next, await, check, done? */
    op(c, OP_DUP2, 2);
    op(c, OP_SWAP, 0);
    emit_byte(c, OP_CALL); emit_u16(c, 0); emit_u16(c, add_const(c, V_STR(str_cstr(c->rt, "next")))); adj(c, -1);
    op(c, OP_AWAIT, 0);
    op(c, OP_ASYNCITERRESULT, 0);
    op(c, OP_DUP, 1);
    emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, c->rt->a_done)); emit_u16(c, new_ic(c));
    int lnotdone = new_label(c);
    jump(c, OP_JF, lnotdone, -1);
    op(c, OP_POP, -1);
    jump(c, OP_JMP, lend, 0);
    place(c, lnotdone);
    emit_byte(c, OP_GETFIELD); emit_u16(c, katom(c, c->rt->a_value)); emit_u16(c, new_ic(c));
  } else if (is_of) jump(c, OP_ITERNEXT, lend, 1);
  else jump(c, OP_FORINNEXT, lend, 1);
  /* a fresh binding per iteration */
  scope *s = n->sc;
  c->sc = s;
  if (s && s->has_env) {
    op16(c, OP_PUSHENV, s->nenv, 0); push_ctx(c, CX_ENV);
    for (var *v = s->vars; v; v = v->next)
      if (v->captured && is_lexical(v)) { op(c, OP_HOLE, 1); emit_byte(c, OP_PUTENV); emit_byte(c, 0); emit_u16(c, v->slot); adj(c, -1); }
  }
  node *left = n->a;
  if (left->k == N_VAR) bind_pattern(c, left->a->a, 1);
  else bind_pattern(c, left, 2);
  cloop_body(c, n->d);
  if (s && s->has_env) { op(c, OP_POPENV, 0); c->nctx--; }
  c->sc = outer;
  jump(c, OP_JMP, lcont, 0);
  c->nctx--; /* loop */
  place(c, lend);
  if (is_of) { op(c, OP_POP, -1); op(c, OP_POP, -1); }
  else op(c, OP_POP, -1);
  int lafter = new_label(c);
  jump(c, OP_JMP, lafter, 0);
  /* break lands here after unwinding: for-of closes the iterator */
  place(c, lbrk);
  if (is_of) op(c, OP_ITERCLOSE, 0); else op(c, OP_POP, 0);
  place(c, lafter);
  c->nctx--; /* iterator context */
  c->sp = x->sp - (is_of ? 2 : 1);
}

static void ctry(cfunc *c, node *n) {
  int lcatch = new_label(c), lend = new_label(c);
  int sp = c->sp;
  node *catchb = n->b, *fin = n->c;
  emit_byte(c, OP_TRY); emit_byte(c, catchb ? 0 : 1); emit_target(c, lcatch);
  push_ctx(c, fin ? CX_FINALLY : CX_TRY);
  c->ctxs[c->nctx - 1].fin = fin;
  cstmt(c, n->a);
  c->nctx--;
  op(c, OP_ENDTRY, 0);
  if (fin) { int s2 = c->sp; cstmt(c, fin); c->sp = s2; }
  jump(c, OP_JMP, lend, 0);
  place(c, lcatch);
  c->sp = sp + 1; /* the exception */
  if (catchb) {
    int lfin = -1;
    if (fin) {
      lfin = new_label(c);
      /* the exception value must leave the stack before the inner try */
      int tmp = new_local(c);
      emit_byte(c, OP_PUTLOC); emit_u16(c, tmp); adj(c, -1);
      emit_byte(c, OP_TRY); emit_byte(c, 1); emit_target(c, lfin);
      push_ctx(c, CX_FINALLY);
      c->ctxs[c->nctx - 1].fin = fin;
      emit_byte(c, OP_GETLOC); emit_u16(c, tmp); adj(c, 1);
    }
    scope *outer = c->sc;
    enter_block(c, catchb->sc);
    if (catchb->b) bind_pattern(c, catchb->b, 1);
    else op(c, OP_POP, -1);
    cstmt(c, catchb->a);
    leave_block(c, catchb->sc, outer);
    if (fin) {
      c->nctx--;
      op(c, OP_ENDTRY, 0);
      { int s2 = c->sp; cstmt(c, fin); c->sp = s2; }
      jump(c, OP_JMP, lend, 0);
      place(c, lfin);
      c->sp = sp + 1;
    } else {
      jump(c, OP_JMP, lend, 0);
    }
  }
  if (fin) {
    /* exception path: run finally, rethrow */
    int tmp = new_local(c);
    emit_byte(c, OP_PUTLOC); emit_u16(c, tmp); adj(c, -1);
    { int s2 = c->sp; cstmt(c, fin); c->sp = s2; }
    emit_byte(c, OP_GETLOC); emit_u16(c, tmp); adj(c, 1);
    op(c, OP_THROW, -1);
  }
  c->sp = sp;
  place(c, lend);
}

static void cswitch(cfunc *c, node *n) {
  scope *outer = c->sc;
  jatom labels[4]; int nl = c->npending;
  memcpy(labels, c->pending_labels, sizeof labels);
  c->npending = 0;
  cexpr(c, n->a);
  enter_block(c, n->sc);
  int tmp = new_local(c);
  emit_byte(c, OP_PUTLOC); emit_u16(c, tmp); adj(c, -1);
  int ncase = count_list(n->b);
  int *lcase = malloc((ncase + 1) * sizeof(int));
  int lbrk = new_label(c), ldef = -1, i = 0;
  for (node *cs = n->b; cs; cs = cs->next, i++) {
    lcase[i] = new_label(c);
    if (!cs->a) { ldef = lcase[i]; continue; }
    emit_byte(c, OP_GETLOC); emit_u16(c, tmp); adj(c, 1);
    cexpr(c, cs->a);
    op(c, OP_SEQ, -1);
    jump(c, OP_JT, lcase[i], -1);
  }
  jump(c, OP_JMP, ldef >= 0 ? ldef : lbrk, 0);
  push_ctx(c, CX_SWITCH);
  ctx *x = &c->ctxs[c->nctx - 1];
  memcpy(x->labels, labels, sizeof labels); x->nlabels = nl;
  x->brk = lbrk;
  i = 0;
  for (node *cs = n->b; cs; cs = cs->next, i++) { place(c, lcase[i]); cstmts(c, cs->b); }
  c->nctx--;
  place(c, lbrk);
  free(lcase);
  leave_block(c, n->sc, outer);
}

static void creturn(cfunc *c, node *n) {
  mark_line(c, n->line);
  if (n->a) cexpr(c, n->a); else op(c, OP_UNDEF, 1);
  if (c->fi->flags & FI_TOP) { cerr(c, n->line, "illegal return statement"); return; }
  int need = 0;
  for (int i = 0; i < c->nctx; i++) if (c->ctxs[i].kind == CX_FINALLY || c->ctxs[i].kind == CX_FOROF) need = 1;
  if (need) {
    int tmp = new_local(c);
    emit_byte(c, OP_PUTLOC); emit_u16(c, tmp); adj(c, -1);
    int sp = c->sp;
    unwind_to(c, -1, 0);
    c->sp = sp;
    emit_byte(c, OP_GETLOC); emit_u16(c, tmp); adj(c, 1);
  }
  op(c, OP_RET, -1);
}

/* an expression whose value is not used */
static void cexpr_void(cfunc *c, node *e) {
  node *t = e->a;
  /* i++, i--, x += e and x = e on a plain local leave nothing on the stack */
  int plain = (e->k == N_UPDATE || e->k == N_ASSIGN) && t && t->k == N_IDENT && t->v && !is_global_var(t->v) && !t->v->captured &&
              !(t->fl & NF_TDZ) && t->v->kind != VK_CONST && t->v->kind != VK_CLASSNAME && !(t->v->kind == VK_HIDDEN && t->v->fdecl) &&
              !(is_lexical(t->v) && t->v->tdz);
  if (plain && e->k == N_UPDATE) { op16(c, e->op == T_INC ? OP_INCLOC : OP_DECLOC, t->v->slot, 0); return; }
  if (plain && e->k == N_ASSIGN && e->op == T_ADD_EQ) {
    cexpr(c, e->b);
    mark_line(c, e->line);
    if (last_is(c, OP_GETLOC) && c->n - c->last_op_pos == 3) {
      int src = rd16c(c, c->last_op_pos + 1);
      c->n = c->last_op_pos;
      adj(c, -1);
      int st = c->n;
      emit_byte(c, OP_ADDLOCL); emit_u16(c, t->v->slot); emit_u16(c, src);
      rec(c, st);
      return;
    }
    op16(c, OP_ADDLOC, t->v->slot, -1);
    return;
  }
  if (e->k == N_ASSIGN && e->op == '=' && t->k == N_IDENT && e->b->k != N_FUNC && e->b->k != N_CLASS) {
    cexpr(c, e->b);
    emit_set_var(c, t->atom, t->v, 2, e->line);
    return;
  }
  if (e->k == N_SEQ) { for (node *x = e->a; x; x = x->next) cexpr_void(c, x); return; }
  if (e->k == N_UPDATE) { cupdate(c, e, 0); op(c, OP_POP, -1); return; }
  cexpr(c, e);
  op(c, OP_POP, -1);
}

static void cstmt(cfunc *c, node *n) {
  if (!n || c->p->failed) return;
  mark_line(c, n->line);
  if (n->k != N_LABEL && n->k != N_FOR && n->k != N_FORIN && n->k != N_FOROF && n->k != N_WHILE &&
      n->k != N_DOWHILE && n->k != N_SWITCH && c->npending) {
    /* a labeled non-loop statement: break L jumps past it */
    push_ctx(c, CX_LABEL);
    ctx *x = &c->ctxs[c->nctx - 1];
    take_labels(c, x);
    x->brk = new_label(c);
    int brk = x->brk;
    cstmt(c, n);
    c->nctx--;
    place(c, brk);
    return;
  }
  switch (n->k) {
  case N_EMPTY: case N_DEBUGGER: case N_FUNCDECL: break;
  case N_EXPR:
    if (c->result_slot >= 0) {
      if (n->a->k == N_UPDATE) cupdate(c, n->a, 0); else cexpr(c, n->a);
      emit_byte(c, OP_PUTLOC); emit_u16(c, c->result_slot); adj(c, -1);
    } else cexpr_void(c, n->a);
    break;
  case N_VAR: cvar(c, n); break;
  case N_BLOCK: {
    scope *outer = c->sc;
    enter_block(c, n->sc);
    cstmts(c, n->a);
    leave_block(c, n->sc, outer);
    break;
  }
  case N_IF: {
    int le = new_label(c), lend = new_label(c);
    cexpr(c, n->a);
    jump(c, OP_JF, le, -1);
    cstmt(c, n->b);
    if (n->c) { jump(c, OP_JMP, lend, 0); place(c, le); cstmt(c, n->c); place(c, lend); }
    else place(c, le);
    break;
  }
  case N_WHILE: {
    jatom labels[4]; int nl = c->npending; memcpy(labels, c->pending_labels, sizeof labels); c->npending = 0;
    int ltop = new_label(c), lcont = new_label(c), lbrk = new_label(c);
    push_ctx(c, CX_LOOP);
    ctx *x = &c->ctxs[c->nctx - 1];
    memcpy(x->labels, labels, sizeof labels); x->nlabels = nl;
    x->brk = lbrk; x->cont = lcont;
    jump(c, OP_JMP, lcont, 0);
    place(c, ltop);
    cstmt(c, n->b);
    place(c, lcont);
    mark_line(c, n->a->line);
    cexpr(c, n->a);
    jump(c, OP_JT, ltop, -1);
    place(c, lbrk);
    c->nctx--;
    break;
  }
  case N_DOWHILE: {
    jatom labels[4]; int nl = c->npending; memcpy(labels, c->pending_labels, sizeof labels); c->npending = 0;
    int ltop = new_label(c), lcont = new_label(c), lbrk = new_label(c);
    push_ctx(c, CX_LOOP);
    ctx *x = &c->ctxs[c->nctx - 1];
    memcpy(x->labels, labels, sizeof labels); x->nlabels = nl;
    x->brk = lbrk; x->cont = lcont;
    place(c, ltop);
    cstmt(c, n->b);
    place(c, lcont);
    cexpr(c, n->a);
    jump(c, OP_JT, ltop, -1);
    place(c, lbrk);
    c->nctx--;
    break;
  }
  case N_FOR: cfor(c, n); break;
  case N_FORIN: case N_FOROF: cforinof(c, n); break;
  case N_RETURN: creturn(c, n); break;
  case N_BREAK: cbreak(c, n, 0); break;
  case N_CONTINUE: cbreak(c, n, 1); break;
  case N_THROW: cexpr(c, n->a); mark_line(c, n->line); op(c, OP_THROW, -1); break;
  case N_TRY: ctry(c, n); break;
  case N_SWITCH: cswitch(c, n); break;
  case N_LABEL:
    if (c->npending < 4) c->pending_labels[c->npending++] = n->atom;
    cstmt(c, n->a);
    c->npending = 0;
    break;
  case N_CLASSDECL:
    cclass(c, n, NULL);
    emit_set_var(c, n->atom, n->v, 1, n->line);
    break;
  default: cerr(c, n->line, "unexpected statement");
  }
}

static void cstmts(cfunc *c, node *n) { for (; n && !c->p->failed; n = n->next) cstmt(c, n); }

/* ---- functions ---- */

/* instruction lengths, for the disassembler and for tools */
int op_len(int o) {
  switch (o) {
  case OP_INT8: case OP_DEFMETHOD: case OP_CLASS: case OP_OBJECT: return 2;
  case OP_CONST: case OP_GETLOC: case OP_SETLOC: case OP_PUTLOC: case OP_PUSHENV: case OP_TYPEOFGLOBAL: case OP_DEFVAR:
  case OP_DEFFUNC: case OP_INITLEX: case OP_DELFIELD: case OP_ARRAY: case OP_CLOSURE: case OP_NEW:
  case OP_CALLARR: case OP_SUPERCALL: case OP_REST: case OP_TEMPLATE: case OP_OBJREST: case OP_INCLOC: case OP_DECLOC:
  case OP_ADDLOC: return 3;
  case OP_GETENV: case OP_SETENV: case OP_PUTENV: case OP_DEFLEX: case OP_THROWERR: return 4;
  case OP_INT32: case OP_GETLOCC: case OP_SETLOCC: case OP_CHKLOC: case OP_GETGLOBAL: case OP_GETFIELD: case OP_GETFIELD2:
  case OP_SETFIELD: case OP_CALL: case OP_JMP: case OP_JF: case OP_JT: case OP_JFK: case OP_JTK: case OP_JNNK: case OP_JNOTUNDEF:
  case OP_FORINNEXT: case OP_ITERNEXT: case OP_YIELDSTAR: case OP_REGEXP: case OP_GETLOC2: case OP_JLT: case OP_JLE: case OP_JGT:
  case OP_JGE: case OP_JNLT: case OP_JNLE: case OP_JNGT: case OP_JNGE: case OP_JSEQ: case OP_JSNE: case OP_JEQ: case OP_JNE:
  case OP_GETTHISF: case OP_ADDLOCL: case OP_GETELEMLL: case OP_DEFFIELD: return 5;
  case OP_GETENVC: case OP_SETENVC: case OP_CHKENV: case OP_SETGLOBAL: case OP_JNUL: case OP_TRY: return 6;
  case OP_GETLOCF: case OP_GETLOCF2: return 7;
  case OP_JCMPLK: case OP_JCMPLL: return 10;
  }
  return 1;
}

#ifdef JS_DUMP
static const char *opnames[] = {
#define OPN(n) #n,
  OPCODES(OPN)
#undef OPN
};
static void dump(funcbc *fb) {
  char *nm = str_to_utf8(NULL, fb->name, NULL);
  fprintf(stderr, "== function %s (locals %d, stack %d)\n", nm ? nm : "", fb->nlocals, fb->maxstack);
  free(nm);
  for (uint32_t pc = 0; pc < fb->ncode; pc += op_len(fb->code[pc])) {
    fprintf(stderr, "  %5u %s", pc, opnames[fb->code[pc]]);
    for (int k = 1; k < op_len(fb->code[pc]); k++) fprintf(stderr, " %02x", fb->code[pc + k]);
    fputc('\n', stderr);
  }
}
#endif

static funcbc *finish(cfunc *c, funcinfo *fi) {
  js_rt *rt = c->rt;
  patch_labels(c);
  funcbc *fb = gc_new(rt, sizeof(funcbc), GT_FUNC);
  fb->code = jm_alloc(rt, c->n ? c->n : 1);
  if (c->n) memcpy(fb->code, c->code, c->n);
  fb->ncode = c->n;
  fb->nconsts = c->nconsts;
  fb->consts = jm_alloc(rt, (c->nconsts ? c->nconsts : 1) * sizeof(jsval));
  if (c->nconsts) memcpy(fb->consts, c->consts, c->nconsts * sizeof(jsval));
  fb->nics = c->nics;
  fb->ics = jm_alloc(rt, (c->nics ? c->nics : 1) * sizeof(ic));
  memset(fb->ics, 0, (c->nics ? c->nics : 1) * sizeof(ic));
  fb->nlines = c->nlines;
  fb->lines = jm_alloc(rt, (c->nlines ? c->nlines : 1) * 2 * sizeof(uint32_t));
  if (c->nlines) memcpy(fb->lines, c->lines, c->nlines * 2 * sizeof(uint32_t));
  fb->nparams = fi->nparams;
  fb->length = fi->length;
  fb->nlocals = c->nlocals;
  fb->maxstack = c->maxsp + 8;
  uint32_t f = 0;
  if (fi->flags & FI_ARROW) f |= FB_ARROW;
  if (fi->strict || (fi->flags & (FI_METHOD | FI_CTOR))) f |= FB_STRICT;
  if (fi->flags & FI_GEN) f |= FB_GEN;
  if (fi->flags & FI_ASYNC) f |= FB_ASYNC;
  if (fi->argvar || !fi->simple_params) f |= FB_ARGS;
  if (fi->flags & FI_DERIVED) f |= FB_DERIVED;
  if (fi->flags & FI_CTOR) f |= FB_CLASSCTOR;
  if ((fi->flags & FI_METHOD) && !(fi->flags & FI_CTOR)) f |= FB_METHOD;
  if (fi->flags & FI_TOP) f |= FB_TOP;
  if (fi->fields) f |= FB_FIELDS;
  fb->flags = f;
  fb->name = fi->name ? ATOM_STR(fi->name) : ATOM_STR(rt->a_empty);
  fb->file = str_cstr(rt, c->p->file ? c->p->file : "");
  fb->src = c->p->srcstr;
  fb->src_start = fi->src_start;
  fb->src_end = fi->src_end;
  free(c->code); free(c->consts); free(c->lines); free(c->labels);
#ifdef JS_DUMP
  dump(fb);
#endif
  return fb;
}

static void cfunc_init(cfunc *c, cfunc *parent, funcinfo *fi) {
  memset(c, 0, sizeof *c);
  c->parent = parent;
  c->rt = parent->rt;
  c->p = parent->p;
  c->fi = fi;
  c->result_slot = -1;
  c->lastline = 0;
}

static funcbc *compile_func(cfunc *parent, funcinfo *fi) {
  if (parent->p->failed) return NULL;
  cfunc cc, *c = &cc;
  cfunc_init(c, parent, fi);
  scope *s = fi->sc;
  mark_line(c, fi->line);
  /* the arguments arrive in slots 0..nparams-1; a simple parameter that no
   * inner function uses stays in its slot */
  c->nlocals = fi->nparams;
  for (var *v = s->vars; v; v = v->next) v->slot = -1;
  if (fi->simple_params) {
    int i = 0;
    for (node *pn = fi->params; pn; pn = pn->next, i++) if (pn->v && !pn->v->captured) pn->v->slot = i;
  }
  assign_scope_slots(c, s);
  c->sc = s;
  if (s->has_env) {
    op16(c, OP_PUSHENV, s->nenv, 0);
    for (var *v = s->vars; v; v = v->next)
      if (v->captured && is_lexical(v)) { op(c, OP_HOLE, 1); emit_byte(c, OP_PUTENV); emit_byte(c, 0); emit_u16(c, v->slot); adj(c, -1); }
  }
  /* the function's own name (function expressions) */
  for (var *v = s->vars; v; v = v->next)
    if (v->kind == VK_HIDDEN && v->fdecl) { op(c, OP_CALLEE, 1); emit_set_var(c, v->name, v, 1, 0); }
  if (fi->argvar) { op(c, OP_ARGUMENTS, 1); emit_set_var(c, fi->argvar->name, fi->argvar, 1, 0); }
  if (fi->simple_params) {
    int i = 0;
    for (node *pn = fi->params; pn; pn = pn->next, i++) {
      if (pn->v && pn->v->captured) { emit_byte(c, OP_GETLOC); emit_u16(c, i); adj(c, 1); emit_set_var(c, pn->v->name, pn->v, 1, 0); }
    }
  } else {
    int i = 0;
    for (node *pn = fi->params; pn; pn = pn->next, i++) {
      if (pn->k == N_REST) { op16(c, OP_REST, i, 1); bind_pattern(c, pn->a, 1); }
      else { emit_byte(c, OP_GETLOC); emit_u16(c, i); adj(c, 1); bind_pattern(c, pn, 1); }
    }
  }
  /* let/const at function top level start in TDZ when something checks them */
  for (var *v = s->vars; v; v = v->next)
    if (!v->captured && is_lexical(v) && v->tdz) { op(c, OP_HOLE, 1); emit_byte(c, OP_PUTLOC); emit_u16(c, v->slot); adj(c, -1); }
  hoist_functions(c, s);
  if ((fi->flags & FI_CTOR) && !(fi->flags & FI_DERIVED) && fi->fields) op(c, OP_INITFIELDS, 0);
  if (fi->flags & FI_GEN) op(c, OP_GENSTART, 0);
  if (fi->flags & FI_DEFAULTCTOR) {
    if (fi->flags & FI_DERIVED) {
      op16(c, OP_REST, 0, 1);
      op(c, OP_SUPERCALLARR, 0);
      op(c, OP_POP, -1);
    }
  } else if (fi->flags & FI_EXPRBODY) {
    cstmt(c, fi->body);
  } else {
    cstmts(c, fi->body);
  }
  op(c, OP_RETUNDEF, 0);
  if (c->p->failed) { free(c->code); free(c->consts); free(c->lines); free(c->labels); return NULL; }
  return finish(c, fi);
}

/* the method that defines a class's instance fields on a new instance */
static funcbc *compile_fieldinit(cfunc *parent, node *cls) {
  cfunc cc, *c = &cc;
  funcinfo *fi = pmalloc(parent->p, sizeof(funcinfo));
  fi->flags = FI_METHOD;
  fi->strict = 1;
  fi->simple_params = 1;
  fi->line = cls->line;
  fi->name = parent->rt->a_empty;
  scope *s = pmalloc(parent->p, sizeof(scope));
  s->kind = SC_FUNC; s->fn = fi; s->parent = parent->sc;
  fi->sc = s;
  cfunc_init(c, parent, fi);
  c->sc = s;
  for (node *m = cls->fn->fields; m; m = m->next) {
    op(c, OP_THIS, 1);
    if (m->fl & NF_COMPUTED) {
      if (m->a->k == N_IDENT && m->a->op == 1) emit_get_var(c, m->a->atom, m->a->v, 0);
      else { cexpr(c, m->a); op(c, OP_TOKEY, 0); }
    } else op16(c, OP_CONST, katom(c, m->a->atom), 1);
    if (m->b) {
      cfunc_expr(c, m->b, NULL);
      emit_byte(c, OP_DEFMETHOD); emit_byte(c, 3); adj(c, -2);
    } else { op(c, OP_UNDEF, 1); op(c, OP_DEFELEM, -2); }
    op(c, OP_POP, -1);
  }
  op(c, OP_RETUNDEF, 0);
  if (c->p->failed) { free(c->code); free(c->consts); free(c->lines); free(c->labels); return NULL; }
  return finish(c, fi);
}

static funcbc *compile_top(parser *p, node *top) {
  cfunc cc, *c = &cc;
  memset(c, 0, sizeof *c);
  c->rt = p->rt; c->p = p;
  funcinfo *fi = top->fn;
  c->fi = fi;
  scope *s = fi->sc;
  c->sc = s;
  c->result_slot = new_local(c);
  /* global declarations */
  for (var *v = s->vars; v; v = v->next) {
    if (v->kind == VK_VAR) op16(c, OP_DEFVAR, katom(c, v->name), 0);
    else if (v->kind == VK_LET || v->kind == VK_CONST || v->kind == VK_CLASS) {
      emit_byte(c, OP_DEFLEX); emit_u16(c, katom(c, v->name)); emit_byte(c, v->kind == VK_CONST);
    }
  }
  hoist_functions(c, s);
  cstmts(c, fi->body);
  emit_byte(c, OP_GETLOC); emit_u16(c, c->result_slot); adj(c, 1);
  op(c, OP_RET, -1);
  if (p->failed) { free(c->code); free(c->consts); free(c->lines); free(c->labels); return NULL; }
  return finish(c, fi);
}

funcbc *js_compile(js_rt *rt, const char *src, size_t len, const char *file, int flags, char *err, size_t errsz, int *errline) {
  parser p;
  memset(&p, 0, sizeof p);
  p.rt = rt; p.src = src; p.len = len;
  p.err = err; p.errsz = errsz;
  p.file = file;
  p.line = 1;
  /* the source as bytes, for Function.prototype.toString */
  jstr *ss = str_alloc(rt, len);
  for (size_t i = 0; i < len; i++) ss->p[i] = (unsigned char)src[i];
  p.srcstr = ss;
  rt->gc_inhibit++;
  node *top = parse_script(&p);
  funcbc *fb = NULL;
  if (!p.failed) {
    rctx r = { rt, &p, NULL, NULL, 0 };
    r.fn = top->fn;
    r.sc = top->fn->sc;
    for (var *v = top->fn->sc->vars; v; v = v->next) v->inited = 1;
    resolve_list(&r, top->fn->body);
  }
  if (!p.failed) fb = compile_top(&p, top);
  rt->gc_inhibit--;
  (void)flags;
  while (p.ar) { arena *n = p.ar->next; free(p.ar); p.ar = n; }
  if (!fb && errline) *errline = p.errline;
  return fb;
}
