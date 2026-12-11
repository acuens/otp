#!/usr/bin/env bash
# Builds the APK from the C sources with the bare SDK and NDK tools:
# clang, aapt2, zip, zipalign and apksigner. No Gradle, no Java code.
#
#   ./build.sh              build build/otp.apk, then audit it
#   ./build.sh install      build, then install on the device adb sees
#   ./build.sh audit [APK]  audit an APK (default build/otp.apk), see audit()
#   ./build.sh test         run the host tests of src/otp.c and src/qr.c
#   ./build.sh test FILE..  decode QR images (PGM) or grids (test/segno_grids.py)
#
# Environment (all optional):
#   ANDROID_HOME      SDK folder (or ANDROID_SDK_ROOT). Default: the usual per-OS location.
#   ANDROID_NDK_HOME  NDK folder (or ANDROID_NDK_ROOT, ANDROID_NDK_LATEST_HOME).
#                     Default: the newest $ANDROID_HOME/ndk/*.
#   BUILD_TOOLS       build-tools version, such as 34.0.0. Default: the newest installed.
#   JAVA_HOME         Java 11+ for apksigner and keytool. Default: java on PATH.
#   VERSION_CODE      Default: 1.
#   VERSION_NAME      Default: 1.0.
#   OUT_APK           Default: build/otp.apk.
#   ABIS              Default: "arm64-v8a armeabi-v7a x86_64".
#   SECURE=0          Allow screenshots (testing only; refused with RELEASE_MODE=1).
#   CC                Host C compiler for the tests. Default: cc, gcc or clang.
#
# Signing. Keep the key: an update signed with a different key cannot be
# installed over the old app, and uninstalling the app erases its accounts.
#   KEYSTORE          Default: ~/.android/debug.keystore, created if missing.
#   KEY_ALIAS         Default: androiddebugkey.
#   KEYSTORE_PASS     Default: android.
#   KEY_PASS          Default: $KEYSTORE_PASS.
#   RELEASE_MODE=1    Sign a release: KEYSTORE must name an existing keystore and
#                     none of the debug defaults may be used. Never creates a key.
#   EXPECT_CERT_SHA256  If set, fail unless the APK is signed by the certificate
#                     with this SHA-256 fingerprint (colons and case ignored).
# Passwords reach keytool and apksigner through the environment, never as
# command-line arguments.
set -euo pipefail
cd "$(dirname "$0")"

APP=otp
MIN_SDK=24
TARGET_SDK=34
VERSION_CODE=${VERSION_CODE:-1}
VERSION_NAME=${VERSION_NAME:-1.0}
OUT_APK=${OUT_APK:-build/$APP.apk}
ABIS=${ABIS:-"arm64-v8a armeabi-v7a x86_64"}
RELEASE_MODE=${RELEASE_MODE:-0}
MAX_APK_BYTES=256000 # 250 KB
# Android system libraries libotp.so may link against; anything else fails the audit.
SYSTEM_LIBS="libandroid.so liblog.so libc.so libm.so libdl.so libcamera2ndk.so libmediandk.so libjnigraphics.so"

die() { echo "error: $*" >&2; exit 1; }
# shellcheck disable=SC2012 # SDK folder names are plain
newest() { ls -1 "$1" 2>/dev/null | sort -V | tail -n 1; }
unix_path() { if command -v cygpath >/dev/null 2>&1; then cygpath -u "$1"; else echo "$1"; fi; }
# A Python with a working zipfile module, for hosts without zip or unzip.
python_cmd() {
    local p
    for p in python3 python; do
        if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import zipfile' >/dev/null 2>&1; then
            echo "$p"
            return 0
        fi
    done
    return 1
}

if [ "${1:-}" = test ]; then
    shift
    mkdir -p build
    CC=${CC:-$(command -v cc || command -v gcc || command -v clang || echo cc)}
    "$CC" -std=c99 -O2 -Wall -Wextra -Werror -o build/test_otp test/test_otp.c src/otp.c
    "$CC" -std=c99 -O2 -Wall -Wextra -Werror -o build/test_qr test/test_qr.c -lm
    ./build/test_otp
    exec ./build/test_qr "$@" # with image files: decode those instead
fi

USER_HOME=$HOME
case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*)
        HOST=windows-x86_64 EXE=.exe
        # Git Bash and MSYS2 each have their own $HOME; the user profile is the same for both.
        USER_HOME=$(unix_path "${USERPROFILE:-$HOME}")
        DEFAULT_SDK="$(unix_path "${LOCALAPPDATA:-}")/Android/Sdk" ;;
    Darwin) HOST=darwin-x86_64 EXE='' DEFAULT_SDK="$HOME/Library/Android/sdk" ;;
    *) HOST=linux-x86_64 EXE='' DEFAULT_SDK="$HOME/Android/Sdk" ;;
