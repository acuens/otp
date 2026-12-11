/* Host tests for src/qr.c. A small encoder (byte mode) builds symbols of
 * every version and level, a renderer turns them into camera-like
 * grayscale images (rotation, perspective, blur, noise, uneven light,
 * damage), and the decoder must read them back. Run: ./build.sh test
 *
 * With file arguments it decodes those instead: binary PGM (P5) images,
 * or text grids of 0/1 rows as written by test/segno_grids.py, checked
 * against the want_N.txt beside each grid_N.txt. */
#include "../src/qr.c"

#include <stdio.h>

static int fails;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            fails++;                                                   \
        }                                                              \
    } while (0)

static uint32_t rng = 2024;
static uint32_t rnd(void)
{
    rng = rng * 1664525u + 1013904223u;
    return rng >> 8;
}
static double frand(void) { return (rnd() & 0xFFFFFF) / 16777216.0; }

/* ---- encoder ---- */

/* The two format bits of each level, L M Q H. */
static const int ECL_BITS[4] = {1, 0, 3, 2};

static void rs_divisor(int deg, uint8_t *res)
{
    int i, j;
    uint8_t root = 1;
    memset(res, 0, (size_t)deg);
    res[deg - 1] = 1;
    for (i = 0; i < deg; i++) {
        for (j = 0; j < deg; j++) {
            res[j] = gf_mul(res[j], root);
            if (j + 1 < deg) res[j] ^= res[j + 1];
        }
        root = gf_mul(root, 2);
    }
}

static void rs_remainder(const uint8_t *data, int n, const uint8_t *div, int deg, uint8_t *res)
{
    int i, k;
    memset(res, 0, (size_t)deg);
    for (i = 0; i < n; i++) {
        uint8_t f = data[i] ^ res[0];
        memmove(res, res + 1, (size_t)deg - 1);
        res[deg - 1] = 0;
        for (k = 0; k < deg; k++) res[k] ^= gf_mul(div[k], f);
    }
}

static void put_bits(uint8_t *d, int *bit, int v, int n)
{
    while (n--) {
        if ((v >> n) & 1) d[*bit >> 3] |= (uint8_t)(0x80 >> (*bit & 7));
        (*bit)++;
    }
}

static int byte_capacity(int ver, int ecl)
{
    int raw = raw_modules(ver) / 8, ndata = raw - NUM_BLOCKS[ecl][ver] * ECC_PER_BLOCK[ecl][ver];
    return (ndata * 8 - 4 - (ver <= 9 ? 8 : 16)) / 8;
}

static int smallest_version(int len, int ecl)
{
    int v;
    for (v = 1; v <= 40; v++)
        if (byte_capacity(v, ecl) >= len) return v;
    return -1;
}

/* Byte-mode symbol of the given version, level and mask into mods
 * (dim x dim, 1 = dark). Returns dim, or -1 if the text does not fit. */
