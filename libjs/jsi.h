// SPDX-License-Identifier: GPL-2.0-or-later
/* libjs internals, shared by the engine's files. Not for programs. */
#ifndef LIBJS_JSI_H
#define LIBJS_JSI_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdarg.h>
#include "js.h"

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

/* ---- values ----
 * A double is stored as is. Anything else is a NaN with a tag in the top
 * 16 bits (0xfff9 and up) and a pointer or small payload below. Every NaN
 * the engine stores is the canonical one, whose top bits are 0x7ff8 or
 * 0xfff8, so it can never be mistaken for a tag. */
#define TAG_SPECIAL 0xfff9u /* undefined, null, booleans, hole */
#define TAG_OBJ     0xfffau
#define TAG_STR     0xfffbu
#define TAG_SYM     0xfffcu
#define TAG_PTR     0xfffdu /* engine-private heap things (accessor pairs, envs, templates) */
#define PAYLOAD_MASK 0x0000ffffffffffffull
#define MKV(tag, x) (((uint64_t)(tag) << 48) | ((uint64_t)(uintptr_t)(x) & PAYLOAD_MASK))
#define V_UNDEF  MKV(TAG_SPECIAL, 0)
#define V_NULL   MKV(TAG_SPECIAL, 1)
#define V_FALSE  MKV(TAG_SPECIAL, 2)
#define V_TRUE   MKV(TAG_SPECIAL, 3)
#define V_HOLE   MKV(TAG_SPECIAL, 4) /* array hole, uninitialized binding, "no value" */
#define V_GENRET MKV(TAG_SPECIAL, 5) /* internal: a generator is being forced to return */
#define TAGOF(v) ((uint32_t)((v) >> 48))
#define V_ISNUM(v) ((v) < ((uint64_t)TAG_SPECIAL << 48))
#define V_ISOBJ(v) (TAGOF(v) == TAG_OBJ)
#define V_ISSTR(v) (TAGOF(v) == TAG_STR)
#define V_ISSYM(v) (TAGOF(v) == TAG_SYM)
#define V_ISPTR(v) (TAGOF(v) == TAG_PTR)
#define V_ISBOOL(v) ((v) == V_TRUE || (v) == V_FALSE)
#define V_ISNULLISH(v) ((v) == V_UNDEF || (v) == V_NULL)
#define V_PTR(v) ((void *)(uintptr_t)((v) & PAYLOAD_MASK))
#define V_OBJ(o) MKV(TAG_OBJ, o)
#define V_STR(s) MKV(TAG_STR, s)
#define V_SYM(s) MKV(TAG_SYM, s)
#define V_P(p)   MKV(TAG_PTR, p)
#define O(v) ((jobj *)V_PTR(v))
#define S(v) ((jstr *)V_PTR(v))
#define V_BOOL(b) ((b) ? V_TRUE : V_FALSE)
static inline double v_num(jsval v) { union { jsval u; double d; } x; x.u = v; return x.d; }
static inline jsval v_mknum(double d) {
  union { jsval u; double d; } x; x.d = d;
  if (UNLIKELY(d != d)) x.u = 0x7ff8000000000000ull;
  return x.u;
}
/* For results of arithmetic on numbers: a NaN produced by wasm or the CPU is already canonical. */
static inline jsval v_rawnum(double d) { union { jsval u; double d; } x; x.d = d; return x.u; }
#define V_NUM(d) v_mknum(d)
/* d as an unsigned 32-bit integer when it is exactly one. A plain cast of an
 * out-of-range double is undefined behaviour in C and clang folds it away. */
static inline int d_u32(double d, uint32_t *u) {
  if (!(d >= 0 && d <= 4294967295.0)) return 0;
  *u = (uint32_t)d;
  return (double)*u == d;
}
static inline int d_i32(double d, int32_t *i) {
  if (!(d >= -2147483648.0 && d <= 2147483647.0)) return 0;
  *i = (int32_t)d;
  return (double)*i == d;
}

/* ---- heap ---- */
enum { GT_STR = 1, GT_SYM, GT_OBJ, GT_SHAPE, GT_FUNC, GT_ENV, GT_ACC, GT_BOX, GT_GENSTATE };
typedef struct gch { struct gch *next; uint8_t type, mark; uint16_t flags; } gch;

/* strings: UTF-16 code units. Flat strings keep their characters in p (inline
 * after the struct, or in an owned buffer once a rope is flattened). */
#define SF_ATOM 1
#define SF_ROPE 2     /* l and r are valid; p is not */
#define SF_EXTBUF 4   /* p is an owned buffer (a flattened rope) */
#define SF_IDXCHK 8   /* index value computed */
#define SF_ISIDX 16   /* the string is a canonical array index (idx) */
#define SF_NUMCHK 32
typedef struct jstr {
  gch h;
  uint32_t len, hash;
  uint16_t *p;
  uint32_t idx;
} jstr;
typedef struct jrope { jstr s; jstr *l, *r; } jrope;

