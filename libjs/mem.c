// SPDX-License-Identifier: GPL-2.0-or-later
/* Memory: a small-block allocator and the mark-and-sweep collector.
 *
 * Small blocks (up to 512 bytes) come from 64 KiB chunks and go back to a
 * free list per size class. The libc's malloc keeps one address-ordered
 * free list, so freeing many small blocks there is quadratic; this avoids it.
 * Built with -DJS_MALLOC_DEBUG every block goes straight to malloc, which
 * lets AddressSanitizer see use-after-free in native test builds.
 *
 * The collector is precise. Roots are the runtime's fields, the VM stack up
 * to rt->sp, the frames, rooted slots and the temporary root stack. Marking
 * uses an explicit gray stack, so deep structures do not recurse in C. */
#include "jsi.h"
#include <stdlib.h>
#include <stdio.h>

#define SMALL_MAX 512
#define CHUNK (64 * 1024)

static void oom(void) {
  static const char m[] = "libjs: out of memory\n";
  fwrite(m, 1, sizeof m - 1, stderr);
  abort();
}

void *jm_alloc(js_rt *rt, size_t n) {
  if (n < 8) n = 8;
  n = (n + 7) & ~(size_t)7;
  rt->heap_bytes += n;
  rt->since_gc += n;
#ifndef JS_MALLOC_DEBUG
  if (n <= SMALL_MAX) {
    size_t c = n >> 3;
    void *p = rt->freel[c];
    if (p) { rt->freel[c] = *(void **)p; return p; }
    if (rt->bump + n > rt->bump_end) {
      /* give the rest of the old chunk to a free list so it is not lost */
      size_t rest = rt->bump_end - rt->bump;
      if (rest >= 8 && rt->bump) { *(void **)rt->bump = rt->freel[rest >> 3]; rt->freel[rest >> 3] = rt->bump; }
      char *ch = malloc(CHUNK);
      if (!ch) oom();
      if (rt->nchunks == rt->chunkcap) {
        rt->chunkcap = rt->chunkcap ? rt->chunkcap * 2 : 64;
        rt->chunks = realloc(rt->chunks, rt->chunkcap * sizeof(void *));
        if (!rt->chunks) oom();
      }
      rt->chunks[rt->nchunks++] = ch;
      rt->bump = ch; rt->bump_end = ch + CHUNK;
    }
    p = rt->bump; rt->bump += n;
    return p;
  }
#endif
  void *p = malloc(n);
  if (!p) oom();
  return p;
}

void jm_free(js_rt *rt, void *p, size_t n) {
  if (!p) return;
  if (n < 8) n = 8;
  n = (n + 7) & ~(size_t)7;
  rt->heap_bytes -= n;
#ifndef JS_MALLOC_DEBUG
  if (n <= SMALL_MAX) { *(void **)p = rt->freel[n >> 3]; rt->freel[n >> 3] = p; return; }
#endif
  free(p);
}

void *jm_realloc(js_rt *rt, void *p, size_t old, size_t n) {
  if (!p) return jm_alloc(rt, n);
  size_t ro = (old < 8 ? 8 : old + 7) & ~(size_t)7, rn = (n < 8 ? 8 : n + 7) & ~(size_t)7;
  if (ro == rn) return p;
#ifndef JS_MALLOC_DEBUG
  if (ro > SMALL_MAX && rn > SMALL_MAX) {
    void *q = realloc(p, rn);
    if (!q) oom();
    rt->heap_bytes += rn - ro; rt->since_gc += rn > ro ? rn - ro : 0;
    return q;
  }
#endif
  void *q = jm_alloc(rt, n);
  memcpy(q, p, old < n ? old : n);
  jm_free(rt, p, old);
  return q;
}

void *gc_new(js_rt *rt, size_t n, int type) {
  gch *h = jm_alloc(rt, n);
  memset(h, 0, n);
  h->type = type;
  h->next = rt->all;
  rt->all = h;
  return h;
}

void tmp_push(js_rt *rt, jsval v) {
  if (rt->ntmp == rt->tmpcap) {
    rt->tmpcap = rt->tmpcap ? rt->tmpcap * 2 : 256;
    rt->tmp = realloc(rt->tmp, rt->tmpcap * sizeof(jsval));
    if (!rt->tmp) oom();
  }
  rt->tmp[rt->ntmp++] = v;
}

void gc_mark(js_rt *rt, gch *h) {
  if (!h || h->mark) return;
  h->mark = 1;
  if (rt->ngray == rt->graycap) {
    rt->graycap = rt->graycap ? rt->graycap * 2 : 1024;
    rt->gray = realloc(rt->gray, rt->graycap * sizeof(gch *));
    if (!rt->gray) oom();
  }
  rt->gray[rt->ngray++] = h;
}

