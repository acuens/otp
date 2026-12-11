/* Host tests for src/otp.c, using the published test vectors of FIPS 180,
 * RFC 2202, RFC 4226 and RFC 6238. Run: ./build.sh test */
#include "../src/otp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            fails++;                                                   \
        }                                                              \
    } while (0)

static void hex(const uint8_t *p, size_t n, char *out)
{
    size_t i;
    for (i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]);
}

static void check_sha1(const void *data, size_t len, const char *want)
{
    uint8_t h[20];
    char s[41];
    otp_sha1(data, len, h);
    hex(h, 20, s);
    if (strcmp(s, want)) { printf("FAIL sha1: got %s want %s\n", s, want); fails++; }
}

static void check_sha2(int bits, const void *data, size_t len, const char *want)
{
    uint8_t h[64];
    char s[129];
    if (bits == 256) otp_sha256(data, len, h);
    else otp_sha512(data, len, h);
    hex(h, (size_t)bits / 8, s);
    if (strcmp(s, want)) { printf("FAIL sha%d: got %s want %s\n", bits, s, want); fails++; }
}

static void check_hmac(int algo, const uint8_t *k, size_t kl, const char *msg, const char *want)
{
    uint8_t h[64];
    char s[129];
    int n = otp_hmac(algo, k, kl, (const uint8_t *)msg, strlen(msg), h);
    hex(h, (size_t)n, s);
    if (strcmp(s, want)) { printf("FAIL hmac %s: got %s want %s\n", otp_algo_name(algo), s, want); fails++; }
}

/* Protobuf writers for building export payloads. */
static size_t pb_varint(uint8_t *p, size_t n, uint64_t v)
{
    while (v >= 0x80) { p[n++] = (uint8_t)(v | 0x80); v >>= 7; }
    p[n++] = (uint8_t)v;
    return n;
}

static size_t pb_int(uint8_t *p, size_t n, int field, uint64_t v)
{
    n = pb_varint(p, n, (uint64_t)field << 3);
    return pb_varint(p, n, v);
}

static size_t pb_bytes(uint8_t *p, size_t n, int field, const void *d, size_t len)
{
    n = pb_varint(p, n, (uint64_t)field << 3 | 2);
    n = pb_varint(p, n, len);
    memcpy(p + n, d, len);
    return n + len;
}

static char *b64enc(const uint8_t *p, size_t n, char *out)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i, o = 0;
    for (i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[o++] = abc[v >> 18 & 63];
        out[o++] = abc[v >> 12 & 63];
        out[o++] = i + 1 < n ? abc[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? abc[v & 63] : '=';
    }
    out[o] = 0;
    return out;
}

/* Percent-encodes '+', '/' and '=' the way Google Authenticator does. */
static const char *pct(const char *s)
{
    static char out[2048];
    size_t o = 0;
    for (; *s; s++) {
        if (*s == '+' || *s == '/' || *s == '=') o += (size_t)sprintf(out + o, "%%%02X", *s);
        else out[o++] = *s;
    }
    out[o] = 0;
    return out;
}

