// SPDX-License-Identifier: GPL-2.0-or-later
/* Extended attributes, and file handles (name_to_handle_at, open_by_handle_at).
 *
 * Attributes live beside the inode, not in it: a small hash keyed by the inode pointer,
 * so an inode without attributes costs nothing and struct inode does not grow.
 * inode_free calls lnx_inode_free (kernel/lnxfd.c), which calls xattr_forget, only while
 * some inode has attributes (lnx_ninodes). The rules are tmpfs's: user.* on regular files
 * and directories with the file's permissions, trusted.* and setting security.* for root,
 * system.* (ACLs) not supported, at most 128 KiB of user.* attributes per inode.
 * Attributes are kept in memory only: the persistent store (kernel/store.c) does not save
 * them yet (docs/syscalls/linux-only.md, open question). */
#include "kernel.h"

#define XHASH 64
#define XUSER_MAX (128 * 1024)      /* tmpfs's limit for user.* per inode */
#define XINODE_MAX (128 * 1024)     /* every namespace together, per inode */
#define XTOTAL_MAX (4 * 1024 * 1024) /* names and values in the whole machine: kernel memory never shrinks */
struct xattr { struct xattr *next; u32 nlen, vlen; char data[]; }; /* name, NUL, value */
struct xnode { struct xnode *next; struct inode *ino; struct xattr *attrs; u32 user_bytes, bytes; };
static struct xnode *xhash[XHASH];
static u32 xtotal; /* bytes of names and values in the machine */
extern u32 lnx_ninodes;
long fs_at_find(int dirfd, u32 upath, int follow, int atflags, char *path, struct nameidata *nd);
long fs_open_inode(struct inode *i, int flags);
static u32 hptr(const void *p) { u32 x = (u32)(usize)p; x ^= x >> 9; x *= 0x9e3779b1u; return (x >> 16) & (XHASH - 1); }

static struct xnode *xnode_of(struct inode *i, int make) {
  struct xnode **pp = &xhash[hptr(i)];
  for (struct xnode *n = *pp; n; n = n->next) if (n->ino == i) return n;
  if (!make) return NULL;
  struct xnode *n = kzalloc(sizeof *n);
  if (!n) return NULL;
  n->ino = i; n->next = *pp; *pp = n;
  lnx_ninodes++;
  return n;
}
void xattr_forget(struct inode *i) {
  for (struct xnode **pp = &xhash[hptr(i)]; *pp; pp = &(*pp)->next) {
    struct xnode *n = *pp;
    if (n->ino != i) continue;
    *pp = n->next;
    while (n->attrs) { struct xattr *a = n->attrs; n->attrs = a->next; kfree(a); }
    xtotal -= n->bytes;
    kfree(n);
    lnx_ninodes--;
    return;
  }
}

enum { NS_USER, NS_TRUSTED, NS_SECURITY };
static int ns_of(const char *name) {
  if (!strncmp(name, "user.", 5)) return name[5] ? NS_USER : -EINVAL; /* nothing after the prefix: EINVAL, as Linux */
  if (!strncmp(name, "trusted.", 8)) return name[8] ? NS_TRUSTED : -EINVAL;
  if (!strncmp(name, "security.", 9)) return name[9] ? NS_SECURITY : -EINVAL;
  return -EOPNOTSUPP; /* system.* (POSIX ACLs) and anything else */
}
static int is_root(void) { return vfs_enforce < 2 || fscred[cur->pid].fsuid == 0; }
/* may the caller read (write = 0) or change (write = 1) attribute name on i? */
static int may(struct inode *i, const char *name, int write) {
  int ns = ns_of(name);
  if (ns < 0) return ns;
  if (ns == NS_TRUSTED) return is_root() ? 0 : write ? -EPERM : -ENODATA; /* Linux's xattr_permission */
  if (ns == NS_SECURITY) return !write || is_root() ? 0 : -EPERM;
  /* user.*: regular files and directories only, with the file's own permissions; in a
   * sticky directory only the owner may change them, as Linux */
  if (!S_ISREG(i->mode) && !S_ISDIR(i->mode)) return write ? -EPERM : -ENODATA;
  if (i->kind) return write ? -EPERM : -ENODATA; /* /proc */
  if (write && S_ISDIR(i->mode) && (i->mode & S_ISVTX) && !is_root() && fscred[cur->pid].fsuid != i->uid) return -EPERM;
  return vfs_may(i, write ? 2 : 4);
}
static struct xattr *find(struct xnode *n, const char *name, u32 nlen, struct xattr ***at) {
  if (!n) return NULL;
  for (struct xattr **pp = &n->attrs; *pp; pp = &(*pp)->next)
    if ((*pp)->nlen == nlen && !memcmp((*pp)->data, name, nlen)) { if (at) *at = pp; return *pp; }
  return NULL;
}
static long get_name(char *name, u32 uname) {
  long n = str_from_user(name, uname, XATTR_NAME_MAX + 1);
  if (n == -ENAMETOOLONG) return -ERANGE;
  if (n < 0) return n;
  if (!n) return -ERANGE;
  return n;
}

