/* QR code reader for camera frames. Plain C99, no platform code. */
#ifndef QR_H
#define QR_H

#include <stddef.h>
#include <stdint.h>

/* Looks for one QR code in an 8-bit grayscale image (dark modules on a
 * light background, any rotation, moderate perspective) and decodes it.
 * stride is the distance between rows in bytes. On success the payload is
 * written to out with a terminating NUL and its length is returned;
 * otherwise -1. Needs about w * h bytes of heap while it runs. */
int qr_decode(const uint8_t *img, int w, int h, int stride, char *out, size_t cap);

#endif
