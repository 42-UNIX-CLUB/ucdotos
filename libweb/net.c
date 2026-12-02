// SPDX-License-Identifier: GPL-2.0-or-later
/* Bytes in: files, data: URLs, and HTTP/1.1 through the router.
 *
 * HTTP goes out as an ordinary TCP connection to port 80; routerd carries
 * it (docs/NETWORKING.md). In a browser tab the host sends a port-80
 * request out as https with fetch(), so an https:// URL is fetched the same
 * way, on port 80. Under Node the request stays plain HTTP. UC.OS has no TLS
 * of its own, so a site that only answers on https cannot be reached there. */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include "web.h"

#define MAX_BODY (32 << 20)
#define TIMEOUT_MS 20000

/* ---------------------------------------------------------------------- URL */
int url_split(const char *url, char *scheme, int ns, char *host, int nh, int *port, const char **path) {
  const char *p = url, *c = strchr(url, ':');
  scheme[0] = host[0] = 0; *port = 0; *path = url;
  if (!c) return -1;
  for (const char *q = url; q < c; q++) if (!((*q | 32) >= 'a' && (*q | 32) <= 'z') && !(q > url && (*q == '+' || *q == '-' || *q == '.' || (*q >= '0' && *q <= '9')))) return -1;
  int n = (int)(c - url);
  if (n >= ns) n = ns - 1;
  for (int i = 0; i < n; i++) scheme[i] = (char)(url[i] | 32);
  scheme[n] = 0;
  p = c + 1;
  if (p[0] == '/' && p[1] == '/') {
    p += 2;
    const char *h = p;
    while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    const char *at = NULL;
    for (const char *q = h; q < p; q++) if (*q == '@') at = q;
    if (at) h = at + 1;
    const char *colon = NULL;
    for (const char *q = h; q < p; q++) if (*q == ':') colon = q;
    const char *he = colon ? colon : p;
    int hl = (int)(he - h);
    if (hl >= nh) hl = nh - 1;
    for (int i = 0; i < hl; i++) host[i] = (char)(h[i] >= 'A' && h[i] <= 'Z' ? h[i] + 32 : h[i]);
    host[hl] = 0;
    if (colon) *port = atoi(colon + 1);
  }
  *path = p;
  return 0;
}