void gc_markv(js_rt *rt, jsval v) {
  uint32_t t = TAGOF(v);
  if (t >= TAG_OBJ && t <= TAG_PTR) gc_mark(rt, V_PTR(v));
}

static void mark_vals(js_rt *rt, const jsval *v, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) gc_markv(rt, v[i]);
}

static void scan(js_rt *rt, gch *h) {
  switch (h->type) {
  case GT_STR:
    if (h->flags & SF_ROPE) { jrope *r = (jrope *)h; gc_mark(rt, &r->l->h); gc_mark(rt, &r->r->h); }
    break;
  case GT_SYM: if (((jsym *)h)->desc) gc_mark(rt, &((jsym *)h)->desc->h); break;
  case GT_SHAPE: {
    shape *s = (shape *)h;
    if (s->proto) gc_mark(rt, &s->proto->h);
    for (uint32_t i = 0; i < s->n; i++) gc_mark(rt, s->props[i].key);
    break;
  }
  case GT_ACC: gc_markv(rt, ((jacc *)h)->get); gc_markv(rt, ((jacc *)h)->set); break;
  case GT_ENV: { env *e = (env *)h; if (e->parent) gc_mark(rt, &e->parent->h); mark_vals(rt, e->v, e->n); break; }
  case GT_FUNC: {
    funcbc *f = (funcbc *)h;
    mark_vals(rt, f->consts, f->nconsts);
    for (uint32_t i = 0; i < f->nics; i++) {
      if (f->ics[i].sh) gc_mark(rt, &f->ics[i].sh->h);
      if (f->ics[i].hsh) gc_mark(rt, &f->ics[i].hsh->h);
      if (f->ics[i].holder) gc_mark(rt, &f->ics[i].holder->h);
    }
    if (f->name) gc_mark(rt, &f->name->h);
    if (f->file) gc_mark(rt, &f->file->h);
    if (f->src) gc_mark(rt, &f->src->h);
    break;
  }
  case GT_GENSTATE: {
    gen *g = (gen *)h;
    if (g->fb) gc_mark(rt, &g->fb->h);
    if (g->fn) gc_mark(rt, &g->fn->h);
    mark_vals(rt, g->vals, g->nlocals);
    gc_markv(rt, g->retval);
    if (g->env) gc_mark(rt, &g->env->h);
    for (uint32_t i = 0; i < g->nhs; i++) if (g->hs[i].env) gc_mark(rt, &g->hs[i].env->h);
    gc_markv(rt, g->thisv); gc_markv(rt, g->newtarget);
    gc_markv(rt, g->promise); gc_markv(rt, g->resolve); gc_markv(rt, g->reject);
    for (uint32_t i = 0; i < g->nq; i++) { gc_markv(rt, g->q[i].v); gc_markv(rt, g->q[i].promise); }
    break;
  }
  case GT_OBJ: {
    jobj *o = (jobj *)h;
    gc_mark(rt, &o->sh->h);
    if (o->rootsh) gc_mark(rt, &o->rootsh->h);
    mark_vals(rt, o->slots, o->sh->n);
    switch (o->cls) {
    case JC_ARRAY: case JC_ARGUMENTS: mark_vals(rt, o->u.arr.v, o->u.arr.dlen); break;
    case JC_FUNCTION:
      gc_mark(rt, &o->u.fn.fb->h);
      if (o->u.fn.env) gc_mark(rt, &o->u.fn.env->h);
      gc_markv(rt, o->u.fn.home); gc_markv(rt, o->u.fn.thisv); gc_markv(rt, o->u.fn.newtarget);
      break;
    case JC_BOUND: gc_markv(rt, o->u.bound.target); gc_markv(rt, o->u.bound.thisv); mark_vals(rt, o->u.bound.args, o->u.bound.nargs); break;
    case JC_BOOLEAN: case JC_NUMBER: case JC_STRING: case JC_SYMBOL: case JC_DATE: case JC_ERROR:
      gc_markv(rt, o->u.prim.v); break;
    case JC_REGEXP: gc_markv(rt, o->u.re.src); gc_markv(rt, o->u.re.flags); break;
    case JC_MAP: case JC_SET: case JC_WEAKMAP: case JC_WEAKSET:
      if (o->u.map) {
        jmap *m = o->u.map;
        for (uint32_t i = 0; i < m->n; i++) if (!m->dead[i]) { gc_markv(rt, m->k[i]); if (m->v) gc_markv(rt, m->v[i]); }
      }
      break;
    case JC_PROMISE:
      gc_markv(rt, o->u.pr.value);
      for (preact *r = o->u.pr.reacts; r; r = r->next) { gc_markv(rt, r->onful); gc_markv(rt, r->onrej); gc_markv(rt, r->cap); }
      break;
    case JC_GENERATOR: if (o->u.gen) gc_mark(rt, &o->u.gen->h); break;
    case JC_HOST: if (o->u.host.c && o->u.host.c->mark) o->u.host.c->mark(rt, o->u.host.p); break;
    case JC_ARRAYITER: case JC_MAPITER: case JC_SETITER: case JC_STRITER: gc_markv(rt, o->u.it.obj); break;
    case JC_FORIN: mark_vals(rt, o->u.forin.keys, o->u.forin.n); gc_markv(rt, o->u.forin.obj); break;
    case JC_REGEXPITER: gc_markv(rt, o->u.rit.re); gc_markv(rt, o->u.rit.str); break;
    case JC_ASYNCFROMSYNC: gc_markv(rt, o->u.it.obj); break;
    }
    break;
  }
  }
}

