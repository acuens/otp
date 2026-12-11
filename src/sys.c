/* Framework calls through JNI. Every function runs on the main thread,
 * the only one with act->env, and keeps its local references inside a
 * local frame. A Java exception never escapes: it is cleared and the
 * call reports failure. */
#include "sys.h"

#include <android/configuration.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ANativeActivity *A;

/* The open text entry dialog: global references while it is up. */
static struct {
    jobject dialog, edit, done;
} P;

void sys_init(ANativeActivity *act) { A = act; }

int sys_jfail(JNIEnv *e)
{
    if ((*e)->ExceptionCheck(e)) {
        (*e)->ExceptionClear(e);
        return 1;
    }
    return 0;
}

#define JTRY(x) do { if (sys_jfail(e) || !(x)) goto out; } while (0)

static jmethodID method(JNIEnv *e, jobject obj, const char *name, const char *sig)
{
    jclass c = (*e)->GetObjectClass(e, obj);
    jmethodID m = c ? (*e)->GetMethodID(e, c, name, sig) : NULL;
    if (sys_jfail(e)) return NULL;
    return m;
}

/* ---- strings ---- */

/* The next code point of UTF-8 text; malformed bytes give U+FFFD. */
static uint32_t next_utf8(const unsigned char **p)
{
    const unsigned char *s = *p;
    uint32_t c = s[0], m;
    int n, i;
    if (c < 0x80) { *p = s + 1; return c; }
    if (c >= 0xC2 && c <= 0xDF) { n = 1; m = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { n = 2; m = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 3; m = c & 0x07; }
    else { *p = s + 1; return 0xFFFD; }
    for (i = 1; i <= n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *p = s + i; return 0xFFFD; }
        m = m << 6 | (s[i] & 0x3F);
    }
    *p = s + n + 1;
    if ((n == 2 && m < 0x800) || (n == 3 && (m < 0x10000 || m > 0x10FFFF)) || (m >= 0xD800 && m <= 0xDFFF))
        return 0xFFFD;
    return m;
}

jstring sys_jstr(JNIEnv *e, const char *utf8)
{
    size_t n = strlen(utf8), k = 0; /* UTF-16 never needs more units than UTF-8 has bytes */
    jchar buf[256], *u = n < 256 ? buf : malloc(n * sizeof *u);
    const unsigned char *p = (const unsigned char *)utf8;
    jstring s;
    if (!u) return NULL;
    while (*p) {
        uint32_t c = next_utf8(&p);
        if (c >= 0x10000) {
            c -= 0x10000;
            u[k++] = (jchar)(0xD800 | c >> 10);
            u[k++] = (jchar)(0xDC00 | (c & 0x3FF));
        } else {
            u[k++] = (jchar)c;
        }
    }
    s = (*e)->NewString(e, u, (jsize)k);
    memset(u, 0, k * sizeof *u); /* it may be a code */
    if (u != buf) free(u);
    if (sys_jfail(e)) return NULL;
    return s;
}