typedef struct jsym { gch h; jstr *desc; uint8_t registered; } jsym;
typedef gch *jatom; /* an interned jstr, or a jsym */
#define ATOM_ISSYM(a) ((a)->type == GT_SYM)
#define ATOM_STR(a) ((jstr *)(a))
static inline jsval atom_val(jatom a) { return ATOM_ISSYM(a) ? V_SYM(a) : V_STR(a); }

/* property attributes */
#define P_W 1
#define P_E 2
#define P_C 4
#define P_ACC 8 /* the slot holds an accessor pair (GT_ACC) */
#define P_DEFAULT (P_W | P_E | P_C)
#define P_HIDDEN (P_W | P_C)

typedef struct jprop { jatom key; uint32_t attrs; } jprop;
struct jobj;
typedef struct shape {
  gch h;          /* h.flags: 1 = dictionary (owned by one object, changes in place) */
  struct jobj *proto;
  uint32_t n, cap;
  jprop *props;    /* slot i holds props[i] */
  uint32_t *hidx;  /* open-addressing index into props (n > 8), hmask+1 entries */
  uint32_t hmask;
  struct strans { jatom key; uint32_t attrs; struct shape *to; } *tr;
  uint32_t ntr, trcap;
} shape;
#define SH_DICT 1

typedef struct jacc { gch h; jsval get, set; } jacc;

/* object classes */
enum {
  JC_OBJECT, JC_ARRAY, JC_FUNCTION, JC_NATIVE, JC_BOUND, JC_ERROR, JC_BOOLEAN, JC_NUMBER,
  JC_STRING, JC_SYMBOL, JC_DATE, JC_REGEXP, JC_MAP, JC_SET, JC_WEAKMAP, JC_WEAKSET, JC_PROMISE,
  JC_GENERATOR, JC_ARGUMENTS, JC_ARRAYITER, JC_MAPITER, JC_SETITER, JC_STRITER, JC_REGEXPITER,
  JC_FORIN, JC_HOST, JC_ASYNCFROMSYNC
};
#define OF_EXT 1      /* extensible */
#define OF_SPARSE 2   /* array: some indices >= dense length live as named properties */
#define OF_CTOR 4     /* native: can be called with new */
#define OF_FROZENARR 8 /* array elements are read-only (frozen) */
#define OF_SEALARR 16  /* array elements cannot be added or deleted */

struct funcbc;
struct env;
struct jmap;
struct gen;
typedef struct jobj {
  gch h;
  uint8_t cls, of;
  uint16_t extra;
  shape *sh;
  jsval *slots;
  uint32_t slotcap;
  shape *rootsh;   /* root shape of objects that have this one as prototype */
  union {
    struct { jsval *v; uint32_t len, cap, dlen; } arr; /* arrays, arguments; len is JS length, dlen dense part */
    struct { struct funcbc *fb; struct env *env; jsval home, thisv, newtarget; } fn;
    struct { js_native f; void *data; int nargs; } nat;
    struct { jsval target, thisv; jsval *args; int nargs; } bound;
    struct { jsval v; } prim;       /* Boolean, Number, String, Symbol wrappers, Date */
    struct { jsval src, flags; void *prog; } re;
    struct jmap *map;
    struct { int state; jsval value; struct preact *reacts; int handled; } pr;
    struct gen *gen;
    struct { const js_class *c; void *p; } host;
    struct { jsval obj; uint32_t i; int kind; } it; /* iterators: array, map, set, string */
    struct { jsval *keys; uint32_t n, i; jsval obj; } forin;
    struct { jsval re, str; int global, unicode, done; } rit;
  } u;
} jobj;

/* environment record for captured variables */
typedef struct env { gch h; struct env *parent; uint32_t n; jsval v[]; } env;

/* compiled function */
typedef struct ic { shape *sh; uint32_t slot; shape *hsh; struct jobj *holder; uint32_t epoch; } ic;
#define FB_ARROW 1
#define FB_STRICT 2
#define FB_GEN 4
#define FB_ASYNC 8
#define FB_ARGS 16      /* uses arguments or rest: keep extra arguments */
#define FB_DERIVED 32   /* derived class constructor */
#define FB_CLASSCTOR 64 /* class constructor: cannot be called without new */
#define FB_METHOD 128   /* method: not a constructor */
#define FB_NOCTOR 256   /* no [[Construct]] */
#define FB_TOP 512      /* top-level script code */
#define FB_FIELDS 1024  /* class constructor that must run field initializers */
typedef struct funcbc {
  gch h;
  uint8_t *code; uint32_t ncode;
  jsval *consts; uint32_t nconsts;
  ic *ics; uint32_t nics;
  uint32_t *lines; uint32_t nlines; /* pairs: pc, line */
  uint16_t nparams, length, nlocals, maxstack;
  uint32_t flags;
  jstr *name, *file, *src; /* src: the whole script text, for toString */
  uint32_t src_start, src_end;
} funcbc;

