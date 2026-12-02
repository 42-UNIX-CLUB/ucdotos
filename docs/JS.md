# The JavaScript engine (`libjs/`)

Read this when you work on `libjs/`, or embed it (the web browser engine does). Every
number here was measured on 2026-12-01 on the laptop of PERFORMANCE.md (Intel i5-8250U,
Node 26), load average about 1.

## 1. What it is

`libjs/` is a JavaScript engine written for UC.OS: a lexer and parser to a syntax tree, a
compiler to stack bytecode, an interpreter, a precise mark-and-sweep collector and the
standard built-ins. A program links it with an empty `USE_JS` file in `bin/NAME/`; the
interface is `libjs/js.h`. It builds with the host compiler too (plain C11, only the C
library), which is how it is tested with AddressSanitizer.

| File | What |
|---|---|
| `js.h` | the public interface, every function documented |
| `jsi.h` | internal types: values, heap header, strings, shapes, objects, frames, opcodes |
| `mem.c` | small-block allocator, collector, roots |
| `str.c`, `dtoa.c` | strings (UTF-16, ropes, atoms); number formatting and parsing |
| `obj.c`, `value.c` | shapes, properties, arrays; conversions, equality, errors |
| `ast.h`, `parse.c` | syntax tree, lexer, parser |
| `compile.c` | scope resolution and bytecode generation |
| `vm.c` | the interpreter, calls, exceptions, generators, async functions |
| `api.c` | `js.h` and runtime setup |
| `b_*.c`, `re.c` | built-ins; `re.c` is the regular expression engine |

Programs: `bin/js/` (`js FILE`, `js -e CODE`, `js` reads lines) and `bin/jstest/` (the
tests, section 6).

## 2. Design

- **Values** are 64-bit NaN-boxed words. A double is stored as is; anything else is a NaN
  with a tag in the top 16 bits (undefined, null, booleans, objects, strings, symbols,
  engine-private pointers). Numbers are always doubles.
- **Strings** are UTF-16, so `length` and indexing follow the language. `a + b` makes a
  rope above 32 units; a rope is flattened (without recursion) when its characters are
  needed, so building a string in a loop is linear. Property names are interned atoms;
  the atom table is weak.
- **Objects** have a shape (hidden class): the property list, attributes and the prototype.
  Objects built the same way share shapes through a transition tree. Above 64 properties,
  or after a delete or a reconfiguration, an object gets a dictionary shape of its own.
  Arrays keep elements in a dense vector; an index far past the end becomes a named
  property ("sparse").
- **Inline caches** on property reads and writes (own property, prototype holder,
  adding a property by transition), on global names and on object literal fields.
- **Compiler.** Two passes over the tree: resolution binds every identifier, marks
  variables used by inner functions (they live in heap environments, the others in frame
  slots) and decides which `let`/`const` reads need a temporal-dead-zone check; code
  generation emits stack bytecode with peephole fusion (compare-and-branch, two locals,
  `local += local`, `obj.field` on a local or `this`, `a[i]` on locals, `i++` on a local).
- **Interpreter.** One `switch` loop. A JavaScript call pushes a frame and continues in
  the same loop: there is no C recursion between JavaScript functions. C recursion happens
  only when native code calls JavaScript (a sort comparator, `forEach`, getters through
  `js_get`, Promise jobs, resuming a generator); it is limited to 160 levels and the call
  stack to 10,000 frames, both reported as `RangeError: Maximum call stack size exceeded`.
- **Exceptions** unwind a handler stack inside the VM. `finally` blocks are compiled
  inline at each exit (normal, `break`, `continue`, `return`) and once more on the
  exception path.
- **Generators and async functions** save their frame (locals, operand stack, handlers)
  in a record when they suspend; `await` subscribes to the promise and resumes from a job.
- **Collector.** Precise mark and sweep with an explicit gray stack. Roots: the runtime's
  own fields, the VM stack and frames, `js_root` slots, a temporary root stack the
  built-ins use, the job queue. It runs only at safe points in the interpreter (loop back
  edges and calls) once allocation passes a threshold (8 MiB, or the live size).
- **Time slices.** `vm_run` returns to a small trampoline every 65,536 back edges or
  calls and is entered again. V8 does not replace a running wasm function with its
  optimized code, so without this a long script would stay in baseline code. The same
  point calls the interrupt hook (`js_set_interrupt`).