/* Remove "." and ".." segments (RFC 3986 section 5.2.4). */
static void remove_dots(wbuf *out, const char *path, int n) {
  wbuf o = {0};
  int i = 0;
  while (i < n) {
    if (n - i >= 3 && !strncmp(path + i, "../", 3)) { i += 3; continue; }
    if (n - i >= 2 && !strncmp(path + i, "./", 2)) { i += 2; continue; }
    if (n - i >= 3 && !strncmp(path + i, "/./", 3)) { i += 2; continue; }
    if (n - i == 2 && !strncmp(path + i, "/.", 2)) { wbuf_putc(&o, '/'); i += 2; continue; }
    if ((n - i >= 4 && !strncmp(path + i, "/../", 4)) || (n - i == 3 && !strncmp(path + i, "/..", 3))) {
      i += 3;
      if (i < n && path[i] == '/') i++;
      while (o.len && o.p[o.len - 1] != '/') o.len--;
      if (o.len) o.len--;
      wbuf_putc(&o, '/');
      continue;
    }
    if ((n - i == 1 && path[i] == '.') || (n - i == 2 && !strncmp(path + i, "..", 2))) break;
    int s = i;
    if (path[i] == '/') i++;
    while (i < n && path[i] != '/') i++;
    wbuf_put(&o, path + s, i - s);
  }
  wbuf_put(out, o.p, o.len);
  wbuf_free(&o);
}
char *url_resolve(const char *base, const char *rel) {
  while (*rel == ' ' || *rel == '\t' || *rel == '\n') rel++;
  int rl = (int)strlen(rel);
  while (rl && (rel[rl - 1] == ' ' || rel[rl - 1] == '\t' || rel[rl - 1] == '\n')) rl--;
  char scheme[16], host[256]; int port; const char *path;
  /* absolute already? */
  const char *c = memchr(rel, ':', (size_t)rl);
  if (c) {
    int ok = c > rel;
    for (const char *q = rel; q < c && ok; q++) ok = ((*q | 32) >= 'a' && (*q | 32) <= 'z') || (q > rel && (*q == '+' || *q == '-' || *q == '.' || (*q >= '0' && *q <= '9')));
    if (ok) return wstrndup(rel, rl);
  }
  if (!base || !*base) {
    if (rl && rel[0] == '/') { wbuf o = {0}; wbuf_puts(&o, "file://"); remove_dots(&o, rel, rl); return wbuf_take(&o); }
    return wstrndup(rel, rl);
  }
  url_split(base, scheme, sizeof scheme, host, sizeof host, &port, &path);
  int plen = (int)(path - base);           /* scheme://authority */
  wbuf o = {0};
  if (rl >= 2 && rel[0] == '/' && rel[1] == '/') { wbuf_puts(&o, scheme); wbuf_putc(&o, ':'); wbuf_put(&o, rel, rl); return wbuf_take(&o); }
  const char *bq = path; while (*bq && *bq != '?' && *bq != '#') bq++;   /* end of the base path */
  const char *bh = path; while (*bh && *bh != '#') bh++;                 /* end of the base query */
  if (!rl) { wbuf_put(&o, base, (int)(bh - base)); return wbuf_take(&o); }
  if (rel[0] == '#') { wbuf_put(&o, base, (int)(bh - base)); wbuf_put(&o, rel, rl); return wbuf_take(&o); }
  if (rel[0] == '?') { wbuf_put(&o, base, (int)(bq - base)); wbuf_put(&o, rel, rl); return wbuf_take(&o); }
  wbuf_put(&o, base, plen);
  /* split rel into path and the rest */
  int rp = 0; while (rp < rl && rel[rp] != '?' && rel[rp] != '#') rp++;
  wbuf merged = {0};
  if (rel[0] == '/') wbuf_put(&merged, rel, rp);
  else {
    const char *slash = NULL;
    for (const char *q = path; q < bq; q++) if (*q == '/') slash = q;
    if (slash) wbuf_put(&merged, path, (int)(slash - path) + 1);
    else wbuf_putc(&merged, '/');
    wbuf_put(&merged, rel, rp);
  }
  remove_dots(&o, merged.p, merged.len);
  wbuf_free(&merged);
  wbuf_put(&o, rel + rp, rl - rp);
  return wbuf_take(&o);
}

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static char *pct_decode(const char *s, int n, int *outn) {
  wbuf o = {0};
  for (int i = 0; i < n; i++) {
    if (s[i] == '%' && i + 2 < n && hexv((unsigned char)s[i + 1]) >= 0 && hexv((unsigned char)s[i + 2]) >= 0) {
      wbuf_putc(&o, hexv((unsigned char)s[i + 1]) * 16 + hexv((unsigned char)s[i + 2])); i += 2;
    } else wbuf_putc(&o, s[i]);
  }
  *outn = o.len;
  return wbuf_take(&o);
}

/* -------------------------------------------------------------------- files */
static const char *type_for(const char *path) {
  const char *dot = strrchr(path, '.');
  if (!dot) return "text/plain";
  if (wstrieq(dot, ".html") || wstrieq(dot, ".htm") || wstrieq(dot, ".xhtml")) return "text/html";
  if (wstrieq(dot, ".css")) return "text/css";
  if (wstrieq(dot, ".js") || wstrieq(dot, ".mjs")) return "text/javascript";
  if (wstrieq(dot, ".png")) return "image/png";
  if (wstrieq(dot, ".txt") || wstrieq(dot, ".md")) return "text/plain";
  return "application/octet-stream";
}
static int fetch_file(const char *path, wresp *r) {
  int n;
  char *p = pct_decode(path, (int)strlen(path), &n);
  struct stat st;
  if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
    /* a directory: a listing, like a web server's */
    wbuf b = {0};
    int pl = (int)strlen(p);
    const char *slash = pl && p[pl - 1] == '/' ? "" : "/";
    wbuf_printf(&b, "<!DOCTYPE html><title>%s</title><h1>Index of %s</h1><ul><li><a href=\"%s%s..\">..</a></li>", p, p, p, slash);
    DIR *dir = opendir(p);
    struct dirent *de;
    while (dir && (de = readdir(dir))) {
      if (de->d_name[0] == '.') continue;
      wbuf_printf(&b, "<li><a href=\"%s%s%s\">%s</a></li>", p, slash, de->d_name, de->d_name);
    }
    if (dir) closedir(dir);
    wbuf_puts(&b, "</ul>");
    free(p);
    r->status = 200;
    r->content_type = wstrndup("text/html", 9);
    r->body = wbuf_take(&b);
    r->len = (int)strlen(r->body);
    return 0;
  }
  int fd = open(p, O_RDONLY);
  if (fd < 0) {
    r->status = 404;
    r->error = malloc(512);
    snprintf(r->error, 512, "%s: %s", p, strerror(errno));
    free(p);
    return 0;
  }
  wbuf b = {0};
  char buf[16384];
  long k;
  while ((k = read(fd, buf, sizeof buf)) > 0) { wbuf_put(&b, buf, (int)k); if (b.len > MAX_BODY) break; }
  close(fd);
  r->status = 200;
  r->content_type = wstrndup(type_for(p), (int)strlen(type_for(p)));
  r->len = b.len;
  r->body = wbuf_take(&b);
  free(p);
  return 0;
}

