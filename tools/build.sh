#!/bin/sh
# One-shot Android APK build for Shadow of the Tomb Raider (arm64-v8a):
#   tools/build.sh --clean                                 -> out/ShadowOfTheTombRaider-Android-AOT-<ver>.apk
#     (clean APK, zero game files; on-device precompiled AOT only, no JIT
#      during gameplay. --lazy is a deprecated alias for --clean.)
#   tools/build.sh --aot <game dir | ZIP | SOTTR.exe> [opts] -> same APK name
#     (legacy offline bundle; runtime ignores bundled bundles, see jit/src/cache.rs)
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

MODE="clean"
GAME=""
EXTRA_AOT_ARGS=""
while [ $# -gt 0 ]; do
  case "$1" in
    --clean|--lazy)
      MODE="clean"; shift ;;
    --aot)
      MODE="aot"; GAME=${2:?--aot requires a path to your SOTTR folder, ZIP, or SOTTR.exe}; shift 2 ;;
    --caps|--tso|--limit|--jobs)
      EXTRA_AOT_ARGS="$EXTRA_AOT_ARGS $1 ${2:?$1 requires a value}"; shift 2 ;;
    *)
      if [ -z "$GAME" ]; then
        MODE="aot"; GAME="$1"; shift
      else
        echo "unknown argument: $1" >&2; exit 2
      fi ;;
  esac
done

SDK=${ANDROID_SDK:-/sdk}
[ -d "$SDK/ndk/27.3.13750724" ] || { echo "ANDROID_SDK ($SDK) has no ndk/27.3.13750724"; exit 1; }
NDK="$SDK/ndk/27.3.13750724"
BT="$SDK/build-tools/35.0.0"
NM="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm"
READELF="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
JOBS=${JOBS:-$(nproc)}

AOT_ASSETS="$ROOT/android/app/src/main/assets/aot"
STAGE="$ROOT/work/aot-stage"
cleanup() { rm -rf "$AOT_ASSETS" "$STAGE"; }
trap cleanup EXIT
rm -rf "$AOT_ASSETS" "$STAGE"

# CI/local caches live under the repo so actions/cache can restore/save them
# (the build runs in Docker with the repo mounted at /w). Saved even on
# failure by the workflow, so a failed build resumes where it stopped.
export CCACHE_DIR="${CCACHE_DIR:-$ROOT/.ci-cache/ccache}"
export GRADLE_USER_HOME="${GRADLE_USER_HOME:-$ROOT/.ci-cache/gradle}"
export CARGO_INCREMENTAL="${CARGO_INCREMENTAL:-1}"
mkdir -p "$CCACHE_DIR" "$GRADLE_USER_HOME"
if command -v ccache >/dev/null 2>&1; then
  ccache --set-config=max_size=2G >/dev/null 2>&1 || true
  ccache --set-config=compression=true >/dev/null 2>&1 || true
  ccache --set-config=base_dir="$ROOT" >/dev/null 2>&1 || true
fi

echo "== 1/7 third-party sources"
sh tools/fetch_deps.sh

echo "== 2/7 build clean-room Cranelift ARM64 AOT compiler (libsottrjit.a, legacy internal name)"
export CARGO_HOME="${CARGO_HOME:-$ROOT/work/cargo}"
export CC_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang"
export AR_aarch64_linux_android="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-ar"
export CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$CC_aarch64_linux_android"
# Always invoke cargo: with a restored jit/target it is a fast no-op when
# nothing changed and recompiles only changed crates/files otherwise.
# (The old skip-if-.a-exists check would silently ship a stale JIT when a
# restored cache predated a Rust source change.)
# Host synthetic tests, RELEASE profile on purpose: dev defaults to
# panic=unwind, so only --release proves aot-compile-v3 per-target
# catch_unwind works with the shipped profile.
(cd jit && cargo test --release --lib)
(cd jit && cargo build --release --target aarch64-linux-android --lib)

