/* QR code decoder, ISO/IEC 18004 model 2, versions 1 to 40.
 *
 * The detector follows the well-tried approach of ZXing's QR reader:
 *  1. Threshold the image in 8x8 blocks, each against the mean of the 5x5
 *     blocks around it, so uneven light does not matter.
 *  2. Scan rows for the 1:1:3:1:1 dark/light runs of a finder pattern,
 *     confirm each hit vertically, horizontally and diagonally, and merge
 *     hits on the same finder.
 *  3. Take three finders that form an isosceles right triangle, estimate
 *     the module size and the symbol size, find the alignment pattern
 *     near the bottom-right corner, and sample the module grid through
 *     the homography those four points define.
 * The grid is then read as the standard says: format and version
 * information (nearest BCH codeword), mask, codeword order, block
 * interleaving, Reed-Solomon correction per block, and the numeric,
 * alphanumeric and byte segments of the payload. */
#include "qr.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef QR_DEBUG
#include <stdio.h>
#define DBG(...) fprintf(stderr, __VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif

/* ---- symbol structure ---- */

/* Error correction levels are indexed L, M, Q, H. */
enum { ECL_L, ECL_M, ECL_Q, ECL_H };

/* Error correction codewords per block, by level and version (ISO 18004 table 9). */
static const int8_t ECC_PER_BLOCK[4][41] = {
    {-1, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28,
     28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26,
     26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30,
     28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28,
     30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},
};

/* Number of error correction blocks, by level and version. */
static const int8_t NUM_BLOCKS[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4, 4, 4, 4, 4, 6, 6, 6, 6, 7, 8,
     8, 9, 9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5, 5, 8, 9, 9, 10, 10, 11, 13, 14, 16,
     17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8, 8, 10, 12, 16, 12, 17, 16, 18, 21, 20,
     23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25,
     25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},
};

/* Level from its two format bits: 00 M, 01 L, 10 H, 11 Q. */
static const int ECL_OF_BITS[4] = {ECL_M, ECL_L, ECL_H, ECL_Q};

/* Modules that carry codewords (and remainder bits). */
static int raw_modules(int ver)
{
    int n = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int na = ver / 7 + 2;
        n -= (25 * na - 10) * na - 55;
        if (ver >= 7) n -= 36;
    }
    return n;
}

/* Row and column centres of the alignment patterns. Returns how many. */
static int align_pos(int ver, int pos[7])
{
    int n, step, i;
    if (ver == 1) return 0;
    n = ver / 7 + 2;
    step = ver == 32 ? 26 : (ver * 4 + n * 2 + 1) / (n * 2 - 2) * 2;
    pos[0] = 6;
    for (i = n - 1; i >= 1; i--) pos[i] = ver * 4 + 10 - (n - 1 - i) * step;
    return n;
}