esac

SDK=$(unix_path "${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$DEFAULT_SDK}}")
[ -d "$SDK" ] || die "no Android SDK at $SDK (set ANDROID_HOME)"
NDK=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-${ANDROID_NDK_LATEST_HOME:-}}}
if [ -n "$NDK" ]; then NDK=$(unix_path "$NDK"); else NDK="$SDK/ndk/$(newest "$SDK/ndk")"; fi
BT="$SDK/build-tools/${BUILD_TOOLS:-$(newest "$SDK/build-tools")}"
PLATFORM="$SDK/platforms/android-$TARGET_SDK/android.jar"
[ -f "$PLATFORM" ] || PLATFORM="$SDK/platforms/$(newest "$SDK/platforms")/android.jar"
LLVM="$NDK/toolchains/llvm/prebuilt/$HOST/bin"
if [ -n "${JAVA_HOME:-}" ]; then
    JAVA="$(unix_path "$JAVA_HOME")/bin/java" KEYTOOL="$(unix_path "$JAVA_HOME")/bin/keytool"
else
    JAVA=java KEYTOOL=keytool
fi
APKSIGNER=("$JAVA" -jar "$BT/lib/apksigner.jar")

[ -x "$BT/aapt2$EXE" ] || die "no aapt2 in $BT (install build-tools or set BUILD_TOOLS)"
[ -x "$LLVM/clang$EXE" ] || die "no NDK clang in $LLVM (install the NDK or set ANDROID_NDK_HOME)"

# Checks an APK before it is shipped:
#  1. it holds lib<app>.so for exactly the ABIs in $ABIS and no other code:
#     no classes*.dex or any other .dex (hasCode="false", no Java or Kotlin);
#  2. each library links only the Android system libraries in $SYSTEM_LIBS,
#     and keeps the hardening of the link flags: BIND_NOW, RELRO, 16 KB pages;
#  3. it asks for the CAMERA permission and nothing else, so no INTERNET;
#  4. it is under $MAX_APK_BYTES bytes.
audit() {
    local apk=$1 listing entries libs want abi lib dyn needed n perms other py size tmp=build/audit
    [ -f "$apk" ] || die "audit: no APK at $apk"
    echo "audit: $apk"
    listing=$("$BT/zipalign$EXE" -c -v 4 "$apk" | tr -d '\r') ||
        die "audit: $apk is not a valid zip aligned to 4 bytes"
    entries=$(echo "$listing" | sed -n 's/^ *[0-9][0-9]* \(.*\) (OK.*/\1/p')
    [ -n "$entries" ] || die "audit: could not list $apk"

    if echo "$entries" | grep -E '\.dex$'; then die "audit: $apk contains dex code"; fi
    libs=$(echo "$entries" | grep -E '^lib/' | sort | tr '\n' ' ')
    want=$(for abi in $ABIS; do echo "lib/$abi/lib$APP.so"; done | sort | tr '\n' ' ')
    [ "$libs" = "$want" ] || die "audit: native libraries are $libs, should be $want"
    echo "  no dex; native code: $libs"

    rm -rf "$tmp"
    mkdir -p "$tmp"
    # shellcheck disable=SC2086
    if command -v unzip >/dev/null 2>&1; then
        unzip -q -o "$apk" $libs -d "$tmp"
    elif py=$(python_cmd); then
        "$py" -c 'import sys, zipfile
zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2], sys.argv[3:])' "$apk" "$tmp" $libs
    else
        die "audit: need unzip or python3 to read the libraries out of $apk"
    fi
    for abi in $ABIS; do
        lib="$tmp/lib/$abi/lib$APP.so"
        dyn=$("$LLVM/llvm-readelf$EXE" -d "$lib" | tr -d '\r')
        needed=$(echo "$dyn" | sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p' | tr '\n' ' ')
        for n in $needed; do
            case " $SYSTEM_LIBS " in
                *" $n "*) ;;
                *) die "audit: lib/$abi/lib$APP.so links $n, which is not one of: $SYSTEM_LIBS" ;;
            esac
        done
        grep -q 'BIND_NOW' <<<"$dyn" || die "audit: lib/$abi/lib$APP.so is not linked with -z now"
        "$LLVM/llvm-readelf$EXE" -lW "$lib" | tr -d '\r' | awk '
            $1 == "GNU_RELRO" { relro = 1 }
            $1 == "LOAD" && $NF != "0x4000" { bad = 1 }
            END { exit !(relro && !bad) }' ||
            die "audit: lib/$abi/lib$APP.so lacks RELRO or 16 KB aligned segments"
        echo "  lib/$abi/lib$APP.so links: $needed"
    done
    rm -rf "$tmp"

    perms=$("$BT/aapt2$EXE" dump permissions "$apk" | tr -d '\r')
    other=$(echo "$perms" | grep -v '^package:' |
        grep -vx "uses-permission: name='android.permission.CAMERA'" || true)
    [ -z "$other" ] || die "audit: permissions other than CAMERA: $other"
    grep -qx "uses-permission: name='android.permission.CAMERA'" <<<"$perms" ||
        die "audit: no CAMERA permission"
    echo "  $(echo "$perms" | grep '^package:'), permissions: CAMERA only (no INTERNET)"

    size=$(($(wc -c <"$apk")))
    [ "$size" -lt "$MAX_APK_BYTES" ] || die "audit: $apk is $size bytes, the limit is $MAX_APK_BYTES"
    echo "  size: $size bytes (limit $MAX_APK_BYTES)"
    echo "audit passed"
}

