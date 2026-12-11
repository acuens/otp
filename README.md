# otp: a two-factor authenticator for Android, written in C

**English** | [中文](README_CN.md)

A TOTP authenticator in the manner of Google Authenticator, written entirely
in C. It scans QR codes with the camera, and its interface is in English and
Chinese.

| | |
| --- | --- |
| APK | about 230 KB, with arm64-v8a, armeabi-v7a and x86_64 |
| Java / Kotlin | 0 lines: `hasCode="false"`, no `classes.dex` |
| Gradle | none: `build.sh` calls clang, aapt2, zip, zipalign and apksigner |
| Third-party dependencies | 0: `libotp.so` links only Android system libraries |
| Internet permission | none: the only permission is CAMERA |

Every one of these is checked by `./build.sh audit` on each build, and the
release workflow will not publish an APK that fails it.

<p align="center">
  <img src="docs/screenshots/en-list.png" alt="Account list showing 6- and 8-digit TOTP codes" width="260">&nbsp;&nbsp;
  <img src="docs/screenshots/en-add.png" alt="Add account screen with built-in Base32 keypad" width="260">
</p>
<p align="center"><sub><code>otp-v1.0.0.apk</code> with demo accounts, captured from the emulator's display on the host computer, as the app blocks screenshots on the phone itself. Text is drawn in the phone's system font, which varies between phones.</sub></p>

## Download and verify