static int encode(const uint8_t *text, int len, int ver, int ecl, int mask, uint8_t *mods)
{
    int dim = 17 + 4 * ver, raw = raw_modules(ver) / 8, nb = NUM_BLOCKS[ecl][ver], ecc = ECC_PER_BLOCK[ecl][ver];
    int ndata = raw - nb * ecc, nshort = nb - raw % nb, slen = raw / nb, bit = 0, i, j, k, x, y, right, n;
    static uint8_t data[4096], cw[4096], blocks[81][200], fn[177 * 177];
    uint8_t div[64], rem[64];
    int pos[7], c[3][2];

    if (len > byte_capacity(ver, ecl)) return -1;
    memset(data, 0, sizeof data);
    put_bits(data, &bit, 4, 4);
    put_bits(data, &bit, len, ver <= 9 ? 8 : 16);
    for (i = 0; i < len; i++) put_bits(data, &bit, text[i], 8);
    put_bits(data, &bit, 0, ndata * 8 - bit < 4 ? ndata * 8 - bit : 4);
    bit = (bit + 7) / 8 * 8;
    for (i = 0; bit < ndata * 8; i++) put_bits(data, &bit, i % 2 ? 0x11 : 0xEC, 8);

    rs_divisor(ecc, div);
    for (j = 0, k = 0; j < nb; j++) {
        int dl = slen - ecc + (j >= nshort);
        memcpy(blocks[j], data + k, (size_t)dl);
        k += dl;
        rs_remainder(blocks[j], dl, div, ecc, rem);
        if (j < nshort) {
            blocks[j][dl] = 0;
            memcpy(blocks[j] + dl + 1, rem, (size_t)ecc);
        } else {
            memcpy(blocks[j] + dl, rem, (size_t)ecc);
        }
    }
    for (i = 0, k = 0; i <= slen; i++)
        for (j = 0; j < nb; j++)
            if (i != slen - ecc || j >= nshort) cw[k++] = blocks[j][i];

    memset(mods, 0, (size_t)dim * dim);
    for (i = 0; i < dim; i++) mods[6 * dim + i] = mods[i * dim + 6] = i % 2 == 0;
    c[0][0] = 3; c[0][1] = 3;
    c[1][0] = dim - 4; c[1][1] = 3;
    c[2][0] = 3; c[2][1] = dim - 4;
    for (k = 0; k < 3; k++)
        for (y = -4; y <= 4; y++)
            for (x = -4; x <= 4; x++) {
                int xx = c[k][0] + x, yy = c[k][1] + y, d = abs(x) > abs(y) ? abs(x) : abs(y);
                if (xx >= 0 && xx < dim && yy >= 0 && yy < dim) mods[yy * dim + xx] = d != 2 && d != 4;
            }
    n = align_pos(ver, pos);
    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++) {
            if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
            for (y = -2; y <= 2; y++)
                for (x = -2; x <= 2; x++) mods[(pos[j] + y) * dim + pos[i] + x] = (abs(x) > abs(y) ? abs(x) : abs(y)) != 1;
        }
    {
        int f = format_code(ECL_BITS[ecl] << 3 | mask);
        for (i = 0; i <= 5; i++) mods[i * dim + 8] = f >> i & 1;
        mods[7 * dim + 8] = f >> 6 & 1;
        mods[8 * dim + 8] = f >> 7 & 1;
        mods[8 * dim + 7] = f >> 8 & 1;
        for (i = 9; i < 15; i++) mods[8 * dim + 14 - i] = f >> i & 1;
        for (i = 0; i < 8; i++) mods[8 * dim + dim - 1 - i] = f >> i & 1;
        for (i = 8; i < 15; i++) mods[(dim - 15 + i) * dim + 8] = f >> i & 1;
        mods[(dim - 8) * dim + 8] = 1;
    }
    if (ver >= 7) {
        int v = version_code(ver);
        for (i = 0; i < 18; i++) {
            int a = dim - 11 + i % 3, b = i / 3;
            mods[b * dim + a] = mods[a * dim + b] = v >> i & 1;
        }
    }
    mark_function(fn, ver);
    k = 0;
    for (right = dim - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (i = 0; i < dim; i++)
            for (j = 0; j < 2; j++) {
                x = right - j;
                y = ((right + 1) & 2) == 0 ? dim - 1 - i : i;
                if (fn[y * dim + x]) continue;
                if (k < raw * 8) mods[y * dim + x] = cw[k >> 3] >> (7 - (k & 7)) & 1;
                mods[y * dim + x] ^= (uint8_t)mask_bit(mask, x, y);
                k++;
            }
    }
    return dim;
}

/* ---- renderer ---- */

typedef struct {
    double angle;      /* degrees */
    double keystone;   /* top edge narrower by this fraction */
    double size;       /* symbol width in pixels, quiet zone excluded */
    double blur;       /* box blur radius in pixels */
    double noise;      /* +- gray levels */
    double light;      /* left-to-right fall-off of light, 0..1 */
    int dark, bright;  /* gray levels of modules */
    double damage;     /* fraction of the symbol's width covered by a light blot */
} look;

