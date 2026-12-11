/* 2FA: a TOTP authenticator for Android written in plain C.
 *
 * It runs as a NativeActivity without android_native_app_glue: every
 * callback arrives on the main thread, and input, a timerfd and an
 * eventfd from the camera are attached to the main looper. Each frame is
 * drawn in software straight into the window's buffer. Text comes from
 * the system fonts (text.c), the camera from Camera2 (camera.c), QR codes
 * are read by qr.c, and the rest of the framework is reached through JNI
 * (sys.c). It links only against libraries every Android device ships
 * with, and there is no Java code in the APK. */

#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <android/window.h>
#include <jni.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include "camera.h"
#include "otp.h"
#include "sys.h"
#include "text.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "otp", __VA_ARGS__)

#define MAX_ACCOUNTS 100
#define MAX_TARGETS 160
#define LONG_PRESS_MS 500

/* The window buffer is RGBX_8888: bytes R, G, B, X in memory. */
#define RGB(r, g, b) (0xFF000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
#define C_BG       RGB(0x13, 0x13, 0x14)
#define C_PRESS    RGB(0x24, 0x25, 0x28)
#define C_TEXT     RGB(0xE3, 0xE3, 0xE3)
#define C_TEXT2    RGB(0x9A, 0xA0, 0xA6)
#define C_ACCENT   RGB(0x8A, 0xB4, 0xF8)
#define C_WARN     RGB(0xF2, 0x8B, 0x82)
#define C_DIV      RGB(0x2A, 0x2B, 0x2E)
#define C_TRACK    RGB(0x30, 0x32, 0x37)
#define C_FAB      RGB(0xA8, 0xC7, 0xFA)
#define C_FAB_P    RGB(0x8F, 0xB0, 0xE8)
#define C_ON_FAB   RGB(0x04, 0x1E, 0x49)
#define C_DIALOG   RGB(0x2B, 0x2C, 0x30)
#define C_TOAST    RGB(0xE3, 0xE3, 0xE3)
#define C_ON_TOAST RGB(0x20, 0x21, 0x24)
#define C_OUTLINE  RGB(0x5F, 0x63, 0x68)
#define C_HINT     RGB(0x5A, 0x5E, 0x63)
#define C_KB       RGB(0x1E, 0x1F, 0x22)
#define C_KEY      RGB(0x37, 0x39, 0x3E)
#define C_KEY_FN   RGB(0x2A, 0x2C, 0x30)
#define C_KEY_P    RGB(0x52, 0x55, 0x5C)
#define C_TONAL    RGB(0x2F, 0x3D, 0x55)
#define C_TONAL_P  RGB(0x3D, 0x4E, 0x6B)
#define C_TEXT_P   RGB(0x3A, 0x3C, 0x42)
#define C_WHITE    RGB(0xFF, 0xFF, 0xFF)
#define C_BLACK    RGB(0, 0, 0)

/* ---- words ---- */

enum {
    S_APP_TITLE, S_ADD_TITLE, S_SCAN_TITLE, S_LIST_HINT, S_EMPTY, S_EMPTY_HINT,
    S_NAME, S_NAME_HINT, S_SECRET, S_SECRET_HINT, S_SCAN, S_PASTE, S_SAVE, S_CANCEL, S_OK, S_DELETE, S_KEY_DEL,
    S_DEL_TITLE, S_DEL_BODY, S_COPIED, S_COPY_FAILED, S_ADDED, S_DELETED, S_SAVE_FAILED, S_BROKEN,
    S_CODE_NOW, S_BAD_CHARS, S_KEY_SHORT, S_KEY_LONG, S_ENTER_KEY, S_FULL, S_DUPLICATE, S_ACCOUNT_N,
    S_CLIP_EMPTY, S_CLIP_NOTHING, S_LINK_READ, S_LINK_READ_X, S_KEY_PASTED, S_QR_READ, S_QR_READ_X,
    S_N_DIGITS, S_N_SECONDS, S_SEP,
    S_E_NOT_OTPAUTH, S_E_HOTP, S_E_TYPE, S_E_DIGITS, S_E_PERIOD, S_E_ALGO, S_E_SECRET, S_E_EXPORT,
    S_SCAN_HINT, S_TORCH, S_NO_CAMERA, S_CAMERA_LOST, S_CAMERA_DENIED, S_OPEN_SETTINGS, S_NOT_OTP,
    S_IMPORTED, S_IMPORTED_SKIPPED, S_IMPORT_NEXT, S_IMPORT_NONE, S_IMPORT_ALL_THERE,
    S_LOCKED, S_UNLOCK, S_UNLOCK_HINT, S_AUTH_TITLE, S_AUTH_DESC, S_AUTH_FAILED, S_NO_SCREEN_LOCK,
    S_COUNT
};

static const char *const STR[S_COUNT][2] = {
    [S_APP_TITLE] = {"Authenticator", "身份验证器"},
    [S_ADD_TITLE] = {"Add account", "添加账户"},
    [S_SCAN_TITLE] = {"Scan QR code", "扫描二维码"},
    [S_LIST_HINT] = {"Tap to copy, hold to delete", "点按复制验证码，长按删除账户"},
    [S_EMPTY] = {"No accounts yet", "还没有账户"},
    [S_EMPTY_HINT] = {"Tap + to add one", "点右下角的 + 添加"},
    [S_NAME] = {"Account name", "账户名称"},
    [S_NAME_HINT] = {"e.g. GitHub:alice", "例如 GitHub:alice"},
    [S_SECRET] = {"Secret key", "密钥"},
    [S_SECRET_HINT] = {"e.g. JBSW Y3DP EHPK 3PXP", "例如 JBSW Y3DP EHPK 3PXP"},
    [S_SCAN] = {"Scan QR code", "扫描二维码"},
    [S_PASTE] = {"Paste", "粘贴"},
    [S_SAVE] = {"Save", "保存"},
    [S_CANCEL] = {"Cancel", "取消"},
    [S_OK] = {"OK", "确定"},
    [S_DELETE] = {"Delete", "删除"},
    [S_KEY_DEL] = {"Del", "删除"},
    [S_DEL_TITLE] = {"Delete account?", "删除这个账户？"},
    [S_DEL_BODY] = {"This cannot be undone.", "删除后无法恢复。"},
    [S_COPIED] = {"Code copied", "验证码已复制"},
    [S_COPY_FAILED] = {"Could not copy", "复制失败"},
    [S_ADDED] = {"Account added", "账户已添加"},
    [S_DELETED] = {"Account deleted", "账户已删除"},
    [S_SAVE_FAILED] = {"Could not save", "保存失败"},
    [S_BROKEN] = {"This key is broken", "这个密钥已损坏"},
    [S_CODE_NOW] = {"Code right now: ", "当前验证码："},
    [S_BAD_CHARS] = {"Use only A-Z and 2-7", "密钥只能包含 A-Z 和 2-7"},
    [S_KEY_SHORT] = {"That key is too short", "密钥太短"},
    [S_KEY_LONG] = {"That key is too long", "密钥太长"},
    [S_ENTER_KEY] = {"Enter the secret key", "请输入密钥"},
    [S_FULL] = {"No room for more accounts", "账户数量已达上限"},
    [S_DUPLICATE] = {"This key is already added", "这个密钥已经添加过了"},
    [S_ACCOUNT_N] = {"Account %d", "账户 %d"},
    [S_CLIP_EMPTY] = {"The clipboard is empty", "剪贴板是空的"},
    [S_CLIP_NOTHING] = {"No link or key on the clipboard", "剪贴板里没有链接或密钥"},
    [S_LINK_READ] = {"Link read. Tap Save.", "已读取链接，点保存即可"},
    [S_LINK_READ_X] = {"Link read (%s)", "已读取链接（%s）"},
    [S_KEY_PASTED] = {"Key pasted", "密钥已粘贴"},
    [S_QR_READ] = {"QR code read. Check it, then tap Save.", "已识别二维码，核对后点保存"},
    [S_QR_READ_X] = {"QR code read (%s). Check it, then tap Save.", "已识别二维码（%s），核对后点保存"},
    [S_N_DIGITS] = {"%d digits", "%d 位"},
    [S_N_SECONDS] = {"%d s", "%d 秒"},
    [S_SEP] = {", ", "，"},
    [S_E_NOT_OTPAUTH] = {"Not an otpauth:// link", "不是 otpauth:// 链接"},
    [S_E_HOTP] = {"Counter-based (HOTP) codes are not supported", "不支持计数器类型（HOTP）"},
    [S_E_TYPE] = {"Unknown kind of otpauth link", "无法识别的 otpauth 链接"},
    [S_E_DIGITS] = {"Only 6 to 8 digits are supported", "只支持 6 到 8 位验证码"},
    [S_E_PERIOD] = {"The link has a bad period", "链接中的刷新周期无效"},
    [S_E_ALGO] = {"Only SHA1, SHA256 and SHA512 are supported", "只支持 SHA1、SHA256 和 SHA512 算法"},
    [S_E_SECRET] = {"The link has no valid key", "链接里没有有效的密钥"},
    [S_E_EXPORT] = {"Cannot read this export code", "无法读取这个导出码"},
    [S_SCAN_HINT] = {"Point at the QR code", "将二维码放入框内"},
    [S_TORCH] = {"Light", "手电筒"},
    [S_NO_CAMERA] = {"The camera cannot be opened", "无法打开相机"},
    [S_CAMERA_LOST] = {"The camera stopped", "相机已断开"},
    [S_CAMERA_DENIED] = {"Camera access was denied", "没有相机权限"},
    [S_OPEN_SETTINGS] = {"Allow the camera in Settings", "请在设置中允许使用相机"},
    [S_NOT_OTP] = {"Not an authenticator QR code", "这不是验证器的二维码"},
    [S_IMPORTED] = {"%d account(s) imported", "已导入 %d 个账户"},
    [S_IMPORTED_SKIPPED] = {"%d imported, %d skipped", "已导入 %d 个，跳过 %d 个"},
    [S_IMPORT_NEXT] = {"Code %d of %d done. Scan the next one.", "第 %d/%d 张已导入，请扫描下一张"},
    [S_IMPORT_NONE] = {"Nothing in it can be used here", "里面没有可用的账户"},
    [S_IMPORT_ALL_THERE] = {"These accounts are already here", "这些账户都已经添加过了"},
    [S_LOCKED] = {"Authenticator is locked", "身份验证器已锁定"},
    [S_UNLOCK] = {"Unlock", "解锁"},
    [S_UNLOCK_HINT] = {"With your fingerprint or screen lock", "使用指纹或锁屏密码解锁"},
    [S_AUTH_TITLE] = {"Unlock Authenticator", "解锁身份验证器"},
    [S_AUTH_DESC] = {"Confirm it is you to see your codes", "验证身份后才能查看验证码"},
    [S_AUTH_FAILED] = {"Not verified. Tap Unlock to try again.", "未通过验证，点“解锁”重试"},
    [S_NO_SCREEN_LOCK] = {"No screen lock is set, so the app lock is off", "手机没有设置锁屏，应用锁未启用"},
};