Releases are built by GitHub Actions from the public source at a version tag,
signed in that run, and published on the
[Releases](https://github.com/acuens/otp/releases) page with
`SHA256SUMS.txt`. Before installing:

```sh
sha256sum -c SHA256SUMS.txt                           # the file is intact
gh attestation verify otp-v1.0.0.apk --repo acuens/otp   # built by this repository's workflow
apksigner verify --print-certs otp-v1.0.0.apk         # signing certificate SHA-256
```

- The SHA-256 line in `SHA256SUMS.txt` must match the file. On Windows:
  `Get-FileHash otp-v1.0.0.apk`.
- `gh attestation verify` ([GitHub CLI](https://cli.github.com/)) checks
  GitHub's build provenance attestation: the APK was built by this
  repository's release workflow, and it names the commit it was built from.
- The certificate SHA-256 is printed in every release's notes, and it is the
  same for every release. If it ever differs, do not install the APK. Android
  itself refuses an update signed with a different key.

An APK you build yourself is signed with your own key, so it cannot be
installed over a release (or the other way round) without uninstalling first,
and uninstalling erases the accounts.

## Features

- **Account list**: large codes and a countdown pie that turns red for the last
  5 seconds.
- **Tap a code to copy it.** On Android 13+ it is marked sensitive, so the
  system clipboard preview shows `••••••`.
- **Long-press an account to delete it**, after a confirmation.
- **Three ways to add an account**:
  - **Scan a QR code**:
    - `otpauth://` codes from websites fill in the name, secret, digits (6–8)
      and period; check them and tap Save.
    - Google Authenticator's "Transfer accounts" codes import in one go. When
      the export spans several codes, the app asks for the next one. Accounts
      already present are skipped.
    - A torch button for dim light, on phones that have one.
  - **Paste** an `otpauth://` link, an export link or a Base32 secret.
  - **Type it in**:
    - The account name opens the system text box, so any keyboard works,
      including handwriting, voice and Chinese input.
    - The secret uses the app's own keyboard, with only A–Z and 2–7, so it
      never passes through a third-party keyboard that might log or upload
      it. A hardware keyboard works too.
  - While you type a secret, the current code is shown, so you can check it
    against the website before saving.
- **Languages**: the interface follows the system language: Chinese on a
  Chinese system, English otherwise. Account names can be any text, including
  Chinese, rare characters and emoji, drawn with the phone's own fonts.
- **App lock** with the phone's own screen lock: fingerprint, password, PIN or
  pattern.
  - **When**: every time the app opens. It locks as soon as it leaves the
    foreground: Home, switching apps, closing it or turning the screen off,
    with no grace period. Having just unlocked the phone does not count.
  - **Exception**: the system's camera permission dialog does not lock it,
    but pressing Home during that dialog does.
  - **No bypass**: Android Keystore decides whether the user has just
    authenticated, and the app unlocks only then; closing the prompt does not
    get past it.
  - **While locked**: scanning stops the camera; a half-filled form is covered,
    not cleared, and comes back as it was after unlocking.
  - **Phones without a screen lock**: the app lock is off, and the app says so
    at start.
- **No screenshots**: screenshots and screen recording are blocked, and the
  recent-apps view shows nothing (`FLAG_SECURE`), the camera preview included.
- Android 7.0+ (API 24); arm64-v8a, armeabi-v7a and x86_64.

## Security

What the app does:

- **Storage**: secrets are kept unencrypted in the app's private directory
  (`/data/data/dev.acuens.otp/files/accounts.txt`), which other apps cannot
  read. This is what Google Authenticator does too, but anyone with root on
  the phone can read the file.
- **Permissions**: only CAMERA, asked for the first time you tap "Scan QR
  code". There is **no INTERNET permission**: nothing the app holds can leave
  the phone through it.
- `allowBackup="false"`: the accounts go into neither adb nor cloud backups.
- **Secrets stay out of Java memory**: secrets and codes reach the system one
  character at a time for drawing, so a whole secret or code never becomes a
  Java string. Camera frames, decoded text and forms are zeroed after use.

What it does not protect against: a rooted or otherwise compromised phone,
malware with accessibility or root access, and anyone who knows the phone's
screen lock.

**Keep each website's recovery codes or the original secrets elsewhere.** If
the phone is lost or the app is uninstalled, the accounts in it are gone.

## Limitations

- **Algorithms**: TOTP with SHA1, SHA256 and SHA512, picked up from links and
  QR codes that name it. No HOTP (counter-based) and no MD5: export links skip
  such accounts and the message counts them.
- **Typed-in secrets** are always SHA1, 6 digits, 30 seconds, which nearly
  every site uses. Add accounts with other settings by scanning or pasting the
  link.
- **QR text encoding**: UTF-8 (or plain ASCII) only. The few generators that
  encode names in Shift_JIS or GBK show them as `?`; the secret still works and
  the name can be edited before saving. Percent-encoded links, as the otpauth
  format asks for, are not affected.
- **Scanning**: inverted (light on dark) and mirrored codes are not read.
- **Recognition rate**: tested with the Android emulator's virtual camera;
  real phone cameras vary a lot, so reports from real devices are welcome.

## Build from source

Needs the Android SDK (build-tools and platform `android-34`), the NDK (r27
is what the releases use), Java 11+ (for `apksigner` and `keytool`), bash
(Git Bash or MSYS2 on Windows) and `zip` (or Python 3).

```sh
./build.sh              # build/otp.apk, then the audit below
./build.sh install      # build, then install with adb
./build.sh audit [APK]  # audit an APK (default build/otp.apk)
./build.sh test         # host tests (needs a C compiler: cc, gcc or clang)
```

The audit fails the build unless the APK holds `libotp.so` for exactly the
three ABIs and no dex code, each library links only `libandroid`, `liblog`,
`libc`, `libm`, `libdl`, `libcamera2ndk`, `libmediandk` and `libjnigraphics`
and keeps its hardening (`-z now`, RELRO, 16 KB pages), the only permission is
CAMERA, and the APK is under 250 KB (256000 bytes).

`./build.sh test` runs:

- **`test_otp`**: the official vectors of RFC 4226, RFC 6238 (SHA1, SHA256,
  SHA512), RFC 2202, RFC 4231 and FIPS 180; parsing of links and export links,
  UTF-8 truncation, storage.
- **`test_qr`**: a built-in QR encoder makes symbols of all 40 versions at all
  4 error correction levels and decodes them; then simulated camera photos
  (rotation, perspective, blur, noise, uneven light, damage), 200 random ones
  of which at least 97% must be read; known capacities and the error
  correction block table.

**Cross-check** against an independent encoder, [segno](https://pypi.org/project/segno/),
to catch errors that an encoder and decoder written together would share.
segno (pinned by hash) is used only here, never in the build:

```sh
python3 -m pip install --require-hashes --no-deps --target build/segno -r test/requirements.txt
python3 -I test/segno_grids.py build/segno build/grids
./build.sh test build/grids/grid_*.txt     # 156 symbols, each compared with its text
```

Settings, all optional, are environment variables: `ANDROID_HOME`,
`ANDROID_NDK_HOME`, `BUILD_TOOLS`, `JAVA_HOME`, `VERSION_CODE`, `VERSION_NAME`,
`OUT_APK`, `ABIS`, `CC`; `SECURE=0` allows screenshots, for testing only. The
top of `build.sh` describes each, and the signing settings.

Build steps (all in `build.sh`): clang → `aapt2` packs the manifest and
resources → `zip` adds the `.so` files → `zipalign` → `apksigner` (APK
signature schemes v1 to v3) → audit.

**Signing key**: local builds are signed with `~/.android/debug.keystore`
(`%USERPROFILE%\.android\debug.keystore` on Windows), created on the first
build. **Keep it**: without it, a new build cannot be installed over the old
one, and uninstalling erases the accounts.

## Continuous integration and releases

The workflows in `.github/workflows` never start on their own: no push, pull
request or tag runs them. `CI` (tests, the segno cross-check, a test APK and
its audit) and `Release` are started by hand. Releasing is described in
[docs/RELEASING.md](docs/RELEASING.md) (Chinese).

## Files

| File | Contents |
| --- | --- |
| `src/main.c` | NativeActivity entry, event loop, software rendering, the three screens, input, English and Chinese strings |
| `src/otp.c`, `otp.h` | SHA-1/256/512, HMAC, Base32/Base64, TOTP, parsing of both link kinds, storage; plain C99, also builds on a PC for tests |
| `src/qr.c`, `qr.h` | QR decoding: adaptive binarization, finder patterns, perspective from the outer corners, alignment pattern tracking, sampling, BCH format information, Reed-Solomon, data segments; plain C99 |
| `src/camera.c`, `camera.h` | NDK Camera2 and AImageReader frames, decoded on a background thread |
| `src/text.c`, `text.h` | Text in the system fonts (JNI to `TextPaint` and `Canvas`, pixels through `libjnigraphics`), cached |
| `src/sys.c`, `sys.h` | Other JNI calls: UTF-8/UTF-16, clipboard, camera permission, text box, haptics, system language, app lock |
| `test/` | Host tests, the segno cross-check and its pinned requirement |
| `AndroidManifest.xml`, `res/` | Manifest, dark theme, vector icon |
| `build.sh` | Build, audit and test script |
| `.github/workflows/` | `ci.yml` and `release.yml`, started by hand only |

## License

[MIT](LICENSE)