/* a saved generator or async function activation */
typedef struct gen {
  gch h;
  int state;            /* GS_* */
  funcbc *fb; jobj *fn;
  uint32_t pc;
  jsval *vals; uint32_t nvals, nlocals; /* locals followed by the operand stack */
  struct env *env;
  jsval thisv, newtarget;
  jsval *argv; int argc;
  struct hsave { uint32_t pc, sp; struct env *env; int kind; } *hs; uint32_t nhs;
  jsval promise;        /* async functions: the result promise; async generators: unused */
  jsval resolve, reject;
  int kind;             /* 0 generator, 1 async function, 2 async generator */
  int in_delegate, delegate_mode, awaiting, yield_await;
  jsval retval;
  struct agreq { int mode; jsval v; jsval promise; } *q; uint32_t nq, qcap; /* async generator requests */
} gen;
enum { GS_START, GS_SUSPENDED, GS_RUNNING, GS_DONE, GS_AWAIT_RETURN };

/* map/set storage: insertion ordered entries with a hash index. Deleted
 * entries keep their place (marked) so iterators stay valid. */
typedef struct jmap {
  jsval *k, *v; uint8_t *dead;
  uint32_t n, cap, live;
  uint32_t *idx; uint32_t imask;
} jmap;

/* promise reactions */
typedef struct preact { struct preact *next; jsval onful, onrej, cap; int kind; } preact;

/* ---- VM ---- */
typedef struct frame {
  funcbc *fb; jobj *fn;
  const uint8_t *pc;
  jsval *base;      /* local slots */
  jsval *sp;        /* operand stack top (saved on calls) */
  struct env *env;
  jsval thisv, newtarget;
  jsval *argv; int argc;
  jsval *ret;       /* where the result goes in the caller's stack */
  uint32_t hbase;   /* handler stack depth at entry */
  uint16_t flags;
  gen *g;
} frame;
#define FR_CONSTRUCT 1
#define FR_ENTRY 2   /* return to C after this frame */
#define FR_GEN 4     /* generator or async activation: suspend saves into g */

typedef struct handler { uint32_t frame; const uint8_t *pc; jsval *sp; struct env *env; int kind; } handler;

typedef struct job { int kind; jsval a, b, c, d; } job;

#define STACK_SIZE (256 * 1024)
#define MAX_FRAMES 10000
#define MAX_NATIVE_DEPTH 160

/* ---- atoms known to the engine ---- */
#define ATOM_LIST(X) \
  X(length) X(prototype) X(constructor) X(name) X(message) X(stack) X(toString) X(valueOf) \
  X(value) X(done) X(next) X(get) X(set) X(writable) X(enumerable) X(configurable) \
  X(arguments) X(caller) X(callee) X(then) X(return_, "return") X(throw_, "throw") X(index) X(input) X(groups) \
  X(lastIndex) X(source) X(flags) X(global) X(ignoreCase) X(multiline) X(sticky) X(unicode) X(dotAll) \
  X(undefined) X(null_, "null") X(true_, "true") X(false_, "false") X(object) X(function) X(number) X(string) X(boolean) X(symbol) \
  X(NaN) X(Infinity) X(empty, "") X(toJSON) X(cause) X(raw) X(eval) X(join) X(errors) X(default_, "default") \
  X(anonymous) X(__proto__) X(size) X(add) X(has) X(delete_, "delete") X(clear) X(status) X(reason) X(fulfilled) X(rejected) \
  X(bigint) X(this_, "this") X(new_target, "new.target") X(home, "<home>")

#define AX1(n) jatom a_##n;
#define AX2(n, s) jatom a_##n;
#define AXSEL(_1, _2, NAME, ...) NAME
#define AX(...) AXSEL(__VA_ARGS__, AX2, AX1)(__VA_ARGS__)

typedef struct root { jsval *slot; } root;