/* ---------------------------------------------------------------------- data: */
static int b64v(int c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}
static int fetch_data(const char *url, wresp *r) {
  const char *comma = strchr(url, ',');
  if (!comma) return -1;
  const char *meta = url + 5;
  int b64 = 0;
  int ml = (int)(comma - meta);
  if (ml >= 7 && wstrnieq(comma - 7, ";base64", 7)) { b64 = 1; ml -= 7; }
  int semi = 0; while (semi < ml && meta[semi] != ';') semi++;
  r->content_type = semi ? wstrndup(meta, semi) : wstrndup("text/plain", 10);
  int n;
  char *dec = pct_decode(comma + 1, (int)strlen(comma + 1), &n);
  if (b64) {
    wbuf o = {0};
    unsigned acc = 0; int bits = 0;
    for (int i = 0; i < n; i++) {
      int v = b64v((unsigned char)dec[i]);
      if (v < 0) continue;
      acc = acc << 6 | (unsigned)v; bits += 6;
      if (bits >= 8) { bits -= 8; wbuf_putc(&o, (int)(acc >> bits) & 255); }
    }
    free(dec);
    r->len = o.len; r->body = wbuf_take(&o);
  } else { r->body = dec; r->len = n; }
  r->status = 200;
  return 0;
}

/* --------------------------------------------------------------------- HTTP */
static int connect_to(const char *host, int port, char *err, int en) {
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  char svc[8];
  snprintf(svc, sizeof svc, "%d", port);
  int e = getaddrinfo(host, svc, &hints, &res);
  if (e || !res) { snprintf(err, (size_t)en, "cannot find %s (%s); is the router running? (routerd)", host, gai_strerror(e)); return -1; }
  struct sockaddr_in a = *(struct sockaddr_in *)res->ai_addr;
  freeaddrinfo(res);
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0) { snprintf(err, (size_t)en, "socket: %s", strerror(errno)); return -1; }
  if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) {
    snprintf(err, (size_t)en, "cannot connect to %s:%d: %s", host, port, strerror(errno));
    close(s);
    return -1;
  }
  return s;
}
static int write_all(int s, const char *p, int n) {
  while (n > 0) { long k = write(s, p, (size_t)n); if (k <= 0) return -1; p += k; n -= (int)k; }
  return 0;
}
static const char *header(const char *h, int hl, const char *name) {
  int nl = (int)strlen(name);
  for (const char *p = h; p < h + hl;) {
    const char *e = memchr(p, '\n', (size_t)(h + hl - p));
    if (!e) e = h + hl;
    if (e - p > nl && wstrnieq(p, name, nl) && p[nl] == ':') {
      const char *v = p + nl + 1;
      while (*v == ' ' || *v == '\t') v++;
      return v;
    }
    p = e + 1;
  }
  return NULL;
}
static char *header_dup(const char *h, int hl, const char *name) {
  const char *v = header(h, hl, name);
  if (!v) return NULL;
  const char *e = v;
  while (e < h + hl && *e != '\r' && *e != '\n') e++;
  return wstrndup(v, (int)(e - v));
}
static int http_once(const char *url, wresp *r, char **location) {
  char scheme[16], host[256]; int port; const char *path;
  url_split(url, scheme, sizeof scheme, host, sizeof host, &port, &path);
  if (!port) port = 80;            /* https too: see the comment at the top */
  if (!*path) path = "/";
  char err[300];
  int s = connect_to(host, port, err, sizeof err);
  if (s < 0) { r->error = wstrndup(err, (int)strlen(err)); return -1; }
  wbuf q = {0};
  const char *frag = strchr(path, '#');
  wbuf_printf(&q, "GET %.*s HTTP/1.1\r\nHost: %s\r\nUser-Agent: UC.OS-web/1 (+https://github.com/42-UNIX-CLUB/ucdotos)\r\n"
              "Accept: text/html,text/css,*/*;q=0.8\r\nConnection: close\r\n\r\n",
              frag ? (int)(frag - path) : (int)strlen(path), path, host);
  if (write_all(s, q.p, q.len) < 0) { wbuf_free(&q); close(s); r->error = wstrndup("the connection closed while sending", 35); return -1; }
  wbuf_free(&q);
  wbuf b = {0};
  char buf[16384];
  for (;;) {
    struct pollfd pf = {s, POLLIN, 0};
    int pr = poll(&pf, 1, TIMEOUT_MS);
    if (pr <= 0) { close(s); wbuf_free(&b); r->error = wstrndup("no answer within 20 seconds", 27); return -1; }
    long k = read(s, buf, sizeof buf);
    if (k <= 0) break;
    wbuf_put(&b, buf, (int)k);
    if (b.len > MAX_BODY) break;
  }
  close(s);
  /* status line and headers */
  char *end = NULL;
  for (int i = 0; i + 3 < b.len; i++) if (!memcmp(b.p + i, "\r\n\r\n", 4)) { end = b.p + i; break; }
  if (!end) for (int i = 0; i + 1 < b.len; i++) if (!memcmp(b.p + i, "\n\n", 2)) { end = b.p + i; break; }
  if (!end || b.len < 12 || strncmp(b.p, "HTTP/", 5)) { wbuf_free(&b); r->error = wstrndup("not an HTTP answer", 18); return -1; }
  const char *sp = memchr(b.p, ' ', (size_t)(end - b.p));
  r->status = sp ? atoi(sp + 1) : 0;
  int hl = (int)(end - b.p);
  char *body = end + (end[0] == '\r' ? 4 : 2);
  int blen = (int)(b.p + b.len - body);
  char *te = header_dup(b.p, hl, "transfer-encoding");
  wbuf out = {0};
  if (te && strstr(te, "chunked")) {
    char *p = body, *e = body + blen;
    while (p < e) {
      long n = strtol(p, NULL, 16);
      char *nl = memchr(p, '\n', (size_t)(e - p));
      if (!nl || n <= 0) break;
      p = nl + 1;
      if (p + n > e) n = e - p;
      wbuf_put(&out, p, (int)n);
      p += n;
      if (p < e && *p == '\r') p++;
      if (p < e && *p == '\n') p++;
    }
  } else wbuf_put(&out, body, blen);
  free(te);
  char *ct = header_dup(b.p, hl, "content-type");
  if (ct) {
    char *cs = strstr(ct, "charset=");
    if (cs) { cs += 8; char *ce = cs; while (*ce && *ce != ';' && *ce != ' ') ce++; r->charset = wstrndup(cs, (int)(ce - cs)); }
    char *semi = strchr(ct, ';'); if (semi) *semi = 0;
    r->content_type = ct;
  }
  if (location) *location = header_dup(b.p, hl, "location");
  r->len = out.len;
  r->body = wbuf_take(&out);
  wbuf_free(&b);
  return 0;
}