static size_t gc_size(gch *h) {
  switch (h->type) {
  case GT_STR: { jstr *s = (jstr *)h; return (h->flags & (SF_ROPE | SF_EXTBUF)) ? sizeof(jrope) : sizeof(jstr) + 2 * (size_t)s->len; }
  case GT_SYM: return sizeof(jsym);
  case GT_OBJ: return sizeof(jobj);
  case GT_SHAPE: return sizeof(shape);
  case GT_FUNC: return sizeof(funcbc);
  case GT_ENV: return sizeof(env) + ((env *)h)->n * sizeof(jsval);
  case GT_ACC: return sizeof(jacc);
  case GT_GENSTATE: return sizeof(gen);
  }
  return 8;
}

static void finalize(js_rt *rt, gch *h) {
  switch (h->type) {
  case GT_STR: { jstr *s = (jstr *)h; if (h->flags & SF_EXTBUF) jm_free(rt, s->p, 2 * (size_t)s->len); break; }
  case GT_SHAPE: {
    shape *s = (shape *)h;
    jm_free(rt, s->props, s->cap * sizeof(jprop));
    if (s->hidx) jm_free(rt, s->hidx, (s->hmask + 1) * sizeof(uint32_t));
    if (s->tr) jm_free(rt, s->tr, s->trcap * sizeof(struct strans));
    break;
  }
  case GT_FUNC: {
    funcbc *f = (funcbc *)h;
    jm_free(rt, f->code, f->ncode);
    jm_free(rt, f->consts, f->nconsts * sizeof(jsval));
    jm_free(rt, f->ics, f->nics * sizeof(ic));
    jm_free(rt, f->lines, f->nlines * 2 * sizeof(uint32_t));
    break;
  }
  case GT_GENSTATE: {
    gen *g = (gen *)h;
    jm_free(rt, g->vals, g->nvals * sizeof(jsval));
    jm_free(rt, g->hs, g->nhs * sizeof(struct hsave));
    jm_free(rt, g->argv, g->argc * sizeof(jsval));
    jm_free(rt, g->q, g->qcap * sizeof(struct agreq));
    break;
  }
  case GT_OBJ: {
    jobj *o = (jobj *)h;
    jm_free(rt, o->slots, o->slotcap * sizeof(jsval));
    switch (o->cls) {
    case JC_ARRAY: case JC_ARGUMENTS: jm_free(rt, o->u.arr.v, o->u.arr.cap * sizeof(jsval)); break;
    case JC_BOUND: jm_free(rt, o->u.bound.args, o->u.bound.nargs * sizeof(jsval)); break;
    case JC_REGEXP: if (o->u.re.prog) re_free(o->u.re.prog); break;
    case JC_MAP: case JC_SET: case JC_WEAKMAP: case JC_WEAKSET: if (o->u.map) map_free(rt, o->u.map); break;
    case JC_PROMISE: { preact *r = o->u.pr.reacts; while (r) { preact *n = r->next; jm_free(rt, r, sizeof *r); r = n; } break; }
    case JC_HOST: if (o->u.host.c && o->u.host.c->finalize) o->u.host.c->finalize(rt, o->u.host.p); break;
    case JC_FORIN: free(o->u.forin.keys); break;
    }
    break;
  }
  }
  jm_free(rt, h, gc_size(h));
}

#define AXM1(n) gc_mark(rt, rt->a_##n);
#define AXM2(n, s) gc_mark(rt, rt->a_##n);
#define AXM(...) AXSEL(__VA_ARGS__, AXM2, AXM1)(__VA_ARGS__)