int sys_utf8(JNIEnv *e, jobject obj, char *out, size_t cap)
{
    jclass sc;
    jstring s = NULL;
    jsize len, i;
    jchar *u;
    size_t n = 0;
    if (!cap) return -1;
    out[0] = 0;
    if (!obj) return -1;
    sc = (*e)->FindClass(e, "java/lang/String");
    if (sys_jfail(e) || !sc) return -1;
    if ((*e)->IsInstanceOf(e, obj, sc)) {
        s = (jstring)obj;
    } else {
        jmethodID m = method(e, obj, "toString", "()Ljava/lang/String;");
        if (!m) return -1;
        s = (jstring)(*e)->CallObjectMethod(e, obj, m);
        if (sys_jfail(e) || !s) return -1;
    }
    len = (*e)->GetStringLength(e, s);
    if (!(u = malloc((size_t)len * sizeof *u + 1))) return -1;
    (*e)->GetStringRegion(e, s, 0, len, u);
    if (sys_jfail(e)) { free(u); return -1; }
    for (i = 0; i < len; i++) {
        uint32_t c = u[i];
        char t[4];
        size_t k;
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00u);
            i++;
        } else if (c >= 0xD800 && c <= 0xDFFF) {
            c = 0xFFFD;
        }
        if (c < 0x80) { t[0] = (char)c; k = 1; }
        else if (c < 0x800) { t[0] = (char)(0xC0 | c >> 6); t[1] = (char)(0x80 | (c & 0x3F)); k = 2; }
        else if (c < 0x10000) {
            t[0] = (char)(0xE0 | c >> 12); t[1] = (char)(0x80 | (c >> 6 & 0x3F)); t[2] = (char)(0x80 | (c & 0x3F)); k = 3;
        } else {
            t[0] = (char)(0xF0 | c >> 18); t[1] = (char)(0x80 | (c >> 12 & 0x3F));
            t[2] = (char)(0x80 | (c >> 6 & 0x3F)); t[3] = (char)(0x80 | (c & 0x3F)); k = 4;
        }
        if (n + k >= cap) break;
        memcpy(out + n, t, k);
        n += k;
    }
    out[n] = 0;
    memset(u, 0, (size_t)len * sizeof *u);
    free(u);
    return (int)n;
}

/* ---- clipboard ---- */

