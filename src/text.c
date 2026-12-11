#include "text.h"

#include <android/bitmap.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sys.h"

static ANativeActivity *A;

/* Framework classes and methods, looked up once. */
static struct {
    int state; /* 0 not tried, 1 ready, -1 unavailable */
    jobject paint, face[2], config_a8, end;
    jclass bitmap, canvas, textutils;
    jmethodID set_size, set_face, measure, metrics, create, recycle, canvas_new, draw, ellipsize, length;
    jfieldID top, ascent, descent, bottom;
} J;

typedef struct {
    uint32_t hash;
    char *s;
    int px, bold, maxw;
    unsigned age;
    text_mask m;
} entry;

#define CACHE_MAX 192
#define CACHE_BYTES (6u << 20)

static entry cache[CACHE_MAX];
static int ncache;
static unsigned tick;
static size_t bytes;
static const text_mask EMPTY;

static struct {
    int px, bold, ascent, descent, top, bottom;
} metric[16];
static int nmetric;

void text_init(ANativeActivity *act) { A = act; }

static void drop_entry(int i)
{
    bytes -= (size_t)cache[i].m.w * cache[i].m.h;
    free(cache[i].s);
    free((void *)cache[i].m.a);
    cache[i] = cache[--ncache];
}

void text_drop(void)
{
    while (ncache) drop_entry(ncache - 1);
    nmetric = 0;
}

#define JTRY(x) do { if (sys_jfail(e) || !(x)) goto out; } while (0)

static jobject global(JNIEnv *e, jobject o) { return o ? (*e)->NewGlobalRef(e, o) : NULL; }