static void mark_roots(js_rt *rt) {
  ATOM_LIST(AXM)
  jsym *syms[] = { rt->s_iterator, rt->s_asyncIterator, rt->s_hasInstance, rt->s_toPrimitive, rt->s_toStringTag,
                   rt->s_species, rt->s_isConcatSpreadable, rt->s_match, rt->s_unscopables };
  for (size_t i = 0; i < sizeof syms / sizeof *syms; i++) if (syms[i]) gc_mark(rt, &syms[i]->h);
  for (uint32_t i = 0; i < rt->nsymreg; i++) gc_mark(rt, &rt->symreg[i]->h);
  if (rt->s_priv) gc_mark(rt, &rt->s_priv->h);
  mark_vals(rt, rt->unhandled, rt->nunhandled);
  jobj **protos = &rt->object_proto;
  jobj **protos_end = &rt->async_from_sync_proto;
  for (jobj **p = protos; p <= protos_end; p++) if (*p) gc_mark(rt, &(*p)->h);
  for (int i = 0; i < 8; i++) if (rt->err_protos[i]) gc_mark(rt, &rt->err_protos[i]->h);
  if (rt->global) gc_mark(rt, &rt->global->h);
  if (rt->glex) gc_mark(rt, &rt->glex->h);
  if (rt->array_ctor) gc_mark(rt, &rt->array_ctor->h);
  if (rt->promise_ctor) gc_mark(rt, &rt->promise_ctor->h);
  if (rt->object_ctor) gc_mark(rt, &rt->object_ctor->h);
  gc_markv(rt, rt->array_values_fn); gc_markv(rt, rt->array_iter_next_fn);
  gc_markv(rt, rt->promise_then_fn); gc_markv(rt, rt->throw_type_error_fn); gc_markv(rt, rt->async_from_sync_next);
  shape *shs[] = { rt->empty_shape, rt->array_shape, rt->func_shape, rt->func_shape_proto, rt->arrow_shape, rt->err_shape, rt->null_shape, rt->args_shape };
  for (size_t i = 0; i < sizeof shs / sizeof *shs; i++) if (shs[i]) gc_mark(rt, &shs[i]->h);
  if (rt->stack) mark_vals(rt, rt->stack, rt->sp - rt->stack);
  vm_mark(rt);
  gc_markv(rt, rt->exc);
  if (rt->exc_file) gc_mark(rt, &rt->exc_file->h);
  gc_markv(rt, rt->new_target);
  for (uint32_t i = 0; i < rt->nroots; i++) gc_markv(rt, *rt->roots[i].slot);
  mark_vals(rt, rt->tmp, rt->ntmp);
  for (uint32_t i = rt->jhead; i != rt->jtail; i = (i + 1) & (rt->jcap - 1)) {
    job *j = &rt->jobs[i];
    gc_markv(rt, j->a); gc_markv(rt, j->b); gc_markv(rt, j->c); gc_markv(rt, j->d);
  }
  mark_vals(rt, rt->templates, rt->ntemplates);
}

void gc_collect(js_rt *rt) {
  if (rt->gc_inhibit) return;
  mark_roots(rt);
  while (rt->ngray) scan(rt, rt->gray[--rt->ngray]);
  /* weak parts: atoms no longer used, shape transitions to dead shapes */
  atoms_sweep(rt);
  for (gch *h = rt->all; h; h = h->next) {
    if (h->type != GT_SHAPE || !h->mark) continue;
    shape *s = (shape *)h;
    uint32_t j = 0;
    for (uint32_t i = 0; i < s->ntr; i++) if (s->tr[i].to->h.mark && s->tr[i].key->mark) s->tr[j++] = s->tr[i];
    s->ntr = j;
  }
  gch **pp = &rt->all;
  while (*pp) {
    gch *h = *pp;
    if (h->mark) { h->mark = 0; pp = &h->next; }
    else { *pp = h->next; finalize(rt, h); }
  }
  rt->since_gc = 0;
  if (rt->gc_hook) rt->gc_hook(rt->gc_hook_ctx);   /* after every finalizer of this collection ran */
  rt->gc_threshold = rt->heap_bytes < 8u * 1024 * 1024 ? 8u * 1024 * 1024 : rt->heap_bytes;
  /* with a limit, the next collection comes when the heap reaches it, so
   * that the host hears about it then and not a doubling later */
  rt->over_limit = rt->heap_limit && rt->heap_bytes > rt->heap_limit;
  if (rt->heap_limit && !rt->over_limit && rt->heap_bytes + rt->gc_threshold > rt->heap_limit) {
    size_t room = rt->heap_limit - rt->heap_bytes;
    rt->gc_threshold = room < 1024 * 1024 ? 1024 * 1024 : room;
  }
#ifdef JS_GC_STRESS
  rt->gc_threshold = 16 * 1024; /* debug builds: collect very often to expose missing roots */
#endif
}

