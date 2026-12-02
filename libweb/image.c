// SPDX-License-Identifier: GPL-2.0-or-later
/* Images: PNG (every colour type and bit depth, palettes with transparency,
 * Adam7 interlacing) and JPEG (baseline and progressive), decoded into libgfx pixels, and the document's image
 * cache (one decode per URL). The zlib stream goes through libarc. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "web.h"
#include "arc.h"

#define MAX_PIXELS (16u << 20)   /* 16 megapixels: 64 MiB decoded, the most one image may take */

static unsigned be32(const unsigned char *p) { return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3]; }

typedef struct { const unsigned char *p; unsigned long n, off; } memsrc;
static long mem_read(void *ctx, void *buf, unsigned long n) {
  memsrc *m = ctx;
  if (m->off >= m->n) return 0;
  if (n > m->n - m->off) n = m->n - m->off;
  memcpy(buf, m->p + m->off, n);
  m->off += n;
  return (long)n;
}
static int paeth(int a, int b, int c) {
  int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
  return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}
/* Undo the row filters of one (sub)image in place. Returns 0 on success. */
static int unfilter(unsigned char *d, unsigned w, unsigned h, unsigned bpp_bits, unsigned long avail) {
  unsigned long stride = ((unsigned long)w * bpp_bits + 7) / 8;
  unsigned bpp = (bpp_bits + 7) / 8;
  if ((stride + 1) * h > avail) return -1;
  unsigned char *prev = NULL;
  for (unsigned y = 0; y < h; y++) {
    unsigned char *row = d + y * (stride + 1);
    int f = row[0];
    unsigned char *r = row + 1;
    switch (f) {
    case 0: break;
    case 1: for (unsigned long i = bpp; i < stride; i++) r[i] = (unsigned char)(r[i] + r[i - bpp]); break;
    case 2: if (prev) for (unsigned long i = 0; i < stride; i++) r[i] = (unsigned char)(r[i] + prev[i]); break;
    case 3: for (unsigned long i = 0; i < stride; i++) { int a = i >= bpp ? r[i - bpp] : 0, b = prev ? prev[i] : 0; r[i] = (unsigned char)(r[i] + ((a + b) >> 1)); } break;
    case 4: for (unsigned long i = 0; i < stride; i++) { int a = i >= bpp ? r[i - bpp] : 0, b = prev ? prev[i] : 0, c = prev && i >= bpp ? prev[i - bpp] : 0; r[i] = (unsigned char)(r[i] + paeth(a, b, c)); } break;
    default: return -1;
    }
    prev = r;
  }
  return 0;
}
typedef struct {
  unsigned w, h, depth, ctype, channels;
  unsigned char pal[256][4]; unsigned npal;
  int trns_gray, trns_r, trns_g, trns_b, has_trns;
} pnginfo;
static unsigned sample(const unsigned char *r, unsigned long i, unsigned depth) {
  if (depth == 8) return r[i];
  if (depth == 16) return r[i * 2];   /* the high byte */
  unsigned long bit = i * depth;
  return (r[bit / 8] >> (8 - depth - bit % 8)) & ((1u << depth) - 1);
}
static unsigned pixel(const pnginfo *I, const unsigned char *r, unsigned x) {
  unsigned c = I->channels, d = I->depth;
  unsigned scale = d < 8 ? 255 / ((1u << d) - 1) : 1;
  switch (I->ctype) {
  case 0: {
    unsigned raw = d == 16 ? (unsigned)(r[x * 2] << 8 | r[x * 2 + 1]) : sample(r, x, d);
    unsigned g = sample(r, x, d) * scale;
    int transparent = I->has_trns && (int)raw == I->trns_gray;
    return GFX_RGBA(g, g, g, transparent ? 0 : 255);
  }
  case 2: {
    unsigned R = sample(r, (unsigned long)x * c, d), G = sample(r, (unsigned long)x * c + 1, d), B = sample(r, (unsigned long)x * c + 2, d);
    int transparent = 0;
    if (I->has_trns) {
      if (d == 16) transparent = (int)(r[x * 6] << 8 | r[x * 6 + 1]) == I->trns_r && (int)(r[x * 6 + 2] << 8 | r[x * 6 + 3]) == I->trns_g && (int)(r[x * 6 + 4] << 8 | r[x * 6 + 5]) == I->trns_b;
      else transparent = (int)R == I->trns_r && (int)G == I->trns_g && (int)B == I->trns_b;
    }
    return GFX_RGBA(R, G, B, transparent ? 0 : 255);
  }
  case 3: {
    unsigned idx = sample(r, x, d);
    if (idx >= I->npal) return 0;
    return GFX_RGBA(I->pal[idx][0], I->pal[idx][1], I->pal[idx][2], I->pal[idx][3]);
  }
  case 4: { unsigned g = sample(r, (unsigned long)x * 2, d), a = sample(r, (unsigned long)x * 2 + 1, d); return GFX_RGBA(g, g, g, a); }
  case 6: return GFX_RGBA(sample(r, (unsigned long)x * 4, d), sample(r, (unsigned long)x * 4 + 1, d), sample(r, (unsigned long)x * 4 + 2, d), sample(r, (unsigned long)x * 4 + 3, d));
  }
  return 0;
}
int image_decode_png(const unsigned char *p, unsigned long n, unsigned **out, int *ow, int *oh) {
  static const unsigned char sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
  if (n < 33 || memcmp(p, sig, 8)) return -1;
  pnginfo I;
  memset(&I, 0, sizeof I);
  unsigned interlace = 0;
  unsigned char *z = NULL; unsigned long zn = 0, zcap = 0;
  unsigned long off = 8;
  int have_hdr = 0;
  while (off + 12 <= n) {
    unsigned len = be32(p + off);
    const unsigned char *type = p + off + 4, *data = p + off + 8;
    if (len > n - off - 12) break;
    if (!memcmp(type, "IHDR", 4) && len >= 13) {
      I.w = be32(data); I.h = be32(data + 4); I.depth = data[8]; I.ctype = data[9]; interlace = data[12];
      have_hdr = 1;
    } else if (!memcmp(type, "PLTE", 4)) {
      I.npal = len / 3 > 256 ? 256 : len / 3;
      for (unsigned i = 0; i < I.npal; i++) { I.pal[i][0] = data[i * 3]; I.pal[i][1] = data[i * 3 + 1]; I.pal[i][2] = data[i * 3 + 2]; I.pal[i][3] = 255; }
    } else if (!memcmp(type, "tRNS", 4)) {
      I.has_trns = 1;
      if (I.ctype == 3) for (unsigned i = 0; i < len && i < 256; i++) I.pal[i][3] = data[i];
      else if (I.ctype == 0 && len >= 2) I.trns_gray = data[0] << 8 | data[1];
      else if (I.ctype == 2 && len >= 6) {
        int s = I.depth == 16 ? 0 : 1;
        I.trns_r = s ? data[1] : data[0] << 8 | data[1];
        I.trns_g = s ? data[3] : data[2] << 8 | data[3];
        I.trns_b = s ? data[5] : data[4] << 8 | data[5];
      }
    } else if (!memcmp(type, "IDAT", 4) && len) {
      if (zn + len > zcap) { zcap = (zn + len) * 2; unsigned char *nz = realloc(z, zcap); if (!nz) { free(z); return -1; } z = nz; }
      memcpy(z + zn, data, len);
      zn += len;
    } else if (!memcmp(type, "IEND", 4)) break;
    off += 12 + (unsigned long)len;
  }
  if (!have_hdr || !I.w || !I.h || (unsigned long long)I.w * I.h > MAX_PIXELS || !zn) { free(z); return -1; }
  static const unsigned ch[7] = { 1, 0, 3, 1, 2, 0, 4 };
  if (I.ctype > 6 || !ch[I.ctype]) { free(z); return -1; }
  I.channels = ch[I.ctype];
  /* the bit depths the format allows for each colour type */
  int dep = (int)I.depth;
  int valid = I.ctype == 0 ? (dep == 1 || dep == 2 || dep == 4 || dep == 8 || dep == 16) :
              I.ctype == 3 ? (dep == 1 || dep == 2 || dep == 4 || dep == 8) : (dep == 8 || dep == 16);
  if (!valid || interlace > 1) { free(z); return -1; }
  unsigned bits = I.channels * I.depth;
  /* the size of the raw data: sum over the passes */
  static const unsigned ax0[7] = { 0, 4, 0, 2, 0, 1, 0 }, ay0[7] = { 0, 0, 4, 0, 2, 0, 1 }, adx[7] = { 8, 8, 4, 4, 2, 2, 1 }, ady[7] = { 8, 8, 8, 4, 4, 2, 2 };
  unsigned long need = 0;
  int passes = interlace ? 7 : 1;
  for (int k = 0; k < passes; k++) {
    unsigned pw = interlace ? (I.w - ax0[k] + adx[k] - 1) / adx[k] : I.w, ph = interlace ? (I.h - ay0[k] + ady[k] - 1) / ady[k] : I.h;
    if (I.w <= ax0[k] && interlace) pw = 0;
    if (I.h <= ay0[k] && interlace) ph = 0;
    if (pw && ph) need += (((unsigned long)pw * bits + 7) / 8 + 1) * ph;
  }
  unsigned char *raw = malloc(need ? need : 1);
  if (!raw) { free(z); return -1; }
  memsrc ms = { z, zn, 0 };
  arc_stream *s = arc_open(ARC_ZLIB, mem_read, &ms);
  unsigned long got = 0;
  while (s && got < need) { long k = arc_read(s, raw + got, need - got); if (k <= 0) break; got += (unsigned long)k; }
  if (s) arc_close(s);
  free(z);
  if (got < need) { free(raw); return -1; }
  unsigned *px = malloc(sizeof *px * I.w * I.h);
  if (!px) { free(raw); return -1; }
  unsigned long at = 0;
  for (int k = 0; k < passes; k++) {
    unsigned pw = interlace ? (I.w > ax0[k] ? (I.w - ax0[k] + adx[k] - 1) / adx[k] : 0) : I.w;
    unsigned ph = interlace ? (I.h > ay0[k] ? (I.h - ay0[k] + ady[k] - 1) / ady[k] : 0) : I.h;
    if (!pw || !ph) continue;
    unsigned long stride = ((unsigned long)pw * bits + 7) / 8;
    if (unfilter(raw + at, pw, ph, bits, need - at) < 0) { free(raw); free(px); return -1; }
    for (unsigned y = 0; y < ph; y++) {
      const unsigned char *r = raw + at + y * (stride + 1) + 1;
      unsigned ty = interlace ? ay0[k] + y * ady[k] : y;
      for (unsigned x = 0; x < pw; x++) {
        unsigned tx = interlace ? ax0[k] + x * adx[k] : x;
        px[ty * I.w + tx] = pixel(&I, r, x);
      }
    }
    at += (stride + 1) * ph;
  }
  free(raw);
  *out = px; *ow = (int)I.w; *oh = (int)I.h;
  return 0;
}

