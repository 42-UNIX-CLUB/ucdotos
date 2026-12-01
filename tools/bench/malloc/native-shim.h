// SPDX-License-Identifier: GPL-2.0-or-later
/* For tools/bench/malloc/stress.c: a stand-in for memory.grow over a static arena. */
#include <stdlib.h>
static unsigned char *arena_base; static unsigned arena_pages;
static unsigned fake_grow(unsigned pages) {
  if (!arena_base) { arena_base = aligned_alloc(65536, 1u << 30); arena_pages = 1; }
  if (arena_pages + pages > 16384) return (unsigned)-1;
  unsigned old = arena_pages; arena_pages += pages; return old;
}
