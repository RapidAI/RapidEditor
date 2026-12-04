#!/usr/bin/env bash
# Build a RapidEditor .pkg for macOS.
#
#   packaging/macos/build_pkg.sh [version] [universal|auto|x86_64|arm64]
#
# "universal" (the default) builds one binary containing both x86_64 and arm64
# slices, so a single .pkg installs correctly on Intel and Apple Silicon Macs.
# "auto" builds just the host architecture (auto-detected by scripts/arch.sh).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
# shellcheck source=../../scripts/arch.sh
source "$ROOT/scripts/arch.sh"

VERSION="${1:-1.0.0}"
MODE="${2:-universal}"

if [ "$(uname -s)" != "Darwin" ]; then
    echo "ERROR: .pkg can only be built on macOS (use GitHub Actions macos-* runners)." >&2
    exit 1
fi

case "$MODE" in
    universal) OARCH="x86_64;arm64"; TAG="universal" ;;
    auto)       OARCH="$(re_macos_arch)"; TAG="$(re_short)" ;;
    x86_64)     OARCH="x86_64"; TAG="x64" ;;
    arm64)      OARCH="arm64";  TAG="arm64" ;;
    *) echo "ERROR: unknown mode '$MODE' (use universal|auto|x86_64|arm64)" >&2; exit 2 ;;
esac

BUILD="$ROOT/build-macos-$TAG"
# Minimum OS is macOS 15 (Sequoia). Passed explicitly rather than relying on
# the runner's SDK default so the .pkg's compatibility is deterministic.
: "${MACOS_DEPLOYMENT_TARGET:=15.0}"
export MACOSX_DEPLOYMENT_TARGET="$MACOS_DEPLOYMENT_TARGET"
echo "==> Building RapidEditor ($OARCH), macOS >= $MACOS_DEPLOYMENT_TARGET ..."
cmake -S "$ROOT" -B "$BUILD" -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_OSX_ARCHITECTURES="$OARCH" \
      -DCMAKE_OSX_DEPLOYMENT_TARGET="$MACOS_DEPLOYMENT_TARGET"
cmake --build "$BUILD" --parallel

EXE="$BUILD/RapidEditor"
[ -f "$EXE" ] || { echo "ERROR: $EXE not found" >&2; exit 1; }
echo "==> Binary architectures: $(lipo -archs "$EXE" 2>/dev/null || echo unknown)"

STAGE="$(mktemp -d)/root"
APP="$STAGE/Applications/RapidEditor.app/Contents"
SERVICES="$STAGE/Library/Services"
mkdir -p "$APP/MacOS" "$APP/Resources" "$SERVICES" "$ROOT/dist"

cp "$EXE" "$APP/MacOS/RapidEditor"
chmod 755 "$APP/MacOS/RapidEditor"

# D1 local OCR (optional): bundle the C-ABI engine next to the executable and
# the PP-OCRv6 models under Contents/MacOS/models/ocr (next to the executable,
# matching np_ocr_open_bundled's search layout). No rpath hacks needed. For a
# universal pkg, lipo the two single-arch dylibs into one fat library.
OCR_LIB=""
case "$MODE" in
    universal)
        X86="$ROOT/vendor/rapidocrlite/macos_x86_64/librapidocrlite.5.0.0.dylib"
        ARM="$ROOT/vendor/rapidocrlite/macos_arm64/librapidocrlite.5.0.0.dylib"
        if [ -f "$X86" ] && [ -f "$ARM" ]; then
            lipo -create "$X86" "$ARM" -o "$APP/MacOS/librapidocrlite.5.0.0.dylib"
            OCR_LIB="$APP/MacOS/librapidocrlite.5.0.0.dylib"
        fi
        ;;
    arm64|auto)
        SRC="$ROOT/vendor/rapidocrlite/macos_arm64/librapidocrlite.5.0.0.dylib"
        [ -f "$SRC" ] && { cp "$SRC" "$APP/MacOS/"; OCR_LIB="$APP/MacOS/librapidocrlite.5.0.0.dylib"; }
        ;;
    x86_64)
        SRC="$ROOT/vendor/rapidocrlite/macos_x86_64/librapidocrlite.5.0.0.dylib"
        [ -f "$SRC" ] && { cp "$SRC" "$APP/MacOS/"; OCR_LIB="$APP/MacOS/librapidocrlite.5.0.0.dylib"; }
        ;;
esac
if [ -n "$OCR_LIB" ] && [ -d "$ROOT/models/ocr" ]; then
    # Copy the parent "models" directory. cp -R models/ocr <dest>/ yields
    # <dest>/ocr, but np_ocr_open_bundled searches <exe_dir>/models/ocr.
    cp -R "$ROOT/models" "$APP/MacOS/"
    MODEL_DIR="$APP/MacOS/models/ocr"
    for model in PP-OCRv6_det_small.onnx PP-OCRv6_rec_small.onnx PP-OCRv6_dict.txt; do
        [ -f "$MODEL_DIR/$model" ] || {
            echo "ERROR: bundled model missing: $MODEL_DIR/$model" >&2
            exit 1
        }
    done
    echo "==> Bundled local OCR: $(lipo -archs "$OCR_LIB" 2>/dev/null || echo unknown) dylib + models/ocr"
else
    echo "==> Local OCR runtime not bundled (optional; np_ocr degrades gracefully)."
fi

cp "$ROOT/assets/rapideditor.icns" "$APP/Resources/rapideditor.icns"
sed "s/__VERSION__/$VERSION/g" "$HERE/Info.plist.in" > "$APP/Info.plist"
/usr/bin/plutil -lint "$APP/Info.plist" >/dev/null

echo "==> Creating Finder Quick Action (right-click menu) ..."
python3 "$HERE/make_quick_action.py" \
        "$SERVICES/Open with RapidEditor.workflow" "$VERSION"
/usr/bin/plutil -lint "$SERVICES/Open with RapidEditor.workflow/Contents/document.wflow" >/dev/null

# Git on Windows does not preserve the executable bit reliably; pkgbuild needs
# postinstall to be executable, so enforce it here as well as in the repo.
chmod 755 "$HERE/scripts/postinstall" "$HERE/scripts/enable_service.py"

OUT="$ROOT/dist/RapidEditor-$VERSION-macos-$TAG.pkg"
echo "==> Packaging $OUT ..."
pkgbuild --root "$STAGE" \
         --identifier "com.rapidaire.rapideditor" \
         --version "$VERSION" \
         --install-location "/" \
         --scripts "$HERE/scripts" \
         "$OUT"

echo "Done: $OUT"