/* ---- state ---- */

enum { SCR_LIST, SCR_ADD, SCR_SCAN };

/* Tap targets: kind in the high 16 bits, index in the low 16. */
enum {
    T_ITEM = 1, T_FAB, T_KEY, T_NAME, T_SECRET, T_SCAN, T_PASTE, T_SAVE, T_CANCEL,
    T_DLG_BG, T_DLG_NO, T_DLG_YES, T_NOP, T_SCAN_CLOSE, T_TORCH, T_UNLOCK
};
#define TID(kind, i) ((kind) << 16 | (i))
#define TKIND(id) ((id) >> 16)
#define TIDX(id) ((id) & 0xFFFF)

/* Keyboard for keys: Base32 only. \002 is backspace. Key id = row * 16 + column. */
#define K_DEL 2
static const char *const KB_ROWS[4] = {"234567", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM\002"};

typedef struct {
    int x, y, w, h, id;
} target;

static struct {
    ANativeActivity *act;
    ANativeWindow *win;
    AInputQueue *queue;
    ALooper *looper;
    int tfd, wake_fd;
    float dp;
    int zh;
    ARect rect;
    int rect_ok;
    int cx0, cy0, cx1, cy1; /* usable area, inside the system bars */

    otp_account acc[MAX_ACCOUNTS];
    int nacc;
    char path[512];

    int screen, resumed;
    int scroll, scroll_max;
    target tg[MAX_TARGETS];
    int ntg;
    int dirty;
    int64_t last_draw;

    int touching, dragging, long_checked, long_fired;
    int down_y, down_scroll;
    int64_t down_ms;
    int pressed;

    int confirm; /* account index awaiting delete confirmation, or -1 */
    char toast[96];
    int64_t toast_until;

    char f_name[128];
    char f_secret[160];
    int imp_digits, imp_period, imp_algo; /* from a link or QR code */
    char msg[128];
    int msg_ok;
    int64_t blink0;
    int prompting; /* the name dialog is up */

    int want_camera, asked_camera; /* waiting for the permission dialog */

    int locked;        /* the lock screen is up */
    int authing;       /* the system confirmation screen is up */
    int auth_failed;   /* it closed without the user proving themselves */
    int scan_state;                /* SCAN_LIVE, SCAN_NO_CAMERA, SCAN_LOST */
    char scan_msg[128];
    int scan_msg_ok;
    uint32_t scan_last; /* hash of the last code acted on */
} g;

enum { SCAN_LIVE, SCAN_NO_CAMERA, SCAN_LOST };

static int TS, TB, TT, TC, TK; /* text sizes in pixels: small, body, title, code, keys */

static const char *T(int id) { return STR[id][g.zh]; }

static int64_t clock_ms(clockid_t id)
{
    struct timespec ts;
    clock_gettime(id, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int D(float v) { return (int)(v * g.dp + 0.5f); }

/* ---- canvas ---- */

static uint32_t *fb;
static int fbw, fbh, fbs;
static int clx0, cly0, clx1, cly1;

static void reset_clip(void) { clx0 = 0; cly0 = 0; clx1 = fbw; cly1 = fbh; }

static void set_clip(int x0, int y0, int x1, int y1)
{
    clx0 = imax(x0, 0); cly0 = imax(y0, 0);
    clx1 = imin(x1, fbw); cly1 = imin(y1, fbh);
}

static void plot(int x, int y, uint32_t c, int a)
{
    uint32_t *d, s, rb, gg;
    if (x < clx0 || x >= clx1 || y < cly0 || y >= cly1 || a <= 0) return;
    d = fb + (size_t)y * fbs + x;
    if (a >= 255) { *d = c; return; }
    s = *d;
    rb = (((c & 0xFF00FFu) * a + (s & 0xFF00FFu) * (255 - a)) >> 8) & 0xFF00FFu;
    gg = (((c & 0x00FF00u) * a + (s & 0x00FF00u) * (255 - a)) >> 8) & 0x00FF00u;
    *d = 0xFF000000u | rb | gg;
}

static void fill(int x, int y, int w, int h, uint32_t c)
{
    int x0 = imax(x, clx0), y0 = imax(y, cly0), x1 = imin(x + w, clx1), y1 = imin(y + h, cly1), i, j;
    for (j = y0; j < y1; j++) {
        uint32_t *d = fb + (size_t)j * fbs;
        for (i = x0; i < x1; i++) d[i] = c;
    }
}

static void shade(int x, int y, int w, int h, uint32_t c, int a)
{
    int i, j;
    for (j = imax(y, cly0); j < imin(y + h, cly1); j++)
        for (i = imax(x, clx0); i < imin(x + w, clx1); i++) plot(i, j, c, a);
}

/* Rounded rectangle with anti-aliased corners. */
static void rrect(int x, int y, int w, int h, int r, uint32_t c)
{
    int i, j;
    if (w <= 0 || h <= 0) return;
    r = imin(r, imin(w, h) / 2);
    for (j = 0; j < h; j++) {
        float dy = j < r ? r - j - 0.5f : j >= h - r ? j - (h - r) + 0.5f : 0.0f;
        if (dy == 0.0f) { fill(x, y + j, w, 1, c); continue; }
        for (i = 0; i < r; i++) {
            float dx = r - i - 0.5f, cov = r - sqrtf(dx * dx + dy * dy) + 0.5f;
            int a = cov <= 0 ? 0 : cov >= 1 ? 255 : (int)(cov * 255);
            plot(x + i, y + j, c, a);
            plot(x + w - 1 - i, y + j, c, a);
        }
        fill(x + r, y + j, w - 2 * r, 1, c);
    }
}

/* Countdown disc: the part still left (frac) in fg, the part used up in track. */
static void pie(int cx, int cy, int r, float frac, uint32_t fg, uint32_t track)
{
    const float tau = 6.2831853f;
    float start = (1.0f - frac) * tau;
    int x, y;
    for (y = cy - r - 1; y <= cy + r + 1; y++)
        for (x = cx - r - 1; x <= cx + r + 1; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            float cov = r - sqrtf(dx * dx + dy * dy) + 0.5f, ang;
            if (cov <= 0) continue;
            ang = atan2f(dx, -dy);
            if (ang < 0) ang += tau;
            plot(x, y, ang >= start ? fg : track, cov >= 1 ? 255 : (int)(cov * 255));
        }
}

/* ---- text ---- */

/* Draws a mask with its pen position at x and its baseline at y. */
static void blit(int x, int y, const text_mask *m, uint32_t c)
{
    int i, j, ox = x - m->left, oy = y - m->base;
    if (!m->a || ox >= clx1 || oy >= cly1 || ox + m->w <= clx0 || oy + m->h <= cly0) return;
    for (j = 0; j < m->h; j++) {
        const uint8_t *row = m->a + (size_t)j * m->w;
        for (i = 0; i < m->w; i++)
            if (row[i]) plot(ox + i, oy + j, c, row[i]);
    }
}

static int asc(int px, int bold) { int a, d; text_metrics(px, bold, &a, &d); return a; }
static int dsc(int px, int bold) { int a, d; text_metrics(px, bold, &a, &d); return d; }
static int line_h(int px, int bold) { return asc(px, bold) + dsc(px, bold); }

/* A line with its baseline at y. Returns x after it. */
static int text(int x, int y, const char *s, int px, int bold, uint32_t c)
{
    const text_mask *m = text_line(s, px, bold, 0);
    blit(x, y, m, c);
    return x + m->adv;
}

/* The same, cut short with an ellipsis if wider than maxw. */
static void text_fit(int x, int y, const char *s, int px, int bold, uint32_t c, int maxw)
{
    blit(x, y, text_line(s, px, bold, imax(1, maxw)), c);
}

/* Centred in a box, vertically on the font's ascent and descent. */
static void text_center(int x, int y, int w, int h, const char *s, int px, int bold, uint32_t c)
{
    const text_mask *m = text_line(s, px, bold, w);
    blit(x + (w - m->adv) / 2, y + (h + asc(px, bold) - dsc(px, bold)) / 2, m, c);
}

/* ASCII one character at a time: keys and codes never become Java strings. */
static int chars(int x, int y, const char *s, int px, int bold, uint32_t c)
{
    for (; *s; s++) {
        const text_mask *m = text_char((unsigned char)*s, px, bold);
        if (*s != ' ') blit(x, y, m, c);
        x += m->adv;
    }
    return x;
}

static int chars_w(const char *s, int px, int bold)
{
    int w = 0;
    for (; *s; s++) w += text_char((unsigned char)*s, px, bold)->adv;
    return w;
}

/* ---- tap targets ---- */

static void add_target(int x, int y, int w, int h, int id)
{
    int ax = imax(x, clx0), ay = imax(y, cly0), bx = imin(x + w, clx1), by = imin(y + h, cly1);
    if (ax >= bx || ay >= by || g.ntg >= MAX_TARGETS) return;
    g.tg[g.ntg].x = ax; g.tg[g.ntg].y = ay;
    g.tg[g.ntg].w = bx - ax; g.tg[g.ntg].h = by - ay;
    g.tg[g.ntg].id = id;
    g.ntg++;
}

/* Later targets are drawn on top, so they win. */
static int hit(int x, int y)
{
    int i;
    for (i = g.ntg - 1; i >= 0; i--) {
        const target *t = &g.tg[i];
        if (x >= t->x && x < t->x + t->w && y >= t->y && y < t->y + t->h) return t->id;
    }
    return 0;
}

/* ---- actions ---- */

static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.toast, sizeof g.toast, fmt, ap);
    va_end(ap);
    g.toast_until = clock_ms(CLOCK_MONOTONIC) + 2200;
}

static void say(int ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.msg, sizeof g.msg, fmt, ap);
    va_end(ap);
    g.msg_ok = ok;
}