int net_fetch(const char *url, wresp *r) {
  memset(r, 0, sizeof *r);
  char scheme[16], host[256]; int port; const char *path;
  if (url_split(url, scheme, sizeof scheme, host, sizeof host, &port, &path) < 0) {
    /* a plain path */
    r->url = wstrndup(url, (int)strlen(url));
    return fetch_file(url, r);
  }
  if (!strcmp(scheme, "file")) { r->url = wstrndup(url, (int)strlen(url)); return fetch_file(path, r); }
  if (!strcmp(scheme, "data")) { r->url = wstrndup(url, (int)strlen(url)); return fetch_data(url, r); }
  if (strcmp(scheme, "http") && strcmp(scheme, "https")) {
    r->error = malloc(128);
    snprintf(r->error, 128, "%s: is not something this browser can open", scheme);
    return -1;
  }
  char *cur = wstrndup(url, (int)strlen(url));
  for (int hop = 0; hop < 8; hop++) {
    char *loc = NULL;
    wresp one;
    memset(&one, 0, sizeof one);
    if (http_once(cur, &one, &loc) < 0) { *r = one; r->url = cur; return -1; }
    if (one.status >= 300 && one.status < 400 && loc) {
      char *next = url_resolve(cur, loc);
      free(loc);
      int loop = !strcmp(next, cur);
      /* plain HTTP sent to https: we already tried port 80 (under Node there is no TLS) */
      if (loop || (!strncmp(next, "https:", 6) && !strncmp(cur, "https:", 6) && hop > 0)) {
        free(next);
        net_resp_free(&one);
        r->url = cur;
        r->error = wstrndup("the site answers only over https, and UC.OS has no TLS of its own (outside a browser tab, https cannot be reached)", 110);
        return -1;
      }
      free(cur);
      cur = next;
      net_resp_free(&one);
      continue;
    }
    free(loc);
    *r = one;
    r->url = cur;
    return 0;
  }
  r->url = cur;
  r->error = wstrndup("too many redirects", 18);
  return -1;
}
void net_resp_free(wresp *r) {
  free(r->url); free(r->content_type); free(r->charset); free(r->body); free(r->error);
  memset(r, 0, sizeof *r);
}