if [ "${1:-}" = audit ]; then
    audit "${2:-$OUT_APK}"
    exit 0
fi

# Signing settings, checked before anything is built.
case $VERSION_CODE in '' | *[!0-9]* | 0) die "VERSION_CODE must be a positive integer" ;; esac
[ -n "$VERSION_NAME" ] || die "VERSION_NAME is empty"
if [ "$RELEASE_MODE" = 1 ]; then
    # In a release nothing falls back to a debug default, and no key is created:
    # a new key would make the update impossible to install over the old app.
    [ -n "${KEYSTORE:-}" ] || die "RELEASE_MODE=1: KEYSTORE is not set"
    KEYSTORE=$(unix_path "$KEYSTORE")
    [ -f "$KEYSTORE" ] || die "RELEASE_MODE=1: no keystore at $KEYSTORE (never created in release mode)"
    [ -s "$KEYSTORE" ] || die "RELEASE_MODE=1: $KEYSTORE is empty"
    [ -n "${KEY_ALIAS:-}" ] || die "RELEASE_MODE=1: KEY_ALIAS is empty"
    [ -n "${KEYSTORE_PASS:-}" ] || die "RELEASE_MODE=1: KEYSTORE_PASS is empty"
    KEY_PASS=${KEY_PASS-$KEYSTORE_PASS}
    [ -n "$KEY_PASS" ] || die "RELEASE_MODE=1: KEY_PASS is empty"
    [ "$KEY_ALIAS" != androiddebugkey ] || die "RELEASE_MODE=1: KEY_ALIAS is the debug key's alias"
    [ "$KEYSTORE_PASS" != android ] && [ "$KEY_PASS" != android ] ||
        die "RELEASE_MODE=1: the keystore uses the debug password"
    [ "${SECURE:-1}" = 1 ] || die "RELEASE_MODE=1: SECURE=0 is for testing only"
elif [ "$RELEASE_MODE" = 0 ]; then
    KEYSTORE=$(unix_path "${KEYSTORE:-$USER_HOME/.android/debug.keystore}")
    KEY_ALIAS=${KEY_ALIAS:-androiddebugkey}
    KEYSTORE_PASS=${KEYSTORE_PASS:-android}
    KEY_PASS=${KEY_PASS:-$KEYSTORE_PASS}
else
    die "RELEASE_MODE must be 0 or 1"
fi
export KEYSTORE_PASS KEY_PASS
[ -f "$PLATFORM" ] || die "no platform android.jar in $SDK/platforms"
[ -x "$BT/zipalign$EXE" ] && [ -f "$BT/lib/apksigner.jar" ] || die "no zipalign or apksigner in $BT"
"$JAVA" -version >/dev/null 2>&1 || die "no java (set JAVA_HOME)"