static void scan_say(int ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.scan_msg, sizeof g.scan_msg, fmt, ap);
    va_end(ap);
    g.scan_msg_ok = ok;
}

static const char *link_error(int err)
{
    switch (err) {
    case OTP_E_NOT_OTPAUTH: return T(S_E_NOT_OTPAUTH);
    case OTP_E_HOTP: return T(S_E_HOTP);
    case OTP_E_TYPE: return T(S_E_TYPE);
    case OTP_E_DIGITS: return T(S_E_DIGITS);
    case OTP_E_PERIOD: return T(S_E_PERIOD);
    case OTP_E_ALGO: return T(S_E_ALGO);
    case OTP_E_SECRET: return T(S_E_SECRET);
    default: return T(S_E_EXPORT);
    }
}

static void fmt_code(uint32_t code, int digits, char *out)
{
    char d[16];
    int h = digits / 2;
    snprintf(d, sizeof d, "%0*u", digits, (unsigned)code);
    memcpy(out, d, (size_t)h);
    out[h] = ' ';
    strcpy(out + h + 1, d + h);
    memset(d, 0, sizeof d);
}

static int have_secret(const char *secret)
{
    int i;
    for (i = 0; i < g.nacc; i++)
        if (!strcmp(g.acc[i].secret, secret)) return 1;
    return 0;
}

static void copy_code(int i)
{
    uint32_t code;
    char s[16];
    if (otp_totp(&g.acc[i], clock_ms(CLOCK_REALTIME) / 1000, &code) != 0) { toast("%s", T(S_BROKEN)); return; }
    snprintf(s, sizeof s, "%0*u", g.acc[i].digits, (unsigned)code);
    toast("%s", sys_clipboard_put(s) ? T(S_COPIED) : T(S_COPY_FAILED));
    memset(s, 0, sizeof s);
}

static void delete_account(int i)
{
    otp_account gone;
    if (i < 0 || i >= g.nacc) return;
    gone = g.acc[i];
    memmove(&g.acc[i], &g.acc[i + 1], (size_t)(g.nacc - i - 1) * sizeof g.acc[0]);
    g.nacc--;
    memset(&g.acc[g.nacc], 0, sizeof g.acc[0]);
    if (otp_store_save(g.path, g.acc, g.nacc) != 0) {
        memmove(&g.acc[i + 1], &g.acc[i], (size_t)(g.nacc - i) * sizeof g.acc[0]);
        g.acc[i] = gone;
        g.nacc++;
        toast("%s", T(S_SAVE_FAILED));
    } else {
        toast("%s", T(S_DELETED));
    }
    memset(&gone, 0, sizeof gone);
}

static void wipe_form(void)
{
    memset(g.f_name, 0, sizeof g.f_name);
    memset(g.f_secret, 0, sizeof g.f_secret);
    g.msg[0] = 0;
    g.imp_digits = g.imp_period = g.imp_algo = 0;
}

static void open_add(void)
{
    wipe_form();
    g.blink0 = clock_ms(CLOCK_MONOTONIC);
    g.screen = SCR_ADD;
}

static void close_add(void)
{
    wipe_form();
    if (g.prompting) {
        sys_prompt_close();
        g.prompting = 0;
    }
    g.screen = SCR_LIST;
}

static void edited(void)
{
    g.msg[0] = 0;
    g.blink0 = clock_ms(CLOCK_MONOTONIC);
}

static void insert_char(int ch)
{
    size_t n = strlen(g.f_secret);
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    if (n + 1 < sizeof g.f_secret) { g.f_secret[n] = (char)ch; g.f_secret[n + 1] = 0; }
    edited();
}

/* An emptied key field starts over: digits and period from a link go too. */
static void key_cleared(void)
{
    if (!g.f_secret[0]) g.imp_digits = g.imp_period = g.imp_algo = 0;
}

static void backspace(void)
{
    size_t n = strlen(g.f_secret);
    if (n) g.f_secret[n - 1] = 0;
    key_cleared();
    edited();
}

static void open_name_dialog(void)
{
    if (g.prompting) return;
    g.prompting = sys_prompt_open(T(S_NAME), g.f_name, T(S_OK), T(S_CANCEL));
}

/* Fills the form from an otpauth:// account. */
static void fill_form(const otp_account *a, int scanned)
{
    wipe_form();
    otp_copy(g.f_name, sizeof g.f_name, a->name);
    otp_copy(g.f_secret, sizeof g.f_secret, a->secret);
    g.imp_digits = a->digits;
    g.imp_period = a->period;
    g.imp_algo = a->algo;
    if (a->digits != 6 || a->period != 30 || a->algo != OTP_SHA1) {
        /* name what differs from the usual 6 digits, 30 s, SHA1 */
        char detail[64] = "", part[24];
        if (a->digits != 6) {
            snprintf(part, sizeof part, T(S_N_DIGITS), a->digits);
            strcat(detail, part);
        }
        if (a->period != 30) {
            snprintf(part, sizeof part, T(S_N_SECONDS), a->period);
            if (detail[0]) strcat(detail, T(S_SEP));
            strcat(detail, part);
        }
        if (a->algo != OTP_SHA1) {
            if (detail[0]) strcat(detail, T(S_SEP));
            strcat(detail, otp_algo_name(a->algo));
        }
        say(1, T(scanned ? S_QR_READ_X : S_LINK_READ_X), detail);
    } else {
        say(1, "%s", T(scanned ? S_QR_READ : S_LINK_READ));
    }
}

