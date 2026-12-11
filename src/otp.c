/* fileno() is POSIX, not C99: glibc hides it under -std=c99 unless asked */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "otp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* ---- SHA-1 (FIPS 180-4) ---- */

typedef struct {
    uint32_t h[5];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sha1_ctx;

static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(sha1_ctx *c, const uint8_t *p)
{
    uint32_t w[80], a, b, cc, d, e, t, f, k;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 80; i++)
        w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20)      { f = (b & cc) | (~b & d);           k = 0x5A827999; }
        else if (i < 40) { f = b ^ cc ^ d;                    k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDC; }
        else             { f = b ^ cc ^ d;                    k = 0xCA62C1D6; }
        t = rol(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rol(b, 30); b = a; a = t;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

static void sha1_init(sha1_ctx *c)
{
    c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE;
    c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0;
    c->len = 0;
    c->n = 0;
}

static void sha1_update(sha1_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = data;
    c->len += len;
    while (len) {
        size_t k = 64 - c->n;
        if (k > len) k = len;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; len -= k;
        if (c->n == 64) { sha1_block(c, c->buf); c->n = 0; }
    }
}

static void sha1_final(sha1_ctx *c, uint8_t out[20])
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, zero = 0, lb[8];
    int i;
    sha1_update(c, &pad, 1);
    while (c->n != 56) sha1_update(c, &zero, 1);
    for (i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_update(c, lb, 8);
    for (i = 0; i < 5; i++) {
        out[4 * i]     = (uint8_t)(c->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(c->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(c->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)c->h[i];
    }
    memset(c, 0, sizeof *c);
}

void otp_sha1(const void *data, size_t len, uint8_t out[20])
{
    sha1_ctx c;
    sha1_init(&c);
    sha1_update(&c, data, len);
    sha1_final(&c, out);
}

/* ---- SHA-256 (FIPS 180-4) ---- */

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    size_t n;
} sha256_ctx;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(sha256_ctx *c, const uint8_t *p)
{
    uint32_t w[64], a, b, cc, d, e, f, g, h, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 |
               (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
               (ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10));
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
    e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
    for (i = 0; i < 64; i++) {
        t1 = h + (ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
    memset(w, 0, sizeof w);
}

static void sha256_init(sha256_ctx *c)
{
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

static void sha256_update(sha256_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = data;
    c->len += len;
    while (len) {
        size_t k = 64 - c->n;
        if (k > len) k = len;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; len -= k;
        if (c->n == 64) { sha256_block(c, c->buf); c->n = 0; }
    }
}

static void sha256_final(sha256_ctx *c, uint8_t out[32])
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, zero = 0, lb[8];
    int i;
    sha256_update(c, &pad, 1);
    while (c->n != 56) sha256_update(c, &zero, 1);
    for (i = 0; i < 8; i++) lb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(c, lb, 8);
    for (i = 0; i < 32; i++) out[i] = (uint8_t)(c->h[i / 4] >> (24 - 8 * (i % 4)));
    memset(c, 0, sizeof *c);
}

void otp_sha256(const void *data, size_t len, uint8_t out[32])
{
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, data, len);
    sha256_final(&c, out);
}

/* ---- SHA-512 (FIPS 180-4) ---- */

typedef struct {
    uint64_t h[8];
    uint64_t len; /* bytes; messages here are far below 2^61 */
    uint8_t buf[128];
    size_t n;
} sha512_ctx;

static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

static uint64_t ror64(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static void sha512_block(sha512_ctx *c, const uint8_t *p)
{
    uint64_t w[80], a, b, cc, d, e, f, g, h, t1, t2;
    int i, j;
    for (i = 0; i < 16; i++)
        for (w[i] = 0, j = 0; j < 8; j++) w[i] = w[i] << 8 | p[8 * i + j];
    for (i = 16; i < 80; i++)
        w[i] = w[i - 16] + (ror64(w[i - 15], 1) ^ ror64(w[i - 15], 8) ^ (w[i - 15] >> 7)) + w[i - 7] +
               (ror64(w[i - 2], 19) ^ ror64(w[i - 2], 61) ^ (w[i - 2] >> 6));
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
    e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
    for (i = 0; i < 80; i++) {
        t1 = h + (ror64(e, 14) ^ ror64(e, 18) ^ ror64(e, 41)) + ((e & f) ^ (~e & g)) + K512[i] + w[i];
        t2 = (ror64(a, 28) ^ ror64(a, 34) ^ ror64(a, 39)) + ((a & b) ^ (a & cc) ^ (b & cc));
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
    memset(w, 0, sizeof w);
}

static void sha512_init(sha512_ctx *c)
{
    static const uint64_t iv[8] = {0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL,
                                   0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
                                   0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    memcpy(c->h, iv, sizeof iv);
    c->len = 0;
    c->n = 0;
}

static void sha512_update(sha512_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = data;
    c->len += len;
    while (len) {
        size_t k = 128 - c->n;
        if (k > len) k = len;
        memcpy(c->buf + c->n, p, k);
        c->n += k; p += k; len -= k;
        if (c->n == 128) { sha512_block(c, c->buf); c->n = 0; }
    }
}

static void sha512_final(sha512_ctx *c, uint8_t out[64])
{
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, zero = 0, lb[16] = {0};
    int i;
    sha512_update(c, &pad, 1);
    while (c->n != 112) sha512_update(c, &zero, 1);
    for (i = 0; i < 8; i++) lb[8 + i] = (uint8_t)(bits >> (56 - 8 * i)); /* 128-bit length, high half 0 */
    sha512_update(c, lb, 16);
    for (i = 0; i < 64; i++) out[i] = (uint8_t)(c->h[i / 8] >> (56 - 8 * (i % 8)));
    memset(c, 0, sizeof *c);
}

void otp_sha512(const void *data, size_t len, uint8_t out[64])
{
    sha512_ctx c;
    sha512_init(&c);
    sha512_update(&c, data, len);
    sha512_final(&c, out);
}

/* ---- HMAC (RFC 2104) over any of the three ---- */

typedef struct {
    int algo;
    union {
        sha1_ctx s1;
        sha256_ctx s256;
        sha512_ctx s512;
    } u;
} hash_ctx;

static size_t hash_len(int algo) { return algo == OTP_SHA512 ? 64 : algo == OTP_SHA256 ? 32 : 20; }
static size_t hash_block_len(int algo) { return algo == OTP_SHA512 ? 128 : 64; }

static void hash_init(hash_ctx *c, int algo)
{
    c->algo = algo;
    if (algo == OTP_SHA512) sha512_init(&c->u.s512);
    else if (algo == OTP_SHA256) sha256_init(&c->u.s256);
    else sha1_init(&c->u.s1);
}

static void hash_update(hash_ctx *c, const void *p, size_t n)
{
    if (c->algo == OTP_SHA512) sha512_update(&c->u.s512, p, n);
    else if (c->algo == OTP_SHA256) sha256_update(&c->u.s256, p, n);
    else sha1_update(&c->u.s1, p, n);
}

static void hash_final(hash_ctx *c, uint8_t *out)
{
    if (c->algo == OTP_SHA512) sha512_final(&c->u.s512, out);
    else if (c->algo == OTP_SHA256) sha256_final(&c->u.s256, out);
    else sha1_final(&c->u.s1, out);
}

int otp_hmac(int algo, const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[64])
{
    uint8_t k[128] = {0}, pad[128], inner[64];
    size_t bl, hl, i;
    hash_ctx c;
    if (algo != OTP_SHA256 && algo != OTP_SHA512) algo = OTP_SHA1;
    bl = hash_block_len(algo);
    hl = hash_len(algo);
    if (klen > bl) {
        hash_init(&c, algo);
        hash_update(&c, key, klen);
        hash_final(&c, k);
    } else {
        memcpy(k, key, klen);
    }

    for (i = 0; i < bl; i++) pad[i] = k[i] ^ 0x36;
    hash_init(&c, algo);
    hash_update(&c, pad, bl);
    hash_update(&c, msg, mlen);
    hash_final(&c, inner);

    for (i = 0; i < bl; i++) pad[i] = k[i] ^ 0x5c;
    hash_init(&c, algo);
    hash_update(&c, pad, bl);
    hash_update(&c, inner, hl);
    hash_final(&c, out);

    memset(k, 0, sizeof k);
    memset(pad, 0, sizeof pad);
    memset(inner, 0, sizeof inner);
    return (int)hl;
}

const char *otp_algo_name(int algo)
{
    return algo == OTP_SHA512 ? "SHA512" : algo == OTP_SHA256 ? "SHA256" : "SHA1";
}

/* ---- Base32 (RFC 4648) ---- */

static int b32val(int ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a';
    if (ch >= '2' && ch <= '7') return ch - '2' + 26;
    return -1;
}

static int b32skip(int ch) { return ch == ' ' || ch == '\t' || ch == '-' || ch == '='; }

int otp_base32_normalize(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    for (; *in; in++) {
        int ch = (unsigned char)*in;
        if (b32skip(ch)) continue;
        if (b32val(ch) < 0) return -1;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (n + 1 >= cap) return -1;
        out[n++] = (char)ch;
    }
    out[n] = 0;
    return (int)n;
}

int otp_base32_decode(const char *in, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    for (; *in; in++) {
        int v, ch = (unsigned char)*in;
        if (b32skip(ch)) continue;
        if ((v = b32val(ch)) < 0) return -1;
        acc = (acc << 5) | (uint32_t)v;
        bits += 5;
        if (bits >= 8) {
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> (bits - 8));
            bits -= 8;
        }
    }
    return (int)n;
}

int otp_base32_encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint32_t acc = 0;
    int bits = 0;
    size_t i, n = 0;
    for (i = 0; i < len; i++) {
        acc = acc << 8 | in[i];
        bits += 8;
        while (bits >= 5) {
            if (n + 1 >= cap) return -1;
            out[n++] = abc[(acc >> (bits - 5)) & 31];
            bits -= 5;
        }
    }
    if (bits > 0) {
        if (n + 1 >= cap) return -1;
        out[n++] = abc[(acc << (5 - bits)) & 31];
    }
    if (cap) out[n] = 0;
    return (int)n;
}

/* ---- Base64 (RFC 4648) ---- */

static int b64val(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-' || c == ' ') return 62; /* ' ': a '+' that went through form decoding */
    if (c == '/' || c == '_') return 63;
    return -1;
}

int otp_base64_decode(const char *in, size_t len, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t i, n = 0;
    for (i = 0; i < len; i++) {
        int v, c = (unsigned char)in[i];
        if (c == '=' || c == '\r' || c == '\n' || c == '\t') continue;
        if ((v = b64val(c)) < 0) return -1;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            if (n >= cap) return -1;
            out[n++] = (uint8_t)(acc >> (bits - 8));
            bits -= 8;
        }
    }
    return (int)n;
}

/* ---- HOTP (RFC 4226) / TOTP (RFC 6238) ---- */

uint32_t otp_hotp(int algo, const uint8_t *key, size_t klen, uint64_t counter, int digits)
{
    uint8_t msg[8], h[64];
    uint32_t bin, mod = 1;
    int i, off, len;
    for (i = 0; i < 8; i++) msg[i] = (uint8_t)(counter >> (56 - 8 * i));
    len = otp_hmac(algo, key, klen, msg, 8, h);
    off = h[len - 1] & 0x0f; /* dynamic truncation, from the last byte as RFC 6238 does */
    bin = (uint32_t)(h[off] & 0x7f) << 24 | (uint32_t)h[off + 1] << 16 |
          (uint32_t)h[off + 2] << 8 | h[off + 3];
    memset(h, 0, sizeof h);
    for (i = 0; i < digits; i++) mod *= 10;
    return bin % mod;
}

int otp_totp(const otp_account *a, int64_t t, uint32_t *code)
{
    uint8_t key[96];
    int n = otp_base32_decode(a->secret, key, sizeof key);
    if (n <= 0 || a->period <= 0 || t < 0) return -1;
    *code = otp_hotp(a->algo, key, (size_t)n, (uint64_t)(t / a->period), a->digits);
    memset(key, 0, sizeof key);
    return 0;
}

/* ---- otpauth:// URIs (Key Uri Format) ---- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int prefix_ci(const char *s, const char *p)
{
    for (; *p; s++, p++)
        if (lower((unsigned char)*s) != lower((unsigned char)*p)) return 0;
    return 1;
}

static int key_is(const char *k, size_t klen, const char *name)
{
    return strlen(name) == klen && prefix_ci(k, name);
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void pct_decode(const char *s, size_t len, char *out, size_t cap, int plus_space)
{
    size_t i, n = 0;
    for (i = 0; i < len && n + 1 < cap; i++) {
        int c = (unsigned char)s[i];
        if (c == '%' && i + 2 < len && hexv((unsigned char)s[i + 1]) >= 0 &&
            hexv((unsigned char)s[i + 2]) >= 0) {
            c = hexv((unsigned char)s[i + 1]) * 16 + hexv((unsigned char)s[i + 2]);
            i += 2;
        } else if (c == '+' && plus_space) {
            c = ' ';
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
}

static int small_int(const char *s, size_t len, int *out)
{
    int v = 0;
    size_t i;
    if (len == 0 || len > 6) return -1;
    for (i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 0;
}

static int is_space(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* ---- UTF-8 ---- */

/* Length of the well-formed UTF-8 sequence at s (1 to 4), or 0 if none starts there. */
static int u8len(const unsigned char *s)
{
    unsigned c = s[0];
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return (s[1] & 0xC0) == 0x80 ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80) return 0;
        if ((c == 0xE0 && s[1] < 0xA0) || (c == 0xED && s[1] >= 0xA0)) return 0; /* overlong, surrogate */
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if ((s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80) return 0;
        if ((c == 0xF0 && s[1] < 0x90) || (c == 0xF4 && s[1] >= 0x90)) return 0;
        return 4;
    }
    return 0;
}

void otp_copy(char *dst, size_t cap, const char *src)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t n = 0;
    if (!cap) return;
    while (*s) {
        int k = u8len(s);
        if (!k) k = 1;
        if (n + (size_t)k >= cap) break;
        memcpy(dst + n, s, (size_t)k);
        n += (size_t)k;
        s += k;
    }
    dst[n] = 0;
}

/* Appends src to the string in dst, cutting it to fit cap bytes. */
static void append(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(dst);
    if (n < cap) otp_copy(dst + n, cap - n, src);
}

/* "issuer:label", or just one of them when the other is empty or the
 * label already starts with the issuer. */
static void make_name(char *out, size_t cap, char *label, char *issuer)
{
    otp_clean_name(label);
    otp_clean_name(issuer);
    out[0] = 0;
    if (issuer[0] && (!label[0] || !prefix_ci(label, issuer))) {
        append(out, cap, issuer);
        if (label[0]) append(out, cap, ":");
    }
    append(out, cap, label);
}

/* ---- otpauth:// ---- */

int otp_parse_uri(const char *uri, otp_account *a)
{
    char label[256], issuer[256] = "", secret[256] = ""; /* longer than a name: cut later, between characters */
    const char *p, *q, *end;
    int digits = 6, period = 30, algo = OTP_SHA1, err = OTP_OK;

    /* Links copied from web pages and chats often carry raw spaces inside
     * the label, so only the two ends are trimmed. */
    while (is_space((unsigned char)*uri)) uri++;
    end = uri + strlen(uri);
    while (end > uri && is_space((unsigned char)end[-1])) end--;
    if (!prefix_ci(uri, "otpauth://")) return OTP_E_NOT_OTPAUTH;
    p = uri + 10;
    if (prefix_ci(p, "hotp/")) return OTP_E_HOTP;
    if (!prefix_ci(p, "totp/")) return OTP_E_TYPE;
    p += 5;

    for (q = p; q < end && *q != '?'; q++) {}
    pct_decode(p, (size_t)(q - p), label, sizeof label, 0);

    if (q < end) {
        p = q + 1;
        while (p < end) {
            const char *e = p, *eq;
            while (e < end && *e != '&') e++;
            eq = memchr(p, '=', (size_t)(e - p));
            if (eq) {
                const char *v = eq + 1;
                size_t kl = (size_t)(eq - p), vl = (size_t)(e - v);
                if (key_is(p, kl, "secret")) {
                    pct_decode(v, vl, secret, sizeof secret, 0);
                } else if (key_is(p, kl, "issuer")) {
                    pct_decode(v, vl, issuer, sizeof issuer, 1);
                } else if (key_is(p, kl, "digits")) {
                    if (small_int(v, vl, &digits) || digits < 6 || digits > 8) err = OTP_E_DIGITS;
                } else if (key_is(p, kl, "period")) {
                    if (small_int(v, vl, &period) || period < 1 || period > 3600) err = OTP_E_PERIOD;
                } else if (key_is(p, kl, "algorithm")) {
                    if (key_is(v, vl, "sha1")) algo = OTP_SHA1;
                    else if (key_is(v, vl, "sha256")) algo = OTP_SHA256;
                    else if (key_is(v, vl, "sha512")) algo = OTP_SHA512;
                    else err = OTP_E_ALGO;
                }
            }
            if (err || e >= end) break;
            p = e + 1;
        }
    }

    memset(a, 0, sizeof *a);
    if (!err && otp_base32_normalize(secret, a->secret, sizeof a->secret) <= 0) err = OTP_E_SECRET;
    memset(secret, 0, sizeof secret);
    if (err) {
        memset(a, 0, sizeof *a);
        return err;
    }
    a->digits = digits;
    a->period = period;
    a->algo = algo;
    make_name(a->name, sizeof a->name, label, issuer);
    return OTP_OK;
}

/* ---- otpauth-migration:// (Google Authenticator export) ----
 *
 * data is Base64 of a protobuf message:
 *   MigrationPayload { repeated OtpParameters otp_parameters = 1; int32 version = 2;
 *                      int32 batch_size = 3; int32 batch_index = 4; int32 batch_id = 5; }
 *   OtpParameters { bytes secret = 1; string name = 2; string issuer = 3;
 *                   Algorithm algorithm = 4;  0 unspecified, 1 SHA1, 2 SHA256, 3 SHA512, 4 MD5
 *                   DigitCount digits = 5;    0 unspecified, 1 six, 2 eight
 *                   OtpType type = 6;         0 unspecified, 1 HOTP, 2 TOTP
 *                   int64 counter = 7; } */

typedef struct {
    const uint8_t *p, *end;
} pbuf;

static int pb_varint(pbuf *b, uint64_t *v)
{
    int shift = 0;
    *v = 0;
    while (b->p < b->end && shift < 64) {
        uint8_t c = *b->p++;
        *v |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) return 0;
        shift += 7;
    }
    return -1;
}