static void render(const uint8_t *mods, int dim, uint8_t *img, int w, int h, const look *lk)
{
    double cs = cos(lk->angle * 3.14159265358979 / 180), sn = sin(lk->angle * 3.14159265358979 / 180), corners[8], src[8];
    double ux[4] = {-0.5, 0.5, 0.5, -0.5}, uy[4] = {-0.5, -0.5, 0.5, 0.5};
    homog inv;
    int i, x, y, sx, sy;
    static uint8_t tmp[1600 * 1600];
    for (i = 0; i < 4; i++) {
        double px = ux[i] * (uy[i] < 0 ? 1 - lk->keystone : 1) * lk->size, py = uy[i] * lk->size;
        corners[2 * i] = w / 2.0 + px * cs - py * sn;
        corners[2 * i + 1] = h / 2.0 + px * sn + py * cs;
    }
    src[0] = 0; src[1] = 0; src[2] = dim; src[3] = 0;
    src[4] = dim; src[5] = dim; src[6] = 0; src[7] = dim;
    homog_fit(&inv, corners, src, 4, 0);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            int acc = 0;
            for (sy = 0; sy < 3; sy++)
                for (sx = 0; sx < 3; sx++) {
                    double u, v;
                    int dark;
                    homog_map(&inv, x + (sx + 0.5) / 3, y + (sy + 0.5) / 3, &u, &v);
                    dark = u >= 0 && v >= 0 && u < dim && v < dim && mods[(int)v * dim + (int)u];
                    if (lk->damage > 0 && fabs(u - dim * 0.62) < dim * lk->damage / 2 &&
                        fabs(v - dim * 0.55) < dim * lk->damage / 2)
                        dark = 0;
                    acc += dark ? lk->dark : lk->bright;
                }
            tmp[y * w + x] = (uint8_t)(acc / 9);
        }
    if (lk->blur > 0) {
        int r = (int)lk->blur;
        static int row[1600 * 1600];
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                int s = 0, c = 0, k;
                for (k = -r; k <= r; k++)
                    if (x + k >= 0 && x + k < w) { s += tmp[y * w + x + k]; c++; }
                row[y * w + x] = s / c;
            }
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                int s = 0, c = 0, k;
                for (k = -r; k <= r; k++)
                    if (y + k >= 0 && y + k < h) { s += row[(y + k) * w + x]; c++; }
                tmp[y * w + x] = (uint8_t)(s / c);
            }
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            double v = tmp[y * w + x] * (1.0 - lk->light * x / w) + (frand() * 2 - 1) * lk->noise;
            img[y * w + x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
}

static look plain(double size)
{
    look l;
    memset(&l, 0, sizeof l);
    l.size = size;
    l.dark = 25;
    l.bright = 230;
    return l;
}

static void write_pgm(const char *path, const uint8_t *img, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P5\n%d %d\n255\n", w, h);
    fwrite(img, 1, (size_t)w * h, f);
    fclose(f);
}

/* Encodes text, renders it, decodes it. Returns 1 if it came back intact.
 * Failed images are saved as build/qr_fail_N.pgm for a closer look. */
static int round_trip(const char *text, int len, int ver, int ecl, int mask, const look *lk, int w, int h)
{
    static uint8_t mods[177 * 177], img[1600 * 1600];
    static char out[4096];
    static int nfail;
    int dim = encode((const uint8_t *)text, len, ver, ecl, mask, mods), n;
    if (dim < 0) return 0;
    render(mods, dim, img, w, h, lk);
    n = qr_decode(img, w, h, w, out, sizeof out);
    if (n == len && memcmp(out, text, (size_t)len) == 0) return 1;
    {
        char path[64];
        snprintf(path, sizeof path, "build/qr_fail_%d.pgm", nfail++);
        write_pgm(path, img, w, h);
        printf("  (saved %s: v%d level %d)\n", path, ver, ecl);
    }
    return 0;
}

/* ---- decoding files given on the command line ---- */