rm -rf build/apk build/*.apk build/res.zip
mkdir -p build/apk "$(dirname "$OUT_APK")"

# 1. Native code, one shared library per ABI.
CFLAGS="-std=gnu11 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden
        -ffunction-sections -fdata-sections -fstack-protector-strong -D_FORTIFY_SOURCE=2"
[ "${SECURE:-1}" = 0 ] && CFLAGS="$CFLAGS -DOTP_ALLOW_SCREENSHOTS"
LDFLAGS="-shared -Wl,--gc-sections -Wl,-z,relro -Wl,-z,now -Wl,-z,max-page-size=16384 -s"
for abi in $ABIS; do
    case $abi in
        arm64-v8a) triple=aarch64-linux-android ;;
        armeabi-v7a) triple=armv7a-linux-androideabi ;;
        x86_64) triple=x86_64-linux-android ;;
        x86) triple=i686-linux-android ;;
        *) die "unknown ABI $abi" ;;
    esac
    mkdir -p "build/apk/lib/$abi"
    # shellcheck disable=SC2086
    "$LLVM/clang$EXE" --target="$triple$MIN_SDK" $CFLAGS src/main.c src/otp.c src/qr.c src/sys.c src/text.c src/camera.c \
        -o "build/apk/lib/$abi/lib$APP.so" $LDFLAGS -landroid -llog -lm -ljnigraphics -lcamera2ndk -lmediandk
    echo "built lib/$abi/lib$APP.so ($(wc -c <"build/apk/lib/$abi/lib$APP.so") bytes)"
done

# 2. Manifest and resources.
"$BT/aapt2$EXE" compile --dir res -o build/res.zip
"$BT/aapt2$EXE" link -o build/unsigned.apk -I "$PLATFORM" --manifest AndroidManifest.xml \
    --min-sdk-version $MIN_SDK --target-sdk-version $TARGET_SDK \
    --version-code "$VERSION_CODE" --version-name "$VERSION_NAME" build/res.zip

# 3. Native libraries into the zip (compressed: the manifest has
#    extractNativeLibs="true"), with a fixed date so the same libraries make
#    the same zip, then align. build-tools 35+ dropped aapt, so zip comes first.
(
    cd build/apk
    export TZ=UTC
    touch -t 200801010000 lib/*/lib$APP.so
    if command -v zip >/dev/null 2>&1; then
        zip -q -X -D -9 ../unsigned.apk lib/*/lib$APP.so
    elif py=$(python_cmd); then
        "$py" -c 'import sys, zipfile
with zipfile.ZipFile(sys.argv[1], "a", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for f in sys.argv[2:]:
        z.write(f)' ../unsigned.apk lib/*/lib$APP.so
    elif [ -x "$BT/aapt$EXE" ]; then
        "$BT/aapt$EXE" add ../unsigned.apk lib/*/lib$APP.so >/dev/null
    else
        die "need zip, python3 or the aapt of build-tools 34 or older to add the native libraries"
    fi
)
"$BT/zipalign$EXE" -f 4 build/unsigned.apk build/aligned.apk

# 4. Sign with schemes v1 to v3. At minSdk 24 verify checks only v2/v3 and prints v1 as false.
if [ ! -f "$KEYSTORE" ]; then # only in debug mode: release mode checked it exists
    mkdir -p "$(dirname "$KEYSTORE")"
    if ! out=$("$KEYTOOL" -genkeypair -keystore "$KEYSTORE" -storepass:env KEYSTORE_PASS \
        -keypass:env KEY_PASS -alias "$KEY_ALIAS" -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" 2>&1); then
        echo "$out" >&2
        die "keytool could not create $KEYSTORE"
    fi
    echo "created debug signing key $KEYSTORE (back it up)"
fi
"${APKSIGNER[@]}" sign --ks "$KEYSTORE" --ks-key-alias "$KEY_ALIAS" \
    --ks-pass env:KEYSTORE_PASS --key-pass env:KEY_PASS --out "$OUT_APK" build/aligned.apk
rm -f build/unsigned.apk build/aligned.apk "$OUT_APK.idsig"
certs=$("${APKSIGNER[@]}" verify --verbose --print-certs "$OUT_APK" | tr -d '\r')
echo "$certs" | grep -E '^Verified using|^Number of signers|^Signer #1 certificate (DN|SHA-256)'
if [ -n "${EXPECT_CERT_SHA256:-}" ]; then
    got=$(echo "$certs" | sed -n 's/^Signer #1 certificate SHA-256 digest: //p')
    want=$(echo "$EXPECT_CERT_SHA256" | tr -d ': ' | tr 'A-F' 'a-f')
    [ "$got" = "$want" ] || { rm -f "$OUT_APK"; die "signed by certificate $got, expected $want: wrong key?"; }
    echo "signing certificate matches EXPECT_CERT_SHA256"
fi
echo "done: $OUT_APK ($(wc -c <"$OUT_APK") bytes)"

audit "$OUT_APK"

if [ "${1:-}" = install ]; then
    "$SDK/platform-tools/adb$EXE" install -r "$OUT_APK"
fi