/* Reads one field. A varint, 64-bit or 32-bit value lands in *v; a
 * length-delimited one in *data and *len. Returns the field number, 0 at
 * the end, -1 on malformed input. */
static int pb_field(pbuf *b, int *wire, uint64_t *v, const uint8_t **data, size_t *len)
{
    uint64_t key;
    if (b->p >= b->end) return 0;
    if (pb_varint(b, &key) || key >> 3 == 0 || key >> 3 > 0x1fffffff) return -1;
    *wire = (int)(key & 7);
    switch (*wire) {
    case 0:
        if (pb_varint(b, v)) return -1;
        break;
    case 1:
    case 5: {
        size_t n = *wire == 1 ? 8 : 4;
        if ((size_t)(b->end - b->p) < n) return -1;
        b->p += n;
        *v = 0;
        break;
    }
    case 2:
        if (pb_varint(b, v) || *v > (uint64_t)(b->end - b->p)) return -1;
        *data = b->p;
        *len = (size_t)*v;
        b->p += *len;
        break;
    default:
        return -1;
    }
    return (int)(key >> 3);
}

static void pb_str(char *out, size_t cap, const uint8_t *s, size_t len)
{
    if (len >= cap) len = cap - 1;
    memcpy(out, s, len);
    out[len] = 0;
}