static int decode_file(const char *path)
{
    static uint8_t img[4096 * 4096], mods[177 * 177];
    static char out[4096];
    char magic[3] = "";
    int w = 0, h = 0, maxv = 0, n, x, y, dim = 0, c;
    FILE *f = fopen(path, "rb");
    if (!f) { printf("%s: cannot open\n", path); return 1; }
    if (fread(magic, 1, 2, f) == 2 && magic[0] == 'P' && magic[1] == '5') {
        if (fscanf(f, "%d %d %d", &w, &h, &maxv) != 3 || w <= 0 || h <= 0 || w > 4096 || h > 4096 || maxv != 255) {
            printf("%s: unsupported PGM\n", path);
            fclose(f);
            return 1;
        }
        fgetc(f);
        if (fread(img, 1, (size_t)w * h, f) != (size_t)w * h) { printf("%s: short read\n", path); fclose(f); return 1; }
    } else {
        /* rows of 0/1: one symbol, rendered here with a quiet zone */
        look lk;
        rewind(f);
        x = y = 0;
        while ((c = fgetc(f)) != EOF) {
            if (c == '0' || c == '1') {
                if (y * 177 + x >= 177 * 177) break;
                mods[y * 177 + x++] = (uint8_t)(c == '1');
            } else if (c == '\n' && x) {
                dim = x;
                x = 0;
                y++;
            }
        }
        if (dim < 21 || dim > 177 || y != dim) { printf("%s: not a grid\n", path); fclose(f); return 1; }
        for (y = 0; y < dim; y++) memmove(mods + y * dim, mods + y * 177, (size_t)dim);
        w = h = (dim + 8) * 4;
        lk = plain(dim * 4);
        render(mods, dim, img, w, h, &lk);
    }
    fclose(f);
    n = qr_decode(img, w, h, w, out, sizeof out);
    if (n < 0) { printf("%s: no QR code found\n", path); return 1; }
    {
        /* grid_N.txt may have the expected text beside it in want_N.txt */
        static char want_path[1024], want[4096];
        const char *base = strrchr(path, '/');
        size_t dir = base ? (size_t)(base + 1 - path) : 0, len;
        base = path + dir;
        if (!strncmp(base, "grid_", 5) && dir + strlen(base) < sizeof want_path) {
            memcpy(want_path, path, dir);
            snprintf(want_path + dir, sizeof want_path - dir, "want_%s", base + 5);
            if ((f = fopen(want_path, "rb")) != NULL) {
                len = fread(want, 1, sizeof want - 1, f);
                fclose(f);
                want[len] = 0;
                if (len != (size_t)n || memcmp(want, out, len)) {
                    printf("%s: MISMATCH, read \"%s\"\n", path, out);
                    return 1;
                }
                printf("%s: ok\n", path);
                return 0;
            }
        }
    }
    printf("%s: %s\n", path, out);
    return 0;
}