struct js_rt {
  /* heap */
  gch *all;
  size_t heap_bytes, since_gc, gc_threshold;
  size_t heap_limit;        /* 0, or the size js_set_heap_limit asked to watch */
  int over_limit;           /* the last collection left more than heap_limit alive */
  size_t charge;            /* work done by native calls, in VM steps, not yet taken from the slice */
  uint32_t pollc;           /* native_poll's counter */
  void (*gc_hook)(void *); void *gc_hook_ctx;   /* js_set_gc_hook */
  void *freel[65];          /* small-block free lists, by size / 8 */
  char *bump, *bump_end;
  void **chunks; uint32_t nchunks, chunkcap;
  gch **gray; uint32_t ngray, graycap;
  int gc_inhibit;
  /* atoms */
  jstr **atoms; uint32_t natoms, atomcap;
  ATOM_LIST(AX)
  /* well-known symbols */
  jsym *s_iterator, *s_asyncIterator, *s_hasInstance, *s_toPrimitive, *s_toStringTag, *s_species, *s_isConcatSpreadable, *s_match, *s_unscopables;
  jsym **symreg; uint32_t nsymreg, symregcap; /* Symbol.for */
  jsym *s_priv;             /* engine-private property key */
  jsval *unhandled; uint32_t nunhandled, unhcap; /* rejected promises nobody handled yet */
  /* prototypes and constructors */
  jobj *global, *glex;      /* global object; global lexical declarations */
  jobj *object_proto, *function_proto, *array_proto, *error_proto, *string_proto, *number_proto,
       *boolean_proto, *symbol_proto, *date_proto, *regexp_proto, *map_proto, *set_proto,
       *weakmap_proto, *weakset_proto, *promise_proto, *generator_proto, *async_generator_proto,
       *iterator_proto, *async_iterator_proto, *array_iter_proto, *map_iter_proto, *set_iter_proto, *str_iter_proto,
       *regexp_iter_proto, *generator_fn_proto, *async_fn_proto, *async_generator_fn_proto, *async_from_sync_proto;
  jobj *err_protos[8];      /* Error, TypeError, RangeError, SyntaxError, ReferenceError, URIError, EvalError, AggregateError */
  jobj *array_ctor, *promise_ctor, *object_ctor;
  jsval array_values_fn, array_iter_next_fn, promise_then_fn, throw_type_error_fn, async_from_sync_next;
  shape *empty_shape;       /* proto Object.prototype, no properties */
  shape *array_shape, *func_shape, *func_shape_proto, *arrow_shape, *err_shape, *null_shape, *args_shape;
  uint32_t ic_epoch;
  /* VM */
  jsval *stack, *stack_end;
  jsval *sp;               /* top of the used stack outside any running frame */
  frame *frames; int nframes;
  handler *hs; uint32_t nhs, hscap;
  int native_depth;
  jsval exc; int has_exc;
  char *exc_text;
  int exc_line; jstr *exc_file;
  jsval new_target;        /* for natives called with new */
  /* roots */
  root *roots; uint32_t nroots, rootcap;
  uint32_t *rhash, rhcap;   /* open addressing, slot -> index + 1 (0: empty), so js_unroot is O(1) */
  jsval *tmp; uint32_t ntmp, tmpcap;   /* temporary roots (stack discipline) */
  /* jobs */
  job *jobs; uint32_t jhead, jtail, jcap;
  /* misc */
  void (*print)(void *, int, const char *, size_t);
  void *print_ctx;
  int (*interrupt)(void *);
  int terminating;    /* the interrupt asked for an uncatchable stop: unwinding skips every handler */
  void *interrupt_ctx;
  jsval *templates; uint32_t ntemplates;
  uint64_t rng;
  const char *cur_file;
};

/* ---- memory (mem.c) ---- */
void *jm_alloc(js_rt *rt, size_t n);
void jm_free(js_rt *rt, void *p, size_t n);
void *jm_realloc(js_rt *rt, void *p, size_t old, size_t n);
void *gc_new(js_rt *rt, size_t n, int type);
void gc_mark(js_rt *rt, gch *h);
void gc_markv(js_rt *rt, jsval v);
void gc_collect(js_rt *rt);
static inline void gc_maybe(js_rt *rt) { if (UNLIKELY(rt->since_gc > rt->gc_threshold)) gc_collect(rt); }

/* Limits for a 32-bit address space (the same as V8's on 32-bit machines
 * for strings). Past them an operation throws RangeError instead of asking
 * malloc for gigabytes, which would end the whole program. */
#define STR_MAX ((1u << 28) - 16)      /* UTF-16 units: 512 MiB */
#define ARR_DENSE_MAX (1u << 26)       /* dense array elements: 512 MiB */

/* A native loop that can run long calls this each time round: about every
 * 65,536 calls it asks the host's interrupt hook, and returns -1 (with the
 * "interrupted" exception thrown) when the host wants the script stopped. */
int native_poll_slow(js_rt *rt);
static inline int native_poll(js_rt *rt) { return UNLIKELY(!(++rt->pollc & 0xFFFF)) ? native_poll_slow(rt) : 0; }
void tmp_push(js_rt *rt, jsval v);
static inline void tmp_pop(js_rt *rt, uint32_t n) { rt->ntmp -= n; }
#define TMP_MARK(rt) ((rt)->ntmp)
#define TMP_RESET(rt, m) ((rt)->ntmp = (m))

