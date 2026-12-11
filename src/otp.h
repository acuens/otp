/* TOTP core: SHA-1, HMAC, Base32, HOTP/TOTP, otpauth:// and Google
 * Authenticator export links, and the account file. Plain C99, no
 * platform code, so it also builds and runs on the host for the tests. */
#ifndef OTP_H
#define OTP_H

#include <stddef.h>
#include <stdint.h>

/* HMAC hash of an account. SHA1 is what nearly every site uses. */
enum { OTP_SHA1, OTP_SHA256, OTP_SHA512 };

typedef struct {
    char name[128];   /* UTF-8 label shown in the list, e.g. "GitHub:alice" */
    char secret[128]; /* normalized Base32: A-Z 2-7, no spaces or padding */
    int digits;       /* 6..8 */
    int period;       /* seconds, usually 30 */
    int algo;         /* OTP_SHA1, OTP_SHA256 or OTP_SHA512 */
} otp_account;

/* Why a link was refused. The app turns these into words. */
enum {
    OTP_OK,
    OTP_E_NOT_OTPAUTH, /* not an otpauth:// link */
    OTP_E_HOTP,        /* counter-based codes are not supported */
    OTP_E_TYPE,        /* otpauth://<type> is neither totp nor hotp */
    OTP_E_DIGITS,      /* digits outside 6..8 */
    OTP_E_PERIOD,      /* period outside 1..3600 */
    OTP_E_ALGO,        /* anything but SHA1, SHA256 and SHA512 */
    OTP_E_SECRET,      /* no usable secret */
    OTP_E_EXPORT,      /* an export link whose data cannot be read */
};

void otp_sha1(const void *data, size_t len, uint8_t out[20]);
void otp_sha256(const void *data, size_t len, uint8_t out[32]);
void otp_sha512(const void *data, size_t len, uint8_t out[64]);
/* HMAC with one of the OTP_SHA hashes. Returns the length written: 20, 32 or 64. */
int otp_hmac(int algo, const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[64]);
/* "SHA1", "SHA256" or "SHA512". */
const char *otp_algo_name(int algo);

/* Uppercases and drops spaces, dashes and '=' padding. Returns the length,
 * or -1 on a character outside the Base32 alphabet or when out is too small. */
int otp_base32_normalize(const char *in, char *out, size_t cap);
/* Returns the number of bytes written, or -1. */
int otp_base32_decode(const char *in, uint8_t *out, size_t cap);
/* Unpadded Base32. Returns the length, or -1 when out is too small. */
int otp_base32_encode(const uint8_t *in, size_t len, char *out, size_t cap);
/* Standard or URL-safe alphabet, padding optional, spaces read as '+'.
 * Returns the number of bytes written, or -1. */
int otp_base64_decode(const char *in, size_t len, uint8_t *out, size_t cap);

uint32_t otp_hotp(int algo, const uint8_t *key, size_t klen, uint64_t counter, int digits);
/* The code for Unix time t. Returns 0, or -1 if the secret is unusable. */
int otp_totp(const otp_account *a, int64_t t, uint32_t *code);

/* otpauth://totp/LABEL?secret=...&issuer=...&digits=...&period=...&algorithm=...
 * Returns OTP_OK or one of the OTP_E_ codes. */
int otp_parse_uri(const char *uri, otp_account *a);

/* Google Authenticator's export link, otpauth-migration://offline?data=...
 * Stores up to max accounts in a and returns how many, or -OTP_E_EXPORT.
 * *skipped counts the entries this app cannot use (HOTP, MD5, ...).
 * A large export is split over several QR codes: *batch is this one's
 * index from 0 and *batches the total. */
int otp_parse_migration(const char *uri, otp_account *a, int max, int *skipped,
                        int *batch, int *batches);

/* Copies src into dst, cut to fit cap bytes but never inside a UTF-8 sequence. */
void otp_copy(char *dst, size_t cap, const char *src);
/* Turns control characters into spaces and bytes that are not UTF-8 into
 * '?', then trims spaces at both ends. */
void otp_clean_name(char *s);

/* One account per line: digits TAB period TAB secret TAB name, then TAB
 * SHA256 or TAB SHA512 for those; a SHA1 line is as the first version
 * wrote it. save writes a temporary file and renames it over the old one. */
int otp_store_load(const char *path, otp_account *a, int max);
int otp_store_save(const char *path, const otp_account *a, int n);

#endif