/* One OtpParameters. Returns 1 for a usable account, 0 for one this app
 * cannot use, -1 for malformed data. */
static int migration_entry(const uint8_t *data, size_t len, otp_account *a)
{
    pbuf b;
    char name[192] = "", issuer[192] = "";
    const uint8_t *secret = NULL, *d = NULL;
    size_t slen = 0, dl = 0;
    uint64_t v = 0, algo = 0, digits = 0, type = 0;
    int f, wire;
    b.p = data;
    b.end = data + len;
    while ((f = pb_field(&b, &wire, &v, &d, &dl)) > 0) {
        if (f == 1 && wire == 2) { secret = d; slen = dl; }
        else if (f == 2 && wire == 2) pb_str(name, sizeof name, d, dl);
        else if (f == 3 && wire == 2) pb_str(issuer, sizeof issuer, d, dl);
        else if (f == 4 && wire == 0) algo = v;
        else if (f == 5 && wire == 0) digits = v;
        else if (f == 6 && wire == 0) type = v;
    }
    if (f < 0) return -1;
    if (type == 1 || (type != 0 && type != 2)) return 0; /* HOTP or unknown */
    if (algo > 3 || digits > 2) return 0;                  /* MD5, or an unknown digit count */
    if (!secret || slen == 0 || slen > 64) return 0;
    memset(a, 0, sizeof *a);
    if (otp_base32_encode(secret, slen, a->secret, sizeof a->secret) <= 0) return 0;
    a->algo = algo == 3 ? OTP_SHA512 : algo == 2 ? OTP_SHA256 : OTP_SHA1;
    a->digits = digits == 2 ? 8 : 6;
    a->period = 30; /* the export format has no period: Google Authenticator only does 30 s */
    make_name(a->name, sizeof a->name, name, issuer);
    return 1;
}