static long do_set(struct inode *i, u32 uname, u32 uval, u32 size, int flags) {
  char name[XATTR_NAME_MAX + 1];
  long nlen = get_name(name, uname);
  if (nlen < 0) return nlen;
  if (flags & ~(XATTR_CREATE | XATTR_REPLACE)) return -EINVAL;
  if (size > XATTR_SIZE_MAX) return -E2BIG;
  int e = may(i, name, 1);
  if (e) return e;
  struct xnode *n = xnode_of(i, 0);
  struct xattr **at = NULL, *old = find(n, name, (u32)nlen, &at);
  if (old && (flags & XATTR_CREATE)) return -EEXIST;
  if (!old && (flags & XATTR_REPLACE)) return -ENODATA;
  int user = ns_of(name) == NS_USER;
  u32 cost = (u32)nlen + size, was = old ? old->nlen + old->vlen : 0;
  if (user && (n ? n->user_bytes : 0) - was + cost > XUSER_MAX) return -ENOSPC;
  if ((n ? n->bytes : 0) - was + cost > XINODE_MAX || xtotal - was + cost > XTOTAL_MAX) return -ENOSPC;
  struct xattr *a = kmalloc(sizeof *a + (u32)nlen + 1 + size);
  if (!a) return -ENOMEM;
  a->nlen = (u32)nlen; a->vlen = size;
  memcpy(a->data, name, (u32)nlen + 1);
  if (size && copy_from_user(a->data + nlen + 1, uval, size)) { kfree(a); return -EFAULT; }
  if (!n && !(n = xnode_of(i, 1))) { kfree(a); return -ENOMEM; }
  if (old) { /* replace in place, so the listing order stays */
    find(n, name, (u32)nlen, &at);
    a->next = old->next; *at = a;
    if (user) n->user_bytes -= was;
    n->bytes -= was; xtotal -= was;
    kfree(old);
  } else { a->next = n->attrs; n->attrs = a; }
  if (user) n->user_bytes += cost;
  n->bytes += cost; xtotal += cost;
  i->ctime = vfs_now();
  vfs_changed(i);
  if (fsn_nwatch) fsnotify(NULL, i, IN_ATTRIB, NULL, 0, 0);
  return 0;
}
static long do_get(struct inode *i, u32 uname, u32 uval, u32 size) {
  char name[XATTR_NAME_MAX + 1];
  long nlen = get_name(name, uname);
  if (nlen < 0) return nlen;
  int e = may(i, name, 0);
  if (e) return e;
  struct xattr *a = find(xnode_of(i, 0), name, (u32)nlen, NULL);
  if (!a) return -ENODATA;
  if (!size) return a->vlen;
  if (size < a->vlen) return -ERANGE;
  return copy_to_user(uval, a->data + a->nlen + 1, a->vlen) ? -EFAULT : (long)a->vlen;
}
static long do_list(struct inode *i, u32 ubuf, u32 size) {
  struct xnode *n = xnode_of(i, 0);
  u32 total = 0;
  int root = is_root();
  for (int pass = 0; pass < 2; pass++) { /* pass 0 measures, pass 1 copies */
    u32 at = 0;
    for (struct xattr *a = n ? n->attrs : NULL; a; a = a->next) {
      if (ns_of(a->data) == NS_TRUSTED && !root) continue; /* trusted.* is listed only for root */
      if (pass && copy_to_user(ubuf + at, a->data, a->nlen + 1)) return -EFAULT;
      at += a->nlen + 1;
    }
    total = at;
    if (!size) return total;
    if (size < total) return -ERANGE;
    if (!total) return 0;
  }
  return total;
}
static long do_remove(struct inode *i, u32 uname) {
  char name[XATTR_NAME_MAX + 1];
  long nlen = get_name(name, uname);
  if (nlen < 0) return nlen;
  int e = may(i, name, 1);
  if (e) return e;
  struct xnode *n = xnode_of(i, 0);
  struct xattr **at = NULL, *a = find(n, name, (u32)nlen, &at);
  if (!a) return -ENODATA;
  *at = a->next;
  if (ns_of(name) == NS_USER) n->user_bytes -= a->nlen + a->vlen;
  n->bytes -= a->nlen + a->vlen; xtotal -= a->nlen + a->vlen;
  kfree(a);
  if (!n->attrs) xattr_forget(i);
  i->ctime = vfs_now();
  vfs_changed(i);
  if (fsn_nwatch) fsnotify(NULL, i, IN_ATTRIB, NULL, 0, 0);
  return 0;
}