/* ------------------------------------------------------------------- JPEG */
/* JPEG: baseline and progressive (Huffman, 8-bit samples), greyscale or
 * YCbCr with any sampling up to 2x2, restart markers. Coefficients are kept
 * per block across scans; dequantization and the inverse DCT run once at
 * the end. Arithmetic coding and lossless JPEG are refused. */
typedef struct { unsigned char bits[17], val[256]; unsigned short code[256]; int count; int maxcode[18], valptr[17], mincode[17]; } huff;
typedef struct { int id, h, v, tq, td, ta, pred; unsigned char *buf; int bw, bh; short *coef; int bxn, byn; } jcomp;
typedef struct {
  const unsigned char *p, *e;
  unsigned bitbuf; int nbits;
  unsigned short q[4][64];
  huff hd[4], ha[4];
  jcomp c[3]; int nc;
  int w, h, hmax, vmax, restart, progressive, mcux, mcuy;
  int eobrun;
} jdec;
static const unsigned char zz[64] = { 0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
  28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };
static void huff_build(huff *h) {
  int code = 0, k = 0;
  for (int len = 1; len <= 16; len++) {
    h->valptr[len] = k;
    h->mincode[len] = code;
    for (int i = 0; i < h->bits[len]; i++) h->code[k++] = (unsigned short)code++;
    h->maxcode[len] = h->bits[len] ? code - 1 : -1;
    code <<= 1;
  }
  h->maxcode[17] = 0x7fffffff;
}
static int jbit(jdec *d) {
  if (!d->nbits) {
    if (d->p >= d->e) return 0;
    unsigned c = *d->p++;
    if (c == 0xFF) { if (d->p < d->e && *d->p == 0) d->p++; else { d->p--; c = 0; } }   /* a marker: feed zeros */
    d->bitbuf = c; d->nbits = 8;
  }
  d->nbits--;
  return (int)((d->bitbuf >> d->nbits) & 1);
}
static int jbits(jdec *d, int n) { unsigned v = 0; if (n > 16) n = 16; while (n-- > 0) v = v << 1 | (unsigned)jbit(d); return (int)v; }
static int jdecode(jdec *d, const huff *h) {
  int code = 0;
  for (int len = 1; len <= 16; len++) {
    code = code << 1 | jbit(d);
    if (h->maxcode[len] >= 0 && code <= h->maxcode[len]) return h->val[h->valptr[len] + code - h->mincode[len]];
  }
  return -1;
}
static int jextend(int v, int n) { if (n <= 0 || n > 16) return 0; return v < (1 << (n - 1)) ? v - (1 << n) + 1 : v; }
/* The inverse DCT, separable, with a table of cosines in 12-bit fixed point. */
static void idct(const int *in, unsigned char *out, int stride) {
  static int ctab_ready; static int ctab[8][8];
  if (!ctab_ready) {
    for (int x = 0; x < 8; x++) for (int u = 0; u < 8; u++) {
      double cu = u ? 1.0 : 0.70710678118654752, c = cos((2 * x + 1) * u * 3.14159265358979323846 / 16);
      ctab[x][u] = (int)(cu * c * 4096 / 2 + (cu * c >= 0 ? 0.5 : -0.5));
    }
    ctab_ready = 1;
  }
  int tmp[64];
  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
    long s = 0;
    for (int u = 0; u < 8; u++) s += (long)ctab[x][u] * in[y * 8 + u];
    tmp[y * 8 + x] = (int)((s + 2048) >> 12);
  }
  for (int x = 0; x < 8; x++) for (int y = 0; y < 8; y++) {
    long s = 0;
    for (int v = 0; v < 8; v++) s += (long)ctab[y][v] * tmp[v * 8 + x];
    int val = (int)((s + 2048) >> 12) + 128;
    out[y * stride + x] = (unsigned char)(val < 0 ? 0 : val > 255 ? 255 : val);
  }
}
/* One block of one scan. ss, se: the spectral band; ah, al: successive approximation. */
static int jblock(jdec *d, jcomp *c, short *coef, int ss, int se, int ah, int al) {
  if (!d->progressive) {
    int t = jdecode(d, &d->hd[c->td]);
    if (t < 0 || t > 16) return -1;
    c->pred += t ? jextend(jbits(d, t), t) : 0;
    coef[0] = (short)c->pred;
    for (int k = 1; k < 64;) {
      int rs = jdecode(d, &d->ha[c->ta]);
      if (rs < 0) return -1;
      int r = rs >> 4, sz = rs & 15;
      if (!sz) { if (r != 15) break; k += 16; continue; }
      k += r;
      if (k > 63) break;
      coef[zz[k]] = (short)jextend(jbits(d, sz), sz);
      k++;
    }
    return 0;
  }
  if (ss == 0) {   /* DC */
    if (!ah) {
      int t = jdecode(d, &d->hd[c->td]);
      if (t < 0 || t > 16 || al > 13) return -1;
      c->pred += t ? jextend(jbits(d, t), t) : 0;
      coef[0] = (short)(c->pred * (1 << al));
    } else if (jbit(d)) coef[0] = (short)(coef[0] | (1 << al));
    return 0;
  }
  if (!ah) {   /* AC, first pass */
    if (d->eobrun > 0) { d->eobrun--; return 0; }
    for (int k = ss; k <= se;) {
      int rs = jdecode(d, &d->ha[c->ta]);
      if (rs < 0) return -1;
      int r = rs >> 4, sz = rs & 15;
      if (!sz) {
        if (r < 15) { d->eobrun = (1 << r) - 1; if (r) d->eobrun += jbits(d, r); break; }
        k += 16;
        continue;
      }
      k += r;
      if (k > 63) break;
      coef[zz[k]] = (short)(jextend(jbits(d, sz), sz) * (1 << al));
      k++;
    }
    return 0;
  }
  /* AC refinement (ITU T.81, G.1.2.3) */
  int p1 = 1 << al, m1 = -(1 << al), k = ss;
  if (d->eobrun <= 0) {
    while (k <= se) {
      int rs = jdecode(d, &d->ha[c->ta]);
      if (rs < 0) return -1;
      int r = rs >> 4, sz = rs & 15, val = 0;
      if (sz) val = jbit(d) ? p1 : m1;
      else if (r != 15) { d->eobrun = 1 << r; if (r) d->eobrun += jbits(d, r); break; }
      for (; k <= se; k++) {
        short *x = &coef[zz[k]];
        if (*x) { if (jbit(d) && !(*x & p1)) *x = (short)(*x + (*x >= 0 ? p1 : m1)); }
        else { if (!r) { if (val) *x = (short)val; k++; break; } r--; }
      }
    }
  }
  if (d->eobrun > 0) {
    for (; k <= se; k++) { short *x = &coef[zz[k]]; if (*x && jbit(d) && !(*x & p1)) *x = (short)(*x + (*x >= 0 ? p1 : m1)); }
    d->eobrun--;
  }
  return 0;
}
static void jrestart(jdec *d) {
  d->nbits = 0;
  while (d->p + 1 < d->e && !(d->p[0] == 0xFF && d->p[1] >= 0xD0 && d->p[1] <= 0xD7)) d->p++;
  if (d->p + 1 < d->e) d->p += 2;
  for (int i = 0; i < d->nc; i++) d->c[i].pred = 0;
  d->eobrun = 0;
}
static int jpeg_scan(jdec *d, jcomp **sc, int ns, int ss, int se, int ah, int al) {
  for (int i = 0; i < d->nc; i++) d->c[i].pred = 0;
  d->eobrun = 0;
  int count = 0;
  if (ns == 1) {
    /* one component: its own blocks, in raster order */
    jcomp *c = sc[0];
    int bw = (((d->w * c->h + d->hmax - 1) / d->hmax) + 7) / 8, bh = (((d->h * c->v + d->vmax - 1) / d->vmax) + 7) / 8;
    for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) {
      if (d->restart && count == d->restart) { jrestart(d); count = 0; }
      count++;
      if (jblock(d, c, c->coef + ((long)by * c->bxn + bx) * 64, ss, se, ah, al) < 0) return -1;
    }
    return 0;
  }
  for (int my = 0; my < d->mcuy; my++) for (int mx = 0; mx < d->mcux; mx++) {
    if (d->restart && count == d->restart) { jrestart(d); count = 0; }
    count++;
    for (int i = 0; i < ns; i++) {
      jcomp *c = sc[i];
      for (int by = 0; by < c->v; by++) for (int bx = 0; bx < c->h; bx++) {
        long b = (long)(my * c->v + by) * c->bxn + (mx * c->h + bx);
        if (jblock(d, c, c->coef + b * 64, ss, se, ah, al) < 0) return -1;
      }
    }
  }
  return 0;
}
static int jpeg_finish(jdec *d, unsigned **out, int *ow, int *oh) {
  for (int i = 0; i < d->nc; i++) {
    jcomp *c = &d->c[i];
    c->bw = c->bxn * 8; c->bh = c->byn * 8;
    c->buf = malloc((size_t)c->bw * (size_t)c->bh);
    if (!c->buf) return -1;
    for (int by = 0; by < c->byn; by++) for (int bx = 0; bx < c->bxn; bx++) {
      const short *k = c->coef + ((long)by * c->bxn + bx) * 64;
      int blk[64];
      for (int z = 0; z < 64; z++) blk[zz[z]] = k[zz[z]] * d->q[c->tq][z];
      idct(blk, c->buf + (long)by * 8 * c->bw + bx * 8, c->bw);
    }
  }
  unsigned *px = malloc(sizeof *px * (size_t)d->w * (size_t)d->h);
  if (!px) return -1;
  for (int y = 0; y < d->h; y++) for (int x = 0; x < d->w; x++) {
    int Y = d->c[0].buf[(long)(y * d->c[0].v / d->vmax) * d->c[0].bw + x * d->c[0].h / d->hmax];
    if (d->nc == 1) { px[(long)y * d->w + x] = GFX_RGB(Y, Y, Y); continue; }
    int cb = d->c[1].buf[(long)(y * d->c[1].v / d->vmax) * d->c[1].bw + x * d->c[1].h / d->hmax] - 128;
    int cr = d->c[2].buf[(long)(y * d->c[2].v / d->vmax) * d->c[2].bw + x * d->c[2].h / d->hmax] - 128;
    int r = Y + ((91881 * cr + 32768) >> 16), g = Y - ((22554 * cb + 46802 * cr + 32768) >> 16), b = Y + ((116130 * cb + 32768) >> 16);
    px[(long)y * d->w + x] = GFX_RGB(r < 0 ? 0 : r > 255 ? 255 : r, g < 0 ? 0 : g > 255 ? 255 : g, b < 0 ? 0 : b > 255 ? 255 : b);
  }
  *out = px; *ow = d->w; *oh = d->h;
  return 0;
}
int image_decode_jpeg(const unsigned char *p, unsigned long n, unsigned **out, int *ow, int *oh) {
  if (n < 4 || p[0] != 0xFF || p[1] != 0xD8) return -1;
  jdec *d = calloc(1, sizeof *d);
  if (!d) return -1;
  d->e = p + n;
  const unsigned char *q = p + 2;
  int ok = -1, have_frame = 0, scans = 0;
  while (q + 4 <= d->e) {
    if (q[0] != 0xFF) { q++; continue; }
    int m = q[1];
    if (m == 0xFF) { q++; continue; }
    if (m == 0xD8 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { q += 2; continue; }
    if (m == 0xD9) break;
    unsigned len = (unsigned)(q[2] << 8 | q[3]);
    const unsigned char *s = q + 4, *se = q + 2 + len;
    if (se > d->e || len < 2) break;
    if (m == 0xDB) {   /* quantization tables */
      while (s < se) {
        int pq = *s >> 4, tq = *s & 3; s++;
        for (int k = 0; k < 64 && s < se; k++) { d->q[tq][k] = pq ? (unsigned short)(s[0] << 8 | s[1]) : *s; s += pq ? 2 : 1; }
      }
    } else if (m == 0xC4) {   /* Huffman tables */
      while (s + 17 <= se) {
        int tc = *s >> 4, th = *s & 3; s++;
        huff *h = tc ? &d->ha[th] : &d->hd[th];
        int total = 0;
        h->bits[0] = 0;
        for (int i = 1; i <= 16; i++) { h->bits[i] = s[i - 1]; total += s[i - 1]; }
        s += 16;
        if (total > 256 || s + total > se) goto done;
        memcpy(h->val, s, (size_t)total);
        s += total;
        huff_build(h);
      }
    } else if (m == 0xC0 || m == 0xC1 || m == 0xC2) {   /* baseline, extended or progressive frame */
      if (len < 8 || s[0] != 8 || have_frame) goto done;
      d->progressive = m == 0xC2;
      d->h = s[1] << 8 | s[2]; d->w = s[3] << 8 | s[4]; d->nc = s[5];
      if (d->nc != 1 && d->nc != 3) goto done;
      if (!d->w || !d->h || (unsigned long long)d->w * d->h > MAX_PIXELS) goto done;
      for (int i = 0; i < d->nc; i++) {
        d->c[i].id = s[6 + i * 3]; d->c[i].h = s[7 + i * 3] >> 4; d->c[i].v = s[7 + i * 3] & 15; d->c[i].tq = s[8 + i * 3] & 3;
        if (d->c[i].h < 1 || d->c[i].h > 2 || d->c[i].v < 1 || d->c[i].v > 2) goto done;
        if (d->c[i].h > d->hmax) d->hmax = d->c[i].h;
        if (d->c[i].v > d->vmax) d->vmax = d->c[i].v;
      }
      d->mcux = (d->w + 8 * d->hmax - 1) / (8 * d->hmax); d->mcuy = (d->h + 8 * d->vmax - 1) / (8 * d->vmax);
      for (int i = 0; i < d->nc; i++) {
        jcomp *c = &d->c[i];
        c->bxn = d->mcux * c->h; c->byn = d->mcuy * c->v;
        c->coef = calloc((size_t)c->bxn * (size_t)c->byn * 64, sizeof(short));
        if (!c->coef) goto done;
      }
      have_frame = 1;
    } else if (m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC8 && m != 0xCC)) goto done;   /* lossless, hierarchical, arithmetic */
    else if (m == 0xDD && len >= 4) d->restart = s[0] << 8 | s[1];
    else if (m == 0xDA) {   /* start of scan */
      if (!have_frame) goto done;
      int ns = s[0];
      if (ns < 1 || ns > 3 || s + 1 + ns * 2 + 3 > se) goto done;
      jcomp *sc[3];
      for (int i = 0; i < ns; i++) {
        int id = s[1 + i * 2], t = s[2 + i * 2];
        sc[i] = NULL;
        for (int k = 0; k < d->nc; k++) if (d->c[k].id == id) { sc[i] = &d->c[k]; d->c[k].td = t >> 4 & 3; d->c[k].ta = t & 3; }
        if (!sc[i]) goto done;
      }
      const unsigned char *sp = s + 1 + ns * 2;
      int ss = sp[0], sse = sp[1], ah = sp[2] >> 4, al = sp[2] & 15;
      if (!d->progressive) { ss = 0; sse = 63; ah = al = 0; }
      if (ss > 63 || sse > 63 || ss > sse || al > 13 || ah > 13) goto done;
      d->p = se; d->nbits = 0;
      if (jpeg_scan(d, sc, ns, ss, sse, ah, al) < 0) goto done;
      scans++;
      /* continue after the entropy-coded data: find the next marker */
      q = d->p;
      while (q + 1 < d->e && !(q[0] == 0xFF && q[1] != 0 && !(q[1] >= 0xD0 && q[1] <= 0xD7))) q++;
      if (!d->progressive) break;   /* a baseline file has one scan (for our purposes) */
      continue;
    }
    q = se;
  }
  if (have_frame && scans && jpeg_finish(d, out, ow, oh) == 0) ok = 0;
done:
  for (int i = 0; i < 3; i++) { free(d->c[i].buf); free(d->c[i].coef); }
  free(d);
  return ok;
}