static int format_code(int data) /* 5 bits in, 15 bits out */
{
    int rem = data, i;
    for (i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    return (data << 10 | rem) ^ 0x5412;
}

static int version_code(int ver) /* 6 bits in, 18 bits out */
{
    int rem = ver, i;
    for (i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    return ver << 12 | rem;
}

static int popcount(unsigned v)
{
    int n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

static int mask_bit(int mask, int x, int y)
{
    switch (mask) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return x * y % 2 + x * y % 3 == 0;
    case 6: return (x * y % 2 + x * y % 3) % 2 == 0;
    default: return ((x + y) % 2 + x * y % 3) % 2 == 0;
    }
}

static void mark_rect(uint8_t *f, int dim, int x, int y, int w, int h)
{
    int i, j;
    for (j = y; j < y + h; j++)
        for (i = x; i < x + w; i++) f[j * dim + i] = 1;
}

/* Sets f[y * dim + x] for every module that is not data. */
static void mark_function(uint8_t *f, int ver)
{
    int dim = 17 + 4 * ver, pos[7], n, i, j;
    memset(f, 0, (size_t)dim * dim);
    mark_rect(f, dim, 0, 0, 9, 9);       /* finders, separators and format info */
    mark_rect(f, dim, dim - 8, 0, 8, 9);
    mark_rect(f, dim, 0, dim - 8, 9, 8);
    mark_rect(f, dim, 6, 0, 1, dim);     /* timing */
    mark_rect(f, dim, 0, 6, dim, 1);
    n = align_pos(ver, pos);
    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++)
            if (!((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)))
                mark_rect(f, dim, pos[i] - 2, pos[j] - 2, 5, 5);
    if (ver >= 7) {
        mark_rect(f, dim, dim - 11, 0, 3, 6);
        mark_rect(f, dim, 0, dim - 11, 6, 3);
    }
}

/* ---- Reed-Solomon over GF(256), polynomial 0x11D, roots a^0 .. a^(n-1) ---- */

static uint8_t gf_exp[512], gf_log[256];

static void gf_init(void)
{
    int i, x = 1;
    if (gf_exp[0]) return;
    for (i = 0; i < 255; i++) {
        gf_exp[i] = (uint8_t)x;
        gf_log[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11D;
    }
    for (i = 255; i < 512; i++) gf_exp[i] = gf_exp[i - 255];
}

static uint8_t gf_mul(int a, int b) { return a && b ? gf_exp[gf_log[a] + gf_log[b]] : 0; }
static uint8_t gf_div(int a, int b) { return a ? gf_exp[gf_log[a] + 255 - gf_log[b]] : 0; }

/* Corrects c[0..n-1] in place: c[0] is the coefficient of x^(n-1) and the
 * last ecc bytes are the check bytes. Returns the number of corrected
 * bytes, or -1 if there are too many errors. */
static int rs_correct(uint8_t *c, int n, int ecc)
{
    uint8_t s[64], lam[64], b[64], t[64], om[64];
    int i, j, r, len = 0, m = 1, nerr = 0, pos[32], any = 0;
    uint8_t bb = 1;
    if (ecc <= 0 || ecc > 62 || n > 255 || n <= ecc) return -1;
    for (j = 0; j < ecc; j++) {
        uint8_t v = 0;
        for (i = 0; i < n; i++) v = gf_mul(v, gf_exp[j]) ^ c[i];
        s[j] = v;
        any |= v;
    }
    if (!any) return 0;

    /* Berlekamp-Massey: the error locator lam */
    memset(lam, 0, sizeof lam);
    memset(b, 0, sizeof b);
    lam[0] = b[0] = 1;
    for (r = 0; r < ecc; r++) {
        uint8_t d = s[r], coef;
        for (i = 1; i <= len; i++) d ^= gf_mul(lam[i], s[r - i]);
        if (!d) { m++; continue; }
        coef = gf_div(d, bb);
        memcpy(t, lam, sizeof t);
        for (i = 0; i + m <= ecc; i++) lam[i + m] ^= gf_mul(coef, b[i]);
        if (2 * len <= r) {
            len = r + 1 - len;
            memcpy(b, t, sizeof b);
            bb = d;
            m = 1;
        } else {
            m++;
        }
    }
    if (2 * len > ecc || len > 31) return -1;

    /* Chien search: byte i is wrong where lam(a^-(n-1-i)) = 0 */
    for (i = 0; i < n; i++) {
        int p = n - 1 - i;
        uint8_t xi = gf_exp[(255 - p) % 255], v = 0;
        for (j = len; j >= 0; j--) v = gf_mul(v, xi) ^ lam[j];
        if (!v) {
            if (nerr >= 31) return -1;
            pos[nerr++] = i;
        }
    }
    if (nerr != len) return -1;

    /* Forney: magnitude = X * om(X^-1) / lam'(X^-1), with om = s * lam mod x^ecc */
    for (i = 0; i < ecc; i++) {
        uint8_t v = 0;
        for (j = 0; j <= i && j <= len; j++) v ^= gf_mul(lam[j], s[i - j]);
        om[i] = v;
    }
    for (i = 0; i < nerr; i++) {
        int p = n - 1 - pos[i];
        uint8_t xi = gf_exp[(255 - p) % 255], num = 0, den = 0, xp = 1;
        for (j = 0; j < ecc; j++) {
            num ^= gf_mul(om[j], xp);
            xp = gf_mul(xp, xi);
        }
        xp = 1;
        for (j = 1; j <= len; j += 2) { /* odd terms of the formal derivative */
            den ^= gf_mul(lam[j], xp);
            xp = gf_mul(xp, gf_mul(xi, xi));
        }
        if (!den) return -1;
        c[pos[i]] ^= gf_mul(gf_exp[p], gf_div(num, den));
    }
    return nerr;
}

/* ---- payload ---- */

static int read_bits(const uint8_t *d, int nbits, int *pos, int n)
{
    int v = 0;
    if (*pos + n > nbits) return -1;
    while (n--) {
        v = v << 1 | (d[*pos >> 3] >> (7 - (*pos & 7)) & 1);
        (*pos)++;
    }
    return v;
}

static int decode_payload(const uint8_t *d, int ndata, int ver, char *out, size_t cap)
{
    static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";
    static const int W_NUM[3] = {10, 12, 14}, W_ALNUM[3] = {9, 11, 13}, W_BYTE[3] = {8, 16, 16},
                     W_KANJI[3] = {8, 10, 12};
    int nbits = ndata * 8, pos = 0, r = ver <= 9 ? 0 : ver <= 26 ? 1 : 2, cnt, v;
    size_t n = 0;
#define BITS(k) do { if ((v = read_bits(d, nbits, &pos, (k))) < 0) return -1; } while (0)
#define PUT(ch) do { if (n + 1 >= cap) return -1; out[n++] = (char)(ch); } while (0)
    while (nbits - pos >= 4) {
        int mode;
        BITS(4);
        mode = v;
        if (mode == 0) break; /* terminator */
        switch (mode) {
        case 1: /* numeric */
            BITS(W_NUM[r]);
            for (cnt = v; cnt >= 3; cnt -= 3) {
                BITS(10);
                if (v > 999) return -1;
                PUT('0' + v / 100); PUT('0' + v / 10 % 10); PUT('0' + v % 10);
            }
            if (cnt == 2) {
                BITS(7);
                if (v > 99) return -1;
                PUT('0' + v / 10); PUT('0' + v % 10);
            } else if (cnt == 1) {
                BITS(4);
                if (v > 9) return -1;
                PUT('0' + v);
            }
            break;
        case 2: /* alphanumeric */
            BITS(W_ALNUM[r]);
            for (cnt = v; cnt >= 2; cnt -= 2) {
                BITS(11);
                if (v >= 45 * 45) return -1;
                PUT(ALNUM[v / 45]); PUT(ALNUM[v % 45]);
            }
            if (cnt == 1) {
                BITS(6);
                if (v >= 45) return -1;
                PUT(ALNUM[v]);
            }
            break;
        case 4: /* bytes, taken to be UTF-8 */
            BITS(W_BYTE[r]);
            for (cnt = v; cnt > 0; cnt--) {
                BITS(8);
                PUT(v);
            }
            break;
        case 8: /* kanji: not used by authenticator links */
            BITS(W_KANJI[r]);
            for (cnt = v; cnt > 0; cnt--) {
                BITS(13);
                PUT('?');
            }
            break;
        case 7: /* ECI designator: 1, 2 or 3 bytes; the payload is read as UTF-8 anyway */
            BITS(8);
            if ((v & 0x80) == 0) break;
            if ((v & 0xC0) == 0x80) { BITS(8); break; }
            if ((v & 0xE0) == 0xC0) { BITS(16); break; }
            return -1;
        case 3: BITS(16); break; /* structured append header */
        case 5: break;           /* FNC1, first position */
        case 9: BITS(8); break;  /* FNC1, second position */
        default: return -1;
        }
    }
#undef BITS
#undef PUT
    out[n] = 0;
    return (int)n;
}

/* ---- reading a sampled grid ---- */

#define M(x, y) (g[(y) * dim + (x)])

static int read_format(const uint8_t *g, int dim, int *ecl, int *mask)
{
    int b1 = 0, b2 = 0, i, best = -1, bestd = 99;
    for (i = 0; i <= 5; i++) b1 |= M(8, i) << i;
    b1 |= M(8, 7) << 6 | M(8, 8) << 7 | M(7, 8) << 8;
    for (i = 9; i < 15; i++) b1 |= M(14 - i, 8) << i;
    for (i = 0; i < 8; i++) b2 |= M(dim - 1 - i, 8) << i;
    for (i = 8; i < 15; i++) b2 |= M(8, dim - 15 + i) << i;
    for (i = 0; i < 32; i++) {
        int c = format_code(i), d1 = popcount((unsigned)(c ^ b1)), d2 = popcount((unsigned)(c ^ b2));
        int d = d1 < d2 ? d1 : d2;
        if (d < bestd) { bestd = d; best = i; }
    }
    if (bestd > 3) return -1;
    *ecl = ECL_OF_BITS[best >> 3];
    *mask = best & 7;
    return 0;
}

static int read_version(const uint8_t *g, int dim)
{
    int v1 = 0, v2 = 0, i, best = -1, bestd = 99;
    for (i = 0; i < 18; i++) {
        v1 |= M(dim - 11 + i % 3, i / 3) << i;
        v2 |= M(i / 3, dim - 11 + i % 3) << i;
    }
    for (i = 7; i <= 40; i++) {
        int c = version_code(i), d1 = popcount((unsigned)(c ^ v1)), d2 = popcount((unsigned)(c ^ v2));
        int d = d1 < d2 ? d1 : d2;
        if (d < bestd) { bestd = d; best = i; }
    }
    return bestd <= 3 ? best : -1;
}

/* Decodes the dim x dim grid g (1 = dark). Returns the payload length, -1
 * on failure, or -2 on failure when the version information names
 * another size, which is then stored in *other_dim. The size is not
 * taken from the version information outright: misread, it can name a
 * wrong one, while a wrong size never gets past Reed-Solomon. */
static int decode_grid(const uint8_t *g, int dim, char *out, size_t cap, int *other_dim)
{
    int ver = (dim - 17) / 4, ecl, mask, raw, nb, ecc, nshort, slen, i, j, k, x, y, right;
    int ndata = 0, ret = -1, vinfo = 0;
    uint8_t *f = NULL, *cw = NULL, *data = NULL, blk[256];

    if (ver < 1 || ver > 40 || dim != 17 + 4 * ver) return -1;
    if (read_format(g, dim, &ecl, &mask) < 0) { DBG("  format unreadable\n"); return -1; }
    if (ver >= 7) {
        vinfo = read_version(g, dim);
        if (vinfo != ver) DBG("  version information says %d\n", vinfo);
    }
    raw = raw_modules(ver) / 8;
    nb = NUM_BLOCKS[ecl][ver];
    ecc = ECC_PER_BLOCK[ecl][ver];
    nshort = nb - raw % nb;
    slen = raw / nb; /* codewords in a short block; long blocks have one more data byte */

    f = malloc((size_t)dim * dim);
    cw = calloc((size_t)raw, 1);
    data = malloc((size_t)raw);
    if (!f || !cw || !data) goto out;
    mark_function(f, ver);

    /* codewords, two columns at a time from the right, snaking up and down */
    k = 0;
    for (right = dim - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5; /* skip the vertical timing pattern */
        for (i = 0; i < dim; i++)
            for (j = 0; j < 2; j++) {
                x = right - j;
                y = ((right + 1) & 2) == 0 ? dim - 1 - i : i;
                if (!f[y * dim + x] && k < raw * 8) {
                    if (M(x, y) ^ mask_bit(mask, x, y)) cw[k >> 3] |= (uint8_t)(0x80 >> (k & 7));
                    k++;
                }
            }
    }

    /* Blocks are interleaved byte by byte: data bytes first, the long blocks'
     * extra data byte after all others, then the check bytes. */
    for (j = 0; j < nb; j++) {
        int dl = slen - ecc + (j >= nshort), len = dl + ecc;
        k = 0;
        for (i = 0; i < dl; i++) blk[k++] = cw[i < slen - ecc ? i * nb + j : (slen - ecc) * nb + (j - nshort)];
        for (i = 0; i < ecc; i++) blk[k++] = cw[(slen - ecc) * nb + (nb - nshort) + i * nb + j];
        if (rs_correct(blk, len, ecc) < 0) {
            DBG("  block %d of %d uncorrectable (v%d level %d mask %d)\n", j, nb, ver, ecl, mask);
            goto out;
        }
        memcpy(data + ndata, blk, (size_t)dl);
        ndata += dl;
    }
    ret = decode_payload(data, ndata, ver, out, cap);
out:
    free(f);
    free(cw);
    free(data);
    if (ret < 0 && vinfo >= 7 && vinfo != ver) {
        *other_dim = 17 + 4 * vinfo;
        return -2;
    }
    return ret;
}

#undef M

/* ---- binarizing ---- */

typedef struct {
    uint8_t *px;   /* 1 = dark */
    uint8_t *mark; /* scratch for flood fills, all 0 between fills */
    int w, h;
} bmap;

#define DARK(b, x, y) ((b)->px[(size_t)(y) * (b)->w + (x)])

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int binarize(const uint8_t *img, int w, int h, int stride, uint8_t *out)
{
    int bw = (w + 7) >> 3, bh = (h + 7) >> 3, bx, by, x, y;
    int *bp = malloc((size_t)bw * bh * sizeof *bp);
    if (!bp) return -1;
    for (by = 0; by < bh; by++)
        for (bx = 0; bx < bw; bx++) {
            int x0 = bx * 8 < w - 8 ? bx * 8 : w - 8, y0 = by * 8 < h - 8 ? by * 8 : h - 8;
            int sum = 0, mn = 255, mx = 0, avg;
            for (y = y0; y < y0 + 8; y++) {
                const uint8_t *p = img + (size_t)y * stride + x0;
                for (x = 0; x < 8; x++) {
                    sum += p[x];
                    if (p[x] < mn) mn = p[x];
                    if (p[x] > mx) mx = p[x];
                }
            }
            avg = sum >> 6;
            if (mx - mn <= 24) {
                /* A flat block: assume background, unless it is darker than
                 * what its neighbours took for dark. */
                avg = mn / 2;
                if (bx > 0 && by > 0) {
                    int nb = (bp[(by - 1) * bw + bx] + 2 * bp[by * bw + bx - 1] + bp[(by - 1) * bw + bx - 1]) / 4;
                    if (mn < nb) avg = nb;
                }
            }
            bp[by * bw + bx] = avg;
        }
    for (by = 0; by < bh; by++)
        for (bx = 0; bx < bw; bx++) {
            int cx = clampi(bx, 2, bw - 3), cy = clampi(by, 2, bh - 3), sum = 0, i, j, t;
            int x0 = bx * 8 < w - 8 ? bx * 8 : w - 8, y0 = by * 8 < h - 8 ? by * 8 : h - 8;
            for (j = -2; j <= 2; j++)
                for (i = -2; i <= 2; i++) sum += bp[(cy + j) * bw + cx + i];
            t = sum / 25;
            for (y = y0; y < y0 + 8; y++) {
                const uint8_t *p = img + (size_t)y * stride + x0;
                uint8_t *o = out + (size_t)y * w + x0;
                for (x = 0; x < 8; x++) o[x] = p[x] <= t;
            }
        }
    free(bp);
    return 0;
}

/* ---- finder patterns ---- */

typedef struct {
    float x, y, size; /* centre and module size in pixels */
    int n;            /* how many scans hit it */
} cand;

#define MAX_CAND 40

typedef struct {
    const bmap *b;
    cand c[MAX_CAND];
    int n;
} finders;

/* Runs in the ratio 1:1:3:1:1, each within tol of a module. */
static int ratio_ok(const int s[5], float tol)
{
    int i, total = 0;
    float m, v;
    for (i = 0; i < 5; i++) {
        if (!s[i]) return 0;
        total += s[i];
    }
    if (total < 7) return 0;
    m = total / 7.0f;
    v = m * tol;
    return fabsf(m - s[0]) < v && fabsf(m - s[1]) < v && fabsf(3 * m - s[2]) < 3 * v &&
           fabsf(m - s[3]) < v && fabsf(m - s[4]) < v;
}

/* Counts the runs through (x, y) along (dx, dy) both ways. Returns how far
 * the centre of the pattern is from (x, y) along that line, or NAN, and
 * stores the pattern's width in *width. */
static float cross_check(const bmap *b, int x, int y, int dx, int dy, int maxc, int total, int *width)
{
    int s[5] = {0, 0, 0, 0, 0}, t, sum;
#define IN(t) (x + (t) * dx >= 0 && x + (t) * dx < b->w && y + (t) * dy >= 0 && y + (t) * dy < b->h)
#define AT(t) DARK(b, x + (t) * dx, y + (t) * dy)
    for (t = 0; IN(-t) && AT(-t); t++) s[2]++;
    if (!IN(-t)) return NAN;
    for (; IN(-t) && !AT(-t) && s[1] <= maxc; t++) s[1]++;
    if (!IN(-t) || s[1] > maxc) return NAN;
    for (; IN(-t) && AT(-t) && s[0] <= maxc; t++) s[0]++;
    if (s[0] > maxc) return NAN;
    for (t = 1; IN(t) && AT(t); t++) s[2]++;
    if (!IN(t)) return NAN;
    for (; IN(t) && !AT(t) && s[3] < maxc; t++) s[3]++;
    if (!IN(t) || s[3] >= maxc) return NAN;
    for (; IN(t) && AT(t) && s[4] < maxc; t++) s[4]++;
    if (s[4] >= maxc) return NAN;
#undef IN
#undef AT
    sum = s[0] + s[1] + s[2] + s[3] + s[4];
    if (5 * abs(sum - total) >= 2 * total) return NAN;
    *width = sum;
    return ratio_ok(s, 0.5f) ? (float)(t - s[4] - s[3]) - s[2] / 2.0f : NAN;
}

/* The same along the diagonal, more leniently. Returns the width in
 * diagonal steps, or 0. */
static int diagonal_check(const bmap *b, int x, int y)
{
    int s[5] = {0, 0, 0, 0, 0}, t;
    for (t = 0; x >= t && y >= t && DARK(b, x - t, y - t); t++) s[2]++;
    if (!s[2]) return 0;
    for (; x >= t && y >= t && !DARK(b, x - t, y - t); t++) s[1]++;
    if (!s[1]) return 0;
    for (; x >= t && y >= t && DARK(b, x - t, y - t); t++) s[0]++;
    if (!s[0]) return 0;
    for (t = 1; x + t < b->w && y + t < b->h && DARK(b, x + t, y + t); t++) s[2]++;
    for (; x + t < b->w && y + t < b->h && !DARK(b, x + t, y + t); t++) s[3]++;
    if (!s[3]) return 0;
    for (; x + t < b->w && y + t < b->h && DARK(b, x + t, y + t); t++) s[4]++;
    if (!s[4]) return 0;
    return ratio_ok(s, 0.75f) ? s[0] + s[1] + s[2] + s[3] + s[4] : 0;
}

/* A row scan ending at column end of row y saw runs s. Returns 1 if they
 * belong to a finder, which is then added or merged. */
static int found_center(finders *f, const int s[5], int y, int end)
{
    int total = s[0] + s[1] + s[2] + s[3] + s[4], i, vw, hw, dw;
    float cx = (float)(end - s[4] - s[3]) - s[2] / 2.0f, cy, off, size;
    off = cross_check(f->b, (int)cx, y, 0, 1, s[2], total, &vw);
    if (isnan(off)) return 0;
    cy = (float)y + off;
    off = cross_check(f->b, (int)cx, (int)cy, 1, 0, s[2], total, &hw);
    if (isnan(off)) return 0;
    cx = (float)(int)cx + off;
    if (!(dw = diagonal_check(f->b, (int)cx, (int)cy))) return 0;
    /* A finder seen at an angle looks wider along rows and columns; of the
     * three widths the smallest is within 8% of the true one. */
    size = fminf(fminf((float)vw, (float)hw), dw * 1.41421f) / 7.0f;
    for (i = 0; i < f->n; i++) {
        cand *c = &f->c[i];
        if (fabsf(cy - c->y) <= size && fabsf(cx - c->x) <= size) {
            float d = fabsf(size - c->size);
            if (d <= 1.0f || d <= c->size) {
                c->x = (c->n * c->x + cx) / (c->n + 1);
                c->y = (c->n * c->y + cy) / (c->n + 1);
                c->size = (c->n * c->size + size) / (c->n + 1);
                c->n++;
                return 1;
            }
        }
    }
    if (f->n < MAX_CAND) {
        cand *c = &f->c[f->n++];
        c->x = cx;
        c->y = cy;
        c->size = size;
        c->n = 1;
    }
    return 1;
}

static void scan_finders(finders *f)
{
    const bmap *b = f->b;
    int x, y, s[5], st;
    for (y = 1; y < b->h; y += 2) {
        memset(s, 0, sizeof s);
        st = 0;
        for (x = 0; x < b->w; x++) {
            if (DARK(b, x, y)) {
                if (st & 1) st++;
                s[st]++;
            } else if (st & 1) {
                s[st]++;
            } else if (st < 4) {
                s[++st]++;
            } else if (ratio_ok(s, 0.5f) && found_center(f, s, y, x)) {
                memset(s, 0, sizeof s);
                st = 0;
            } else {
                s[0] = s[2]; s[1] = s[3]; s[2] = s[4]; s[3] = 1; s[4] = 0;
                st = 3;
            }
        }
        if (st == 4 && ratio_ok(s, 0.5f)) found_center(f, s, y, b->w);
    }
}

/* ---- geometry ---- */

static float dist(cand a, cand b) { return hypotf(a.x - b.x, a.y - b.y); }

/* Length of the dark-light-dark run from (fx, fy) towards (tx, ty): from
 * a finder's centre to the far edge of its outer ring, 3.5 modules. */
static float bwb_run(const bmap *b, int fx, int fy, int tx, int ty)
{
    int steep = abs(ty - fy) > abs(tx - fx), dx, dy, err, xs, ys, x, y, st = 0, lim, t;
    if (steep) {
        t = fx; fx = fy; fy = t;
        t = tx; tx = ty; ty = t;
    }
    dx = abs(tx - fx);
    dy = abs(ty - fy);
    err = -dx / 2;
    xs = fx < tx ? 1 : -1;
    ys = fy < ty ? 1 : -1;
    lim = tx + xs;
    for (x = fx, y = fy; x != lim; x += xs) {
        int rx = steep ? y : x, ry = steep ? x : y;
        if ((st == 1) == DARK(b, rx, ry)) {
            if (st == 2) return hypotf((float)(x - fx), (float)(y - fy));
            st++;
        }
        err += dy;
        if (err > 0) {
            if (y == ty) break;
            y += ys;
            err -= dx;
        }
    }
    if (st == 2) return hypotf((float)(tx + xs - fx), (float)(ty - fy));
    return NAN;
}

static float bwb_both(const bmap *b, int fx, int fy, int tx, int ty)
{
    float r = bwb_run(b, fx, fy, tx, ty), scale = 1.0f;
    int ox = fx - (tx - fx), oy;
    if (ox < 0) {
        scale = fx / (float)(fx - ox);
        ox = 0;
    } else if (ox >= b->w) {
        scale = (b->w - 1 - fx) / (float)(ox - fx);
        ox = b->w - 1;
    }
    oy = (int)(fy - (ty - fy) * scale);
    scale = 1.0f;
    if (oy < 0) {
        scale = fy / (float)(fy - oy);
        oy = 0;
    } else if (oy >= b->h) {
        scale = (b->h - 1 - fy) / (float)(oy - fy);
        oy = b->h - 1;
    }
    ox = (int)(fx + (ox - fx) * scale);
    return r + bwb_run(b, fx, fy, ox, oy) - 1.0f;
}

static float module_size_one_way(const bmap *b, cand p, cand q)
{
    float e1 = bwb_both(b, (int)p.x, (int)p.y, (int)q.x, (int)q.y);
    float e2 = bwb_both(b, (int)q.x, (int)q.y, (int)p.x, (int)p.y);
    if (isnan(e1)) return e2 / 7.0f;
    if (isnan(e2)) return e1 / 7.0f;
    return (e1 + e2) / 14.0f;
}

/* ---- homography ---- */

/* x = (h0 u + h1 v + h2) / (h6 u + h7 v + 1), y = (h3 u + h4 v + h5) / (same) */
typedef struct {
    double h[8];
} homog;

static void homog_map(const homog *H, double u, double v, double *x, double *y)
{
    const double *h = H->h;
    double z = h[6] * u + h[7] * v + 1.0;
    *x = (h[0] * u + h[1] * v + h[2]) / z;
    *y = (h[3] * u + h[4] * v + h[5]) / z;
}

/* Solves the m x m system in a (augmented with the right-hand side). */
static int solve(double a[8][9], int m, double *out)
{
    int i, j, k;
    for (i = 0; i < m; i++) {
        int p = i;
        for (j = i + 1; j < m; j++)
            if (fabs(a[j][i]) > fabs(a[p][i])) p = j;
        if (fabs(a[p][i]) < 1e-12) return 0;
        if (p != i)
            for (k = 0; k <= m; k++) {
                double t = a[i][k];
                a[i][k] = a[p][k];
                a[p][k] = t;
            }
        for (j = 0; j < m; j++) {
            double f;
            if (j == i) continue;
            f = a[j][i] / a[i][i];
            for (k = i; k <= m; k++) a[j][k] -= f * a[i][k];
        }
    }
    for (i = 0; i < m; i++) out[i] = a[i][m] / a[i][i];
    return 1;
}

/* Least-squares fit of the map taking the n points src (u, v pairs) to
 * dst (x, y pairs): affine (h6 = h7 = 0) or a full homography. With 3
 * points for affine or 4 for a homography it is the exact map.
 * Coordinates are scaled to about 1 first, to keep the normal equations
 * well conditioned. */
static int homog_fit(homog *H, const double *src, const double *dst, int n, int affine)
{
    double a[8][9], su = 0, sx = 0, r[2][9], p[8];
    int m = affine ? 6 : 8, i, j, k, e;
    for (i = 0; i < n; i++) {
        su = fmax(su, fmax(fabs(src[2 * i]), fabs(src[2 * i + 1])));
        sx = fmax(sx, fmax(fabs(dst[2 * i]), fabs(dst[2 * i + 1])));
    }
    if (su <= 0 || sx <= 0 || n < (affine ? 3 : 4)) return 0;
    memset(a, 0, sizeof a);
    for (i = 0; i < n; i++) {
        double u = src[2 * i] / su, v = src[2 * i + 1] / su, x = dst[2 * i] / sx, y = dst[2 * i + 1] / sx;
        double r0[9] = {u, v, 1, 0, 0, 0, -u * x, -v * x, x};
        double r1[9] = {0, 0, 0, u, v, 1, -u * y, -v * y, y};
        memcpy(r[0], r0, sizeof r0);
        memcpy(r[1], r1, sizeof r1);
        if (affine) { /* drop the two perspective columns */
            r[0][6] = r[0][8]; r[1][6] = r[1][8];
        }
        for (e = 0; e < 2; e++)
            for (j = 0; j < m; j++) {
                for (k = 0; k < m; k++) a[j][k] += r[e][j] * r[e][k];
                a[j][m] += r[e][j] * r[e][m];
            }
    }
    if (!solve(a, m, p)) return 0;
    if (affine) p[6] = p[7] = 0;
    for (i = 0; i < 6; i++) H->h[i] = p[i] * (i % 3 == 2 ? sx : sx / su);
    H->h[6] = p[6] / su;
    H->h[7] = p[7] / su;
    return 1;
}

/* ---- alignment patterns ---- */

/* How many of the 25 modules of an alignment pattern centred at (cx, cy),
 * with module steps du and dv, have the right colour. */
static int align_score(const bmap *b, double cx, double cy, const double du[2], const double dv[2])
{
    int k, l, s = 0;
    for (l = -2; l <= 2; l++)
        for (k = -2; k <= 2; k++) {
            double x = cx + k * du[0] + l * dv[0], y = cy + k * du[1] + l * dv[1];
            int ix = (int)floor(x), iy = (int)floor(y), ring = abs(k) > abs(l) ? abs(k) : abs(l);
            int dark = ix >= 0 && iy >= 0 && ix < b->w && iy < b->h && DARK(b, ix, iy);
            s += dark == (ring != 1);
        }
    return s;
}

/* Looks for an alignment pattern within radius modules of the image
 * point (px, py), by matching the whole 5x5 pattern along module steps
 * du and dv. Those are estimates, so each is also tried 12% shorter and
 * longer. The centre is the middle of the best-matching spots. */
static int find_alignment(const bmap *b, const double du0[2], const double dv0[2], double px, double py,
                          double radius, double *ax, double *ay)
{
    static const double SCALE[3] = {1.0, 0.88, 1.14};
    double sx = 0, sy = 0, du[2], dv[2];
    int best = 0, nbest = 0, i, j, n, a, c;
    n = (int)ceil(radius * fmax(hypot(du0[0], du0[1]), hypot(dv0[0], dv0[1])));
    if (n > 80) n = 80;
    for (a = 0; a < 3; a++)
        for (c = 0; c < 3; c++) {
            du[0] = du0[0] * SCALE[a];
            du[1] = du0[1] * SCALE[a];
            dv[0] = dv0[0] * SCALE[c];
            dv[1] = dv0[1] * SCALE[c];
            for (j = -n; j <= n; j++)
                for (i = -n; i <= n; i++) {
                    int s = align_score(b, px + i, py + j, du, dv);
                    if (s > best) {
                        best = s;
                        nbest = 1;
                        sx = i;
                        sy = j;
                    } else if (s == best) {
                        nbest++;
                        sx += i;
                        sy += j;
                    }
                }
            if (best == 25 && a == 0 && c == 0) goto done; /* the estimate was good enough */
        }
done:
    if (best < 23) {
        DBG("     best score %d\n", best);
        return 0;
    }
    *ax = px + sx / nbest;
    *ay = py + sy / nbest;
    return 1;
}

/* Samples the centre of every module. Points up to two pixels outside the
 * image are pulled in; anything further means the geometry is wrong. */
static int sample_grid(const bmap *b, const homog *H, int dim, uint8_t *g)
{
    int x, y;
    for (y = 0; y < dim; y++)
        for (x = 0; x < dim; x++) {
            double px, py;
            int ix, iy;
            homog_map(H, x + 0.5, y + 0.5, &px, &py);
            if (!(px > -2 && py > -2 && px < b->w + 2 && py < b->h + 2)) return 0;
            ix = clampi((int)floor(px), 0, b->w - 1);
            iy = clampi((int)floor(py), 0, b->h - 1);
            g[y * dim + x] = DARK(b, ix, iy);
        }
    return 1;
}

/* ---- putting it together ---- */

/* Maps the grid of a dim x dim symbol onto the image and decodes it.
 *
 * The first map comes from the finders: a projective fit to the outer
 * corners of all three when corners holds them (TL, TR, BL, four each),
 * else an affine one through their centres. The alignment patterns are
 * then visited from the top-left outwards. Each one's position is
 * predicted from neighbours already placed, so the guess never reaches
 * far: inside the grid from its left, upper and upper-left neighbours
 * (exact for any affine map, and close for a projective one over one
 * step), along an edge from the two before it. Every pattern found adds
 * a point to a least-squares fit, which is affine until a point off the
 * edges or the corners pin the perspective down. That fit maps the grid. */
static int try_dimension(const bmap *b, cand tl, cand tr, cand bl, const double *corners, int dim,
                         int use_align, char *out, size_t cap, int *other_dim)
{
    static const int CU[4] = {0, 7, 7, 0}, CV[4] = {0, 0, 7, 7};
    int ver = (dim - 17) / 4, pos[7], na, i, j, s, n = 3, interior = 0, r;
    double src[2 * 64], dst[2 * 64], px[7][7], py[7][7];
    homog H;
    uint8_t *g;

    src[0] = 3.5; src[1] = 3.5; dst[0] = tl.x; dst[1] = tl.y;
    src[2] = dim - 3.5; src[3] = 3.5; dst[2] = tr.x; dst[3] = tr.y;
    src[4] = 3.5; src[5] = dim - 3.5; dst[4] = bl.x; dst[5] = bl.y;
    if (corners) {
        for (i = 0; i < 3; i++)
            for (j = 0; j < 4; j++) {
                src[2 * n] = (i == 1 ? dim - 7 : 0) + CU[j];
                src[2 * n + 1] = (i == 2 ? dim - 7 : 0) + CV[j];
                dst[2 * n] = corners[8 * i + 2 * j];
                dst[2 * n + 1] = corners[8 * i + 2 * j + 1];
                n++;
            }
        interior = 1;
    }
    if (!homog_fit(&H, src, dst, n, !interior)) {
        n = 3;
        interior = 0;
        if (!homog_fit(&H, src, dst, 3, 1)) return -1;
    }
    if (use_align && ver >= 2) {
        na = align_pos(ver, pos);
        /* the three corners of the grid sit inside the finders, where the map is good */
        homog_map(&H, pos[0] + 0.5, pos[0] + 0.5, &px[0][0], &py[0][0]);
        homog_map(&H, pos[na - 1] + 0.5, pos[0] + 0.5, &px[na - 1][0], &py[na - 1][0]);
        homog_map(&H, pos[0] + 0.5, pos[na - 1] + 0.5, &px[0][na - 1], &py[0][na - 1]);
        for (s = 1; s <= 2 * (na - 1); s++)
            for (i = 0; i < na; i++) {
                double u, v, ex, ey, ax, ay, du[2], dv[2], x0, y0;
                homog h2;
                j = s - i;
                if (j < 0 || j >= na || (i == na - 1 && j == 0) || (i == 0 && j == na - 1)) continue;
                u = pos[i] + 0.5;
                v = pos[j] + 0.5;
                homog_map(&H, u, v, &ex, &ey);
                if (i > 0 && j > 0) {
                    ex = px[i - 1][j] + px[i][j - 1] - px[i - 1][j - 1];
                    ey = py[i - 1][j] + py[i][j - 1] - py[i - 1][j - 1];
                } else if (j == 0 && i >= 2) {
                    double f = (double)(pos[i] - pos[i - 1]) / (pos[i - 1] - pos[i - 2]);
                    ex = px[i - 1][0] + (px[i - 1][0] - px[i - 2][0]) * f;
                    ey = py[i - 1][0] + (py[i - 1][0] - py[i - 2][0]) * f;
                } else if (i == 0 && j >= 2) {
                    double f = (double)(pos[j] - pos[j - 1]) / (pos[j - 1] - pos[j - 2]);
                    ex = px[0][j - 1] + (px[0][j - 1] - px[0][j - 2]) * f;
                    ey = py[0][j - 1] + (py[0][j - 1] - py[0][j - 2]) * f;
                }
                /* module steps there: from the neighbours where they exist, else from the fit */
                homog_map(&H, u + 1, v, &du[0], &du[1]);
                homog_map(&H, u, v + 1, &dv[0], &dv[1]);
                homog_map(&H, u, v, &x0, &y0);
                du[0] -= x0; du[1] -= y0;
                dv[0] -= x0; dv[1] -= y0;
                if (i > 0 && j > 0) {
                    du[0] = (px[i][j - 1] - px[i - 1][j - 1]) / (pos[i] - pos[i - 1]);
                    du[1] = (py[i][j - 1] - py[i - 1][j - 1]) / (pos[i] - pos[i - 1]);
                    dv[0] = (px[i - 1][j] - px[i - 1][j - 1]) / (pos[j] - pos[j - 1]);
                    dv[1] = (py[i - 1][j] - py[i - 1][j - 1]) / (pos[j] - pos[j - 1]);
                } else if (j == 0 && i >= 2) {
                    du[0] = (px[i - 1][0] - px[i - 2][0]) / (pos[i - 1] - pos[i - 2]);
                    du[1] = (py[i - 1][0] - py[i - 2][0]) / (pos[i - 1] - pos[i - 2]);
                } else if (i == 0 && j >= 2) {
                    dv[0] = (px[0][j - 1] - px[0][j - 2]) / (pos[j - 1] - pos[j - 2]);
                    dv[1] = (py[0][j - 1] - py[0][j - 2]) / (pos[j - 1] - pos[j - 2]);
                }
                DBG("   (%d,%d) predicted (%.1f, %.1f)\n", i, j, ex, ey);
                if (find_alignment(b, du, dv, ex, ey, ver < 7 ? 6.0 : 4.0, &ax, &ay)) {
                    DBG("     found (%.1f, %.1f)\n", ax, ay);
                    src[2 * n] = u;
                    src[2 * n + 1] = v;
                    dst[2 * n] = ax;
                    dst[2 * n + 1] = ay;
                    n++;
                    if (i > 0 && j > 0) interior = 1;
                    if (homog_fit(&h2, src, dst, n, !interior)) H = h2;
                } else {
                    ax = ex;
                    ay = ey;
                }
                px[i][j] = ax;
                py[i][j] = ay;
            }
    }
    DBG("  dim %d, map fitted to %d points\n", dim, n);
    if (!(g = malloc((size_t)dim * dim))) return -1;
    r = sample_grid(b, &H, dim, g) ? decode_grid(g, dim, out, cap, other_dim) : -1;
    free(g);
    if (r < 0 && use_align && ver >= 2) { /* an alignment pattern may have been a look-alike */
        int r2 = try_dimension(b, tl, tr, bl, corners, dim, 0, out, cap, other_dim);
        if (r2 >= 0 || r != -2) r = r2;
    }
    return r;
}

/* The outer corners of finder c, found by flood-filling its dark ring and
 * taking the pixels furthest out along the four diagonals of the frame
 * (ux, uy), (vx, vy). Stored in the order: -u-v, +u-v, +u+v, -u+v.
 * Returns 0 if no ring of about the right size is there. */
static int finder_corners(const bmap *b, cand c, double ux, double uy, double vx, double vy, double out[8])
{
    static const int SU[4] = {-1, 1, 1, -1}, SV[4] = {-1, -1, 1, 1};
    double best[4] = {-1e30, -1e30, -1e30, -1e30};
    int maxpix = (int)(72 * c.size * c.size) + 64, *q, head = 0, tail = 0, ok = 1, k, i, sx = -1, sy = -1;

    for (k = 0; k < 4 && sx < 0; k++) { /* a seed on the ring, 3 modules out */
        double dx = k < 2 ? ux : vx, dy = k < 2 ? uy : vy, sg = k % 2 ? -1 : 1;
        int x = (int)(c.x + sg * dx * 3 * c.size), y = (int)(c.y + sg * dy * 3 * c.size);
        if (x >= 0 && y >= 0 && x < b->w && y < b->h && DARK(b, x, y)) { sx = x; sy = y; }
    }
    if (sx < 0 || !(q = malloc(sizeof *q * (size_t)(maxpix + 1)))) return 0;
    q[tail++] = sy * b->w + sx;
    b->mark[sy * b->w + sx] = 1;
    while (head < tail) {
        int p = q[head++], x = p % b->w, y = p / b->w, nb[4], m;
        double dx = x + 0.5 - c.x, dy = y + 0.5 - c.y, a = dx * ux + dy * uy, v = dx * vx + dy * vy;
        for (k = 0; k < 4; k++) {
            double s = SU[k] * a + SV[k] * v;
            if (s > best[k]) {
                best[k] = s;
                /* the far corner of the pixel, not its centre */
                out[2 * k] = x + 0.5 + 0.5 * (SU[k] * ux + SV[k] * vx);
                out[2 * k + 1] = y + 0.5 + 0.5 * (SU[k] * uy + SV[k] * vy);
            }
        }
        nb[0] = x > 0 ? p - 1 : -1;
        nb[1] = x < b->w - 1 ? p + 1 : -1;
        nb[2] = y > 0 ? p - b->w : -1;
        nb[3] = y < b->h - 1 ? p + b->w : -1;
        for (m = 0; m < 4; m++) {
            if (nb[m] < 0 || b->mark[nb[m]] || !b->px[nb[m]]) continue;
            if (tail >= maxpix) { ok = 0; break; } /* leaked into the data: not a clean ring */
            b->mark[nb[m]] = 1;
            q[tail++] = nb[m];
        }
        if (!ok) break;
    }
    for (i = 0; i < tail; i++) b->mark[q[i]] = 0;
    free(q);
    /* a ring is 24 modules; allow for blur and a rough module size */
    return ok && tail >= 8 * c.size * c.size;
}

/* Distance from finder p's centre to the outer edge of its ring in
 * direction (dx, dy): 3.5 modules. */
static double half_width(const bmap *b, cand p, double dx, double dy)
{
    int tx = clampi((int)(p.x + dx * 12 * p.size), 0, b->w - 1);
    int ty = clampi((int)(p.y + dy * 12 * p.size), 0, b->h - 1);
    return bwb_run(b, (int)p.x, (int)p.y, tx, ty);
}

/* Counts the runs of alternating colour along the line from (x0, y0) to
 * (x1, y1), once runs shorter than minrun pixels (noise) are merged into
 * their neighbours. 0 unless it starts and ends on dark. */
static int count_runs(const bmap *b, double x0, double y0, double x1, double y1, double minrun)
{
    double len = hypot(x1 - x0, y1 - y0), rl[400];
    int n = (int)(len * 2), i, k, nrun = 0, cur = -1;
    uint8_t rc[400];
    if (n < 2) return 0;
    for (i = 0; i <= n; i++) {
        double x = x0 + (x1 - x0) * i / n, y = y0 + (y1 - y0) * i / n;
        int ix = (int)floor(x), iy = (int)floor(y), c;
        if (ix < 0 || iy < 0 || ix >= b->w || iy >= b->h) return 0;
        c = DARK(b, ix, iy);
        if (c == cur) {
            rl[nrun - 1] += len / n;
        } else {
            if (nrun >= 400) return 0;
            rc[nrun] = (uint8_t)c;
            rl[nrun++] = len / n;
            cur = c;
        }
    }
    for (i = 1; i + 1 < nrun;) {
        if (rl[i] >= minrun) { i++; continue; }
        rl[i - 1] += rl[i] + rl[i + 1];
        for (k = i; k + 2 < nrun; k++) {
            rl[k] = rl[k + 2];
            rc[k] = rc[k + 2];
        }
        nrun -= 2;
        i = 1;
    }
    return nrun >= 3 && rc[0] && rc[nrun - 1] ? nrun : 0;
}

/* Symbol size from the timing pattern that joins finders a and c, the
 * third finder being side. The pattern runs along the finders' outer
 * ring, 3 modules from their centres towards side; walking it from
 * centre to centre crosses dim - 12 runs. A straight line stays straight
 * under perspective, so this count holds where measuring fails. */
static int timing_dim(const bmap *b, cand a, cand c, cand side)
{
    double ux = c.x - a.x, uy = c.y - a.y, vx = side.x - a.x, vy = side.y - a.y;
    double lu = hypot(ux, uy), lv = hypot(vx, vy), ha, hc, mu;
    int runs;
    if (lu < 1 || lv < 1) return 0;
    ux /= lu; uy /= lu;
    vx /= lv; vy /= lv;
    ha = half_width(b, a, vx, vy);
    hc = half_width(b, c, vx, vy);
    mu = fmin(half_width(b, a, ux, uy), half_width(b, c, -ux, -uy)) / 3.5;
    if (!(ha > 2) || !(hc > 2) || !(mu > 0.7)) return 0;
    runs = count_runs(b, a.x + vx * ha * 3 / 3.5, a.y + vy * ha * 3 / 3.5, c.x + vx * hc * 3 / 3.5,
                      c.y + vy * hc * 3 / 3.5, 0.4 * mu);
    return runs ? runs + 12 : 0;
}

static int try_finders(const bmap *b, cand p0, cand p1, cand p2, char *out, size_t cap)
{
    float d01 = dist(p0, p1), d12 = dist(p1, p2), d02 = dist(p0, p2), ma, mb, est, cross;
    cand tl, tr, bl, t;
    int d0, dims[6], nd, i, other = 0, have_corners;
    double corners[24];

    /* top-left is the corner opposite the longest side; the other two
     * follow from the sense of rotation */
    if (d12 >= d01 && d12 >= d02) { tl = p0; bl = p1; tr = p2; }
    else if (d02 >= d12 && d02 >= d01) { tl = p1; bl = p0; tr = p2; }
    else { tl = p2; bl = p0; tr = p1; }
    cross = (tr.x - tl.x) * (bl.y - tl.y) - (tr.y - tl.y) * (bl.x - tl.x);
    if (cross < 0) { t = bl; bl = tr; tr = t; }

    /* Module size along each edge, measured on the finders at both ends:
     * under perspective the two edges differ. */
    ma = module_size_one_way(b, tl, tr);
    mb = module_size_one_way(b, tl, bl);
    if (!(ma >= 1.0f)) ma = (tl.size + tr.size) / 2.0f;
    if (!(mb >= 1.0f)) mb = (tl.size + bl.size) / 2.0f;
    if (ma < 1.0f || mb < 1.0f) return -1;
    est = (dist(tl, tr) / ma + dist(tl, bl) / mb) / 2.0f + 7.0f;
    DBG(" finders tl (%.1f, %.1f) tr (%.1f, %.1f) bl (%.1f, %.1f), module %.2f/%.2f, size %.1f\n", tl.x,
        tl.y, tr.x, tr.y, bl.x, bl.y, ma, mb, est);

    /* Sizes to try: the counts along both timing patterns, then the two
     * sizes around the estimate (sizes are 4k+1), nearest first, then one
     * step further each way. A wrong size fails the format or
     * Reed-Solomon checks. */
    nd = 0;
    dims[nd++] = timing_dim(b, tl, tr, bl);
    dims[nd++] = timing_dim(b, tl, bl, tr);
    DBG("  timing patterns: %d, %d\n", dims[0], dims[1]);
    d0 = ((int)floorf(est) - 1) / 4 * 4 + 1;
    if (est - d0 <= d0 + 4 - est) { dims[nd++] = d0; dims[nd++] = d0 + 4; }
    else { dims[nd++] = d0 + 4; dims[nd++] = d0; }
    dims[nd] = dims[nd - 2] < dims[nd - 1] ? dims[nd - 2] - 4 : dims[nd - 2] + 4;
    dims[nd + 1] = dims[nd - 2] < dims[nd - 1] ? dims[nd - 1] + 4 : dims[nd - 1] - 4;
    nd += 2;
    /* the finders' outer corners, in a frame along the symbol's edges */
    {
        double ux = tr.x - tl.x, uy = tr.y - tl.y, vx = bl.x - tl.x, vy = bl.y - tl.y;
        double lu = hypot(ux, uy), lv = hypot(vx, vy);
        ux /= lu; uy /= lu;
        vx /= lv; vy /= lv;
        have_corners = finder_corners(b, tl, ux, uy, vx, vy, corners) &&
                       finder_corners(b, tr, ux, uy, vx, vy, corners + 8) &&
                       finder_corners(b, bl, ux, uy, vx, vy, corners + 16);
        DBG("  finder corners %s\n", have_corners ? "found" : "not found");
    }
    for (i = 0; i < nd; i++) {
        int r, j, seen = 0;
        if (dims[i] < 21 || dims[i] > 177 || dims[i] % 4 != 1) continue;
        for (j = 0; j < i; j++) seen |= dims[j] == dims[i];
        if (seen) continue;
        r = try_dimension(b, tl, tr, bl, have_corners ? corners : NULL, dims[i], 1, out, cap, &other);
        if (r == -2) {
            for (j = 0; j < nd; j++) seen |= dims[j] == other;
            if (!seen) r = try_dimension(b, tl, tr, bl, have_corners ? corners : NULL, other, 1, out, cap, &other);
        }
        if (r >= 0) return r;
    }
    return -1;
}

#define TOP_CAND 16 /* finders considered for triples, most often seen first */
#define MAX_TRIES 12 /* triples tried per frame */

typedef struct {
    int a, b, c;
    float score;
} triple;

static int by_hits(const void *a, const void *b)
{
    return ((const cand *)b)->n - ((const cand *)a)->n;
}

static int by_score(const void *a, const void *b)
{
    float d = ((const triple *)a)->score - ((const triple *)b)->score;
    return d < 0 ? -1 : d > 0;
}

/* Triples of finders with similar module sizes, best first by how close
 * they come to an isosceles right triangle. Specks of noise can pass for
 * tiny finders, so those under MIN_MODULE pixels are dropped and finders
 * seen on a single row count against a triple. */
#define MIN_MODULE 1.8f
static int pick_triples(finders *f, triple *t)
{
    int i, j, k, n = 0, lim;
    for (i = j = 0; i < f->n; i++)
        if (f->c[i].size >= MIN_MODULE) f->c[j++] = f->c[i];
    f->n = j;
    qsort(f->c, (size_t)f->n, sizeof f->c[0], by_hits);
    lim = f->n < TOP_CAND ? f->n : TOP_CAND;
    for (i = 0; i < lim; i++)
        for (j = i + 1; j < lim; j++)
            for (k = j + 1; k < lim; k++) {
                const cand *p = &f->c[i], *q = &f->c[j], *r = &f->c[k];
                float lo = fminf(p->size, fminf(q->size, r->size)), hi = fmaxf(p->size, fmaxf(q->size, r->size));
                float d[3], s, score;
                if (hi > lo * 1.75f) continue;
                d[0] = (p->x - q->x) * (p->x - q->x) + (p->y - q->y) * (p->y - q->y);
                d[1] = (q->x - r->x) * (q->x - r->x) + (q->y - r->y) * (q->y - r->y);
                d[2] = (p->x - r->x) * (p->x - r->x) + (p->y - r->y) * (p->y - r->y);
                if (d[0] > d[1]) { s = d[0]; d[0] = d[1]; d[1] = s; }
                if (d[1] > d[2]) { s = d[1]; d[1] = d[2]; d[2] = s; }
                if (d[0] > d[1]) { s = d[0]; d[0] = d[1]; d[1] = s; }
                /* finder centres of the smallest symbol are 14 modules apart */
                if (d[0] < (10 * lo) * (10 * lo)) continue;
                score = (fabsf(d[2] - 2 * d[1]) + fabsf(d[2] - 2 * d[0])) / d[2];
                if (score > 1.0f) continue;
                score += 0.25f * ((p->n < 2) + (q->n < 2) + (r->n < 2));
                t[n].a = i;
                t[n].b = j;
                t[n].c = k;
                t[n].score = score;
                n++;
            }
    qsort(t, (size_t)n, sizeof t[0], by_score);
    return n;
}

int qr_decode(const uint8_t *img, int w, int h, int stride, char *out, size_t cap)
{
    bmap b;
    finders f;
    triple *t = NULL;
    int nt, i, r = -1;
    if (!out || cap < 2) return -1;
    out[0] = 0;
    if (w < 40 || h < 40 || stride < w) return -1;
    gf_init();
    b.w = w;
    b.h = h;
    b.px = malloc((size_t)w * h);
    b.mark = calloc((size_t)w * h, 1);
    t = malloc(sizeof *t * TOP_CAND * TOP_CAND * TOP_CAND / 6);
    if (b.px && b.mark && t && binarize(img, w, h, stride, b.px) == 0) {
        f.b = &b;
        f.n = 0;
        scan_finders(&f);
        nt = pick_triples(&f, t);
        DBG("%d finder candidates, %d triples\n", f.n, nt);
        for (i = 0; i < f.n; i++)
            DBG("  (%.1f, %.1f) module %.2f, %d hits\n", f.c[i].x, f.c[i].y, f.c[i].size, f.c[i].n);
        for (i = 0; i < nt && i < MAX_TRIES && r < 0; i++)
            r = try_finders(&b, f.c[t[i].a], f.c[t[i].b], f.c[t[i].c], out, cap);
    }
    free(b.px);
    free(b.mark);
    free(t);
    if (r < 0) out[0] = 0;
    return r;
}