/* the inode a path names (follow: symbolic links in the last component) or a descriptor */
static long path_inode(u32 upath, int follow, struct inode **out) {
  char path[VFS_PATH_MAX];
  struct nameidata nd;
  long e = fs_at_find(AT_FDCWD, upath, follow, 0, path, &nd);
  if (e) return e;
  if (!nd.ino) return -ENOTSUP; /* /proc/N/fd/M of a pipe or a socket */
  *out = nd.ino;
  return 0;
}
static long fd_inode(int fd, struct inode **out) {
  struct file *f = fd_get(fd);
  if (!f || (f->flags & O_PATH)) return -EBADF;
  if (!f->ino) return -ENOTSUP; /* pipes, sockets and the anonymous descriptors keep no attributes here */
  *out = f->ino;
  return 0;
}
long xattr_syscall(long nr, long a, long b, long c, long d, long e) {
  struct inode *i;
  long err;
  switch (nr) {
  case SYS_setxattr: case SYS_lsetxattr:
    if ((err = path_inode(a, nr == SYS_setxattr, &i))) return err;
    return do_set(i, b, c, d, e);
  case SYS_fsetxattr: if ((err = fd_inode(a, &i))) return err; return do_set(i, b, c, d, e);
  case SYS_getxattr: case SYS_lgetxattr:
    if ((err = path_inode(a, nr == SYS_getxattr, &i))) return err;
    return do_get(i, b, c, d);
  case SYS_fgetxattr: if ((err = fd_inode(a, &i))) return err; return do_get(i, b, c, d);
  case SYS_listxattr: case SYS_llistxattr:
    if ((err = path_inode(a, nr == SYS_listxattr, &i))) return err;
    return do_list(i, b, c);
  case SYS_flistxattr: if ((err = fd_inode(a, &i))) return err; return do_list(i, b, c);
  case SYS_removexattr: case SYS_lremovexattr:
    if ((err = path_inode(a, nr == SYS_removexattr, &i))) return err;
    return do_remove(i, b);
  case SYS_fremovexattr: if ((err = fd_inode(a, &i))) return err; return do_remove(i, b);
  }
  return -ENOSYS;
}

/* ---- file handles. A handle is the inode number, which is never reused while the
 * machine runs (vfs.c counts up), and a number drawn once per boot: inode numbers start
 * again after a reload (the persistent store rebuilds the tree), so a handle kept across
 * one gives ESTALE instead of opening another file. Opening by handle looks the number up
 * by walking the tree: a rare call (root only), O(files). ---- */
#define FILEID_INO32_GEN 1
static u32 boot_id(void) { static u32 id; while (!id) id = host_random(); return id; }
long sys_name_to_handle_at(int dirfd, u32 upath, u32 uhandle, u32 umount, int flags) {
  if (flags & ~(AT_SYMLINK_FOLLOW | AT_EMPTY_PATH | AT_HANDLE_FID)) return -EINVAL;
  u32 hbytes;
  if (copy_from_user(&hbytes, uhandle, 4)) return -EFAULT;
  if (hbytes > MAX_HANDLE_SZ) return -EINVAL;
  char path[VFS_PATH_MAX];
  struct nameidata nd;
  long e = fs_at_find(dirfd, upath, !!(flags & AT_SYMLINK_FOLLOW), flags & AT_EMPTY_PATH, path, &nd);
  if (e) return e;
  struct inode *i = nd.ino;
  if (!i) return -EOPNOTSUPP; /* pipes and sockets */
  if (i->kind) return -EOPNOTSUPP; /* /proc, as Linux */
  if (hbytes < 8) {
    u32 need = 8;
    if (copy_to_user(uhandle, &need, 4)) return -EFAULT;
    return -EOVERFLOW;
  }
  struct { u32 bytes; s32 type; u32 ino, gen; } h = {8, FILEID_INO32_GEN, i->ino, boot_id()};
  int mnt = 1; /* the one file system (st_dev 1) */
  if (copy_to_user(uhandle, &h, sizeof h) || copy_to_user(umount, &mnt, sizeof mnt)) return -EFAULT;
  return 0;
}
static struct inode *by_ino(struct inode *dir, u32 ino, int depth) {
  if (dir->ino == ino) return dir;
  if (!dir->dir || depth > 256) return NULL;
  for (struct dentry *d = dir->dir->first; d; d = d->next) {
    struct inode *c = d->ino;
    if (!c || c->kind) continue;
    if (c->ino == ino) return c;
    if (S_ISDIR(c->mode)) { struct inode *r = by_ino(c, ino, depth + 1); if (r) return r; }
  }
  return NULL;
}
long sys_open_by_handle_at(int mountfd, u32 uhandle, int flags) {
  if (!is_root()) return -EPERM; /* CAP_DAC_READ_SEARCH */
  struct file *mf = mountfd == AT_FDCWD ? NULL : fd_get(mountfd);
  if (mountfd != AT_FDCWD && !mf) return -EBADF;
  struct { u32 bytes; s32 type; u32 ino, gen; } h;
  if (copy_from_user(&h, uhandle, 8)) return -EFAULT;
  if (h.bytes > MAX_HANDLE_SZ || !h.bytes) return -EINVAL;
  if (h.type != FILEID_INO32_GEN || h.bytes != 8) return -ESTALE;
  if (copy_from_user(&h.ino, uhandle + 8, 8)) return -EFAULT;
  if (h.gen != boot_id()) return -ESTALE; /* made before a reload */
  struct inode *i = by_ino(vfs_root, h.ino, 0);
  if (!i) return -ESTALE; /* removed, or never existed */
  return fs_open_inode(i, flags);
}