## 3. Embedding (rules for the host)

- One `js_rt` per JavaScript world. Nothing is thread safe (UC.OS has one thread).
- **A jsval held only in a C variable can be freed** by any call that runs JavaScript:
  `js_eval`, `js_call`, `js_construct`, `js_run_jobs`, and `js_get`/`js_set` when they hit
  a getter or setter. Keep long-lived values in a slot registered with `js_root`, or
  reachable from a rooted value or from a host object's `mark` hook.
- **Host objects** (`js_host_new`) carry a pointer and a `js_class` with `mark` (call
  `js_mark_value` on every jsval the C side keeps, such as event listeners) and
  `finalize` (called when the object is freed, and for every live one at `js_free`).
- **Natives** return 0 with the result in `*ret`, or -1 after throwing
  (`js_throw_error`, `js_throw`). An exception stays pending until the host takes it
  (`js_exception`) or describes it (`js_exception_message`: `"file:line: TypeError: ..."`).
- **Jobs.** `js_eval` does not run Promise jobs. Call `js_run_jobs` after each task (a
  script, an event handler, a timer). Rejections that nobody handled by then are printed
  at level 2 as `Uncaught (in promise) ...`.
- **Output.** `console.log` and friends go through `js_set_print` (levels 0, 1, 2).
- **Runaway scripts.** `js_set_interrupt` installs a callback that runs about every
  65,536 iterations; it can make a cheap system call so that the kernel can schedule
  other processes, or return nonzero to throw `Error: interrupted` into the script.
  Returning 1, a `try`/`catch` can catch it; returning 2, it cannot: the exception
  unwinds past every `catch` and `finally` to the host, and `js_exception` clears the
  stop. The web engine uses 2 to end a runaway page script (`libweb/script.c`).
  The hook is reached often enough to keep its promise whatever the script does:
  - steps taken in nested runs (a native's callbacks, such as `forEach` or a `sort`
    comparator, each start a run with a fresh slice) are added to the run that called
    them, so `for (;;) a.forEach(f)` reaches the hook as a plain loop does;
  - a host function that did a lot of work says so with `js_charge(rt, steps)` (the web
    engine charges per node walked, per 8 bytes of a long string, and by time for a
    forced layout);
  - long loops inside the built-ins (`fill`, `join`, `indexOf`, `map`, `reduce`, `sort`,
    `slice`, `splice`, global `replace` and `match` ...) ask the hook about every 65,536
    rounds (`native_poll`), so `new Array(1e9).fill(0)` can be stopped.
- **After a collection.** `js_set_gc_hook` runs a callback at the end of every
  collection, after all its finalizers. It must not run JavaScript or make values. The
  web engine uses it to free detached DOM subtrees once, instead of once per
  finalized wrapper.
- **Memory.** `js_set_heap_limit(rt, bytes)` watches the heap: the collector runs when
  the heap reaches the limit and, if more is still alive, the interrupt hook is called
  at the next loop iteration or call. The engine never refuses memory itself, except
  for single objects past its fixed limits: strings over 2^28 - 16 units and arrays
  whose dense part would pass 2^26 elements throw `RangeError`. Other allocation
  failures end the program (`libjs: out of memory`).

## 4. Language and library

ES2015 to ES2020 with some later additions: `let`/`const` with TDZ, arrow functions,
classes (fields, private `#names`, static blocks, getters and setters, `super`),
destructuring, default and rest parameters, spread, template literals and tagged
templates, `for...of`, symbols, generators, `async`/`await`, async generators and
`for await`, optional chaining, `??`, `**`, logical assignment, labels, getters and
setters in literals, automatic semicolon insertion, sloppy-mode globals and Annex B block
functions (`"use strict"` gives strict semantics). Built-ins: Object, Function, Array
(with `toSorted`, `toReversed`, `with`, `findLast`, `flat`...), String, Number, Boolean,
Symbol, Math, JSON, Date (UTC is local time, as in the C library), RegExp (own
backtracking engine: classes, groups, named groups, backreferences, lookahead and
lookbehind, lazy quantifiers, flags `gimsuy`), Map, Set, WeakMap, WeakSet, Promise (with
`all`, `allSettled`, `race`, `any`, `finally`), Reflect, Error types with `cause` and a
`stack` text, `globalThis`, `parseInt`, `parseFloat`, URI functions, `queueMicrotask`,
`console`, `performance.now()`.