int main(void)
{
    int i;

    /* SHA-1 */
    check_sha1("", 0, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    check_sha1("abc", 3, "a9993e364706816aba3e25717850c26c9cd0d89d");
    check_sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
               "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    {
        char *m = malloc(1000000);
        memset(m, 'a', 1000000);
        check_sha1(m, 1000000, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
        free(m);
    }

    /* SHA-256 and SHA-512, FIPS 180 examples (also checked with .NET) */
    {
        static const char m56[] = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        static const char m112[] = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmno"
                                   "ijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
        char *m = malloc(1000000);
        check_sha2(256, "", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        check_sha2(256, "abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        check_sha2(256, m56, 56, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        check_sha2(256, m112, 112, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");
        check_sha2(512, "", 0, "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                               "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
        check_sha2(512, "abc", 3, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                                  "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
        check_sha2(512, m56, 56, "204a8fc6dda82f0a0ced7beb8e08a41657c16ef468b228a8279be331a703c335"
                                 "96fd15c13b1b07f9aa1d3bea57789ca031ad85c7a71dd70354ec631238ca3445");
        check_sha2(512, m112, 112, "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
                                   "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");
        memset(m, 'a', 1000000);
        check_sha2(256, m, 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        check_sha2(512, m, 1000000, "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
                                    "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");
        free(m);
    }

    /* HMAC: RFC 2202 cases 1, 2 and 6 for SHA1, RFC 4231 cases 1, 2 and 6 for SHA-2 */
    {
        uint8_t k1[20], k6[131];
        static const char big[] = "Test Using Larger Than Block-Size Key - Hash Key First";
        memset(k1, 0x0b, sizeof k1);
        memset(k6, 0xaa, sizeof k6);
        check_hmac(OTP_SHA1, k1, 20, "Hi There", "b617318655057264e28bc0b6fb378c8ef146be00");
        check_hmac(OTP_SHA1, (const uint8_t *)"Jefe", 4, "what do ya want for nothing?",
                   "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
        check_hmac(OTP_SHA1, k6, 80, big, "aa4ae5e15272d00e95705637ce8a3b55ed402112");
        check_hmac(OTP_SHA256, k1, 20, "Hi There", "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
        check_hmac(OTP_SHA256, (const uint8_t *)"Jefe", 4, "what do ya want for nothing?",
                   "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
        check_hmac(OTP_SHA256, k6, 131, big, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
        check_hmac(OTP_SHA512, k1, 20, "Hi There",
                   "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
                   "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854");
        check_hmac(OTP_SHA512, (const uint8_t *)"Jefe", 4, "what do ya want for nothing?",
                   "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea250554"
                   "9758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737");
        check_hmac(OTP_SHA512, k6, 131, big,
                   "80b24263c7c1a3ebb71493c1dd7be8b49b46d1f41b4aeec1121b013783f8f352"
                   "6b56d037e05f2598bd0fd2215d6a1e5295e64f73f63f0aec8b915a985d786598");
    }

    /* Base32 */
    {
        uint8_t b[64];
        char n[64];
        CHECK(otp_base32_decode("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ", b, sizeof b) == 20);
        CHECK(memcmp(b, "12345678901234567890", 20) == 0);
        CHECK(otp_base32_decode("jbsw y3dp ehpk 3pxp", b, sizeof b) == 10);
        CHECK(memcmp(b, "Hello!\xde\xad\xbe\xef", 10) == 0);
        CHECK(otp_base32_decode("MZXW6===", b, sizeof b) == 3 && memcmp(b, "foo", 3) == 0);
        CHECK(otp_base32_decode("ABC1", b, sizeof b) == -1);
        CHECK(otp_base32_decode("GEZDGNBV", b, 4) == -1);
        CHECK(otp_base32_normalize("jbsw-y3dp ehpk 3pxp==", n, sizeof n) == 16);
        CHECK(strcmp(n, "JBSWY3DPEHPK3PXP") == 0);
        CHECK(otp_base32_normalize("abc0", n, sizeof n) == -1);
        CHECK(otp_base32_normalize("  ", n, sizeof n) == 0);
    }

    /* HOTP, RFC 4226 appendix D */
    {
        static const uint32_t want[10] = {755224, 287082, 359152, 969429, 338314,
                                          254676, 287922, 162583, 399871, 520489};
        for (i = 0; i < 10; i++)
            CHECK(otp_hotp(OTP_SHA1, (const uint8_t *)"12345678901234567890", 20, (uint64_t)i, 6) == want[i]);
    }

    /* TOTP, RFC 6238 appendix B: SHA1, SHA256 and SHA512, 8 digits. The
     * seeds are "1234567890" repeated to 20, 32 and 64 bytes. */
    {
        static const struct { int64_t t; uint32_t code[3]; } v[] = {
            {59, {94287082, 46119246, 90693936}},
            {1111111109, {7081804, 68084774, 25091201}},
            {1111111111, {14050471, 67062674, 99943326}},
            {1234567890, {89005924, 91819424, 93441116}},
            {2000000000, {69279037, 90698825, 38618901}},
            {20000000000LL, {65353130, 77737706, 47863826}},
        };
        static const char seed[] = "1234567890123456789012345678901234567890123456789012345678901234";
        static const int algo[3] = {OTP_SHA1, OTP_SHA256, OTP_SHA512}, seed_len[3] = {20, 32, 64};
        otp_account a;
        uint32_t c;
        int j;
        for (j = 0; j < 3; j++) {
            memset(&a, 0, sizeof a);
            CHECK(otp_base32_encode((const uint8_t *)seed, (size_t)seed_len[j], a.secret, sizeof a.secret) > 0);
            a.digits = 8;
            a.period = 30;
            a.algo = algo[j];
            for (i = 0; i < (int)(sizeof v / sizeof v[0]); i++) {
                CHECK(otp_totp(&a, v[i].t, &c) == 0);
                if (c != v[i].code[j]) {
                    printf("FAIL totp %s t=%lld got %u\n", otp_algo_name(algo[j]), (long long)v[i].t, c);
                    fails++;
                }
            }
        }
        strcpy(a.secret, "NOT*BASE32");
        CHECK(otp_totp(&a, 59, &c) == -1);
    }

    /* Base32 encoding and Base64 decoding */
    {
        char s[64];
        uint8_t b[64];
        CHECK(otp_base32_encode((const uint8_t *)"Hello!\xde\xad\xbe\xef", 10, s, sizeof s) == 16);
        CHECK(strcmp(s, "JBSWY3DPEHPK3PXP") == 0);
        CHECK(otp_base32_encode((const uint8_t *)"foo", 3, s, sizeof s) == 5 && strcmp(s, "MZXW6") == 0);
        CHECK(otp_base32_encode((const uint8_t *)"12345678901234567890", 20, s, 32) == -1);
        CHECK(otp_base64_decode("SGVsbG8h3q2+7w==", 16, b, sizeof b) == 10);
        CHECK(memcmp(b, "Hello!\xde\xad\xbe\xef", 10) == 0);
        CHECK(otp_base64_decode("SGVsbG8h3q2-7w", 14, b, sizeof b) == 10); /* URL-safe, unpadded */
        CHECK(memcmp(b, "Hello!\xde\xad\xbe\xef", 10) == 0);
        CHECK(otp_base64_decode("SGVsbG8h3q2 7w", 14, b, sizeof b) == 10); /* '+' turned into ' ' */
        CHECK(memcmp(b, "Hello!\xde\xad\xbe\xef", 10) == 0);
        CHECK(otp_base64_decode("SGV*", 4, b, sizeof b) == -1);
        CHECK(otp_base64_decode("SGVsbG8h", 8, b, 3) == -1);
    }

    /* UTF-8: cutting and cleaning never leave half a character */
    {
        char s[16];
        otp_copy(s, 8, "ab\xe4\xb8\xad\xe6\x96\x87x"); /* "ab中文x" */
        CHECK(strcmp(s, "ab\xe4\xb8\xad") == 0);
        otp_copy(s, 6, "ab\xe4\xb8\xad");
        CHECK(strcmp(s, "ab\xe4\xb8\xad") == 0);
        otp_copy(s, 5, "ab\xe4\xb8\xad");
        CHECK(strcmp(s, "ab") == 0);
        strcpy(s, " \t\xe4\xb8\xad\xff\x01z\xe4\xb8 ");
        otp_clean_name(s);
        CHECK(strcmp(s, "\xe4\xb8\xad? z??") == 0);
        strcpy(s, "\xf0\x9f\x94\x91 key"); /* emoji survive */
        otp_clean_name(s);
        CHECK(strcmp(s, "\xf0\x9f\x94\x91 key") == 0);
    }

    /* otpauth:// */
    {
        otp_account a;
        CHECK(otp_parse_uri("otpauth://totp/Example:alice@google.com?secret=JBSWY3DPEHPK3PXP&issuer=Example",
                            &a) == OTP_OK);
        CHECK(strcmp(a.name, "Example:alice@google.com") == 0);
        CHECK(strcmp(a.secret, "JBSWY3DPEHPK3PXP") == 0);
        CHECK(a.digits == 6 && a.period == 30);

        CHECK(otp_parse_uri("  OTPAUTH://TOTP/alice%40corp.com?issuer=ACME+Co&secret=jbsw%20y3dp&digits=8&period=60&algorithm=SHA1\n",
                            &a) == OTP_OK);
        CHECK(strcmp(a.name, "ACME Co:alice@corp.com") == 0);
        CHECK(strcmp(a.secret, "JBSWY3DP") == 0);
        CHECK(a.digits == 8 && a.period == 60);

        /* raw spaces, as in links copied out of chats; trailing newline */
        CHECK(otp_parse_uri("otpauth://totp/ACME Co:bob@acme.io?secret=GEZD GNBV&issuer=ACME Co&period=60\r\n",
                            &a) == OTP_OK);
        CHECK(strcmp(a.name, "ACME Co:bob@acme.io") == 0);
        CHECK(strcmp(a.secret, "GEZDGNBV") == 0);
        CHECK(a.digits == 6 && a.period == 60);

        CHECK(otp_parse_uri("otpauth://totp/?secret=JBSWY3DP&issuer=Only", &a) == OTP_OK);
        CHECK(strcmp(a.name, "Only") == 0);

        CHECK(otp_parse_uri("otpauth://totp/x%09y%0A?secret=JBSWY3DP", &a) == OTP_OK);
        CHECK(strcmp(a.name, "x y") == 0);

        /* Chinese issuer and label, percent-encoded and raw */
        CHECK(otp_parse_uri("otpauth://totp/%E5%BC%A0%E4%B8%89?secret=JBSWY3DP&issuer=%E6%8B%9B%E5%95%86%E9%93%B6%E8%A1%8C",
                            &a) == OTP_OK);
        CHECK(strcmp(a.name, "招商银行:张三") == 0);
        CHECK(otp_parse_uri("otpauth://totp/阿里云:李四?secret=JBSWY3DP&issuer=阿里云", &a) == OTP_OK);
        CHECK(strcmp(a.name, "阿里云:李四") == 0);
        /* a label longer than the name keeps whole characters */
        CHECK(otp_parse_uri("otpauth://totp/一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十?secret=JBSWY3DP",
                            &a) == OTP_OK);
        CHECK(strlen(a.name) == 126);

        /* algorithms */
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP", &a) == OTP_OK && a.algo == OTP_SHA1);
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP&algorithm=SHA256", &a) == OTP_OK && a.algo == OTP_SHA256);
        CHECK(otp_parse_uri("otpauth://totp/x?algorithm=sha512&secret=JBSWY3DP", &a) == OTP_OK && a.algo == OTP_SHA512);
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP&algorithm=MD5", &a) == OTP_E_ALGO);
        /* an error after the secret leaves nothing of it behind */
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP&digits=9", &a) == OTP_E_DIGITS && a.secret[0] == 0);

        CHECK(otp_parse_uri("otpauth://hotp/x?secret=JBSWY3DP&counter=1", &a) == OTP_E_HOTP);
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP&digits=10", &a) == OTP_E_DIGITS);
        CHECK(otp_parse_uri("otpauth://totp/x?secret=JBSWY3DP&period=0", &a) == OTP_E_PERIOD);
        CHECK(otp_parse_uri("otpauth://totp/x?issuer=y", &a) == OTP_E_SECRET);
        CHECK(otp_parse_uri("otpauth://totp/x?secret=0189", &a) == OTP_E_SECRET);
        CHECK(otp_parse_uri("otpauth://steam/x?secret=JBSWY3DP", &a) == OTP_E_TYPE);
        CHECK(otp_parse_uri("https://example.com", &a) == OTP_E_NOT_OTPAUTH);
    }

    /* otpauth-migration://, built here field by field */
    {
        static const char want_b64[] = "Ci0KCkhlbGxvId6tvu8SEGFsaWNlQGdvb2dsZS5jb20aB0V4YW1wbGUgASgBMAI=";
        uint8_t pb[512], e1[128], e2[128], e3[64], e4[64], e5[64];
        size_t n = 0, n1 = 0, n2 = 0, n3 = 0, n4 = 0, n5 = 0;
        char uri[2048], b64[1024];
        otp_account a[8];
        int skipped, batch, batches;

        n1 = pb_bytes(e1, n1, 1, "Hello!\xde\xad\xbe\xef", 10);
        n1 = pb_bytes(e1, n1, 2, "alice@google.com", 16);
        n1 = pb_bytes(e1, n1, 3, "Example", 7);
        n1 = pb_int(e1, n1, 4, 1);
        n1 = pb_int(e1, n1, 5, 1);
        n1 = pb_int(e1, n1, 6, 2);
        n2 = pb_bytes(e2, n2, 1, "12345678901234567890", 20);
        n2 = pb_bytes(e2, n2, 2, "张三", strlen("张三"));
        n2 = pb_bytes(e2, n2, 3, "招商银行", strlen("招商银行"));
        n2 = pb_int(e2, n2, 5, 2);
        n2 = pb_int(e2, n2, 6, 2);
        n2 = pb_int(e2, n2, 99, 7); /* unknown fields are skipped */
        n3 = pb_bytes(e3, n3, 1, "12345678901234567890", 20);
        n3 = pb_int(e3, n3, 6, 1); /* HOTP */
        n4 = pb_bytes(e4, n4, 1, "12345678901234567890", 20);
        n4 = pb_int(e4, n4, 4, 2); /* SHA256 */
        n4 = pb_int(e4, n4, 6, 2);
        n5 = pb_bytes(e5, n5, 1, "12345678901234567890", 20);
        n5 = pb_int(e5, n5, 4, 4); /* MD5 */

        n = pb_bytes(pb, n, 1, e1, n1);
        CHECK(strcmp(b64enc(pb, n, b64), want_b64) == 0); /* same as .NET Convert.ToBase64String */
        n = pb_bytes(pb, n, 1, e2, n2);
        n = pb_bytes(pb, n, 1, e3, n3);
        n = pb_bytes(pb, n, 1, e4, n4);
        n = pb_bytes(pb, n, 1, e5, n5);
        n = pb_int(pb, n, 2, 1);
        n = pb_int(pb, n, 3, 2);
        n = pb_int(pb, n, 4, 1);
        n = pb_int(pb, n, 5, 12345);
        snprintf(uri, sizeof uri, "otpauth-migration://offline?data=%.2000s", pct(b64enc(pb, n, b64)));
        CHECK(otp_parse_migration(uri, a, 8, &skipped, &batch, &batches) == 3);
        CHECK(skipped == 2 && batch == 1 && batches == 2); /* the HOTP and the MD5 one */
        CHECK(strcmp(a[0].name, "Example:alice@google.com") == 0);
        CHECK(strcmp(a[0].secret, "JBSWY3DPEHPK3PXP") == 0);
        CHECK(a[0].digits == 6 && a[0].period == 30 && a[0].algo == OTP_SHA1);
        CHECK(strcmp(a[1].name, "招商银行:张三") == 0);
        CHECK(strcmp(a[1].secret, "GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ") == 0);
        CHECK(a[1].digits == 8 && a[1].algo == OTP_SHA1);
        CHECK(a[2].algo == OTP_SHA256 && a[2].digits == 6);

        /* room for one: the rest count as skipped */
        CHECK(otp_parse_migration(uri, a, 1, &skipped, &batch, &batches) == 1 && skipped == 4);
        /* unencoded Base64 with '+' and '/' as some scanners pass it on */
        snprintf(uri, sizeof uri, "otpauth-migration://offline?data=%s", b64enc(pb, n, b64));
        CHECK(otp_parse_migration(uri, a, 8, &skipped, &batch, &batches) == 3);
        /* broken data */
        CHECK(otp_parse_migration("otpauth-migration://offline?data=Cj0KCkhl", a, 8, &skipped, &batch, &batches) == -OTP_E_EXPORT);
        CHECK(otp_parse_migration("otpauth-migration://offline?x=1", a, 8, &skipped, &batch, &batches) == -OTP_E_EXPORT);
        CHECK(otp_parse_migration("otpauth://totp/x?secret=JBSWY3DP", a, 8, &skipped, &batch, &batches) == -OTP_E_EXPORT);
    }

    /* storage round trip, including lines that must be skipped */
    {
        otp_account in[3], out[6];
        const char *path = "build/test_store.txt";
        char text[512];
        size_t len;
        FILE *f;
        memset(in, 0, sizeof in);
        strcpy(in[0].name, "GitHub:alice");
        strcpy(in[0].secret, "JBSWY3DPEHPK3PXP");
        in[0].digits = 6; in[0].period = 30;
        strcpy(in[1].name, "招商银行:张三");
        strcpy(in[1].secret, "GEZDGNBV");
        in[1].digits = 8; in[1].period = 60;
        strcpy(in[2].name, "corp");
        strcpy(in[2].secret, "MFRGGZDF");
        in[2].digits = 6; in[2].period = 30; in[2].algo = OTP_SHA512;
        CHECK(otp_store_save(path, in, 3) == 0);
        /* SHA1 lines are as the first version wrote them; others add the algorithm */
        f = fopen(path, "rb");
        len = fread(text, 1, sizeof text - 1, f);
        fclose(f);
        text[len] = 0;
        CHECK(strcmp(text, "6\t30\tJBSWY3DPEHPK3PXP\tGitHub:alice\n8\t60\tGEZDGNBV\t招商银行:张三\n"
                           "6\t30\tMFRGGZDF\tcorp\tSHA512\n") == 0);
        f = fopen(path, "ab");
        fputs("garbage line\n9\t30\tJBSWY3DP\tbad digits\n6\t30\tJBSWY3DP\tunknown\tMD5\n", f);
        fputs("7\t45\tKRUGKZJA\told line\r\n", f); /* as an old version wrote it, with a stray CR */
        fclose(f);
        CHECK(otp_store_load(path, out, 6) == 4);
        CHECK(memcmp(in, out, sizeof in) == 0);
        CHECK(strcmp(out[3].name, "old line") == 0 && out[3].digits == 7 && out[3].period == 45 &&
              out[3].algo == OTP_SHA1);
        CHECK(otp_store_load("build/does_not_exist.txt", out, 4) == 0);
        remove(path);
    }

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("all tests passed\n");
    return 0;
}