int otp_parse_migration(const char *uri, otp_account *a, int max, int *skipped,
                        int *batch, int *batches)
{
    char b64[4096];
    uint8_t raw[3072];
    const char *p, *end;
    pbuf b;
    const uint8_t *d = NULL;
    size_t dl = 0;
    uint64_t v = 0;
    int n = 0, f, wire, len, ret = -OTP_E_EXPORT;

    *skipped = 0;
    *batch = 0;
    *batches = 1;
    while (is_space((unsigned char)*uri)) uri++;
    end = uri + strlen(uri);
    while (end > uri && is_space((unsigned char)end[-1])) end--;
    if (!prefix_ci(uri, "otpauth-migration://")) return -OTP_E_EXPORT;
    if (!(p = strchr(uri, '?')) || p >= end) return -OTP_E_EXPORT;
    for (p++; p < end;) {
        const char *e = p;
        while (e < end && *e != '&') e++;
        if (e - p > 5 && prefix_ci(p, "data=")) break;
        p = e < end ? e + 1 : e;
    }
    if (p >= end) return -OTP_E_EXPORT;
    {
        const char *e = p + 5;
        while (e < end && *e != '&') e++;
        pct_decode(p + 5, (size_t)(e - (p + 5)), b64, sizeof b64, 0);
    }
    len = otp_base64_decode(b64, strlen(b64), raw, sizeof raw);
    if (len <= 0) goto out;

    b.p = raw;
    b.end = raw + len;
    while ((f = pb_field(&b, &wire, &v, &d, &dl)) > 0) {
        if (f == 1 && wire == 2) {
            otp_account acc;
            int r = migration_entry(d, dl, &acc);
            if (r < 0) goto out;
            if (r == 0 || n >= max) (*skipped)++;
            else a[n++] = acc;
            memset(&acc, 0, sizeof acc);
        } else if (f == 3 && wire == 0 && v >= 1 && v <= 1000) {
            *batches = (int)v;
        } else if (f == 4 && wire == 0 && v < 1000) {
            *batch = (int)v;
        }
    }
    if (f < 0) goto out;
    if (*batch >= *batches) *batch = 0;
    ret = n;
out:
    if (ret < 0) {
        int i;
        for (i = 0; i < n; i++) memset(&a[i], 0, sizeof a[i]);
    }
    memset(b64, 0, sizeof b64);
    memset(raw, 0, sizeof raw);
    return ret;
}