/* Adds the accounts of a Google Authenticator export. */
static void import_export(const char *s, int scanned)
{
    static otp_account in[64];
    int n, skipped, batch, batches, added = 0, dup = 0, i;
    n = otp_parse_migration(s, in, 64, &skipped, &batch, &batches);
    if (n < 0) {
        if (scanned) scan_say(0, "%s", T(S_E_EXPORT));
        else say(0, "%s", T(S_E_EXPORT));
        return;
    }
    for (i = 0; i < n; i++) {
        if (have_secret(in[i].secret)) dup++;
        else if (g.nacc < MAX_ACCOUNTS) g.acc[g.nacc++] = in[i], added++;
        else skipped++;
    }
    memset(in, 0, sizeof in);
    if (added && otp_store_save(g.path, g.acc, g.nacc) != 0) {
        for (i = 0; i < added; i++) memset(&g.acc[--g.nacc], 0, sizeof g.acc[0]);
        if (scanned) scan_say(0, "%s", T(S_SAVE_FAILED));
        else say(0, "%s", T(S_SAVE_FAILED));
        return;
    }
    sys_haptic();
    if (scanned && batches > 1 && batch + 1 < batches) { /* more codes to come */
        scan_say(1, T(S_IMPORT_NEXT), batch + 1, batches);
        return;
    }
    if (scanned) cam_stop();
    wipe_form();
    g.screen = SCR_LIST;
    g.scroll = 1 << 30;
    if (!added) toast("%s", T(dup && !skipped ? S_IMPORT_ALL_THERE : S_IMPORT_NONE));
    else if (dup + skipped) toast(T(S_IMPORTED_SKIPPED), added, dup + skipped);
    else toast(T(S_IMPORTED), added);
}

/* A link from the clipboard or a QR code. */
static void use_text(char *s, int scanned)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;

    if (!strncasecmp(s, "otpauth-migration:", 18)) {
        import_export(s, scanned);
    } else if (!strncasecmp(s, "otpauth:", 8)) {
        otp_account a;
        int err = otp_parse_uri(s, &a);
        if (err) {
            if (scanned) scan_say(0, "%s", link_error(err));
            else say(0, "%s", link_error(err));
        } else {
            fill_form(&a, scanned);
            if (scanned) {
                cam_stop();
                sys_haptic();
                g.screen = SCR_ADD;
            }
        }
        memset(&a, 0, sizeof a);
    } else if (scanned) {
        scan_say(0, "%s", T(S_NOT_OTP));
    } else {
        char norm[160];
        if (otp_base32_normalize(s, norm, sizeof norm) >= 16) {
            otp_copy(g.f_secret, sizeof g.f_secret, norm);
            g.imp_digits = g.imp_period = g.imp_algo = 0;
            say(1, "%s", T(S_KEY_PASTED));
        } else {
            say(0, "%s", T(S_CLIP_NOTHING));
        }
        memset(norm, 0, sizeof norm);
    }
}

static void do_paste(void)
{
    static char buf[4096];
    edited();
    if (sys_clipboard_get(buf, sizeof buf) <= 0) say(0, "%s", T(S_CLIP_EMPTY));
    else use_text(buf, 0);
    memset(buf, 0, sizeof buf);
}

static void do_save(void)
{
    otp_account a;
    uint32_t code;
    int n;
    memset(&a, 0, sizeof a);
    n = otp_base32_normalize(g.f_secret, a.secret, sizeof a.secret);
    if (n == 0) { say(0, "%s", T(S_ENTER_KEY)); return; }
    if (n < 0) {
        char tmp[sizeof g.f_secret + 1];
        say(0, "%s", otp_base32_normalize(g.f_secret, tmp, sizeof tmp) < 0 ? T(S_BAD_CHARS) : T(S_KEY_LONG));
        memset(tmp, 0, sizeof tmp);
        return;
    }
    a.digits = g.imp_digits ? g.imp_digits : 6;
    a.period = g.imp_period ? g.imp_period : 30;
    a.algo = g.imp_algo;
    if (otp_totp(&a, 0, &code) != 0) { say(0, "%s", T(S_KEY_SHORT)); memset(&a, 0, sizeof a); return; }
    if (have_secret(a.secret)) { say(0, "%s", T(S_DUPLICATE)); memset(&a, 0, sizeof a); return; }
    if (g.nacc >= MAX_ACCOUNTS) { say(0, "%s", T(S_FULL)); memset(&a, 0, sizeof a); return; }
    otp_copy(a.name, sizeof a.name, g.f_name);
    otp_clean_name(a.name);
    if (!a.name[0]) snprintf(a.name, sizeof a.name, T(S_ACCOUNT_N), g.nacc + 1);

    g.acc[g.nacc++] = a;
    memset(&a, 0, sizeof a);
    if (otp_store_save(g.path, g.acc, g.nacc) != 0) {
        g.nacc--;
        memset(&g.acc[g.nacc], 0, sizeof g.acc[0]);
        say(0, "%s", T(S_SAVE_FAILED));
        return;
    }
    close_add();
    g.scroll = 1 << 30; /* clamped to the end on the next frame */
    toast("%s", T(S_ADDED));
}

/* ---- scanning ---- */

static void start_camera(void)
{
    g.scan_state = cam_start(g.wake_fd) == 0 ? SCAN_LIVE : SCAN_NO_CAMERA;
}

static void open_scan(void)
{
    if (!sys_camera_allowed()) {
        if (g.asked_camera && !sys_camera_ask_again()) {
            /* "don't ask again": only Settings can change it now */
            say(0, "%s", T(S_OPEN_SETTINGS));
            sys_open_app_settings();
            return;
        }
        g.asked_camera = 1;
        g.want_camera = 1;
        sys_camera_request(); /* answered in on_resume */
        return;
    }
    g.scan_msg[0] = 0;
    g.scan_last = 0;
    g.screen = SCR_SCAN;
    start_camera();
}

static void close_scan(void)
{
    cam_stop();
    g.screen = SCR_ADD;
}

/* ---- app lock ----
 *
 * The phone's own screen lock guards the app: fingerprint, PIN, pattern
 * or password, checked by the system (sys.c). The app locks on a cold
 * start and every time it leaves the screen, and every unlock goes
 * through the system's confirmation screen: no grace period, and no
 * free pass for having unlocked the phone a moment ago. Locking only
 * covers the app; a form half filled in stays, hidden, for after. */

static void lock_app(void)
{
    g.locked = 1;
    g.auth_failed = 0;
    g.confirm = -1;
    g.toast_until = 0;
    g.touching = g.dragging = g.pressed = 0;
    cam_stop(); /* on_resume starts it again after the unlock if scanning */
    if (g.prompting) { /* the name dialog would sit on top of the lock screen */
        sys_prompt_close();
        g.prompting = 0;
    }
}

static void unlock_app(void)
{
    g.locked = 0;
    g.auth_failed = 0;
    g.blink0 = clock_ms(CLOCK_MONOTONIC);
    g.dirty = 1;
}

/* With prompt, puts up the system's confirmation screen. Without, as the
 * app comes back from it, asks the keystore whether it was passed just
 * now, and unlocks if so. */
static void try_unlock(int prompt)
{
    int r;
    if (!sys_device_secure()) { /* nothing to check against: see S_NO_SCREEN_LOCK */
        unlock_app();
        return;
    }
    if (prompt && (g.authing = sys_auth_prompt(T(S_AUTH_TITLE), T(S_AUTH_DESC))) != 0) return;
    r = sys_auth_recent();
    if (r < 0) LOGI("keystore cannot check the app lock; leaving it open");
    if (r != 0) unlock_app(); /* 1: verified; -1: the keystore failed, and locking the codes away for good is worse */
}

static uint32_t hash_str(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h | 1;
}

static void on_scanned(char *s)
{
    uint32_t h = hash_str(s);
    if (h == g.scan_last) return; /* the same code, still in view */
    g.scan_last = h;
    use_text(s, 1);
}

static void activate(int id)
{
    int i = TIDX(id);
    switch (TKIND(id)) {
    case T_ITEM: if (i < g.nacc) copy_code(i); break;
    case T_FAB: open_add(); break;
    case T_KEY:
        if (KB_ROWS[i / 16][i % 16] == K_DEL) backspace();
        else insert_char((unsigned char)KB_ROWS[i / 16][i % 16]);
        break;
    case T_NAME: open_name_dialog(); break;
    case T_SECRET: g.blink0 = clock_ms(CLOCK_MONOTONIC); break;
    case T_SCAN: open_scan(); break;
    case T_PASTE: do_paste(); break;
    case T_SAVE: do_save(); break;
    case T_CANCEL: close_add(); break;
    case T_DLG_BG:
    case T_DLG_NO: g.confirm = -1; break;
    case T_DLG_YES: delete_account(g.confirm); g.confirm = -1; break;
    case T_SCAN_CLOSE: close_scan(); break;
    case T_TORCH: cam_set_torch(!cam_torch()); break;
    case T_UNLOCK: g.auth_failed = 0; try_unlock(1); break;
    }
}