static jobject clipboard_manager(JNIEnv *e)
{
    jmethodID m = method(e, A->clazz, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jobject cm;
    if (!m) return NULL;
    cm = (*e)->CallObjectMethod(e, A->clazz, m, (*e)->NewStringUTF(e, "clipboard"));
    return sys_jfail(e) ? NULL : cm;
}

/* Asks Android 13+ to hide the clipboard preview for this clip. */
static void mark_sensitive(JNIEnv *e, jobject clip)
{
    jclass c;
    jmethodID ctor, put, m;
    jobject bundle, desc;
    c = (*e)->FindClass(e, "android/os/PersistableBundle");
    JTRY(c);
    ctor = (*e)->GetMethodID(e, c, "<init>", "()V");
    JTRY(ctor);
    put = (*e)->GetMethodID(e, c, "putBoolean", "(Ljava/lang/String;Z)V");
    JTRY(put);
    bundle = (*e)->NewObject(e, c, ctor);
    JTRY(bundle);
    (*e)->CallVoidMethod(e, bundle, put, (*e)->NewStringUTF(e, "android.content.extra.IS_SENSITIVE"), JNI_TRUE);
    JTRY(1);
    m = method(e, clip, "getDescription", "()Landroid/content/ClipDescription;");
    JTRY(m);
    desc = (*e)->CallObjectMethod(e, clip, m);
    JTRY(desc);
    m = method(e, desc, "setExtras", "(Landroid/os/PersistableBundle;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, desc, m, bundle);
out:
    sys_jfail(e);
}

int sys_clipboard_put(const char *s)
{
    JNIEnv *e = A->env;
    jobject cm, clip;
    jclass c;
    jmethodID m;
    int ok = 0;
    if ((*e)->PushLocalFrame(e, 32) < 0) { sys_jfail(e); return 0; }
    cm = clipboard_manager(e);
    JTRY(cm);
    c = (*e)->FindClass(e, "android/content/ClipData");
    JTRY(c);
    m = (*e)->GetStaticMethodID(e, c, "newPlainText",
                                "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/ClipData;");
    JTRY(m);
    clip = (*e)->CallStaticObjectMethod(e, c, m, (*e)->NewStringUTF(e, "OTP"), sys_jstr(e, s));
    JTRY(clip);
    mark_sensitive(e, clip);
    m = method(e, cm, "setPrimaryClip", "(Landroid/content/ClipData;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, cm, m, clip);
    ok = !sys_jfail(e);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return ok;
}

int sys_clipboard_get(char *out, size_t cap)
{
    JNIEnv *e = A->env;
    jobject cm, clip, item, cs;
    jmethodID m;
    jint count;
    int n = 0;
    out[0] = 0;
    if ((*e)->PushLocalFrame(e, 32) < 0) { sys_jfail(e); return 0; }
    cm = clipboard_manager(e);
    JTRY(cm);
    m = method(e, cm, "getPrimaryClip", "()Landroid/content/ClipData;");
    JTRY(m);
    clip = (*e)->CallObjectMethod(e, cm, m);
    JTRY(clip);
    m = method(e, clip, "getItemCount", "()I");
    JTRY(m);
    count = (*e)->CallIntMethod(e, clip, m);
    JTRY(count > 0);
    m = method(e, clip, "getItemAt", "(I)Landroid/content/ClipData$Item;");
    JTRY(m);
    item = (*e)->CallObjectMethod(e, clip, m, 0);
    JTRY(item);
    m = method(e, item, "coerceToText", "(Landroid/content/Context;)Ljava/lang/CharSequence;");
    JTRY(m);
    cs = (*e)->CallObjectMethod(e, item, m, A->clazz);
    JTRY(cs);
    n = sys_utf8(e, cs, out, cap);
    if (n < 0) n = 0;
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return n;
}

/* ---- camera permission ---- */

#define CAMERA_PERMISSION "android.permission.CAMERA"

int sys_camera_allowed(void)
{
    JNIEnv *e = A->env;
    jmethodID m;
    int ok = 0;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return 0; }
    m = method(e, A->clazz, "checkSelfPermission", "(Ljava/lang/String;)I");
    JTRY(m);
    ok = (*e)->CallIntMethod(e, A->clazz, m, (*e)->NewStringUTF(e, CAMERA_PERMISSION)) == 0; /* PERMISSION_GRANTED */
    if (sys_jfail(e)) ok = 0;
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return ok;
}

/* The answer comes back to Activity.onRequestPermissionsResult, which a
 * NativeActivity does not pass on. The dialog pauses the activity,
 * though, so the app checks again in onResume. */
void sys_camera_request(void)
{
    JNIEnv *e = A->env;
    jclass sc;
    jobjectArray arr;
    jmethodID m;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return; }
    sc = (*e)->FindClass(e, "java/lang/String");
    JTRY(sc);
    arr = (*e)->NewObjectArray(e, 1, sc, (*e)->NewStringUTF(e, CAMERA_PERMISSION));
    JTRY(arr);
    m = method(e, A->clazz, "requestPermissions", "([Ljava/lang/String;I)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, A->clazz, m, arr, 1);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
}

int sys_camera_ask_again(void)
{
    JNIEnv *e = A->env;
    jmethodID m;
    int r = 0;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return 0; }
    m = method(e, A->clazz, "shouldShowRequestPermissionRationale", "(Ljava/lang/String;)Z");
    JTRY(m);
    r = (*e)->CallBooleanMethod(e, A->clazz, m, (*e)->NewStringUTF(e, CAMERA_PERMISSION)) ? 1 : 0;
    if (sys_jfail(e)) r = 0;
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

void sys_open_app_settings(void)
{
    JNIEnv *e = A->env;
    jclass ic, uc;
    jmethodID m;
    jobject name, uri, intent;
    char pkg[160], s[200];
    if ((*e)->PushLocalFrame(e, 16) < 0) { sys_jfail(e); return; }
    m = method(e, A->clazz, "getPackageName", "()Ljava/lang/String;");
    JTRY(m);
    name = (*e)->CallObjectMethod(e, A->clazz, m);
    JTRY(name);
    JTRY(sys_utf8(e, name, pkg, sizeof pkg) > 0);
    snprintf(s, sizeof s, "package:%s", pkg);
    uc = (*e)->FindClass(e, "android/net/Uri");
    JTRY(uc);
    m = (*e)->GetStaticMethodID(e, uc, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    JTRY(m);
    uri = (*e)->CallStaticObjectMethod(e, uc, m, (*e)->NewStringUTF(e, s));
    JTRY(uri);
    ic = (*e)->FindClass(e, "android/content/Intent");
    JTRY(ic);
    m = (*e)->GetMethodID(e, ic, "<init>", "(Ljava/lang/String;Landroid/net/Uri;)V");
    JTRY(m);
    intent = (*e)->NewObject(e, ic, m, (*e)->NewStringUTF(e, "android.settings.APPLICATION_DETAILS_SETTINGS"), uri);
    JTRY(intent);
    m = method(e, A->clazz, "startActivity", "(Landroid/content/Intent;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, A->clazz, m, intent);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
}

/* ---- text entry dialog ----
 *
 * The native window cannot host an input method's text: a NativeActivity
 * has no input connection, so typed Chinese never reaches native code.
 * A framework AlertDialog with an EditText can, with any keyboard,
 * handwriting or voice. Its OK button carries a Message whose callback is
 * a FutureTask (a framework class, so no Java code is needed here): the
 * task is done exactly when OK was pressed, which tells OK from Cancel
 * once the dialog has gone. */

static void prompt_release(JNIEnv *e)
{
    if (P.dialog) (*e)->DeleteGlobalRef(e, P.dialog);
    if (P.edit) (*e)->DeleteGlobalRef(e, P.edit);
    if (P.done) (*e)->DeleteGlobalRef(e, P.done);
    memset(&P, 0, sizeof P);
}

int sys_prompt_open(const char *title, const char *initial, const char *ok, const char *cancel)
{
    JNIEnv *e = A->env;
    jobject act = A->clazz, et, bld, dlg, looper, handler, thread, task, msg, win, text;
    jclass c;
    jmethodID m;
    int r = 0, pad, dp = 160;
    AConfiguration *cfg;
    if (P.dialog) return 0;
    cfg = AConfiguration_new();
    if (cfg) {
        AConfiguration_fromAssetManager(cfg, A->assetManager);
        dp = AConfiguration_getDensity(cfg);
        AConfiguration_delete(cfg);
    }
    if (dp <= 0 || dp >= ACONFIGURATION_DENSITY_ANY) dp = 160;
    pad = 20 * dp / 160;
    if ((*e)->PushLocalFrame(e, 64) < 0) { sys_jfail(e); return 0; }

    c = (*e)->FindClass(e, "android/widget/EditText");
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "(Landroid/content/Context;)V");
    JTRY(m);
    et = (*e)->NewObject(e, c, m, act);
    JTRY(et);
    m = method(e, et, "setSingleLine", "(Z)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, et, m, JNI_TRUE);
    text = sys_jstr(e, initial);
    JTRY(text);
    m = method(e, et, "setText", "(Ljava/lang/CharSequence;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, et, m, text);
    m = method(e, et, "setSelection", "(I)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, et, m, (*e)->GetStringLength(e, (jstring)text));
    JTRY(1);

    c = (*e)->FindClass(e, "android/app/AlertDialog$Builder");
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "(Landroid/content/Context;)V");
    JTRY(m);
    bld = (*e)->NewObject(e, c, m, act);
    JTRY(bld);
    m = method(e, bld, "setTitle", "(Ljava/lang/CharSequence;)Landroid/app/AlertDialog$Builder;");
    JTRY(m);
    (*e)->CallObjectMethod(e, bld, m, sys_jstr(e, title));
    m = method(e, bld, "setNegativeButton",
               "(Ljava/lang/CharSequence;Landroid/content/DialogInterface$OnClickListener;)Landroid/app/AlertDialog$Builder;");
    JTRY(m);
    (*e)->CallObjectMethod(e, bld, m, sys_jstr(e, cancel), NULL);
    m = method(e, bld, "create", "()Landroid/app/AlertDialog;");
    JTRY(m);
    dlg = (*e)->CallObjectMethod(e, bld, m);
    JTRY(dlg);
    m = method(e, dlg, "setView", "(Landroid/view/View;IIII)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, dlg, m, et, pad, pad / 2, pad, 0);
    JTRY(1);

    /* OK: a Message to the main looper whose callback is the FutureTask */
    c = (*e)->FindClass(e, "android/os/Looper");
    JTRY(c);
    m = (*e)->GetStaticMethodID(e, c, "getMainLooper", "()Landroid/os/Looper;");
    JTRY(m);
    looper = (*e)->CallStaticObjectMethod(e, c, m);
    JTRY(looper);
    c = (*e)->FindClass(e, "android/os/Handler");
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "(Landroid/os/Looper;)V");
    JTRY(m);
    handler = (*e)->NewObject(e, c, m, looper);
    JTRY(handler);
    c = (*e)->FindClass(e, "java/lang/Thread"); /* any Runnable that does nothing: never started */
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "()V");
    JTRY(m);
    thread = (*e)->NewObject(e, c, m);
    JTRY(thread);
    c = (*e)->FindClass(e, "java/util/concurrent/FutureTask");
    JTRY(c);
    m = (*e)->GetMethodID(e, c, "<init>", "(Ljava/lang/Runnable;Ljava/lang/Object;)V");
    JTRY(m);
    task = (*e)->NewObject(e, c, m, thread, NULL);
    JTRY(task);
    c = (*e)->FindClass(e, "android/os/Message");
    JTRY(c);
    m = (*e)->GetStaticMethodID(e, c, "obtain", "(Landroid/os/Handler;Ljava/lang/Runnable;)Landroid/os/Message;");
    JTRY(m);
    msg = (*e)->CallStaticObjectMethod(e, c, m, handler, task);
    JTRY(msg);
    m = method(e, dlg, "setButton", "(ILjava/lang/CharSequence;Landroid/os/Message;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, dlg, m, -1 /* BUTTON_POSITIVE */, sys_jstr(e, ok), msg);
    JTRY(1);

    m = method(e, dlg, "getWindow", "()Landroid/view/Window;");
    JTRY(m);
    win = (*e)->CallObjectMethod(e, dlg, m);
    JTRY(win);
    m = method(e, win, "setSoftInputMode", "(I)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, win, m, 5 /* SOFT_INPUT_STATE_ALWAYS_VISIBLE */);
    JTRY(1);
    m = method(e, dlg, "show", "()V");
    JTRY(m);
    (*e)->CallVoidMethod(e, dlg, m);
    JTRY(1);
    m = method(e, et, "requestFocus", "()Z");
    if (m) (*e)->CallBooleanMethod(e, et, m);
    sys_jfail(e);

    P.dialog = (*e)->NewGlobalRef(e, dlg);
    P.edit = (*e)->NewGlobalRef(e, et);
    P.done = (*e)->NewGlobalRef(e, task);
    r = P.dialog && P.edit && P.done;
    if (!r) prompt_release(e);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

int sys_prompt_active(void) { return P.dialog != NULL; }

int sys_prompt_poll(char *out, size_t cap)
{
    JNIEnv *e = A->env;
    jmethodID m;
    int r = -1, showing, done;
    if (!P.dialog) return -1;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return 0; }
    m = method(e, P.dialog, "isShowing", "()Z");
    showing = m && (*e)->CallBooleanMethod(e, P.dialog, m);
    if (sys_jfail(e)) showing = 0;
    if (showing) {
        (*e)->PopLocalFrame(e, NULL);
        return 0;
    }
    m = method(e, P.done, "isDone", "()Z");
    done = m && (*e)->CallBooleanMethod(e, P.done, m);
    if (sys_jfail(e)) done = 0;
    if (done) {
        jobject text;
        m = method(e, P.edit, "getText", "()Landroid/text/Editable;");
        text = m ? (*e)->CallObjectMethod(e, P.edit, m) : NULL;
        if (!sys_jfail(e) && text && sys_utf8(e, text, out, cap) >= 0) r = 1;
    }
    sys_jfail(e);
    prompt_release(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

void sys_prompt_close(void)
{
    JNIEnv *e = A->env;
    jmethodID m;
    if (!P.dialog) return;
    m = method(e, P.dialog, "dismiss", "()V");
    if (m) (*e)->CallVoidMethod(e, P.dialog, m);
    sys_jfail(e);
    prompt_release(e);
}

/* ---- app lock ----
 *
 * BiometricPrompt reports through an abstract callback class, which takes
 * Java code to subclass. The older KeyguardManager confirmation screen
 * needs none: it is an activity, and on Android 10+ it offers the
 * fingerprint as well as the PIN, pattern or password. Its result goes to
 * onActivityResult, which a NativeActivity drops, so the app does not
 * trust the screen closing. It asks the Android Keystore instead: an AES
 * key made with setUserAuthenticationRequired and a validity of
 * AUTH_WINDOW seconds can only be used that long after the user last
 * authenticated, and the check happens in the system's keystore. The
 * window only has to cover the moment between the confirmation screen
 * closing and the app asking, so it is short. */

#define LOCK_KEY "otp_app_lock_v2"
#define OLD_LOCK_KEY "otp_app_lock" /* version 1, with a 10 s window */
#define AUTH_WINDOW 5

static jobject keyguard(JNIEnv *e)
{
    jmethodID m = method(e, A->clazz, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jobject km;
    if (!m) return NULL;
    km = (*e)->CallObjectMethod(e, A->clazz, m, (*e)->NewStringUTF(e, "keyguard"));
    return sys_jfail(e) ? NULL : km;
}

int sys_device_secure(void)
{
    JNIEnv *e = A->env;
    jobject km;
    jmethodID m;
    int r = 0;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return 0; }
    km = keyguard(e);
    JTRY(km);
    m = method(e, km, "isDeviceSecure", "()Z");
    JTRY(m);
    r = (*e)->CallBooleanMethod(e, km, m) ? 1 : 0;
    if (sys_jfail(e)) r = 0;
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

static jobjectArray one_string(JNIEnv *e, const char *s)
{
    jclass sc = (*e)->FindClass(e, "java/lang/String");
    if (sys_jfail(e) || !sc) return NULL;
    return (*e)->NewObjectArray(e, 1, sc, (*e)->NewStringUTF(e, s));
}

/* Makes the lock key. Needs a secure lock screen. Returns 1 on success. */
static int make_lock_key(JNIEnv *e)
{
    static const char B[] = "Landroid/security/keystore/KeyGenParameterSpec$Builder;";
    char sig[160];
    jclass bc, kc;
    jobject b, spec, kg;
    jmethodID m;
    int ok = 0;
    if ((*e)->PushLocalFrame(e, 16) < 0) { sys_jfail(e); return 0; }
    bc = (*e)->FindClass(e, "android/security/keystore/KeyGenParameterSpec$Builder");
    JTRY(bc);
    m = (*e)->GetMethodID(e, bc, "<init>", "(Ljava/lang/String;I)V");
    JTRY(m);
    b = (*e)->NewObject(e, bc, m, (*e)->NewStringUTF(e, LOCK_KEY), 3 /* PURPOSE_ENCRYPT | PURPOSE_DECRYPT */);
    JTRY(b);
    snprintf(sig, sizeof sig, "([Ljava/lang/String;)%s", B);
    m = (*e)->GetMethodID(e, bc, "setBlockModes", sig);
    JTRY(m);
    (*e)->CallObjectMethod(e, b, m, one_string(e, "GCM"));
    m = (*e)->GetMethodID(e, bc, "setEncryptionPaddings", sig);
    JTRY(m);
    (*e)->CallObjectMethod(e, b, m, one_string(e, "NoPadding"));
    snprintf(sig, sizeof sig, "(Z)%s", B);
    m = (*e)->GetMethodID(e, bc, "setUserAuthenticationRequired", sig);
    JTRY(m);
    (*e)->CallObjectMethod(e, b, m, JNI_TRUE);
    snprintf(sig, sizeof sig, "(I)%s", B);
    m = (*e)->GetMethodID(e, bc, "setUserAuthenticationValidityDurationSeconds", sig);
    JTRY(m);
    (*e)->CallObjectMethod(e, b, m, AUTH_WINDOW);
    m = (*e)->GetMethodID(e, bc, "build", "()Landroid/security/keystore/KeyGenParameterSpec;");
    JTRY(m);
    spec = (*e)->CallObjectMethod(e, b, m);
    JTRY(spec);

    kc = (*e)->FindClass(e, "javax/crypto/KeyGenerator");
    JTRY(kc);
    m = (*e)->GetStaticMethodID(e, kc, "getInstance", "(Ljava/lang/String;Ljava/lang/String;)Ljavax/crypto/KeyGenerator;");
    JTRY(m);
    kg = (*e)->CallStaticObjectMethod(e, kc, m, (*e)->NewStringUTF(e, "AES"), (*e)->NewStringUTF(e, "AndroidKeyStore"));
    JTRY(kg);
    m = (*e)->GetMethodID(e, kc, "init", "(Ljava/security/spec/AlgorithmParameterSpec;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, kg, m, spec);
    JTRY(1);
    m = (*e)->GetMethodID(e, kc, "generateKey", "()Ljavax/crypto/SecretKey;");
    JTRY(m);
    ok = (*e)->CallObjectMethod(e, kg, m) != NULL && !sys_jfail(e);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return ok;
}

static int is_a(JNIEnv *e, jobject obj, const char *cls)
{
    jclass c = (*e)->FindClass(e, cls);
    int r = !sys_jfail(e) && c && (*e)->IsInstanceOf(e, obj, c);
    sys_jfail(e);
    return r;
}

int sys_auth_recent(void)
{
    JNIEnv *e = A->env;
    jclass ksc, cc;
    jobject ks, key = NULL, cipher;
    jmethodID get_key, m;
    jthrowable ex;
    int r = -1, tries;
    if ((*e)->PushLocalFrame(e, 32) < 0) { sys_jfail(e); return -1; }
    ksc = (*e)->FindClass(e, "java/security/KeyStore");
    JTRY(ksc);
    m = (*e)->GetStaticMethodID(e, ksc, "getInstance", "(Ljava/lang/String;)Ljava/security/KeyStore;");
    JTRY(m);
    ks = (*e)->CallStaticObjectMethod(e, ksc, m, (*e)->NewStringUTF(e, "AndroidKeyStore"));
    JTRY(ks);
    m = (*e)->GetMethodID(e, ksc, "load", "(Ljava/security/KeyStore$LoadStoreParameter;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, ks, m, NULL);
    JTRY(1);
    get_key = (*e)->GetMethodID(e, ksc, "getKey", "(Ljava/lang/String;[C)Ljava/security/Key;");
    JTRY(get_key);
    cc = (*e)->FindClass(e, "javax/crypto/Cipher");
    JTRY(cc);
    m = (*e)->GetMethodID(e, ksc, "deleteEntry", "(Ljava/lang/String;)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, ks, m, (*e)->NewStringUTF(e, OLD_LOCK_KEY)); /* gone already is fine */
    sys_jfail(e);

    for (tries = 0; tries < 2; tries++) {
        key = (*e)->CallObjectMethod(e, ks, get_key, (*e)->NewStringUTF(e, LOCK_KEY), NULL);
        if (sys_jfail(e)) key = NULL;
        if (!key) {
            JTRY(make_lock_key(e));
            key = (*e)->CallObjectMethod(e, ks, get_key, (*e)->NewStringUTF(e, LOCK_KEY), NULL);
            JTRY(key);
        }
        m = (*e)->GetStaticMethodID(e, cc, "getInstance", "(Ljava/lang/String;)Ljavax/crypto/Cipher;");
        JTRY(m);
        cipher = (*e)->CallStaticObjectMethod(e, cc, m, (*e)->NewStringUTF(e, "AES/GCM/NoPadding"));
        JTRY(cipher);
        m = (*e)->GetMethodID(e, cc, "init", "(ILjava/security/Key;)V");
        JTRY(m);
        (*e)->CallVoidMethod(e, cipher, m, 1 /* ENCRYPT_MODE */, key);
        if (!(*e)->ExceptionCheck(e)) {
            r = 1; /* the keystore let the key be used: authenticated just now */
            break;
        }
        ex = (*e)->ExceptionOccurred(e);
        (*e)->ExceptionClear(e);
        if (is_a(e, ex, "android/security/keystore/UserNotAuthenticatedException")) {
            r = 0;
            break;
        }
        if (is_a(e, ex, "android/security/keystore/KeyPermanentlyInvalidatedException")) {
            /* the screen lock was removed or reset since: start over with a new key */
            m = (*e)->GetMethodID(e, ksc, "deleteEntry", "(Ljava/lang/String;)V");
            JTRY(m);
            (*e)->CallVoidMethod(e, ks, m, (*e)->NewStringUTF(e, LOCK_KEY));
            JTRY(1);
            continue;
        }
        break; /* anything else: cannot tell */
    }
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

int sys_auth_prompt(const char *title, const char *desc)
{
    JNIEnv *e = A->env;
    jobject km, intent;
    jmethodID m;
    int r = 0;
    if ((*e)->PushLocalFrame(e, 16) < 0) { sys_jfail(e); return 0; }
    km = keyguard(e);
    JTRY(km);
    m = method(e, km, "createConfirmDeviceCredentialIntent",
               "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/Intent;");
    JTRY(m);
    intent = (*e)->CallObjectMethod(e, km, m, sys_jstr(e, title), sys_jstr(e, desc));
    JTRY(intent); /* NULL when there is no secure screen lock */
    m = method(e, A->clazz, "startActivityForResult", "(Landroid/content/Intent;I)V");
    JTRY(m);
    (*e)->CallVoidMethod(e, A->clazz, m, intent, 2);
    r = !sys_jfail(e);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
    return r;
}

/* ---- the rest ---- */

/* Feedback through the view, which needs no VIBRATE permission. */
void sys_haptic(void)
{
    JNIEnv *e = A->env;
    jmethodID m;
    jobject win, view;
    if ((*e)->PushLocalFrame(e, 8) < 0) { sys_jfail(e); return; }
    m = method(e, A->clazz, "getWindow", "()Landroid/view/Window;");
    JTRY(m);
    win = (*e)->CallObjectMethod(e, A->clazz, m);
    JTRY(win);
    m = method(e, win, "getDecorView", "()Landroid/view/View;");
    JTRY(m);
    view = (*e)->CallObjectMethod(e, win, m);
    JTRY(view);
    m = method(e, view, "performHapticFeedback", "(I)Z");
    JTRY(m);
    (*e)->CallBooleanMethod(e, view, m, A->sdkVersion >= 30 ? 16 /* CONFIRM */ : 1 /* VIRTUAL_KEY */);
out:
    sys_jfail(e);
    (*e)->PopLocalFrame(e, NULL);
}

/* From the activity's current Resources: after a language change, the
 * AAssetManager a NativeActivity was given can still hold the old
 * configuration. */
int sys_lang_zh(void)
{
    JNIEnv *e = A->env;
    jmethodID m;
    jobject res, cfg, locales, loc, lang;
    char s[16];
    int r = -1;
    if ((*e)->PushLocalFrame(e, 16) == 0) {
        m = method(e, A->clazz, "getResources", "()Landroid/content/res/Resources;");
        JTRY(m);
        res = (*e)->CallObjectMethod(e, A->clazz, m);
        JTRY(res);
        m = method(e, res, "getConfiguration", "()Landroid/content/res/Configuration;");
        JTRY(m);
        cfg = (*e)->CallObjectMethod(e, res, m);
        JTRY(cfg);
        m = method(e, cfg, "getLocales", "()Landroid/os/LocaleList;");
        JTRY(m);
        locales = (*e)->CallObjectMethod(e, cfg, m);
        JTRY(locales);
        m = method(e, locales, "get", "(I)Ljava/util/Locale;");
        JTRY(m);
        loc = (*e)->CallObjectMethod(e, locales, m, 0);
        JTRY(loc);
        m = method(e, loc, "getLanguage", "()Ljava/lang/String;");
        JTRY(m);
        lang = (*e)->CallObjectMethod(e, loc, m);
        JTRY(lang);
        if (sys_utf8(e, lang, s, sizeof s) >= 0) r = !strcmp(s, "zh");
    out:
        sys_jfail(e);
        (*e)->PopLocalFrame(e, NULL);
    } else {
        sys_jfail(e);
    }
    if (r < 0) {
        AConfiguration *c = AConfiguration_new();
        char l2[2] = {0, 0};
        if (!c) return 0;
        AConfiguration_fromAssetManager(c, A->assetManager);
        AConfiguration_getLanguage(c, l2);
        AConfiguration_delete(c);
        r = l2[0] == 'z' && l2[1] == 'h';
    }
    return r;
}
