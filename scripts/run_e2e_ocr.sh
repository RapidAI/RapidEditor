#!/usr/bin/env bash
# One-shot OCR E2E runner for macOS / Linux (no mock server, no pandoc).
#
# Builds scripts/e2e_ocr.c + src/np_ocr.c with the native compiler and runs
# the real platform library (vendor/rapidocrlite/<platform>/) against the
# bundled PP-OCRv6 models and tests/golden/ocr_e2e.rgba. This closes the gap
# where macOS/Linux packages passed static payload checks but the runtime
# dlopen path was never exercised on those platforms.
#
# Exit 0 also when the vendor library or fixture is absent (harness SKIPs),
# matching the Windows run_e2e.ps1 -OnlyOcr behaviour.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cc="${CC:-cc}"
out="${TMPDIR:-/tmp}/rapideditor-e2e-ocr"
mkdir -p "$out"

# gnu99 (not strict c99) so POSIX declarations such as lstat/getcwd/readlink
# stay visible on glibc. The harness itself is plain C99-compatible code.
cflags=(-std=gnu99 -O2 -Wall -Wextra -I "$repo/src" \
        -I "$repo/vendor/rapidocrlite/include")
# macOS ships bash 3.2, where `"${empty_array[@]}"` under `set -u` aborts
# with "unbound variable". Pass the platform linker flags as function args
# instead of expanding an array that is empty on Darwin.
build_harness() {
  "$cc" "${cflags[@]}" -o "$out/e2e_ocr" \
    "$repo/scripts/e2e_ocr.c" "$repo/src/np_ocr.c" "$@"
}

echo "== build e2e_ocr ($(uname -s)) =="
case "$(uname -s)" in
  Linux)  build_harness -ldl -lm -lpthread ;;
  Darwin) build_harness ;;  # dlopen/dlsym live in libSystem
  *)      echo "unsupported platform for OCR E2E: $(uname -s)" >&2; exit 1 ;;
esac

echo "== e2e_ocr (real RapidOCRLite engine + PP-OCRv6) =="
cd "$repo"   # harness locates vendor/ + models/ from the repo root
"$out/e2e_ocr"