static void long_press(void)
{
    int id = g.pressed, i = TIDX(id);
    g.long_checked = 1;
    if (TKIND(id) == T_ITEM && i < g.nacc && g.confirm < 0) {
        g.confirm = i;
        g.pressed = 0;
        g.long_fired = 1;
    } else if (TKIND(id) == T_KEY && KB_ROWS[i / 16][i % 16] == K_DEL) {
        memset(g.f_secret, 0, sizeof g.f_secret);
        key_cleared();
        edited();
        g.long_fired = 1;
    }
}

/* ---- screens ---- */

enum { BTN_TEXT, BTN_TONAL, BTN_FILLED };

static void button(int x, int y, int w, int h, const char *label, int style, uint32_t fg, int id)
{
    int p = g.pressed == id;
    if (style == BTN_FILLED) rrect(x, y, w, h, h / 2, p ? C_FAB_P : C_FAB);
    else if (style == BTN_TONAL) rrect(x, y, w, h, h / 2, p ? C_TONAL_P : C_TONAL);
    else if (p) rrect(x, y, w, h, h / 2, C_TEXT_P);
    text_center(x + D(12), y, w - D(24), h, label, TB, 1, fg);
    add_target(x, y, w, h, id);
}

static int button_w(const char *label, int pad) { return text_width(label, TB, 1) + 2 * pad; }

static void title(const char *s, int bar)
{
    text_fit(g.cx0 + D(20), g.cy0 + (bar + asc(TT, 0) - dsc(TT, 0)) / 2, s, TT, 0, C_TEXT, g.cx1 - g.cx0 - D(40));
}

static void draw_toast(int bottom)
{
    int tw, th = D(44), tx, ty;
    if (clock_ms(CLOCK_MONOTONIC) >= g.toast_until) return;
    tw = imin(text_width(g.toast, TB, 0) + D(40), g.cx1 - g.cx0 - D(32));
    tx = (g.cx0 + g.cx1 - tw) / 2;
    ty = bottom - th;
    rrect(tx, ty, tw, th, D(10), C_TOAST);
    text_center(tx + D(16), ty, tw - D(32), th, g.toast, TB, 0, C_ON_TOAST);
}

static void draw_list(void)
{
    int x0 = g.cx0, x1 = g.cx1, y0 = g.cy0, y1 = g.cy1;
    int pad = D(20), bar = D(64), top = y0 + bar, fab = D(56), i;
    int as = asc(TS, 0), ds = dsc(TS, 0), ac = asc(TC, 0), dc = dsc(TC, 0);
    int ih = D(16) + as + ds + D(4) + ac + dc + D(14);
    int64_t now = clock_ms(CLOCK_REALTIME);

    title(T(S_APP_TITLE), bar);
    g.scroll_max = imax(0, g.nacc * ih + D(24) + line_h(TS, 0) + fab + D(32) - (y1 - top));
    g.scroll = clampi(g.scroll, 0, g.scroll_max);

    set_clip(x0, top, x1, y1);
    for (i = 0; i < g.nacc; i++) {
        const otp_account *a = &g.acc[i];
        int iy = top + i * ih - g.scroll, id = TID(T_ITEM, i), r = D(13), base, px, rem, warn, avail;
        int64_t period = (int64_t)a->period * 1000;
        uint32_t code;
        char cs[16];
        if (iy + ih <= top || iy >= y1) continue;
        if (g.pressed == id) fill(x0, iy, x1 - x0, ih, C_PRESS);
        text_fit(x0 + pad, iy + D(16) + as, a->name, TS, 0, C_TEXT2, x1 - x0 - 2 * pad);
        rem = (int)(period - now % period);
        warn = rem <= 5000;
        if (otp_totp(a, now / 1000, &code) == 0) fmt_code(code, a->digits, cs);
        else strcpy(cs, "------");
        base = iy + D(16) + as + ds + D(4) + ac;
        avail = x1 - x0 - 2 * pad - 2 * r - D(16);
        for (px = TC; px > TB && chars_w(cs, px, 0) > avail; px -= D(2)) {}
        chars(x0 + pad, base, cs, px, 0, warn ? C_WARN : C_ACCENT);
        memset(cs, 0, sizeof cs);
        pie(x1 - pad - r, base - TC * 36 / 100, r, (float)rem / (float)period, warn ? C_WARN : C_ACCENT, C_TRACK);
        fill(x0 + pad, iy + ih - imax(1, D(1)), x1 - x0 - 2 * pad, imax(1, D(1)), C_DIV);
        add_target(x0, iy, x1 - x0, ih, id);
    }
    if (g.nacc > 0)
        text_fit(x0 + pad, top + g.nacc * ih - g.scroll + D(24) + as, T(S_LIST_HINT), TS, 0, C_HINT, x1 - x0 - 2 * pad);
    reset_clip();

    if (g.nacc == 0) {
        int cy = (top + y1) / 2 - D(48);
        text_center(x0 + pad, cy, x1 - x0 - 2 * pad, line_h(TT, 0), T(S_EMPTY), TT, 0, C_TEXT);
        text_center(x0 + pad, cy + line_h(TT, 0) + D(8), x1 - x0 - 2 * pad, line_h(TB, 0), T(S_EMPTY_HINT), TB, 0, C_TEXT2);
    }

    {
        int fx = x1 - D(16) - fab, fy = y1 - D(16) - fab, len = D(20), th = imax(2, D(2.5f));
        rrect(fx, fy, fab, fab, D(16), g.pressed == TID(T_FAB, 0) ? C_FAB_P : C_FAB);
        fill(fx + (fab - len) / 2, fy + (fab - th) / 2, len, th, C_ON_FAB);
        fill(fx + (fab - th) / 2, fy + (fab - len) / 2, th, len, C_ON_FAB);
        add_target(fx, fy, fab, fab, TID(T_FAB, 0));
    }

    draw_toast(y1 - D(16) - fab - D(20));

    if (g.confirm >= 0 && g.confirm < g.nacc) {
        int dw = imin(x1 - x0 - D(48), D(340)), dx = (x0 + x1 - dw) / 2, bh = D(40);
        int dh = D(24) + line_h(TT, 0) + D(16) + line_h(TB, 0) + D(8) + line_h(TB, 0) + D(24) + bh + D(16);
        int dy = (y0 + y1 - dh) / 2, ty = dy + D(24);
        int wd = button_w(T(S_DELETE), D(16)), wc = button_w(T(S_CANCEL), D(16));
        shade(0, 0, fbw, fbh, C_BLACK, 150);
        add_target(0, 0, fbw, fbh, TID(T_DLG_BG, 0));
        rrect(dx, dy, dw, dh, D(24), C_DIALOG);
        add_target(dx, dy, dw, dh, TID(T_NOP, 0));
        text_fit(dx + D(24), ty + asc(TT, 0), T(S_DEL_TITLE), TT, 0, C_TEXT, dw - D(48));
        ty += line_h(TT, 0) + D(16);
        text_fit(dx + D(24), ty + asc(TB, 0), g.acc[g.confirm].name, TB, 0, C_TEXT, dw - D(48));
        ty += line_h(TB, 0) + D(8);
        text_fit(dx + D(24), ty + asc(TB, 0), T(S_DEL_BODY), TB, 0, C_TEXT2, dw - D(48));
        ty += line_h(TB, 0) + D(24);
        button(dx + dw - D(12) - wd, ty, wd, bh, T(S_DELETE), BTN_TEXT, C_WARN, TID(T_DLG_YES, 0));
        button(dx + dw - D(12) - wd - D(4) - wc, ty, wc, bh, T(S_CANCEL), BTN_TEXT, C_ACCENT, TID(T_DLG_NO, 0));
    }
}

static int caret_on(void) { return ((clock_ms(CLOCK_MONOTONIC) - g.blink0) / 500) % 2 == 0; }

/* A labelled box. Returns the y below it. */
static int field_box(int y, const char *label, int focus, int id, int *bx, int *by, int *bw, int *bh)
{
    int x = g.cx0 + D(20), w = g.cx1 - g.cx0 - D(40), h = D(52);
    int border = focus ? imax(2, D(2)) : imax(1, D(1));
    text(x, y + asc(TS, 0), label, TS, 0, focus ? C_ACCENT : C_TEXT2);
    add_target(x, y - D(8), w, line_h(TS, 0) + D(16) + h + D(8), id);
    y += line_h(TS, 0) + D(8);
    rrect(x, y, w, h, D(8), focus ? C_ACCENT : C_OUTLINE);
    rrect(x + border, y + border, w - 2 * border, h - 2 * border, imax(0, D(8) - border), C_BG);
    *bx = x + D(16);
    *by = y + (h + asc(TB, 0) - dsc(TB, 0)) / 2;
    *bw = w - D(32);
    *bh = h;
    return y + h + D(14);
}