static int setup(JNIEnv *e)
{
    jclass c;
    jmethodID m;
    jfieldID f;
    if (J.state) return J.state > 0;
    J.state = -1;
    if ((*e)->PushLocalFrame(e, 32) < 0) { sys_jfail(e); return 0; }
    c = (*e)->FindClass(e, "android/text/TextPaint");
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "(I)V");
    JTRY(m);
    J.paint = global(e, (*e)->NewObject(e, c, m, 1 /* ANTI_ALIAS_FLAG */));
    JTRY(J.paint);
    J.set_size = (*e)->GetMethodID(e, c, "setTextSize", "(F)V");
    JTRY(J.set_size);
    J.set_face = (*e)->GetMethodID(e, c, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;");
    JTRY(J.set_face);
    J.measure = (*e)->GetMethodID(e, c, "measureText", "(Ljava/lang/CharSequence;II)F");
    JTRY(J.measure);
    J.metrics = (*e)->GetMethodID(e, c, "getFontMetricsInt", "()Landroid/graphics/Paint$FontMetricsInt;");
    JTRY(J.metrics);

    c = (*e)->FindClass(e, "android/graphics/Paint$FontMetricsInt");
    JTRY(c);
    J.top = (*e)->GetFieldID(e, c, "top", "I");
    J.ascent = (*e)->GetFieldID(e, c, "ascent", "I");
    J.descent = (*e)->GetFieldID(e, c, "descent", "I");
    J.bottom = (*e)->GetFieldID(e, c, "bottom", "I");
    JTRY(J.top && J.ascent && J.descent && J.bottom);

    c = (*e)->FindClass(e, "android/graphics/Typeface");
    JTRY(c);
    m = (*e)->GetStaticMethodID(e, c, "create", "(Ljava/lang/String;I)Landroid/graphics/Typeface;");
    JTRY(m);
    J.face[0] = global(e, (*e)->CallStaticObjectMethod(e, c, m, (*e)->NewStringUTF(e, "sans-serif"), 0));
    JTRY(J.face[0]);
    J.face[1] = global(e, (*e)->CallStaticObjectMethod(e, c, m, (*e)->NewStringUTF(e, "sans-serif-medium"), 0));
    JTRY(J.face[1]);

    c = (*e)->FindClass(e, "android/graphics/Bitmap$Config");
    JTRY(c);
    f = (*e)->GetStaticFieldID(e, c, "ALPHA_8", "Landroid/graphics/Bitmap$Config;");
    JTRY(f);
    J.config_a8 = global(e, (*e)->GetStaticObjectField(e, c, f));
    JTRY(J.config_a8);
    c = (*e)->FindClass(e, "android/graphics/Bitmap");
    JTRY(c);
    J.bitmap = global(e, c);
    J.create = (*e)->GetStaticMethodID(e, c, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    JTRY(J.create);
    J.recycle = (*e)->GetMethodID(e, c, "recycle", "()V");
    JTRY(J.recycle);
    c = (*e)->FindClass(e, "android/graphics/Canvas");
    JTRY(c);
    J.canvas = global(e, c);
    J.canvas_new = (*e)->GetMethodID(e, c, "<init>", "(Landroid/graphics/Bitmap;)V");
    JTRY(J.canvas_new);
    J.draw = (*e)->GetMethodID(e, c, "drawText", "(Ljava/lang/CharSequence;IIFFLandroid/graphics/Paint;)V");
    JTRY(J.draw);

    c = (*e)->FindClass(e, "android/text/TextUtils");
    JTRY(c);
    J.textutils = global(e, c);
    J.ellipsize = (*e)->GetStaticMethodID(
        e, c, "ellipsize",
        "(Ljava/lang/CharSequence;Landroid/text/TextPaint;FLandroid/text/TextUtils$TruncateAt;)Ljava/lang/CharSequence;");
    JTRY(J.ellipsize);
    c = (*e)->FindClass(e, "android/text/TextUtils$TruncateAt");
    JTRY(c);
    f = (*e)->GetStaticFieldID(e, c, "END", "Landroid/text/TextUtils$TruncateAt;");
    JTRY(f);
    J.end = global(e, (*e)->GetStaticObjectField(e, c, f));
    JTRY(J.end);
    c = (*e)->FindClass(e, "java/lang/CharSequence");
    JTRY(c);
    J.length = (*e)->GetMethodID(e, c, "length", "()I");
    JTRY(J.length);
    J.state = 1;
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return J.state > 0;
}

static void style(JNIEnv *e, int px, int bold)
{
    (*e)->CallVoidMethod(e, J.paint, J.set_size, (jfloat)px);
    (*e)->CallObjectMethod(e, J.paint, J.set_face, J.face[bold ? 1 : 0]);
    sys_jfail(e);
}

static int find_metric(JNIEnv *e, int px, int bold)
{
    int i;
    jobject fm;
    for (i = 0; i < nmetric; i++)
        if (metric[i].px == px && metric[i].bold == bold) return i;
    if (nmetric == 16) nmetric = 0;
    i = nmetric;
    memset(&metric[i], 0, sizeof metric[i]);
    metric[i].px = px;
    metric[i].bold = bold;
    /* a fallback close to Roboto's, should the framework fail */
    metric[i].ascent = px * 93 / 100;
    metric[i].descent = px * 25 / 100;
    metric[i].top = -px * 106 / 100;
    metric[i].bottom = px * 28 / 100;
    if (setup(e) && (*e)->PushLocalFrame(e, 4) == 0) {
        style(e, px, bold);
        fm = (*e)->CallObjectMethod(e, J.paint, J.metrics);
        if (!sys_jfail(e) && fm) {
            metric[i].top = (*e)->GetIntField(e, fm, J.top);
            metric[i].ascent = -(*e)->GetIntField(e, fm, J.ascent);
            metric[i].descent = (*e)->GetIntField(e, fm, J.descent);
            metric[i].bottom = (*e)->GetIntField(e, fm, J.bottom);
        }
        (*e)->PopLocalFrame(e, NULL);
    }
    nmetric++;
    return i;
}

void text_metrics(int px, int bold, int *ascent, int *descent)
{
    int i = find_metric(A->env, px, bold);
    *ascent = metric[i].ascent;
    *descent = metric[i].descent;
}

/* Draws cs into a fresh mask. */
static int render(JNIEnv *e, jobject cs, int px, int bold, text_mask *m)
{
    AndroidBitmapInfo info;
    void *pix = NULL;
    jobject bm, cv;
    jint len;
    float width;
    int mi = find_metric(e, px, bold), pad = px / 6 + 2, w, h, y, ok = 0;
    uint8_t *a;

    memset(m, 0, sizeof *m);
    len = (*e)->CallIntMethod(e, cs, J.length);
    JTRY(len >= 0);
    style(e, px, bold);
    width = (*e)->CallFloatMethod(e, J.paint, J.measure, cs, 0, len);
    JTRY(1);
    m->h = metric[mi].bottom - metric[mi].top;
    m->base = -metric[mi].top;
    m->adv = (int)lroundf(width);
    if (len == 0 || width <= 0 || m->h <= 0) return 1;
    w = (int)ceilf(width) + 2 * pad;
    h = m->h;
    bm = (*e)->CallStaticObjectMethod(e, J.bitmap, J.create, w, h, J.config_a8);
    JTRY(bm);
    cv = (*e)->NewObject(e, J.canvas, J.canvas_new, bm);
    JTRY(cv);
    (*e)->CallVoidMethod(e, cv, J.draw, cs, 0, len, (jfloat)pad, (jfloat)m->base, J.paint);
    JTRY(1);
    if (AndroidBitmap_getInfo(e, bm, &info) == ANDROID_BITMAP_RESULT_SUCCESS &&
        info.format == ANDROID_BITMAP_FORMAT_A_8 && (int)info.width == w && (int)info.height == h &&
        AndroidBitmap_lockPixels(e, bm, &pix) == ANDROID_BITMAP_RESULT_SUCCESS) {
        if ((a = malloc((size_t)w * h)) != NULL) {
            for (y = 0; y < h; y++) memcpy(a + (size_t)y * w, (uint8_t *)pix + (size_t)y * info.stride, (size_t)w);
            m->a = a;
            m->w = w;
            m->left = pad;
            ok = 1;
        }
        AndroidBitmap_unlockPixels(e, bm);
    }
    (*e)->CallVoidMethod(e, bm, J.recycle);
out:
    sys_jfail(e);
    return ok;
}

static uint32_t hash(const char *s, int px, int bold, int maxw)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h ^ (uint32_t)px * 2654435761u ^ (uint32_t)bold << 31 ^ (uint32_t)maxw * 40503u;
}