/* ---- strings (str.c) ---- */
jstr *str_alloc(js_rt *rt, uint32_t len);          /* uninitialized flat string */
jstr *str_ascii(js_rt *rt, const char *s, size_t n);
jstr *str_cstr(js_rt *rt, const char *s);
jstr *str_utf8(js_rt *rt, const char *s, size_t n);
jstr *str_u16(js_rt *rt, const uint16_t *p, size_t n);
jstr *str_concat(js_rt *rt, jstr *a, jstr *b);
jstr *str_flatten(js_rt *rt, jstr *s);
static inline jstr *str_flat(js_rt *rt, jstr *s) { return (s->h.flags & SF_ROPE) ? str_flatten(rt, s) : s; }
jstr *str_sub(js_rt *rt, jstr *s, uint32_t start, uint32_t end);
int str_eq(js_rt *rt, jstr *a, jstr *b);
int str_cmp(js_rt *rt, jstr *a, jstr *b);
uint32_t str_hash(js_rt *rt, jstr *s);
char *str_to_utf8(js_rt *rt, jstr *s, size_t *len);  /* malloc'd */
int str_is_index(js_rt *rt, jstr *s, uint32_t *idx);
jstr *str_char(js_rt *rt, uint16_t c);
int str_eq_ascii(js_rt *rt, jstr *s, const char *a);
int64_t str_index_of(js_rt *rt, jstr *s, jstr *pat, uint32_t from);
int64_t str_last_index_of(js_rt *rt, jstr *s, jstr *pat, int64_t from);
jatom atom_str(js_rt *rt, jstr *s);
jatom atom_cstr(js_rt *rt, const char *s);
jatom atom_u16(js_rt *rt, const uint16_t *p, size_t n);
jatom atom_index(js_rt *rt, uint32_t i);
void atoms_sweep(js_rt *rt);
jsym *sym_new(js_rt *rt, jstr *desc);
jstr *num_to_str(js_rt *rt, double d);
jstr *int_to_str(js_rt *rt, int64_t i);

/* string builder (malloc'd buffer) */
typedef struct sb { uint16_t *p; uint32_t n, cap; int oom; } sb;
void sb_init(sb *b);
void sb_free(sb *b);
void sb_putc(sb *b, uint32_t c);   /* a code unit, or a code point above 0xffff as a pair */
void sb_unit(sb *b, uint16_t c);
void sb_ascii(sb *b, const char *s);
void sb_mem(sb *b, const char *s, size_t n);
void sb_u16(sb *b, const uint16_t *p, uint32_t n);
void sb_str(js_rt *rt, sb *b, jstr *s);
jstr *sb_done(js_rt *rt, sb *b);   /* frees the buffer */

/* ---- numbers (dtoa.c) ---- */
int dtoa_shortest(double d, char *digits, int *exp10); /* digits of |d|, returns count; value = 0.d1d2.. * 10^exp10 */
void num_format(double d, char *out);                  /* JS Number::toString(10) */
double js_strtod(const char *s, const char **end);     /* correctly rounded decimal parse */
int dtoa_fixed(double d, int ndigits, char *out, size_t outsz);
int dtoa_precision(double d, int p, char *out, size_t outsz);
int dtoa_exponential(double d, int f, int auto_f, char *out, size_t outsz);
void dtoa_radix(double d, int radix, char *out, size_t outsz);