static void draw_keyboard(int top, int kh, int gap)
{
    int x0 = g.cx0 + gap, x1 = g.cx1 - gap, r, c;
    float u = (x1 - x0 - 9.0f * gap) / 10.0f;
    fill(0, top, fbw, fbh - top, C_KB); /* down to the screen edge, under the navigation bar too */
    for (r = 0; r < 4; r++) {
        const char *row = KB_ROWS[r];
        int n = (int)strlen(row);
        float units = 0, x;
        int y = top + gap + r * (kh + gap);
        for (c = 0; c < n; c++) units += r == 0 ? 1.6f : row[c] == K_DEL ? 1.6f : 1.0f;
        x = x0 + ((x1 - x0) - (units * u + (n - 1) * gap)) / 2;
        for (c = 0; c < n; c++) {
            int ch = (unsigned char)row[c], id = TID(T_KEY, r * 16 + c), kx, kw;
            float w = (r == 0 || ch == K_DEL ? 1.6f : 1.0f) * u;
            uint32_t bg = ch == K_DEL ? C_KEY_FN : C_KEY;
            kx = (int)(x + 0.5f);
            kw = (int)(x + w + 0.5f) - kx;
            if (g.pressed == id) bg = C_KEY_P;
            rrect(kx, y, kw, kh, D(6), bg);
            if (ch == K_DEL) {
                text_center(kx, y, kw, kh, T(S_KEY_DEL), TB, 0, C_TEXT);
            } else {
                const text_mask *m = text_char(ch, TK, 0);
                blit(kx + (kw - m->adv) / 2, y + (kh + asc(TK, 0) - dsc(TK, 0)) / 2, m, C_TEXT);
            }
            add_target(kx - gap / 2, y - gap / 2, kw + gap, kh + gap, id);
            x += w + gap;
        }
    }
}

/* Under the key field when there is no message: the live code, so it can
 * be checked against the site, or why the key is bad. Returns 0 if bad. */
static int key_status(int x, int y, int maxw)
{
    otp_account a;
    uint32_t code;
    char cs[16];
    int n, ok = 1;
    memset(&a, 0, sizeof a);
    n = otp_base32_normalize(g.f_secret, a.secret, sizeof a.secret);
    if (n < 0) {
        char tmp[sizeof g.f_secret + 1];
        if (otp_base32_normalize(g.f_secret, tmp, sizeof tmp) < 0) {
            text_fit(x, y, T(S_BAD_CHARS), TS, 0, C_WARN, maxw);
            ok = 0;
        }
        memset(tmp, 0, sizeof tmp);
    } else if (n > 0) {
        a.digits = g.imp_digits ? g.imp_digits : 6;
        a.period = g.imp_period ? g.imp_period : 30;
        a.algo = g.imp_algo;
        if (otp_totp(&a, clock_ms(CLOCK_REALTIME) / 1000, &code) == 0) {
            int ex = text(x, y, T(S_CODE_NOW), TS, 0, C_TEXT2);
            fmt_code(code, a.digits, cs);
            chars(ex, y, cs, TS, 1, C_ACCENT);
            memset(cs, 0, sizeof cs);
        }
    }
    memset(&a, 0, sizeof a);
    return ok;
}

static void draw_add(void)
{
    int x0 = g.cx0, x1 = g.cx1, y0 = g.cy0, y1 = g.cy1;
    int pad = D(20), bar = D(64), gap = D(6), kh = D(52), bh = D(44), y, bx, by, bw, bhh, kb_h;
    int need, ws, wc;

    title(T(S_ADD_TITLE), bar);
    y = y0 + bar;
    {
        int full = x1 - x0 - 2 * pad, w1 = (full - D(12)) * 3 / 5;
        button(x0 + pad, y, w1, bh, T(S_SCAN), BTN_TONAL, C_TEXT, TID(T_SCAN, 0));
        button(x0 + pad + w1 + D(12), y, full - w1 - D(12), bh, T(S_PASTE), BTN_TONAL, C_TEXT, TID(T_PASTE, 0));
    }
    y += bh + D(20);

    y = field_box(y, T(S_NAME), 0, TID(T_NAME, 0), &bx, &by, &bw, &bhh);
    if (g.f_name[0]) text_fit(bx, by, g.f_name, TB, 0, C_TEXT, bw);
    else text_fit(bx, by, T(S_NAME_HINT), TB, 0, C_HINT, bw);

    y = field_box(y, T(S_SECRET), 1, TID(T_SECRET, 0), &bx, &by, &bw, &bhh);
    if (!g.f_secret[0]) {
        text_fit(bx, by, T(S_SECRET_HINT), TB, 0, C_HINT, bw);
        if (caret_on()) fill(bx - D(3), by - asc(TB, 0), imax(2, D(2)), line_h(TB, 0), C_ACCENT);
    } else {
        /* the tail of the key when it does not fit */
        const char *s = g.f_secret;
        int ex;
        while (*s && chars_w(s, TB, 0) > bw - D(4)) s++;
        ex = chars(bx, by, s, TB, 0, C_TEXT);
        if (caret_on()) fill(ex + D(1), by - asc(TB, 0), imax(2, D(2)), line_h(TB, 0), C_ACCENT);
    }

    if (g.msg[0]) text_fit(x0 + pad, y + asc(TS, 0), g.msg, TS, 0, g.msg_ok ? C_ACCENT : C_WARN, x1 - x0 - 2 * pad);
    else key_status(x0 + pad, y + asc(TS, 0), x1 - x0 - 2 * pad);
    y += line_h(TS, 0) + D(14);

    ws = button_w(T(S_SAVE), D(24));
    wc = button_w(T(S_CANCEL), D(16));
    button(x1 - pad - ws, y, ws, bh, T(S_SAVE), BTN_FILLED, C_ON_FAB, TID(T_SAVE, 0));
    button(x1 - pad - ws - D(8) - wc, y, wc, bh, T(S_CANCEL), BTN_TEXT, C_ACCENT, TID(T_CANCEL, 0));
    y += bh + D(12);

    need = y - y0;
    kb_h = 4 * kh + 5 * gap;
    if ((y1 - y0) - need < kb_h) {
        kh = imax(D(32), ((y1 - y0) - need - 5 * gap) / 4);
        kb_h = 4 * kh + 5 * gap;
    }
    draw_keyboard(y1 - kb_h, kh, gap);
    draw_toast(y1 - kb_h - D(12));
}

/* The camera picture, scaled to cover the box and drawn in 2x2 blocks:
 * a camera pixel covers about that much of the screen anyway. */
static void draw_preview(int X0, int Y0, int X1, int Y1, const cam_frame *f)
{
    static int colx[4096];
    int rot = f->rotation, rw = rot % 180 ? f->h : f->w, rh = rot % 180 ? f->w : f->h, cw = f->w / 2, x, y;
    float sc = fmaxf((X1 - X0) / (float)rw, (Y1 - Y0) / (float)rh);
    float ox = X0 + ((X1 - X0) - rw * sc) / 2, oy = Y0 + ((Y1 - Y0) - rh * sc) / 2;
    if (X1 - X0 > 4096) X1 = X0 + 4096;
    for (x = X0; x < X1; x += 2) colx[x - X0] = clampi((int)((x + 1 - ox) / sc), 0, rw - 1);
    for (y = Y0; y < Y1; y += 2) {
        int ry = clampi((int)((y + 1 - oy) / sc), 0, rh - 1);
        uint32_t *d0 = fb + (size_t)y * fbs, *d1 = y + 1 < Y1 ? d0 + fbs : d0;
        for (x = X0; x < X1; x += 2) {
            int rx = colx[x - X0], sx, sy, Yv, U, V, r, gr, b;
            uint32_t c;
            switch (rot) {
            case 90: sx = ry; sy = f->h - 1 - rx; break;
            case 180: sx = f->w - 1 - rx; sy = f->h - 1 - ry; break;
            case 270: sx = f->w - 1 - ry; sy = rx; break;
            default: sx = rx; sy = ry; break;
            }
            Yv = f->y[(size_t)sy * f->w + sx];
            U = f->u[(size_t)(sy / 2) * cw + sx / 2] - 128;
            V = f->v[(size_t)(sy / 2) * cw + sx / 2] - 128;
            r = Yv + ((91881 * V) >> 16);
            gr = Yv - ((22554 * U + 46802 * V) >> 16);
            b = Yv + ((116130 * U) >> 16);
            c = RGB(clampi(r, 0, 255), clampi(gr, 0, 255), clampi(b, 0, 255));
            d0[x] = d1[x] = c;
            if (x + 1 < X1) d0[x + 1] = d1[x + 1] = c;
        }
    }
}