int main(int argc, char **argv)
{
    int i, v, e;
    static char text[4096];
    static uint8_t img[1600 * 1600];
    static char out[4096];

    if (argc > 1) {
        int bad = 0;
        for (i = 1; i < argc; i++) bad |= decode_file(argv[i]);
        return bad;
    }
    gf_init();

    /* Byte capacities from the standard's table 7: checks the block tables. */
    {
        static const int cap[][5] = {
            {1, 17, 14, 11, 7},     {2, 32, 26, 20, 14},    {3, 53, 42, 32, 24},
            {4, 78, 62, 46, 34},    {5, 106, 84, 60, 44},   {6, 134, 106, 74, 58},
            {7, 154, 122, 86, 64},  {8, 192, 152, 108, 84}, {9, 230, 180, 130, 98},
            {10, 271, 213, 151, 119}, {40, 2953, 2331, 1663, 1273},
        };
        for (i = 0; i < (int)(sizeof cap / sizeof cap[0]); i++)
            for (e = 0; e < 4; e++)
                if (byte_capacity(cap[i][0], e) != cap[i][e + 1]) {
                    printf("FAIL capacity v%d level %d: %d, want %d\n", cap[i][0], e, byte_capacity(cap[i][0], e), cap[i][e + 1]);
                    fails++;
                }
        /* every level of every version leaves room for data in each block */
        for (v = 1; v <= 40; v++)
            for (e = 0; e < 4; e++) {
                int raw = raw_modules(v) / 8, nb = NUM_BLOCKS[e][v], ecc = ECC_PER_BLOCK[e][v];
                CHECK(raw / nb - ecc > 0 && raw / nb <= 153);
            }
    }

    /* Reed-Solomon: up to ecc/2 wrong bytes anywhere are repaired */
    {
        uint8_t div[64], rem[64], c[160], orig[160];
        int t, ecc, n, k, ok = 1;
        for (t = 0; t < 2000; t++) {
            ecc = 2 * (1 + (int)(rnd() % 15));
            n = ecc + 1 + (int)(rnd() % (150 - ecc));
            for (k = 0; k < n - ecc; k++) c[k] = (uint8_t)rnd();
            rs_divisor(ecc, div);
            rs_remainder(c, n - ecc, div, ecc, rem);
            memcpy(c + n - ecc, rem, (size_t)ecc);
            memcpy(orig, c, (size_t)n);
            for (k = (int)(rnd() % (ecc / 2 + 1)); k > 0; k--) c[rnd() % n] ^= (uint8_t)(1 + rnd() % 255);
            if (rs_correct(c, n, ecc) < 0 || memcmp(c, orig, (size_t)n)) ok = 0;
        }
        CHECK(ok);
    }

    /* every version and level, near full, clean image */
    for (v = 1; v <= 40; v++)
        for (e = 0; e < 4; e++) {
            int len = byte_capacity(v, e) * 9 / 10 + 1, dim = 17 + 4 * v, w = (dim + 8) * 3 + 20;
            look lk = plain(dim * 3);
            for (i = 0; i < len; i++) text[i] = (char)(32 + rnd() % 95);
            if (!round_trip(text, len, v, e, (v + e) % 8, &lk, w, w)) {
                printf("FAIL round trip v%d level %d mask %d\n", v, e, (v + e) % 8);
                fails++;
            }
        }

    /* all eight masks */
    for (i = 0; i < 8; i++) {
        look lk = plain(33 * 4);
        CHECK(round_trip("otpauth://totp/x?secret=JBSWY3DPEHPK3PXP", 40, 4, ECL_M, i, &lk, 200, 200));
    }

    /* camera-like images of a typical link */
    {
        const char *uri = "otpauth://totp/GitHub:alice%40example.com?secret=JBSWY3DPEHPK3PXPJBSWY3DPEHPK3PXP&issuer=GitHub&algorithm=SHA1&digits=6&period=30";
        int len = (int)strlen(uri), ver = smallest_version(len, ECL_M), dim = 17 + 4 * ver, ok = 0, total = 0;
        double a;
        look lk;
        for (a = 0; a < 360; a += 15) {
            lk = plain(dim * 4);
            lk.angle = a;
            total++;
            ok += round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480);
        }
        if (ok != total) { printf("FAIL rotation: %d of %d\n", ok, total); fails++; }

        lk = plain(dim * 4); lk.keystone = 0.25; lk.angle = 8;
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.keystone = -0.2; lk.angle = 95;
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 2.5); lk.angle = 30; /* small: 2.5 pixels per module */
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.blur = 1.5; lk.angle = 5;
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.noise = 40; lk.angle = 12;
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.light = 0.7; lk.angle = -20;
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.dark = 110; lk.bright = 160; /* low contrast */
        CHECK(round_trip(uri, len, ver, ECL_M, 3, &lk, 640, 480));
        lk = plain(dim * 4); lk.damage = 0.3; /* a blot over 9% of the symbol */
        ver = smallest_version(len, ECL_H);
        dim = 17 + 4 * ver;
        lk.size = dim * 4;
        CHECK(round_trip(uri, len, ver, ECL_H, 5, &lk, 640, 640));
        lk = plain(dim * 5); lk.keystone = 0.2; lk.blur = 1; lk.noise = 25; lk.light = 0.5; lk.angle = 200;
        if (!round_trip(uri, len, ver, ECL_H, 5, &lk, 640, 640)) {
            printf("FAIL everything at once\n");
            fails++;
        }
    }

    /* a long export link, about the size of ten accounts */
    {
        int len = 700, ver = smallest_version(len, ECL_M), dim = 17 + 4 * ver;
        look lk = plain(dim * 4);
        memcpy(text, "otpauth-migration://offline?data=", 33);
        for (i = 33; i < len; i++) text[i] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789%"[rnd() % 63];
        lk.angle = 7;
        lk.keystone = 0.1;
        lk.blur = 1;
        lk.noise = 15;
        CHECK(round_trip(text, len, ver, ECL_M, 6, &lk, (int)(dim * 4.6), (int)(dim * 4.6)));
    }

    /* large symbols at a slant: the alignment patterns carry the geometry */
    {
        static const struct { int ver; double keystone, angle, px; } c[] = {
            {12, 0.25, 15, 3.4}, {20, -0.25, 160, 3.4}, {25, 0.3, 45, 3.4}, {32, 0.2, 280, 3.4}, {40, 0.25, 10, 3.4}, {40, -0.15, 120, 3.4},
        };
        for (i = 0; i < (int)(sizeof c / sizeof c[0]); i++) {
            int len = byte_capacity(c[i].ver, ECL_L) - 3, dim = 17 + 4 * c[i].ver, w = (int)(dim * c[i].px * 1.8);
            look lk = plain(dim * c[i].px);
            for (e = 0; e < len; e++) text[e] = (char)(32 + rnd() % 95);
            lk.keystone = c[i].keystone;
            lk.angle = c[i].angle;
            lk.noise = 10;
            if (!round_trip(text, len, c[i].ver, ECL_L, i % 8, &lk, w, w)) {
                printf("FAIL slanted v%d keystone %.2f angle %.0f\n", c[i].ver, c[i].keystone, c[i].angle);
                fails++;
            }
        }
    }

    /* random camera conditions: at least 97 in 100 must read */
    {
        int ok = 0, total = 200, t;
        for (t = 0; t < total; t++) {
            int ver = 1 + (int)(rnd() % 25), ecl = (int)(rnd() % 4), len = byte_capacity(ver, ecl) * 3 / 4 + 1;
            int dim = 17 + 4 * ver, w;
            look lk = plain(dim * (3 + frand() * 4));
            lk.angle = frand() * 360;
            lk.keystone = (frand() * 2 - 1) * 0.25;
            lk.blur = frand() < 0.3 ? 1 : 0;
            lk.noise = frand() * 30;
            lk.light = frand() * 0.6;
            w = (int)(lk.size * 1.7);
            if (w > 1600) continue;
            for (i = 0; i < len; i++) text[i] = (char)(32 + rnd() % 95);
            if (round_trip(text, len, ver, ecl, (int)(rnd() % 8), &lk, w, w)) ok++;
            else printf("  random case %d: v%d level %d, %.1f px, angle %.0f, keystone %.2f, blur %.0f, noise %.0f\n", t,
                        ver, ecl, lk.size / dim, lk.angle, lk.keystone, lk.blur, lk.noise);
        }
        printf("random camera conditions: %d of %d read\n", ok, total);
        CHECK(ok * 100 >= total * 97);
    }

    /* nothing there: no result, no crash */
    {
        look lk = plain(0);
        static uint8_t mods[177 * 177];
        int t;
        for (i = 0; i < 640 * 480; i++) img[i] = (uint8_t)rnd();
        CHECK(qr_decode(img, 640, 480, 640, out, sizeof out) == -1 && out[0] == 0);
        memset(img, 200, 640 * 480);
        CHECK(qr_decode(img, 640, 480, 640, out, sizeof out) == -1);
        CHECK(qr_decode(img, 30, 30, 30, out, sizeof out) == -1);
        /* random grids straight into the grid reader */
        for (t = 0; t < 3000; t++) {
            int ver = 1 + (int)(rnd() % 40), dim = 17 + 4 * ver, other = 0;
            for (i = 0; i < dim * dim; i++) mods[i] = (uint8_t)(rnd() & 1);
            decode_grid(mods, dim, out, sizeof out, &other);
        }
        (void)lk;
    }

    if (getenv("QR_DUMP")) { /* QR_DUMP=1 writes a sample camera image for a look */
        look lk = plain(37 * 4);
        static uint8_t mods[177 * 177];
        lk.angle = 20; lk.keystone = 0.2; lk.blur = 1; lk.noise = 20; lk.light = 0.5;
        render(mods, encode((const uint8_t *)"otpauth://totp/x?secret=JBSWY3DP", 32, 5, ECL_M, 2, mods), img, 640, 480, &lk);
        write_pgm("build/qr_sample.pgm", img, 640, 480);
    }

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("all QR tests passed\n");
    return 0;
}