/* ---- objects (obj.c) ---- */
shape *shape_root(js_rt *rt, jobj *proto);
int shape_find(shape *sh, jatom key);          /* slot index or -1 */
jobj *obj_alloc(js_rt *rt, int cls, jobj *proto);
jobj *obj_new(js_rt *rt);                       /* plain object */
jobj *obj_with_shape(js_rt *rt, int cls, shape *sh);
jobj *arr_new(js_rt *rt, uint32_t cap);
int arr_push(js_rt *rt, jobj *a, jsval v);
int arr_reserve(js_rt *rt, jobj *a, uint32_t n);
jobj *arr_from(js_rt *rt, const jsval *v, uint32_t n);
static inline jobj *obj_proto(jobj *o) { return o->sh->proto; }
void obj_set_proto(js_rt *rt, jobj *o, jobj *proto);
int obj_add(js_rt *rt, jobj *o, jatom key, jsval v, uint32_t attrs); /* new own property, key must not exist */
int obj_def(js_rt *rt, jobj *o, jatom key, jsval v, uint32_t attrs); /* add or redefine own data property */
int obj_def_acc(js_rt *rt, jobj *o, jatom key, jsval get, jsval set, uint32_t attrs);
void obj_make_dict(js_rt *rt, jobj *o);
void obj_slots_room(js_rt *rt, jobj *o, uint32_t n);
int set_prop_with_receiver(js_rt *rt, jsval obj, jatom key, jsval v, jsval recv);
int obj_del_own(js_rt *rt, jobj *o, jatom key);
int obj_find_own(jobj *o, jatom key);
/* full operations (may run JS) */
int get_prop(js_rt *rt, jsval obj, jatom key, jsval *out);
int get_prop_recv(js_rt *rt, jsval obj, jatom key, jsval recv, jsval *out);
int set_prop(js_rt *rt, jsval obj, jatom key, jsval v);
int get_index(js_rt *rt, jsval obj, uint32_t i, jsval *out);
int set_index(js_rt *rt, jsval obj, uint32_t i, jsval v);
int get_elem(js_rt *rt, jsval obj, jsval key, jsval *out);
int set_elem(js_rt *rt, jsval obj, jsval key, jsval v);
int del_elem(js_rt *rt, jsval obj, jsval key, int *res);
int has_prop(js_rt *rt, jobj *o, jatom key);   /* 1, 0, -1 */
int has_elem(js_rt *rt, jobj *o, jsval key);
int has_own(js_rt *rt, jobj *o, jatom key);
int def_elem(js_rt *rt, jobj *o, jsval key, jsval v, uint32_t attrs);
int to_key(js_rt *rt, jsval k, jatom *out, uint32_t *idx);  /* 1 if index (idx set), 0 if atom, -1 */
int get_own_keys(js_rt *rt, jobj *o, int flags, jobj **out); /* flags: 1 strings, 2 symbols, 4 only enumerable */
int get_own_prop(js_rt *rt, jobj *o, jsval key, jsval *val, uint32_t *attrs, int *found); /* data value or jacc as V_P */
void define_native(js_rt *rt, jobj *o, const char *name, js_native f, int nargs);
void define_native_sym(js_rt *rt, jobj *o, jsym *s, const char *name, js_native f, int nargs);
void define_val(js_rt *rt, jobj *o, const char *name, jsval v, uint32_t attrs);
void define_getter(js_rt *rt, jobj *o, const char *name, js_native f);
jobj *native_new(js_rt *rt, const char *name, int nargs, js_native f, void *data);
jobj *ctor_new(js_rt *rt, const char *name, int nargs, js_native f, jobj *proto);
uint32_t arr_len(jobj *a);
int arr_set_len(js_rt *rt, jobj *a, uint32_t len);
void arr_spill(js_rt *rt, jobj *o, uint32_t idx);
int obj_is_callable(jsval v);
int obj_is_ctor(jsval v);
jobj *obj_create_from_ctor(js_rt *rt, jsval newtarget, jobj *fallback_proto, int cls);

/* ---- conversions (value.c) ---- */
int to_number(js_rt *rt, jsval v, double *out);
int to_numeric(js_rt *rt, jsval v, jsval *out);
jstr *to_string(js_rt *rt, jsval v);        /* NULL on exception */
int to_primitive(js_rt *rt, jsval v, int hint, jsval *out); /* hint: 0 default, 1 number, 2 string */
jobj *to_object(js_rt *rt, jsval v);         /* NULL on exception */
int to_bool(jsval v);
int32_t to_int32_d(double d);
int to_int32(js_rt *rt, jsval v, int32_t *out);
int to_uint32(js_rt *rt, jsval v, uint32_t *out);
int to_integer(js_rt *rt, jsval v, double *out); /* ToIntegerOrInfinity */
int to_length(js_rt *rt, jsval v, double *out);
int to_index_rel(js_rt *rt, jsval v, double len, double dflt, double *out); /* relative index clamp */
const char *typeof_str(jsval v);
jatom typeof_atom(js_rt *rt, jsval v);
int strict_eq(js_rt *rt, jsval a, jsval b);
int loose_eq(js_rt *rt, jsval a, jsval b, int *res);
int same_value(js_rt *rt, jsval a, jsval b);
int same_value_zero(js_rt *rt, jsval a, jsval b);
double str_to_number(js_rt *rt, jstr *s);
jstr *val_to_display(js_rt *rt, jsval v);    /* for messages: never throws */
int js_less(js_rt *rt, jsval a, jsval b, int left_first, int *res); /* res: 1 true, 0 false, 2 undefined */
int instance_of(js_rt *rt, jsval v, jsval ctor, int *res);
int ordinary_has_instance(js_rt *rt, jsval ctor, jsval v, int *res);

