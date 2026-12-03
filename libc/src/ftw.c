// SPDX-License-Identifier: GPL-2.0-or-later
/* ftw(3) and nftw(3): walk a tree, calling a function for each name. One path buffer is
 * shared by the whole walk; each level appends its name and takes it off again. The
 * descriptor limit `fds` is honoured by never holding more than that many directories
 * open at once: a level deeper than that reads its directory into memory first. With
 * FTW_CHDIR the walk enters each directory (and comes back through a saved descriptor),
 * so the function runs in the directory that holds the name it is given. */
#include <ftw.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define FTW_PATH 4096
struct walk {
  int (*fn)(const char *, const struct stat *, int, struct FTW *);
  int flags, fds;
  char *path;
  unsigned long long dev;
};
static int visit(struct walk *w, size_t len, int base, int level) {
  struct stat st;
  int phys = w->flags & FTW_PHYS, type;
  struct FTW f = {base, level};
  int chd = w->flags & FTW_CHDIR;
  const char *nm0 = chd && level > 0 ? w->path + base : w->path; /* with FTW_CHDIR the parent is the current directory */
  int r = phys ? lstat(nm0, &st) : stat(nm0, &st);
  if (r != 0) {
    if (!phys && errno == ENOENT && lstat(nm0, &st) == 0 && S_ISLNK(st.st_mode)) type = FTW_SLN;
    else if (level == 0) return -1; /* POSIX: the starting path must exist (errno from stat) */
    else return w->fn(w->path, &st, FTW_NS, &f);
  } else if (S_ISLNK(st.st_mode)) type = FTW_SL;
  else if (S_ISDIR(st.st_mode)) type = FTW_D;
  else type = FTW_F;
  if (level == 0) w->dev = st.st_dev;
  else if ((w->flags & FTW_MOUNT) && st.st_dev != w->dev) return 0;
  if (type != FTW_D) return w->fn(w->path, &st, type, &f);
  DIR *d = opendir(nm0);
  if (!d) return w->fn(w->path, &st, FTW_DNR, &f);
  if (!(w->flags & FTW_DEPTH) && (r = w->fn(w->path, &st, FTW_D, &f))) { closedir(d); return r; }
  int back = -1;
  if (chd) {
    back = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (back < 0 || fchdir(dirfd(d)) < 0) { if (back >= 0) close(back); closedir(d); return -1; }
  }
  /* deeper than the descriptor budget: read the names now and close the directory */
  char **names = 0;
  size_t nn = 0, cap = 0;
  int buffered = level + 1 >= w->fds;
  struct dirent *e;
  r = 0;
  while (!r && (e = readdir(d))) {
    const char *nm = e->d_name;
    if (nm[0] == '.' && (!nm[1] || (nm[1] == '.' && !nm[2]))) continue;
    if (buffered) {
      if (nn == cap) {
        cap = cap ? cap * 2 : 16;
        char **v = realloc(names, cap * sizeof *v);
        if (!v) { r = -1; break; }
        names = v;
      }
      if (!(names[nn] = strdup(nm))) { r = -1; break; }
      nn++;
      continue;
    }
    size_t l = strlen(nm);
    if (len + 1 + l >= FTW_PATH) { errno = ENAMETOOLONG; r = -1; break; }
    w->path[len] = '/';
    memcpy(w->path + len + 1, nm, l + 1);
    r = visit(w, len + 1 + l, (int)len + 1, level + 1);
    w->path[len] = 0;
  }
  closedir(d);
  for (size_t i = 0; i < nn; i++) {
    if (!r) {
      size_t l = strlen(names[i]);
      if (len + 1 + l >= FTW_PATH) { errno = ENAMETOOLONG; r = -1; }
      else {
        w->path[len] = '/';
        memcpy(w->path + len + 1, names[i], l + 1);
        r = visit(w, len + 1 + l, (int)len + 1, level + 1);
        w->path[len] = 0;
      }
    }
    free(names[i]);
  }
  free(names);
  if (back >= 0) { if (fchdir(back) < 0 && !r) r = -1; close(back); }
  if (!r && (w->flags & FTW_DEPTH)) r = w->fn(w->path, &st, FTW_DP, &f);
  return r;
}
int nftw(const char *path, int (*fn)(const char *, const struct stat *, int, struct FTW *), int fds, int flags) {
  if (fds < 1) fds = 1;
  size_t len = strlen(path);
  if (len >= FTW_PATH) { errno = ENAMETOOLONG; return -1; }
  struct walk w = {fn, flags, fds, malloc(FTW_PATH), 0};
  if (!w.path) return -1;
  memcpy(w.path, path, len + 1);
  while (len > 1 && w.path[len - 1] == '/') w.path[--len] = 0; /* "dir/" is "dir" */
  const char *slash = strrchr(w.path, '/');
  int base = slash && slash[1] ? (int)(slash - w.path) + 1 : 0;
  int r = visit(&w, len, base, 0);
  free(w.path);
  return r;
}
static int (*ftw_fn)(const char *, const struct stat *, int);
static int ftw_shim(const char *p, const struct stat *st, int type, struct FTW *f) {
  (void)f;
  if (type == FTW_SLN) type = FTW_F; /* ftw follows links and has no FTW_SLN of its own */
  return ftw_fn(p, st, type);
}
int ftw(const char *path, int (*fn)(const char *, const struct stat *, int), int fds) {
  int (*saved)(const char *, const struct stat *, int) = ftw_fn;
  ftw_fn = fn;
  int r = nftw(path, ftw_shim, fds, 0);
  ftw_fn = saved;
  return r;
}