static void draw_scan(void)
{
    int x0 = g.cx0, x1 = g.cx1, y0 = g.cy0, y1 = g.cy1, bar = D(64), bh = D(48), pad = D(20);
    int side = imin(x1 - x0, y1 - y0) * 68 / 100, sx = (x0 + x1 - side) / 2, sy = y0 + bar + D(24);
    int len = D(28), th = imax(3, D(4)), by = y1 - D(24) - bh, wc;
    cam_frame f;
    const char *msg;

    if (sy + side > by - D(72)) sy = imax(y0 + bar, by - D(72) - side);
    if (g.scan_state == SCAN_LIVE && cam_frame_lock(&f)) {
        draw_preview(0, 0, fbw, fbh, &f);
        cam_frame_unlock();
    } else {
        fill(0, 0, fbw, fbh, C_BLACK);
    }
    /* dim all but the viewfinder */
    shade(0, 0, fbw, sy, C_BLACK, 140);
    shade(0, sy + side, fbw, fbh - sy - side, C_BLACK, 140);
    shade(0, sy, sx, side, C_BLACK, 140);
    shade(sx + side, sy, fbw - sx - side, side, C_BLACK, 140);
    fill(sx - th, sy - th, len, th, C_ACCENT); fill(sx - th, sy - th, th, len, C_ACCENT);
    fill(sx + side + th - len, sy - th, len, th, C_ACCENT); fill(sx + side, sy - th, th, len, C_ACCENT);
    fill(sx - th, sy + side, len, th, C_ACCENT); fill(sx - th, sy + side + th - len, th, len, C_ACCENT);
    fill(sx + side + th - len, sy + side, len, th, C_ACCENT); fill(sx + side, sy + side + th - len, th, len, C_ACCENT);

    title(T(S_SCAN_TITLE), bar);
    if (g.scan_state == SCAN_NO_CAMERA) msg = T(S_NO_CAMERA);
    else if (g.scan_state == SCAN_LOST) msg = T(S_CAMERA_LOST);
    else msg = g.scan_msg[0] ? g.scan_msg : T(S_SCAN_HINT);
    text_center(x0 + pad, sy + side + D(20), x1 - x0 - 2 * pad, line_h(TB, 0), msg, TB, 0,
                g.scan_state != SCAN_LIVE ? C_WARN : !g.scan_msg[0] ? C_WHITE : g.scan_msg_ok ? C_ACCENT : C_WARN);

    wc = button_w(T(S_CANCEL), D(24));
    if (g.scan_state == SCAN_LIVE && cam_has_torch()) {
        int wt = button_w(T(S_TORCH), D(24));
        button(x0 + pad, by, wt, bh, T(S_TORCH), cam_torch() ? BTN_FILLED : BTN_TONAL, cam_torch() ? C_ON_FAB : C_TEXT,
               TID(T_TORCH, 0));
    }
    button(x1 - pad - wc, by, wc, bh, T(S_CANCEL), BTN_TONAL, C_TEXT, TID(T_SCAN_CLOSE, 0));
}

/* Upper half of a ring: the padlock's shackle. */
static void arch(int cx, int cy, float r_out, float r_in, uint32_t c)
{
    int x, y;
    for (y = (int)(cy - r_out - 1); y <= cy; y++)
        for (x = (int)(cx - r_out - 1); x <= (int)(cx + r_out + 1); x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
            float cov = fminf(r_out - d, d - r_in) + 0.5f;
            if (cov > 0) plot(x, y, c, cov >= 1 ? 255 : (int)(cov * 255));
        }
}

static void draw_locked(void)
{
    int x0 = g.cx0, x1 = g.cx1, y0 = g.cy0, y1 = g.cy1, pad = D(24), cx = (x0 + x1) / 2;
    int bw = D(64), bh = D(50), sh = D(22), th = D(7), top = (y0 + y1) / 2 - D(150), y, wb, hb = D(48);

    /* padlock */
    arch(cx, top + sh + D(4), bw / 2 - D(9), bw / 2 - D(9) - th, C_ACCENT);
    fill(cx - bw / 2 + D(9), top + sh + D(4), th, D(6), C_ACCENT);
    fill(cx + bw / 2 - D(9) - th, top + sh + D(4), th, D(6), C_ACCENT);
    rrect(cx - bw / 2, top + sh + D(8), bw, bh, D(10), C_ACCENT);
    rrect(cx - D(4), top + sh + D(8) + bh / 2 - D(9), D(8), D(14), D(4), C_BG);

    y = top + sh + D(8) + bh + D(36);
    text_center(x0 + pad, y, x1 - x0 - 2 * pad, line_h(TT, 0), T(S_LOCKED), TT, 0, C_TEXT);
    y += line_h(TT, 0) + D(10);
    text_center(x0 + pad, y, x1 - x0 - 2 * pad, line_h(TB, 0), g.auth_failed ? T(S_AUTH_FAILED) : T(S_UNLOCK_HINT),
                TB, 0, g.auth_failed ? C_WARN : C_TEXT2);
    y += line_h(TB, 0) + D(32);
    wb = imax(button_w(T(S_UNLOCK), D(40)), D(160));
    button(cx - wb / 2, y, wb, hb, T(S_UNLOCK), BTN_FILLED, C_ON_FAB, TID(T_UNLOCK, 0));
}

static void draw(void)
{
    ANativeWindow_Buffer b;
    if (!g.win || ANativeWindow_lock(g.win, &b, NULL) != 0) return;
    if (b.format == WINDOW_FORMAT_RGBX_8888 || b.format == WINDOW_FORMAT_RGBA_8888) {
        fb = b.bits;
        fbw = b.width;
        fbh = b.height;
        fbs = b.stride;
        if (g.rect_ok && g.rect.right > g.rect.left && g.rect.bottom > g.rect.top) {
            g.cx0 = clampi(g.rect.left, 0, fbw);
            g.cy0 = clampi(g.rect.top, 0, fbh);
            g.cx1 = clampi(g.rect.right, 0, fbw);
            g.cy1 = clampi(g.rect.bottom, 0, fbh);
        } else {
            g.cx0 = 0; g.cy0 = 0; g.cx1 = fbw; g.cy1 = fbh;
        }
        TS = D(14);
        TB = D(16);
        TT = D(22);
        TC = D(34);
        TK = D(22);
        reset_clip();
        g.ntg = 0;
        if (g.locked || g.screen != SCR_SCAN) fill(0, 0, fbw, fbh, C_BG);
        if (g.locked) draw_locked();
        else if (g.screen == SCR_LIST) draw_list();
        else if (g.screen == SCR_ADD) draw_add();
        else draw_scan();
    }
    ANativeWindow_unlockAndPost(g.win);
    g.dirty = 0;
    g.last_draw = clock_ms(CLOCK_MONOTONIC);
}

/* ---- input ---- */

static int on_motion(const AInputEvent *ev)
{
    int action = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
    int x = (int)AMotionEvent_getX(ev, 0), y = (int)AMotionEvent_getY(ev, 0);
    switch (action) {
    case AMOTION_EVENT_ACTION_DOWN:
        g.touching = 1;
        g.dragging = g.long_checked = g.long_fired = 0;
        g.down_y = y;
        g.down_scroll = g.scroll;
        g.down_ms = clock_ms(CLOCK_MONOTONIC);
        g.pressed = hit(x, y);
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        if (!g.touching) return 1;
        if (!g.dragging && g.screen == SCR_LIST && g.confirm < 0 && abs(y - g.down_y) > D(8)) {
            g.dragging = 1;
            g.pressed = 0;
        }
        if (g.dragging) g.scroll = clampi(g.down_scroll - (y - g.down_y), 0, g.scroll_max);
        else if (g.pressed && hit(x, y) != g.pressed) g.pressed = 0;
        break;
    case AMOTION_EVENT_ACTION_UP:
        if (g.touching && !g.dragging && !g.long_fired && g.pressed && hit(x, y) == g.pressed) activate(g.pressed);
        g.touching = g.dragging = g.pressed = 0;
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        g.touching = g.dragging = g.pressed = 0;
        break;
    default:
        return 1;
    }
    g.dirty = 1;
    return 1;
}

static int on_key(const AInputEvent *ev)
{
    int code = AKeyEvent_getKeyCode(ev), down = AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_DOWN;
    if (g.locked) return 0; /* the form under the lock screen stays as it was; back leaves the app */
    if (code == AKEYCODE_BACK || code == AKEYCODE_ESCAPE) {
        if (g.confirm < 0 && g.screen == SCR_LIST) return 0; /* let Android close the app */
        if (!down) {
            if (g.confirm >= 0) g.confirm = -1;
            else if (g.screen == SCR_SCAN) close_scan();
            else close_add();
            g.dirty = 1;
        }
        return 1;
    }
    if (g.screen != SCR_ADD) return 0;
    if (code == AKEYCODE_DEL) {
        if (down) backspace();
    } else if (code == AKEYCODE_TAB) {
        if (down) open_name_dialog();
    } else if (code == AKEYCODE_ENTER || code == AKEYCODE_NUMPAD_ENTER) {
        if (down) do_save();
    } else if (code >= AKEYCODE_A && code <= AKEYCODE_Z) {
        if (down) insert_char('A' + (code - AKEYCODE_A));
    } else if (code >= AKEYCODE_0 && code <= AKEYCODE_9) {
        if (down) insert_char('0' + (code - AKEYCODE_0));
    } else if (code == AKEYCODE_SPACE) {
        if (down) insert_char(' ');
    } else {
        return 0;
    }
    g.dirty = 1;
    return 1;
}