/* ---- errors ---- */
enum { E_ERROR, E_TYPE, E_RANGE, E_SYNTAX, E_REFERENCE, E_URI, E_EVAL, E_AGGREGATE };
int throw_err(js_rt *rt, int kind, const char *fmt, ...);
int throw_val(js_rt *rt, jsval v);
jobj *make_error(js_rt *rt, int kind, jstr *msg);
void error_set_stack(js_rt *rt, jobj *e);
#define THROW_TYPE(...) throw_err(rt, E_TYPE, __VA_ARGS__)
#define THROW_RANGE(...) throw_err(rt, E_RANGE, __VA_ARGS__)

/* ---- compiler (compile.c) ---- */
funcbc *js_compile(js_rt *rt, const char *src, size_t len, const char *file, int flags, char *err, size_t errsz, int *errline);
funcbc *js_compile_function(js_rt *rt, jstr *params, jstr *body, int kind, char *err, size_t errsz);

/* ---- VM (vm.c) ---- */
int vm_call(js_rt *rt, jsval fn, jsval thisv, int argc, const jsval *argv, jsval *ret);
int vm_construct(js_rt *rt, jsval fn, int argc, const jsval *argv, jsval newtarget, jsval *ret);
int vm_run_top(js_rt *rt, funcbc *fb, jsval *ret);
jobj *closure_new(js_rt *rt, funcbc *fb, struct env *env, jobj *proto);
int gen_resume(js_rt *rt, jobj *genobj, int mode, jsval v, jsval *ret, int *done);
void current_location(js_rt *rt, jstr **file, int *line, int skip);
jstr *build_stack(js_rt *rt);
int vm_func_line(funcbc *fb, uint32_t pc);
void vm_mark(js_rt *rt);
int call_method(js_rt *rt, jsval obj, jatom name, int argc, const jsval *argv, jsval *ret);
jsval func_name(js_rt *rt, jobj *f);

/* ---- iteration helpers (b_iter.c) ---- */
int get_iterator(js_rt *rt, jsval obj, jsval *it, jsval *next);
int iter_step(js_rt *rt, jsval it, jsval next, jsval *val, int *done);
int iter_close(js_rt *rt, jsval it);
jobj *iter_result(js_rt *rt, jsval v, int done);
int iterate_to_array(js_rt *rt, jsval iterable, jobj **out);

/* ---- promises (b_promise.c) ---- */
jobj *promise_new(js_rt *rt);
int promise_resolve_fn(js_rt *rt, jobj *p, jsval v);   /* resolve with thenable unwrapping */
void promise_settle(js_rt *rt, jobj *p, int rejected, jsval v);
int promise_then_internal(js_rt *rt, jobj *p, jsval onful, jsval onrej, jobj *cap);
int promise_resolve_value(js_rt *rt, jsval v, jobj **out); /* Promise.resolve(v) */
void enqueue_job(js_rt *rt, int kind, jsval a, jsval b, jsval c, jsval d);
enum { JOB_REACTION, JOB_THENABLE, JOB_ASYNC_RESUME, JOB_CALL };
void async_await(js_rt *rt, gen *g, jobj *genobj, jsval v);
void async_resume(js_rt *rt, gen *g, int rejected, jsval v);
int agen_request(js_rt *rt, jsval genv, int mode, jsval v, jsval *ret);

/* ---- regexp (re.c) ---- */
void *re_compile(js_rt *rt, jstr *src, jstr *flags, char *err, size_t errsz);
void re_free(void *prog);
int re_exec(void *prog, const uint16_t *s, uint32_t len, uint32_t start, int32_t *caps); /* 1 match, 0 none, -1 too deep */
int re_ncaps(void *prog);
const char *re_group_name(void *prog, int i);
int re_flag(void *prog, char f);

/* ---- maps (b_map.c) ---- */
jmap *map_new(js_rt *rt);
void map_free(js_rt *rt, jmap *m);
int map_find(js_rt *rt, jmap *m, jsval k);
void map_set(js_rt *rt, jmap *m, jsval k, jsval v);
int map_delete(js_rt *rt, jmap *m, jsval k);
void map_clear(js_rt *rt, jmap *m);

