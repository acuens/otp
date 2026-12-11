/* What the app asks of the Android framework, reached through JNI from
 * the main thread: strings, clipboard, camera permission, a text entry
 * dialog that works with any input method, haptics and the language. */
#ifndef SYS_H
#define SYS_H

#include <android/native_activity.h>
#include <jni.h>
#include <stddef.h>

void sys_init(ANativeActivity *act);

/* Clears a pending Java exception. Returns 1 if there was one. */
int sys_jfail(JNIEnv *e);
/* A Java string from UTF-8, through UTF-16 so that any input is safe
 * (malformed bytes become U+FFFD). */
jstring sys_jstr(JNIEnv *e, const char *utf8);
/* A Java string (or CharSequence) as UTF-8 in out, cut between characters.
 * Returns the length in bytes, or -1. */
int sys_utf8(JNIEnv *e, jobject s, char *out, size_t cap);

int sys_clipboard_put(const char *s);
int sys_clipboard_get(char *out, size_t cap);

int sys_camera_allowed(void);
void sys_camera_request(void);
/* 1 when Android would show the permission request again; 0 after the
 * user chose "don't ask again" (or before the first request). */
int sys_camera_ask_again(void);
void sys_open_app_settings(void);

/* Opens a dialog with one text field, filled with initial. */
int sys_prompt_open(const char *title, const char *initial, const char *ok, const char *cancel);
/* 0 while it is open; then once 1 with the text in out (OK) or -1
 * (cancelled), after which it is gone. */
int sys_prompt_poll(char *out, size_t cap);
int sys_prompt_active(void);
void sys_prompt_close(void);

/* App lock, through the phone's own screen lock: fingerprint (or another
 * strong biometric), PIN, pattern or password. */
int sys_device_secure(void);
/* Whether the user proved themselves to the system in the last few
 * seconds: 1 yes, 0 no, -1 cannot tell.
 * Decided by the Android Keystore, which only lets a key made for this
 * be used shortly after an authentication, so it cannot be faked. */
int sys_auth_recent(void);
/* Shows the system's confirmation screen. Returns 1 if it is up; the
 * app sees it close as onResume, and asks sys_auth_recent then. */
int sys_auth_prompt(const char *title, const char *desc);

void sys_haptic(void);
/* 1 if the device language is Chinese. */
int sys_lang_zh(void);

#endif