/* ---------------------------------------------------------- the image cache */
struct wimage { char *url; unsigned *px; int w, h, failed; };
static struct wimage *find(wdoc *d, const char *url) {
  for (int i = 0; i < d->nimages; i++) if (!strcmp(d->images[i].url, url)) return &d->images[i];
  return NULL;
}
static void load_one(wdoc *d, const char *src) {
  char *url = doc_resolve_url(d, src);
  if (find(d, url)) { free(url); return; }
  d->images = realloc(d->images, sizeof *d->images * (size_t)(d->nimages + 1));
  struct wimage *im = &d->images[d->nimages++];
  memset(im, 0, sizeof *im);
  im->url = url;
  wresp r;
  if (net_fetch(url, &r) == 0 && r.status >= 200 && r.status < 300 && r.body) {
    const unsigned char *b = (const unsigned char *)r.body;
    int ok = r.len > 3 && b[0] == 0xFF && b[1] == 0xD8 ? image_decode_jpeg(b, (unsigned long)r.len, &im->px, &im->w, &im->h)
                                                       : image_decode_png(b, (unsigned long)r.len, &im->px, &im->w, &im->h);
    if (ok < 0) im->failed = 1;
  } else im->failed = 1;
  net_resp_free(&r);
}
static void walk(wdoc *d, wnode *n) {
  for (wnode *c = n->first; c; c = dom_next(c, n))
    if (c->type == N_ELEM && c->ns == NS_HTML && c->tag == A_img) { const char *s = dom_attr(c, A_src); if (s && *s) load_one(d, s); }
}
void doc_load_images(wdoc *d) { walk(d, d->root); }
int doc_image(wdoc *d, const wnode *img, unsigned **px, int *w, int *h) {
  const char *s = dom_attr(img, A_src);
  if (!s || !*s) return 0;
  char *url = doc_resolve_url(d, s);
  struct wimage *im = find(d, url);
  free(url);
  if (!im || im->failed || !im->px) return 0;
  *px = im->px; *w = im->w; *h = im->h;
  return 1;
}
void doc_free_images(wdoc *d) {
  for (int i = 0; i < d->nimages; i++) { free(d->images[i].url); free(d->images[i].px); }
  free(d->images);
  d->images = NULL; d->nimages = 0;
}