const text_mask *text_line(const char *s, int px, int bold, int maxw)
{
    JNIEnv *e = A->env;
    uint32_t h = hash(s, px, bold, maxw);
    entry n;
    int i;
    jobject str, cs;

    for (i = 0; i < ncache; i++) {
        entry *c = &cache[i];
        if (c->hash == h && c->px == px && c->bold == bold && c->maxw == maxw && !strcmp(c->s, s)) {
            c->age = ++tick;
            return &c->m;
        }
    }
    if (!s[0] || px <= 0 || !setup(e)) return &EMPTY;
    memset(&n, 0, sizeof n);
    if ((*e)->PushLocalFrame(e, 16) < 0) { sys_jfail(e); return &EMPTY; }
    str = sys_jstr(e, s);
    cs = str;
    if (str && maxw > 0) {
        float width;
        style(e, px, bold);
        width = (*e)->CallFloatMethod(e, J.paint, J.measure, str, 0, (*e)->GetStringLength(e, (jstring)str));
        if (!sys_jfail(e) && width > maxw) {
            cs = (*e)->CallStaticObjectMethod(e, J.textutils, J.ellipsize, str, J.paint, (jfloat)maxw, J.end);
            if (sys_jfail(e) || !cs) cs = str;
        }
    }
    if (cs) render(e, cs, px, bold, &n.m);
    (*e)->PopLocalFrame(e, NULL);

    n.s = strdup(s);
    if (!n.s) {
        free((void *)n.m.a);
        return &EMPTY;
    }
    n.hash = h;
    n.px = px;
    n.bold = bold;
    n.maxw = maxw;
    n.age = ++tick;
    bytes += (size_t)n.m.w * n.m.h;
    while (ncache && (ncache >= CACHE_MAX || bytes > CACHE_BYTES)) {
        int old = 0;
        for (i = 1; i < ncache; i++)
            if (cache[i].age < cache[old].age) old = i;
        drop_entry(old);
    }
    cache[ncache] = n;
    return &cache[ncache++].m;
}

int text_width(const char *s, int px, int bold) { return text_line(s, px, bold, 0)->adv; }

const text_mask *text_char(int ch, int px, int bold)
{
    char s[2];
    s[0] = (char)(ch > 32 && ch < 127 ? ch : ' ');
    s[1] = 0;
    return text_line(s, px, bold, 0);
}