Number formatting is exact: shortest round-trip output (Burger and Dybvig on big
integers), `toFixed`/`toPrecision`/`toExponential` by exact digit generation, and a
correctly rounded decimal parser.

## 5. Not done, or different

- Direct `eval` runs in the global scope (as indirect `eval`); `with` is refused; modules
  (`import`, `export`) are refused.
- Missing: Proxy, typed arrays, ArrayBuffer, DataView, BigInt, Intl, WeakRef,
  FinalizationRegistry, SharedArrayBuffer, Atomics, `RegExp` flags `d` (accepted,
  ignored) and `v`.
- WeakMap and WeakSet hold their keys strongly.
- A `for...of` loop left by an exception does not call the iterator's `return()`
  (`break` and `return` do).
- In sloppy mode a primitive `this` is not boxed into an object.
- With default parameter values, a `var` in the body that has a parameter's name shares
  the parameter's binding (the specification makes it a separate one).
- `String.prototype.normalize` returns the string unchanged; case mapping covers ASCII,
  Latin-1, Latin Extended-A, Greek and Cyrillic; `localeCompare` compares code units.
- `String.prototype.replace` and `match` with a regular expression use the built-in
  `exec` even when a script replaced `RegExp.prototype.exec`.
- Searching a sparse array (`indexOf`, `includes`, `lastIndexOf` on `a = []; a[4e9] = 1`)
  visits every index up to the length, not only the ones that exist: on a huge length
  it runs until the host stops it.

## 6. Tests

| Suite | Command | Result (2026-12-01) |
|---|---|---|
| language and library, in UC.OS | `make B=B PROGS="jstest js sh"`, then `node tools/run.mjs --build=B --init=/bin/jstest --args="--api /usr/share/tests/js"` | `jstest: 1312 passed, 0 failed` |
| the same, natively with ASan and UBSan | `cc -g -fsanitize=address,undefined,float-cast-overflow -DJS_MALLOC_DEBUG -Ilibjs libjs/*.c bin/jstest/*.c -lm -o jstest && ./jstest --api rootfs/usr/share/tests/js` | 1312 passed, 0 failed |
| collector stress | the native line plus `-DJS_GC_STRESS` (collects every 16 KiB of allocation) | every file passes (19-gc.js skipped: too slow under stress) |

The test files are `rootfs/usr/share/tests/js/*.js` (one area per file; `check`, `eq`,
`throws`, `asyncTest`); `--api` adds the C interface tests in `bin/jstest/api.c`.
`-DJS_MALLOC_DEBUG` sends every block to `malloc` so that AddressSanitizer sees
use-after-free; `-DJS_DUMP` prints the bytecode of every compiled function.

## 7. Speed

`js /usr/share/tests/js-bench/bench.js 5`: best of 5 rounds (first round in brackets),
milliseconds.

| Benchmark | UC.OS, Node | native (`clang -O2`, same laptop) |
|---|---|---|
| `fib(25)` recursive | 32.4 (46.0) | 11.1 |
| loop of 10 million additions | 773 (775) | 109 |
| string building, 100,000 appends | 47.8 (57.3) | 38.0 |
| sort of 100,000 numbers with a comparator | 158 (179) | 78.7 |
| property access, 10 million iterations of three reads | 1,951 (1,966) | 286 |
| method calls, 1 million | 170 (172) | 37.8 |
| array index, 10 million reads | 1,000 (1,002) | 154 |
| object literals, 1 million | 183 (187) | 65.5 |
| closures created and called, 1 million | 318 (328) | 154 |

What limits the UC.OS figures: a bytecode dispatch costs about 13.5 ns in UC.OS under Node
on this laptop even for a two-instruction C interpreter (`switch` dispatch; a tail-call
threaded version was slower, 771 ms against 520 ms on a five-instruction loop), against
about 3 ns natively. Natively, libjs runs that loop as fast as a minimal interpreter
(141 ms against 147 ms). So the lever left is fewer, larger instructions. Not measured:
Chromium, Firefox.