void otp_clean_name(char *s)
{
    unsigned char *r = (unsigned char *)s, *w = r, *start;
    while (*r) {
        int k = u8len(r);
        if (k == 0) { *w++ = '?'; r++; }
        else if (k == 1) { *w++ = (*r < 0x20 || *r == 0x7f) ? ' ' : *r; r++; }
        else while (k--) *w++ = *r++;
    }
    while (w > (unsigned char *)s && w[-1] == ' ') w--;
    *w = 0;
    for (start = (unsigned char *)s; *start == ' '; start++) {}
    if (start != (unsigned char *)s) memmove(s, start, (size_t)(w - start) + 1);
}

/* ---- storage ---- */

int otp_store_load(const char *path, otp_account *a, int max)
{
    char line[512];
    int n = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    while (n < max && fgets(line, sizeof line, f)) {
        char *t1, *t2, *t3, *t4;
        int d, p, algo = OTP_SHA1;
        line[strcspn(line, "\r\n")] = 0;
        if (!(t1 = strchr(line, '\t')) || !(t2 = strchr(t1 + 1, '\t')) ||
            !(t3 = strchr(t2 + 1, '\t')))
            continue;
        *t1 = *t2 = *t3 = 0;
        if ((t4 = strchr(t3 + 1, '\t')) != NULL) { /* the algorithm, when not SHA1 */
            *t4 = 0;
            if (!strcmp(t4 + 1, "SHA256")) algo = OTP_SHA256;
            else if (!strcmp(t4 + 1, "SHA512")) algo = OTP_SHA512;
            else if (strcmp(t4 + 1, "SHA1")) continue;
        }
        if (small_int(line, strlen(line), &d) || d < 6 || d > 8) continue;
        if (small_int(t1 + 1, strlen(t1 + 1), &p) || p < 1 || p > 3600) continue;
        memset(&a[n], 0, sizeof a[n]);
        if (otp_base32_normalize(t2 + 1, a[n].secret, sizeof a[n].secret) <= 0) continue;
        otp_copy(a[n].name, sizeof a[n].name, t3 + 1);
        otp_clean_name(a[n].name);
        a[n].digits = d;
        a[n].period = p;
        a[n].algo = algo;
        n++;
    }
    memset(line, 0, sizeof line);
    fclose(f);
    return n;
}

int otp_store_save(const char *path, const otp_account *a, int n)
{
    char tmp[640];
    int i, ok = 1;
    FILE *f;
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return -1;
    if (!(f = fopen(tmp, "wb"))) return -1;
    /* SHA1 lines are written as the first version wrote them */
    for (i = 0; i < n; i++)
        if (fprintf(f, "%d\t%d\t%s\t%s%s%s\n", a[i].digits, a[i].period, a[i].secret, a[i].name,
                    a[i].algo == OTP_SHA1 ? "" : "\t", a[i].algo == OTP_SHA1 ? "" : otp_algo_name(a[i].algo)) < 0)
            ok = 0;
    if (fflush(f) != 0) ok = 0;
#ifndef _WIN32
    if (fsync(fileno(f)) != 0) ok = 0;
#endif
    if (fclose(f) != 0) ok = 0;
    if (!ok) { remove(tmp); return -1; }
#ifdef _WIN32
    remove(path);
#endif
    return rename(tmp, path) == 0 ? 0 : -1;
}
