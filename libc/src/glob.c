// SPDX-License-Identifier: GPL-2.0-or-later
/* glob(3): expand a pattern into the path names that match it, one directory level at a
 * time with fnmatch. Levels without a wildcard are taken as they are (only checked to
 * exist at the end), so a pattern like /usr/share/X.txt with a wildcard for X reads one
 * directory, not three. */
#include <glob.h>
#include <fnmatch.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct gctx { glob_t *g; int flags; int (*errfn)(const char *, int); size_t cap; int err; };
static int has_magic(const char *s, size_t n, int noesc) {
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '\\' && !noesc && i + 1 < n) { i++; continue; }
    if (s[i] == '*' || s[i] == '?' || s[i] == '[') return 1;
  }
  return 0;
}
static int add(struct gctx *c, const char *path, int mark) {
  glob_t *g = c->g;
  size_t need = g->gl_offs + g->gl_pathc + 2;
  if (need > c->cap) {
    size_t cap = c->cap ? c->cap * 2 : 16;
    while (cap < need) cap *= 2;
    char **v = realloc(g->gl_pathv, cap * sizeof *v);
    if (!v) return GLOB_NOSPACE;
    for (size_t i = c->cap; i < cap; i++) v[i] = 0;
    g->gl_pathv = v;
    c->cap = cap;
  }
  size_t n = strlen(path);
  char *s = malloc(n + 2);
  if (!s) return GLOB_NOSPACE;
  memcpy(s, path, n + 1);
  if (mark) { s[n] = '/'; s[n + 1] = 0; }
  g->gl_pathv[g->gl_offs + g->gl_pathc++] = s;
  g->gl_pathv[g->gl_offs + g->gl_pathc] = 0;
  return 0;
}
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
/* remove backslash escapes from a level without wildcards */
static void unescape(char *d, const char *s, size_t n, int noesc) {
  size_t k = 0;
  for (size_t i = 0; i < n; i++) { if (s[i] == '\\' && !noesc && i + 1 < n) i++; d[k++] = s[i]; }
  d[k] = 0;
}
/* base: what has been matched so far (with its trailing slash, or empty); rest: the pattern left */
static int expand(struct gctx *c, char *base, size_t blen, const char *rest) {
  while (*rest == '/') { if (blen + 1 >= 4096) return 0; base[blen++] = '/'; base[blen] = 0; rest++; }
  if (!*rest) { /* the whole pattern matched: it exists (checked by the caller's lstat) */
    struct stat st;
    if (lstat(base, &st) != 0) return 0;
    return add(c, base, (c->flags & GLOB_MARK) && is_dir(base));
  }
  const char *end = strchr(rest, '/');
  size_t n = end ? (size_t)(end - rest) : strlen(rest);
  int noesc = c->flags & GLOB_NOESCAPE;
  if (!has_magic(rest, n, noesc)) {
    if (blen + n + 1 >= 4096) return 0;
    unescape(base + blen, rest, n, noesc);
    return expand(c, base, strlen(base), rest + n);
  }
  char pat[256];
  if (n >= sizeof pat) return 0;
  memcpy(pat, rest, n);
  pat[n] = 0;
  DIR *d = opendir(blen ? base : ".");
  if (!d) {
    int e = errno;
    if (e == ENOTDIR || e == ENOENT) return 0;
    if ((c->errfn && c->errfn(blen ? base : ".", e)) || (c->flags & GLOB_ERR)) return GLOB_ABORTED;
    return 0;
  }
  int fl = (noesc ? FNM_NOESCAPE : 0) | ((c->flags & GLOB_PERIOD) ? 0 : FNM_PERIOD);
  struct dirent *e;
  int r = 0;
  while (!r && (e = readdir(d))) {
    const char *nm = e->d_name;
    if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2])) && pat[0] != '.') continue; /* . and .. only when asked for */
    if (fnmatch(pat, nm, fl)) continue;
    size_t l = strlen(nm);
    if (blen + l + 1 >= 4096) continue;
    memcpy(base + blen, nm, l + 1);
    if (end) { if (is_dir(base)) r = expand(c, base, blen + l, end); }
    else r = add(c, base, (c->flags & GLOB_MARK) && is_dir(base));
    base[blen] = 0;
  }
  closedir(d);
  return r;
}
static int cmp(const void *a, const void *b) { return strcoll(*(char *const *)a, *(char *const *)b); }
int glob(const char *pattern, int flags, int (*errfn)(const char *, int), glob_t *g) {
  struct gctx c = {g, flags, errfn, 0, 0};
  if (!(flags & GLOB_APPEND)) {
    g->gl_pathc = 0;
    g->gl_pathv = 0;
    if (!(flags & GLOB_DOOFFS)) g->gl_offs = 0;
  } else {
    c.cap = g->gl_pathv ? g->gl_offs + g->gl_pathc + 1 : 0;
  }
  if (!g->gl_pathv) { /* the offset slots, empty */
    size_t cap = g->gl_offs + 16;
    if (!(g->gl_pathv = calloc(cap, sizeof(char *)))) return GLOB_NOSPACE;
    c.cap = cap;
  }
  size_t first = g->gl_pathc;
  char *base = malloc(4096);
  if (!base) return GLOB_NOSPACE;
  base[0] = 0;
  int r = expand(&c, base, 0, pattern);
  free(base);
  if (r) return r;
  if (g->gl_pathc == first) {
    if (!(flags & GLOB_NOCHECK)) return GLOB_NOMATCH;
    if ((r = add(&c, pattern, 0))) return r;
  }
  if (!(flags & GLOB_NOSORT)) qsort(g->gl_pathv + g->gl_offs + first, g->gl_pathc - first, sizeof(char *), cmp);
  return 0;
}
void globfree(glob_t *g) {
  if (!g->gl_pathv) return;
  for (size_t i = 0; i < g->gl_pathc; i++) free(g->gl_pathv[g->gl_offs + i]);
  free(g->gl_pathv);
  g->gl_pathv = 0;
  g->gl_pathc = 0;
}
