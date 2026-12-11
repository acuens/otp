/* Text in the system's own fonts. The framework's TextPaint draws a line
 * into an 8-bit alpha bitmap through JNI and the coverage is copied out,
 * so any script the phone can show works: Chinese, emoji, everything.
 * Lines are cached; all calls belong on the main thread. */
#ifndef TEXT_H
#define TEXT_H

#include <android/native_activity.h>
#include <stdint.h>

typedef struct {
    int w, h;         /* coverage mask, h is the font's full line height */
    int base;         /* baseline, from the top of the mask */
    int left;         /* where the text starts, from the left of the mask */
    int adv;          /* advance width */
    const uint8_t *a; /* w * h coverage, NULL when empty */
} text_mask;

void text_init(ANativeActivity *act);
/* Frees the cache, for low memory or a new density. */
void text_drop(void);

/* A line of UTF-8 text px pixels high, regular or bold (medium weight).
 * With maxw > 0 a line too wide is cut with an ellipsis to fit. The
 * result stays valid until the next text_ call. Never NULL. */
const text_mask *text_line(const char *s, int px, int bold, int maxw);
int text_width(const char *s, int px, int bold);
/* One ASCII character. Keys and codes are drawn this way, so that
 * they never exist as a whole Java string. */
const text_mask *text_char(int ch, int px, int bold);
/* Distance from the baseline up to the top of capitals and accents,
 * and down to the bottom of descenders. */
void text_metrics(int px, int bold, int *ascent, int *descent);

#endif
