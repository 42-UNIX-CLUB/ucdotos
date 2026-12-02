// SPDX-License-Identifier: GPL-2.0-or-later
/* Numbers to text and back, exactly.
 *
 * Shortest output: the free-format algorithm of Burger and Dybvig ("Printing
 * floating-point numbers quickly and accurately", 1996) on big integers.
 * Fixed and precision output: exact digit generation with round-half-up,
 * as Number.prototype.toFixed and toPrecision require.
 * Parsing: a first guess in double arithmetic, then a correction loop that
 * compares the decimal input with the halfway points around the guess using
 * big integers, so the result is the correctly rounded double. */
#include "jsi.h"
#include <math.h>
#include <stdio.h>

#define BN_LIMBS 240
typedef struct { int n; uint32_t d[BN_LIMBS]; } bn;

static void bn_set(bn *a, uint64_t v) {
  a->n = 0;
  while (v) { a->d[a->n++] = (uint32_t)v; v >>= 32; }
}
static void bn_trim(bn *a) { while (a->n && !a->d[a->n - 1]) a->n--; }
static void bn_mul_small(bn *a, uint32_t m) {
  uint64_t c = 0;
  for (int i = 0; i < a->n; i++) { c += (uint64_t)a->d[i] * m; a->d[i] = (uint32_t)c; c >>= 32; }
  if (c && a->n < BN_LIMBS) a->d[a->n++] = (uint32_t)c;
}
static void bn_add_small(bn *a, uint32_t m) {
  uint64_t c = m;
  for (int i = 0; i < a->n && c; i++) { c += a->d[i]; a->d[i] = (uint32_t)c; c >>= 32; }
  if (c && a->n < BN_LIMBS) a->d[a->n++] = (uint32_t)c;
}
static void bn_shl(bn *a, int bits) {
  if (!a->n || bits <= 0) return;
  int w = bits / 32, b = bits % 32;
  if (a->n + w + 1 > BN_LIMBS) return; /* cannot happen with the sizes used here */
  if (b) {
    a->d[a->n] = 0;
    for (int i = a->n; i > 0; i--) a->d[i] = (a->d[i] << b) | (a->d[i - 1] >> (32 - b));
    a->d[0] <<= b;
    a->n++;
  }
  if (w) {
    memmove(a->d + w, a->d, a->n * sizeof(uint32_t));
    memset(a->d, 0, w * sizeof(uint32_t));
    a->n += w;
  }
  bn_trim(a);
}
static void bn_mul_pow10(bn *a, int k) {
  while (k >= 9) { bn_mul_small(a, 1000000000u); k -= 9; }
  static const uint32_t p[] = { 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000 };
  if (k) bn_mul_small(a, p[k]);
}
static void bn_mul_pow5(bn *a, int k) {
  while (k >= 13) { bn_mul_small(a, 1220703125u); k -= 13; }
  uint32_t m = 1;
  while (k--) m *= 5;
  if (m > 1) bn_mul_small(a, m);
}
static int bn_cmp(const bn *a, const bn *b) {
  if (a->n != b->n) return a->n < b->n ? -1 : 1;
  for (int i = a->n; i-- > 0;) if (a->d[i] != b->d[i]) return a->d[i] < b->d[i] ? -1 : 1;
  return 0;
}
static void bn_sub(bn *a, const bn *b) { /* a -= b, a >= b */
  int64_t c = 0;
  for (int i = 0; i < a->n; i++) {
    c += (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0);
    a->d[i] = (uint32_t)c;
    c >>= 32;
  }
  bn_trim(a);
}
static void bn_add(bn *r, const bn *a, const bn *b) {
  int n = a->n > b->n ? a->n : b->n;
  uint64_t c = 0;
  for (int i = 0; i < n; i++) {
    c += (uint64_t)(i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
    r->d[i] = (uint32_t)c; c >>= 32;
  }
  r->n = n;
  if (c) r->d[r->n++] = (uint32_t)c;
}
/* cmp(a + b, c) */
static int bn_cmp_sum(const bn *a, const bn *b, const bn *c) {
  bn t; bn_add(&t, a, b);
  return bn_cmp(&t, c);
}

static void decompose(double d, uint64_t *f, int *e) {
  union { double d; uint64_t u; } x; x.d = d;
  int ex = (int)((x.u >> 52) & 0x7ff);
  uint64_t fr = x.u & 0xfffffffffffffull;
  if (ex == 0) { *f = fr; *e = -1074; }
  else { *f = fr | (1ull << 52); *e = ex - 1075; }
}

static int bitlen(uint64_t f) { int n = 0; while (f) { n++; f >>= 1; } return n; }

/* Shortest digits of d > 0: returns the count; d = 0.digits * 10^*k. */
int dtoa_shortest(double d, char *digits, int *kout) {
  uint64_t f; int e;
  decompose(d, &f, &e);
  bn r, s, mp, mm;
  int even = !(f & 1);
  if (e >= 0) {
    if (f != (1ull << 52)) {
      bn_set(&r, f); bn_shl(&r, e + 1);
      bn_set(&s, 2);
      bn_set(&mp, 1); bn_shl(&mp, e);
      mm = mp;
    } else {
      bn_set(&r, f); bn_shl(&r, e + 2);
      bn_set(&s, 4);
      bn_set(&mp, 1); bn_shl(&mp, e + 1);
      bn_set(&mm, 1); bn_shl(&mm, e);
    }
  } else {
    if (e == -1074 || f != (1ull << 52)) {
      bn_set(&r, f); bn_shl(&r, 1);
      bn_set(&s, 1); bn_shl(&s, 1 - e);
      bn_set(&mp, 1); bn_set(&mm, 1);
    } else {
      bn_set(&r, f); bn_shl(&r, 2);
      bn_set(&s, 1); bn_shl(&s, 2 - e);
      bn_set(&mp, 2); bn_set(&mm, 1);
    }
  }
  int k = (int)ceil((e + bitlen(f) - 1) * 0.30102999566398119521 - 1e-10);
  if (k >= 0) bn_mul_pow10(&s, k);
  else { bn_mul_pow10(&r, -k); bn_mul_pow10(&mp, -k); bn_mul_pow10(&mm, -k); }
  int c = bn_cmp_sum(&r, &mp, &s);
  if (even ? c >= 0 : c > 0) { bn_mul_small(&s, 10); k++; }
  int n = 0;
  for (;;) {
    bn_mul_small(&r, 10); bn_mul_small(&mp, 10); bn_mul_small(&mm, 10);
    int dg = 0;
    while (bn_cmp(&r, &s) >= 0) { bn_sub(&r, &s); dg++; }
    int c1 = bn_cmp(&r, &mm);
    int tc1 = even ? c1 <= 0 : c1 < 0;
    int c2 = bn_cmp_sum(&r, &mp, &s);
    int tc2 = even ? c2 >= 0 : c2 > 0;
    if (!tc1 && !tc2) { digits[n++] = '0' + dg; if (n > 30) break; continue; }
    if (tc1 && tc2) {
      bn r2 = r; bn_shl(&r2, 1);
      if (bn_cmp(&r2, &s) >= 0) dg++;
    } else if (tc2) dg++;
    digits[n++] = '0' + dg;
    break;
  }
  *kout = k;
  return n;
}

void num_format(double d, char *out) {
  if (d != d) { strcpy(out, "NaN"); return; }
  if (d == 0) { strcpy(out, "0"); return; }
  char *o = out;
  if (d < 0) { *o++ = '-'; d = -d; }
  if (isinf(d)) { strcpy(o, "Infinity"); return; }
  char dg[40]; int n10;
  int k = dtoa_shortest(d, dg, &n10);
  int n = n10;
  if (k <= n && n <= 21) {
    memcpy(o, dg, k); o += k;
    for (int i = k; i < n; i++) *o++ = '0';
  } else if (0 < n && n <= 21) {
    memcpy(o, dg, n); o += n; *o++ = '.';
    memcpy(o, dg + n, k - n); o += k - n;
  } else if (-6 < n && n <= 0) {
    *o++ = '0'; *o++ = '.';
    for (int i = 0; i < -n; i++) *o++ = '0';
    memcpy(o, dg, k); o += k;
  } else {
    *o++ = dg[0];
    if (k > 1) { *o++ = '.'; memcpy(o, dg + 1, k - 1); o += k - 1; }
    *o++ = 'e';
    int ex = n - 1;
    *o++ = ex < 0 ? '-' : '+';
    if (ex < 0) ex = -ex;
    o += sprintf(o, "%d", ex);
  }
  *o = 0;
}

/* Exact digits with round-half-up. mode 0: count significant digits;
 * mode 1: digits up to count places after the point. Returns the number of
 * digits written; d = 0.digits * 10^*kout. d > 0 and finite. */
static int exact_digits(double d, int mode, int count, char *digits, int *kout) {
  uint64_t f; int e;
  decompose(d, &f, &e);
  bn r, s;
  bn_set(&r, f); bn_set(&s, 1);
  if (e >= 0) bn_shl(&r, e); else bn_shl(&s, -e);
  int k = (int)ceil((e + bitlen(f) - 1) * 0.30102999566398119521 - 1e-10);
  if (k >= 0) bn_mul_pow10(&s, k); else bn_mul_pow10(&r, -k);
  while (bn_cmp(&r, &s) >= 0) { bn_mul_small(&s, 10); k++; }
  for (;;) { bn t = r; bn_mul_small(&t, 10); if (bn_cmp(&t, &s) >= 0) break; bn_mul_small(&r, 10); k--; }
  int want = mode == 0 ? count : k + count;
  int n = 0;
  if (want < 0) { *kout = k; digits[0] = 0; return 0; }
  for (int i = 0; i < want; i++) {
    bn_mul_small(&r, 10);
    int dg = 0;
    while (bn_cmp(&r, &s) >= 0) { bn_sub(&r, &s); dg++; }
    digits[n++] = '0' + dg;
  }
  bn r2 = r; bn_shl(&r2, 1);
  if (bn_cmp(&r2, &s) >= 0) {
    int i = n - 1;
    while (i >= 0 && digits[i] == '9') digits[i--] = '0';
    if (i >= 0) digits[i]++;
    else {
      /* all nines: 0.999 -> 1.000, one more integer digit */
      if (n) { digits[0] = '1'; }
      else { digits[0] = '1'; n = 1; }
      k++;
      if (mode == 1 && n < k + count) digits[n++] = '0';
    }
  }
  *kout = k;
  return n;
}

int dtoa_fixed(double d, int f, char *out, size_t outsz) {
  char *o = out;
  if (d < 0) { *o++ = '-'; d = -d; }
  if (d == 0) {
    *o++ = '0';
    if (f > 0) { *o++ = '.'; for (int i = 0; i < f; i++) *o++ = '0'; }
    *o = 0;
    return 0;
  }
  char dg[1200]; int k;
  int n = exact_digits(d, 1, f, dg, &k);
  /* write integer part */
  if (k <= 0) *o++ = '0';
  else for (int i = 0; i < k; i++) *o++ = i < n ? dg[i] : '0';
  if (f > 0) {
    *o++ = '.';
    for (int i = 0; i < f; i++) {
      int idx = k + i;
      *o++ = (idx >= 0 && idx < n) ? dg[idx] : '0';
    }
  }
  *o = 0;
  (void)outsz;
  return 0;
}

int dtoa_exponential(double d, int f, int auto_f, char *out, size_t outsz) {
  char *o = out;
  if (d < 0) { *o++ = '-'; d = -d; }
  char dg[1200]; int k, n;
  if (d == 0) { n = auto_f ? 1 : f + 1; for (int i = 0; i < n; i++) dg[i] = '0'; k = 1; }
  else if (auto_f) n = dtoa_shortest(d, dg, &k);
  else n = exact_digits(d, 0, f + 1, dg, &k);
  *o++ = dg[0];
  if (n > 1) { *o++ = '.'; memcpy(o, dg + 1, n - 1); o += n - 1; }
  int ex = d == 0 ? 0 : k - 1;
  *o++ = 'e'; *o++ = ex < 0 ? '-' : '+';
  snprintf(o, outsz - (o - out), "%d", ex < 0 ? -ex : ex);
  return 0;
}

int dtoa_precision(double d, int p, char *out, size_t outsz) {
  char *o = out;
  if (d < 0) { *o++ = '-'; d = -d; }
  char dg[1200]; int k, n;
  if (d == 0) { n = p; for (int i = 0; i < p; i++) dg[i] = '0'; k = 1; }
  else n = exact_digits(d, 0, p, dg, &k);
  int e = k - 1;
  if (e < -6 || e >= p) {
    *o++ = dg[0];
    if (p > 1) { *o++ = '.'; memcpy(o, dg + 1, p - 1); o += p - 1; }
    *o++ = 'e'; *o++ = e < 0 ? '-' : '+';
    snprintf(o, outsz - (o - out), "%d", e < 0 ? -e : e);
    return 0;
  }
  if (e >= 0) {
    memcpy(o, dg, e + 1); o += e + 1;
    if (p > e + 1) { *o++ = '.'; memcpy(o, dg + e + 1, p - e - 1); o += p - e - 1; }
  } else {
    *o++ = '0'; *o++ = '.';
    for (int i = 0; i < -e - 1; i++) *o++ = '0';
    memcpy(o, dg, n); o += n;
  }
  *o = 0;
  return 0;
}

void dtoa_radix(double d, int radix, char *out, size_t outsz) {
  static const char dig[] = "0123456789abcdefghijklmnopqrstuvwxyz";
  if (d != d) { snprintf(out, outsz, "NaN"); return; }
  if (isinf(d)) { snprintf(out, outsz, d < 0 ? "-Infinity" : "Infinity"); return; }
  int neg = d < 0;
  if (neg) d = -d;
  double ip = floor(d), fp = d - ip;
  /* fraction digits first: a carry out of them changes the integer part */
  int fd[1100], nf = 0;
  if (fp > 0) {
    double delta = 0.5 * (nextafter(d, INFINITY) - d);
    if (delta <= 0) delta = 5e-324;
    do {
      fp *= radix; delta *= radix;
      int g = (int)floor(fp);
      fp -= g;
      fd[nf++] = g;
    } while (fp >= delta && nf < 1100);
    if (fp > 0.5 || (fp == 0.5 && (fd[nf - 1] & 1))) {
      int i = nf - 1;
      while (i >= 0 && fd[i] == radix - 1) { fd[i] = 0; i--; }
      if (i >= 0) fd[i]++; else ip += 1;
    }
    while (nf && fd[nf - 1] == 0) nf--;
  }
  char ib[1100]; int in = 0;
  if (ip == 0) ib[in++] = '0';
  while (ip > 0 && in < 1100) {
    double q = floor(ip / radix);
    int r = (int)(ip - q * radix);
    if (r < 0) r = 0;
    if (r >= radix) r = radix - 1;
    ib[in++] = dig[r];
    ip = q;
  }
  size_t n = 0;
  if (neg && n + 1 < outsz) out[n++] = '-';
  while (in && n + 1 < outsz) out[n++] = ib[--in];
  if (nf && n + 1 < outsz) out[n++] = '.';
  for (int i = 0; i < nf && n + 1 < outsz; i++) out[n++] = dig[fd[i]];
  out[n] = 0;
}

/* ---- parsing ---- */

#define MAXDIG 780
static const double p10[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
                              1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };

/* compare digits*10^e10 (+ sticky) with (2m+1) * 2^(e2-1) when half=1, or m * 2^e2 */
static int cmp_dec_bin(const char *dg, int nd, int sticky, int e10, uint64_t num, int e2) {
  bn a, b;
  a.n = 0;
  for (int i = 0; i < nd; i += 9) {
    uint32_t chunk = 0, mul = 1;
    for (int j = i; j < nd && j < i + 9; j++) { chunk = chunk * 10 + (dg[j] - '0'); mul *= 10; }
    bn_mul_small(&a, mul);
    if (!a.n && chunk) bn_set(&a, chunk); else bn_add_small(&a, chunk);
  }
  bn_set(&b, num);
  if (e10 >= 0) bn_mul_pow5(&a, e10); else bn_mul_pow5(&b, -e10);
  int p2 = e10 - e2;
  if (p2 >= 0) bn_shl(&a, p2); else bn_shl(&b, -p2);
  int c = bn_cmp(&a, &b);
  if (c == 0 && sticky) c = 1;
  return c;
}

double js_strtod(const char *s, const char **end) {
  const char *p = s;
  int neg = 0;
  if (*p == '+' || *p == '-') neg = *p++ == '-';
  char dg[MAXDIG];
  int nd = 0, sticky = 0, e10 = 0, any = 0;
  while (*p == '0') { p++; any = 1; }
  while (*p >= '0' && *p <= '9') {
    any = 1;
    if (nd < MAXDIG) dg[nd++] = *p; else { e10++; if (*p != '0') sticky = 1; }
    p++;
  }
  if (*p == '.') {
    const char *q = p + 1;
    if (any || (*q >= '0' && *q <= '9')) {
      p++;
      if (!nd) while (*p == '0') { p++; e10--; any = 1; }
      while (*p >= '0' && *p <= '9') {
        any = 1;
        if (nd < MAXDIG) { dg[nd++] = *p; e10--; } else if (*p != '0') sticky = 1;
        p++;
      }
    }
  }
  if (!any) { if (end) *end = s; return 0; }
  if (*p == 'e' || *p == 'E') {
    const char *q = p + 1;
    int eneg = 0;
    if (*q == '+' || *q == '-') eneg = *q++ == '-';
    if (*q >= '0' && *q <= '9') {
      long ev = 0;
      while (*q >= '0' && *q <= '9') { if (ev < 100000) ev = ev * 10 + (*q - '0'); q++; }
      e10 += eneg ? -ev : ev;
      p = q;
    }
  }
  if (end) *end = p;
  while (nd && dg[nd - 1] == '0') { nd--; e10++; }
  if (!nd) return neg ? -0.0 : 0.0;
  if (nd + e10 > 310) return neg ? -INFINITY : INFINITY;
  if (nd + e10 < -326) return neg ? -0.0 : 0.0;
  uint64_t m = 0;
  int take = nd < 19 ? nd : 19;
  for (int i = 0; i < take; i++) m = m * 10 + (dg[i] - '0');
  int me = e10 + (nd - take);
  if (nd <= 15 && !sticky && me >= -22 && me <= 22) {
    double v = (double)m;
    v = me >= 0 ? v * p10[me] : v / p10[-me];
    return neg ? -v : v;
  }
  /* first guess */
  double z = (double)m;
  int k = me;
  while (k > 0) { int c = k > 22 ? 22 : k; z *= p10[c]; k -= c; }
  while (k < 0) {
    int c = -k > 22 ? 22 : -k;
    if (z < 1e-280) { z *= 1e30; z /= p10[c]; z /= 1e30; } else z /= p10[c];
    k += c;
  }
  if (z > 1.7976931348623157e308) z = 1.7976931348623157e308;
  for (int iter = 0; iter < 100; iter++) {
    if (z == 0) {
      /* compare with half the smallest subnormal */
      if (cmp_dec_bin(dg, nd, sticky, e10, 1, -1075) > 0) { z = 4.9406564584124654e-324; continue; }
      break;
    }
    uint64_t f; int e2;
    decompose(z, &f, &e2);
    int cu = cmp_dec_bin(dg, nd, sticky, e10, 2 * f + 1, e2 - 1);
    if (cu > 0 || (cu == 0 && (f & 1))) {
      if (z == 1.7976931348623157e308) { z = INFINITY; break; }
      z = nextafter(z, INFINITY); continue;
    }
    int cl;
    if (f == (1ull << 52) && e2 > -1074) cl = cmp_dec_bin(dg, nd, sticky, e10, 4 * f - 1, e2 - 2);
    else cl = cmp_dec_bin(dg, nd, sticky, e10, 2 * f - 1, e2 - 1);
    if (cl < 0 || (cl == 0 && (f & 1))) { z = nextafter(z, 0); continue; }
    break;
  }
  return neg ? -z : z;
}