void js_gc(js_rt *rt) { gc_collect(rt); }
size_t js_heap_size(js_rt *rt) { return rt->heap_bytes; }
void js_set_heap_limit(js_rt *rt, size_t bytes) { rt->heap_limit = bytes; rt->over_limit = 0; }
void js_set_gc_hook(js_rt *rt, void (*cb)(void *), void *ctx) { rt->gc_hook = cb; rt->gc_hook_ctx = ctx; }

/* Roots live in an array (for marking) with a hash index beside it: a page
 * can hold 100,000 rooted wrappers, and a linear search made removing them
 * quadratic. The index is linear probing with backward-shift deletion. */
static uint32_t rh_home(const js_rt *rt, const jsval *slot) {
  uintptr_t k = (uintptr_t)slot >> 3;
  return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> 32) & (rt->rhcap - 1);
}
static void rh_insert(js_rt *rt, jsval *slot, uint32_t idx) {
  uint32_t i = rh_home(rt, slot);
  while (rt->rhash[i]) i = (i + 1) & (rt->rhcap - 1);
  rt->rhash[i] = idx + 1;
}
/* the hash position holding slot at array index idx (it is there) */
static uint32_t rh_find(js_rt *rt, const jsval *slot, uint32_t idx) {
  uint32_t i = rh_home(rt, slot);
  while (rt->rhash[i] != idx + 1) i = (i + 1) & (rt->rhcap - 1);
  return i;
}
static void rh_delete(js_rt *rt, uint32_t i) {
  uint32_t m = rt->rhcap - 1;
  rt->rhash[i] = 0;
  for (uint32_t j = (i + 1) & m; rt->rhash[j]; j = (j + 1) & m) {
    uint32_t h = rh_home(rt, rt->roots[rt->rhash[j] - 1].slot);
    /* move j back into the hole when its home is not in (i, j] */
    if (((j - h) & m) >= ((j - i) & m)) { rt->rhash[i] = rt->rhash[j]; rt->rhash[j] = 0; i = j; }
  }
}
static void rh_rebuild(js_rt *rt, uint32_t cap) {
  free(rt->rhash);
  rt->rhash = calloc(cap, sizeof *rt->rhash);
  if (!rt->rhash) oom();
  rt->rhcap = cap;
  for (uint32_t i = 0; i < rt->nroots; i++) rh_insert(rt, rt->roots[i].slot, i);
}

void js_root(js_rt *rt, jsval *slot) {
  if (rt->nroots == rt->rootcap) {
    rt->rootcap = rt->rootcap ? rt->rootcap * 2 : 64;
    rt->roots = realloc(rt->roots, rt->rootcap * sizeof(root));
    if (!rt->roots) oom();
  }
  if ((rt->nroots + 1) * 2 > rt->rhcap) rh_rebuild(rt, rt->rhcap ? rt->rhcap * 2 : 128);
  rt->roots[rt->nroots].slot = slot;
  rh_insert(rt, slot, rt->nroots);
  rt->nroots++;
}

void js_unroot(js_rt *rt, jsval *slot) {
  /* find any array index holding slot: probe from its home */
  if (!rt->rhcap) return;
  uint32_t m = rt->rhcap - 1, i = rh_home(rt, slot);
  for (; rt->rhash[i]; i = (i + 1) & m) if (rt->roots[rt->rhash[i] - 1].slot == slot) break;
  if (!rt->rhash[i]) return;   /* not rooted */
  uint32_t idx = rt->rhash[i] - 1, last = rt->nroots - 1;
  rh_delete(rt, i);
  if (idx != last) {   /* the last root moves into the hole */
    uint32_t j = rh_find(rt, rt->roots[last].slot, last);
    rt->rhash[j] = idx + 1;
    rt->roots[idx] = rt->roots[last];
  }
  rt->nroots--;
}

/* Called by js_free: run finalizers and release every chunk. */
void mem_teardown(js_rt *rt) {
  gch *h = rt->all;
  while (h) { gch *n = h->next; finalize(rt, h); h = n; }
  rt->all = NULL;
  for (uint32_t i = 0; i < rt->nchunks; i++) free(rt->chunks[i]);
  free(rt->chunks);
  free(rt->gray);
  free(rt->roots);
  free(rt->rhash);
  free(rt->tmp);
  free(rt->unhandled);
}