if [ "$MODE" = "aot" ]; then
  echo "== 2b/7 precompile SOTTR.exe -> aarch64-linux-android AOT bundle ($JOBS threads)"
  mkdir -p "$AOT_ASSETS" "$STAGE"
  EXE_PATH=$(python3 - "$GAME" "$STAGE" <<'PYEOF'
import os, shutil, sys, zipfile
src, stage = sys.argv[1], sys.argv[2]
if os.path.isdir(src):
    for root, _, files in os.walk(src):
        if os.path.relpath(root, src).count(os.sep) > 2:
            continue
        for f in files:
            if f.lower() == "sekiro.exe":
                print(os.path.join(root, f))
                sys.exit(0)
    sys.exit(f"SOTTR.exe not found in {src}")
elif os.path.isfile(src) and zipfile.is_zipfile(src):
    with zipfile.ZipFile(src) as z:
        for m in z.infolist():
            if os.path.basename(m.filename.replace("\\", "/")).lower() == "sekiro.exe":
                out = os.path.join(stage, "sekiro.exe")
                with z.open(m) as i, open(out, "wb") as o:
                    shutil.copyfileobj(i, o)
                print(out)
                sys.exit(0)
    sys.exit(f"SOTTR.exe not found inside ZIP {src}")
elif os.path.isfile(src):
    print(src)
else:
    sys.exit(f"{src}: expected a game folder, ZIP archive, or SOTTR.exe")
PYEOF
  )
  (cd jit && cargo build --release --bin aot_compile)
  # shellcheck disable=SC2086
  ./jit/target/release/aot_compile "$EXE_PATH" "$AOT_ASSETS" --jobs "$JOBS" $EXTRA_AOT_ARGS
  ls -lh "$AOT_ASSETS"
fi

echo "== 3/7 build DXVK 2.7.1 (Meson, Android WSI, dxvk-only-v2; the only Android backend)"
sh tools/build_dxvk_android.sh third_party/dxvk-2.7.1 "$NDK"


echo "== 4/7 compile native Android libraries (arm64-v8a, 16-KiB aligned)"
W64_LAZY_JIT=1 sh tools/build_android_so.sh

echo "== 5/7 verify clean-room ELF invariants (0 lifted symbols, 16-KiB PT_LOAD)"
# The one game library (dxvk-only-v2).
for LIB in libmain.so; do
  test -f "android/app/src/main/jniLibs/arm64-v8a/$LIB"
  LIFTED=$("$NM" -D "android/app/src/main/jniLibs/arm64-v8a/$LIB" 2>/dev/null | grep -cE " sub_14[0-9a-f]{6}" || true)
  [ "$LIFTED" = "0" ] || { echo "ERROR: lifted symbols found in $LIB ($LIFTED)"; exit 1; }
  "$READELF" -lW "android/app/src/main/jniLibs/arm64-v8a/$LIB" | grep LOAD
done
echo "Clean-room ELF check PASS (0 lifted symbols in libmain.so)"

echo "== 6/7 generate procedural launcher icons"
if [ ! -f android/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png ] || [ ! -f docs/icon_512.png ] || [ -n "$FORCE" ]; then
  python3 tools/make_icon.py android/app/src/main/res
fi

echo "== 7/7 build, 16-KiB zipalign & v2+v3 sign APK (no v4 .idsig)"
if [ -z "$SOTTR_KEYSTORE" ]; then
  KS="$ROOT/work/release.keystore"
  mkdir -p "$ROOT/work"
  if [ ! -f "$KS" ]; then
    keytool -genkeypair -v -keystore "$KS" -storepass android -keypass android \
      -alias sottrrecomp -keyalg RSA -keysize 2048 -validity 10000 \
      -dname "CN=SOTTRRecompAndroid, O=LocalBuild" >/dev/null 2>&1
  fi
  export SOTTR_KEYSTORE="$KS" SOTTR_KEYSTORE_PASSWORD=android SOTTR_KEY_ALIAS=sottrrecomp SOTTR_KEY_PASSWORD=android
fi
echo "sdk.dir=$SDK" > android/local.properties
(cd android && sh ./gradlew -q --no-daemon assembleRelease)
VER=$(grep -o 'versionName = "[^"]*"' android/app/build.gradle.kts | cut -d'"' -f2)
mkdir -p out
RAW="android/app/build/outputs/apk/release/app-release.apk"
ALIGNED="$ROOT/work/sottr-aligned.apk"
OUT="out/ShadowOfTheTombRaider-Android-AOT-$VER.apk"
"$BT/zipalign" -f -P 16 4 "$RAW" "$ALIGNED"
"$BT/apksigner" sign --ks "$SOTTR_KEYSTORE" --ks-pass "pass:$SOTTR_KEYSTORE_PASSWORD" \
  --ks-key-alias "$SOTTR_KEY_ALIAS" --key-pass "pass:$SOTTR_KEY_PASSWORD" \
  --v2-signing-enabled true --v3-signing-enabled true --v4-signing-enabled false \
  --out "$OUT" "$ALIGNED"
rm -f "$OUT.idsig" "$ALIGNED"
"$BT/zipalign" -c -P 16 4 "$OUT"
"$BT/apksigner" verify --verbose --print-certs "$OUT" | grep -E "Verifies|Verified using|certificate SHA-256 digest"
(cd out && sha256sum "$(basename "$OUT")" > SHA256SUMS.txt)
ls -lh "$OUT"
cat out/SHA256SUMS.txt
command -v ccache >/dev/null 2>&1 && ccache -s || true
echo "done."