static int on_input(int fd, int events, void *data)
{
    AInputEvent *ev = NULL;
    (void)fd; (void)events; (void)data;
    while (g.queue && AInputQueue_getEvent(g.queue, &ev) >= 0) {
        int handled = 0;
        if (AInputQueue_preDispatchEvent(g.queue, ev)) continue;
        switch (AInputEvent_getType(ev)) {
        case AINPUT_EVENT_TYPE_MOTION: handled = on_motion(ev); break;
        case AINPUT_EVENT_TYPE_KEY: handled = on_key(ev); break;
        }
        AInputQueue_finishEvent(g.queue, ev, handled);
    }
    if (g.dirty) draw();
    return 1;
}

static void poll_prompt(void)
{
    char buf[256];
    int r;
    if (!g.prompting) return;
    r = sys_prompt_poll(buf, sizeof buf);
    if (r == 0) return;
    g.prompting = 0;
    if (r > 0) {
        otp_clean_name(buf);
        otp_copy(g.f_name, sizeof g.f_name, buf);
        edited();
    }
    g.dirty = 1;
}

static int on_timer(int fd, int events, void *data)
{
    uint64_t n;
    int64_t now;
    (void)events; (void)data;
    while (read(fd, &n, sizeof n) > 0) {}
    now = clock_ms(CLOCK_MONOTONIC);
    poll_prompt();
    if (g.touching && !g.dragging && !g.long_checked && g.pressed && now - g.down_ms >= LONG_PRESS_MS) {
        long_press();
        g.dirty = 1;
    }
    if (g.dirty || now - g.last_draw >= 200) draw();
    return 1;
}

/* The camera thread has a new frame, or the decoder a result. */
static int on_camera(int fd, int events, void *data)
{
    uint64_t n;
    static char buf[4096];
    (void)events; (void)data;
    while (read(fd, &n, sizeof n) > 0) {}
    if (g.screen != SCR_SCAN || !cam_running()) return 1;
    if (cam_failed()) {
        cam_stop();
        g.scan_state = SCAN_LOST;
    } else if (cam_take_result(buf, sizeof buf) > 0) {
        on_scanned(buf);
        memset(buf, 0, sizeof buf);
    }
    draw();
    return 1;
}

static void timer_run(int on)
{
    struct itimerspec its;
    if (g.tfd < 0) return;
    memset(&its, 0, sizeof its);
    if (on) its.it_interval.tv_nsec = its.it_value.tv_nsec = 100 * 1000 * 1000;
    timerfd_settime(g.tfd, 0, &its, NULL);
}

static void read_config(void)
{
    AConfiguration *c = AConfiguration_new();
    int d = 160;
    if (c) {
        AConfiguration_fromAssetManager(c, g.act->assetManager);
        d = AConfiguration_getDensity(c);
        AConfiguration_delete(c);
    }
    if (d <= 0 || d >= ACONFIGURATION_DENSITY_ANY) d = 160;
    g.dp = d / 160.0f;
    g.zh = sys_lang_zh();
}

/* ---- activity callbacks, all on the main thread ---- */

/* Leaving the foreground locks: home, recents, another app, the screen
 * turning off, the app's own settings page. Pause comes first and comes
 * every time; stop can be skipped by a quick switch back. The camera
 * permission dialog pauses the app without leaving it, so pause lets that
 * pass and stop, should the user go elsewhere from it, still locks. The
 * system confirmation screen comes up only while locked already. */
static void lock_on_leave(int stopping)
{
    if (g.locked || (!stopping && g.want_camera) || !sys_device_secure()) return;
    lock_app();
    if (g.win) draw(); /* what recents and a quick return show */
}

static void on_stop(ANativeActivity *a)
{
    (void)a;
    lock_on_leave(1);
}

static void on_resume(ANativeActivity *a)
{
    (void)a;
    g.resumed = 1;
    timer_run(1);
    if (g.authing) { /* back from the system confirmation screen */
        g.authing = 0;
        if (g.locked) {
            try_unlock(0);
            g.auth_failed = g.locked;
        }
    } else if (g.locked) {
        try_unlock(1);
    }
    if (g.locked) {
        g.want_camera = 0;
    } else if (g.want_camera) { /* back from the permission dialog */
        g.want_camera = 0;
        if (sys_camera_allowed()) open_scan();
        else say(0, "%s", T(S_CAMERA_DENIED));
    } else if (g.screen == SCR_SCAN && g.scan_state == SCAN_LIVE && !cam_running()) {
        start_camera();
    }
    g.dirty = 1;
    draw();
}

static void on_pause(ANativeActivity *a)
{
    (void)a;
    g.resumed = 0;
    timer_run(0);
    cam_stop(); /* let other apps have the camera; on_resume starts it again */
    g.touching = g.dragging = g.pressed = 0;
    lock_on_leave(0);
}

static void on_destroy(ANativeActivity *a)
{
    (void)a;
    cam_stop();
    if (g.prompting) sys_prompt_close();
    if (g.tfd >= 0) {
        ALooper_removeFd(g.looper, g.tfd);
        close(g.tfd);
        g.tfd = -1;
    }
    if (g.wake_fd >= 0) {
        ALooper_removeFd(g.looper, g.wake_fd);
        close(g.wake_fd);
        g.wake_fd = -1;
    }
    text_drop();
    wipe_form();
    memset(g.acc, 0, sizeof g.acc);
    g.act = NULL;
}

static void on_window_created(ANativeActivity *a, ANativeWindow *w)
{
    (void)a;
    g.win = w;
    ANativeWindow_setBuffersGeometry(w, 0, 0, WINDOW_FORMAT_RGBX_8888);
    draw();
}

static void on_window_changed(ANativeActivity *a, ANativeWindow *w) { (void)a; (void)w; draw(); }

static void on_window_destroyed(ANativeActivity *a, ANativeWindow *w) { (void)a; (void)w; g.win = NULL; }

static void on_queue_created(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    g.queue = q;
    AInputQueue_attachLooper(q, g.looper, ALOOPER_POLL_CALLBACK, on_input, NULL);
}

static void on_queue_destroyed(ANativeActivity *a, AInputQueue *q)
{
    (void)a;
    AInputQueue_detachLooper(q);
    g.queue = NULL;
}

static void on_rect_changed(ANativeActivity *a, const ARect *r)
{
    (void)a;
    g.rect = *r;
    g.rect_ok = 1;
    draw();
}

static void on_config_changed(ANativeActivity *a)
{
    (void)a;
    read_config();
    text_drop();
    draw();
}

static void on_low_memory(ANativeActivity *a) { (void)a; text_drop(); }

JNIEXPORT void ANativeActivity_onCreate(ANativeActivity *a, void *saved, size_t saved_len)
{
    ANativeActivityCallbacks *cb = a->callbacks;
    (void)saved; (void)saved_len;

    memset(&g, 0, sizeof g);
    g.act = a;
    g.confirm = -1;
    g.tfd = g.wake_fd = -1;

    cb->onResume = on_resume;
    cb->onPause = on_pause;
    cb->onStop = on_stop;
    cb->onDestroy = on_destroy;
    cb->onNativeWindowCreated = on_window_created;
    cb->onNativeWindowResized = on_window_changed;
    cb->onNativeWindowRedrawNeeded = on_window_changed;
    cb->onNativeWindowDestroyed = on_window_destroyed;
    cb->onInputQueueCreated = on_queue_created;
    cb->onInputQueueDestroyed = on_queue_destroyed;
    cb->onContentRectChanged = on_rect_changed;
    cb->onConfigurationChanged = on_config_changed;
    cb->onLowMemory = on_low_memory;

    sys_init(a);
    text_init(a);
    read_config();
    g.looper = ALooper_forThread();
    g.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (g.tfd >= 0) ALooper_addFd(g.looper, g.tfd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_timer, NULL);
    g.wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (g.wake_fd >= 0) ALooper_addFd(g.looper, g.wake_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_camera, NULL);

    snprintf(g.path, sizeof g.path, "%s/accounts.txt", a->internalDataPath ? a->internalDataPath : ".");
    g.nacc = otp_store_load(g.path, g.acc, MAX_ACCOUNTS);
    LOGI("loaded %d account(s)", g.nacc);

    /* locked from the first frame; on_resume asks to unlock */
    g.locked = sys_device_secure();
    if (!g.locked) toast("%s", T(S_NO_SCREEN_LOCK));

#ifndef OTP_ALLOW_SCREENSHOTS
    /* Keep codes out of screenshots, screen recordings and the recents view. */
    ANativeActivity_setWindowFlags(a, AWINDOW_FLAG_SECURE, 0);
#endif
}