/* ---- built-ins ---- */
void init_object(js_rt *rt);
void init_function(js_rt *rt);
void init_array(js_rt *rt);
void init_string(js_rt *rt);
void init_number(js_rt *rt);
void init_math(js_rt *rt);
void init_json(js_rt *rt);
void init_error(js_rt *rt);
void init_symbol(js_rt *rt);
void init_iter(js_rt *rt);
void init_map(js_rt *rt);
void init_promise(js_rt *rt);
void init_date(js_rt *rt);
void init_regexp(js_rt *rt);
void init_global(js_rt *rt);
void init_symbol_objects(js_rt *rt);
void init_prelude(js_rt *rt);
jobj *array_iter_new(js_rt *rt, jsval obj, int kind);
void init_reflect(js_rt *rt);
int regexp_exec(js_rt *rt, jsval re, jstr *s, jsval *out);
int regexp_create(js_rt *rt, jsval pattern, jsval flags, jsval *out);
int is_regexp(js_rt *rt, jsval v);
int json_stringify_val(js_rt *rt, jsval v, jstr **out);
int array_sort_vals(js_rt *rt, jsval *v, uint32_t n, jsval cmp);
void js_print(js_rt *rt, int level, const char *s, size_t n);
int format_values(js_rt *rt, int argc, const jsval *argv, jstr **out);
jstr *func_to_string(js_rt *rt, jobj *f);
double date_now(void);

#define A(i) ((i) < argc ? argv[(i)] : V_UNDEF)
#define NATIVE(name) static int name(js_rt *rt, jsval this_, int argc, const jsval *argv, jsval *ret, void *data)

/* bytecode */
#define OPCODES(X) \
  X(NOP) X(UNDEF) X(NULL) X(TRUE) X(FALSE) X(INT8) X(INT32) X(CONST) X(HOLE) \
  X(POP) X(DUP) X(DUP2) X(SWAP) X(OVER) X(ROT3L) X(ROT3R) X(ROT4L) X(SWAP2) \
  X(GETLOC) X(SETLOC) X(PUTLOC) X(GETLOCC) X(SETLOCC) X(CHKLOC) \
  X(GETENV) X(SETENV) X(PUTENV) X(GETENVC) X(SETENVC) X(CHKENV) \
  X(PUSHENV) X(POPENV) X(COPYENV) \
  X(GETGLOBAL) X(SETGLOBAL) X(TYPEOFGLOBAL) X(DEFVAR) X(DEFFUNC) X(DEFLEX) X(INITLEX) X(SETGLOBALS) \
  X(GETFIELD) X(GETFIELD2) X(SETFIELD) X(GETELEM) X(GETELEM2) X(SETELEM) X(DELFIELD) X(DELELEM) \
  X(GETLENGTH) X(IN) X(INSTANCEOF) \
  X(OBJECT) X(ARRAY) X(DEFFIELD) X(DEFELEM) X(DEFMETHOD) X(SPREADOBJ) X(ARRPUSH) X(ARRSPREAD) X(ARRHOLE) X(SETPROTO) \
  X(CLOSURE) X(CALL) X(NEW) X(CALLARR) X(NEWARR) X(SUPERCALL) X(SUPERCALLARR) X(RET) X(RETUNDEF) \
  X(THIS) X(NEWTARGET) X(CALLEE) X(ARGUMENTS) X(REST) X(CLASS) X(GETSUPER) X(SETSUPER) X(INITFIELDS) X(SETFIELDINIT) \
  X(ADD) X(SUB) X(MUL) X(DIV) X(MOD) X(EXP) X(BAND) X(BOR) X(BXOR) X(SHL) X(SAR) X(SHR) \
  X(EQ) X(NE) X(SEQ) X(SNE) X(LT) X(LE) X(GT) X(GE) \
  X(NEG) X(PLUS) X(NOT) X(BITNOT) X(TYPEOF) X(INC) X(DEC) X(TONUMERIC) X(TOSTR) X(TOKEY) X(TOOBJ) X(VOID) \
  X(JMP) X(JF) X(JT) X(JFK) X(JTK) X(JNNK) X(JNUL) X(JNOTUNDEF) \
  X(TRY) X(ENDTRY) X(THROW) X(THROWERR) X(FINALLY) X(ENDFINALLY) \
  X(FORIN) X(FORINNEXT) X(GETITER) X(GETASYNCITER) X(ITERNEXT) X(ITERCLOSE) X(ITERVAL) X(ITERREST) X(ITERDONE) \
  X(YIELD) X(YIELDSTAR) X(AWAIT) X(GENSTART) \
  X(TEMPLATE) X(REGEXP) X(OBJREST) X(DEBUGGER) X(SETNAME) X(ADDLOC) X(INCLOC) X(LTLOCJF) X(ASYNCITERRESULT) X(NEWSYM) X(GETLOC2) X(PUTLOCK) X(DECLOC) \
  X(JLT) X(JLE) X(JGT) X(JGE) X(JNLT) X(JNLE) X(JNGT) X(JNGE) X(JSEQ) X(JSNE) X(JEQ) X(JNE) \
  X(GETLOCF) X(GETLOCF2) X(GETTHISF) X(JCMPLK) X(JCMPLL) X(ADDLOCL) X(GETELEMLL)

enum {
#define OPX(n) OP_##n,
  OPCODES(OPX)
#undef OPX
  OP__COUNT
};

#endif
