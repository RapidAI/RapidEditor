#!/usr/bin/env python3
"""Assert that release artifacts contain OCR assets at the paths the runtime reads.

The earlier preflight only checked that the model/library files exist in the
source tree. v1.3.14 shipped macOS/Linux packages that *contained* all OCR
files but placed them in <exe_dir>/ocr/ instead of <exe_dir>/models/ocr/, so
OCR silently degraded at runtime while CI stayed green. This script inspects
the built artifacts themselves and fails on a wrong directory layout.

Usage:
    python3 scripts/verify_release_payload.py dist/
    python3 scripts/verify_release_payload.py dist/ --installed /path/to/installed

macOS .pkg is a xar whose Payload is gzip + old-ASCII cpio. Linux AppImage is
an ELF with an embedded squashfs (zstd metadata). No macOS/Linux host is
required. Requires the `zstandard` Python package for AppImage inspection.
"""
import argparse
import gzip
import lzma
import os
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zlib

MODELS = ["PP-OCRv6_det_small.onnx", "PP-OCRv6_rec_small.onnx",
          "PP-OCRv6_dict.txt"]
MAC_ROOT = "Applications/RapidEditor.app/Contents/MacOS"
MAC_TARGETS = [MAC_ROOT + "/librapidocrlite.5.0.0.dylib"] + [
    MAC_ROOT + "/models/ocr/" + m for m in MODELS]
LINUX_TARGETS = ["librapidocrlite.so.5.0.0"] + MODELS
WIN_TARGETS = ["RapidEditor.exe", "rapidocrlite.dll"] + [
    "models/ocr/" + m for m in MODELS]


def fail(msg):
    """Emit an Actions annotation as well as plain stderr output."""
    print(f"::error::{msg}", file=sys.stderr)
    print(f"  MISS {msg}")


def pkg_payload_strings(path):
    """Return printable strings from a macOS pkg's Payload."""
    with open(path, "rb") as f:
        blob = f.read()
    if blob[:4] != b"xar!":
        raise ValueError(f"{path}: not a xar archive")
    hdr_size = struct.unpack_from(">H", blob, 4)[0]
    toc_len = struct.unpack_from(">Q", blob, 8)[0]
    toc_raw_len = struct.unpack_from(">Q", blob, 16)[0]
    toc = blob[hdr_size:hdr_size + toc_len]
    if toc_len != toc_raw_len:
        toc = zlib.decompress(toc)
    payload = None
    data_start = hdr_size + toc_len
    for node in ET.fromstring(toc).iter("file"):
        if node.findtext("name") != "Payload":
            continue
        d = node.find("data")
        off = int(d.findtext("offset"))
        size = int(d.findtext("size"))
        payload = blob[data_start + off:data_start + off + size]
        break
    if payload is None:
        raise ValueError(f"{path}: no Payload entry in xar TOC")
    try:
        payload = gzip.decompress(payload)
    except (gzip.BadGzipFile, zlib.error):
        payload = zlib.decompress(payload, 31)
    # pkgbuild's old-ASCII cpio header layout varies by macOS release, but
    # entry names are always plain ASCII; scanning them is enough here.
    return [s.decode("ascii", "replace")
            for s in re.findall(rb"[ -~]{4,}", payload)]


def squashfs_metadata(path):
    """Return decompressed squashfs directory-metadata bytes from an AppImage."""
    try:
        import zstandard
    except ImportError as exc:
        raise RuntimeError(
            "zstandard is required to inspect AppImages: pip install zstandard"
        ) from exc

    with open(path, "rb") as f:
        blob = f.read()
    sb = None
    for m in re.finditer(b"hsqs", blob):
        cand = m.start()
        if cand + 96 > len(blob):
            continue
        comp = struct.unpack_from("<H", blob, cand + 20)[0]
        block_log = struct.unpack_from("<H", blob, cand + 22)[0]
        major = struct.unpack_from("<H", blob, cand + 28)[0]
        if 12 <= block_log <= 24 and major == 4:
            sb = cand
            break
    if sb is None:
        raise ValueError(f"{path}: squashfs superblock not found")
    bytes_used = struct.unpack_from("<Q", blob, sb + 40)[0]
    dir_start = struct.unpack_from("<Q", blob, sb + 72)[0]
    if not (0 < dir_start < bytes_used <= len(blob)):
        raise ValueError(f"{path}: bad squashfs offsets")

    zstd = zstandard.ZstdDecompressor()

    def dec(chunk):
        # appimagetool writes raw zstd frames but does not always set the
        # 0x8000 "compressed" flag, so try zstd before the other codecs.
        for attempt in (zstd.decompress,
                        lambda c: zlib.decompress(c, 31),
                        lambda c: lzma.decompress(c, format=lzma.FORMAT_XZ)):
            try:
                return attempt(chunk)
            except Exception:
                pass
        raise ValueError("cannot decompress metadata block")

    out = bytearray()
    pos = sb + dir_start
    end = min(sb + bytes_used, len(blob))
    while pos + 2 <= end:
        hdr = struct.unpack_from("<H", blob, pos)[0]
        size = hdr & 0x7fff
        if size == 0 or pos + 2 + size > len(blob):
            break
        chunk = blob[pos + 2:pos + 2 + size]
        pos += 2 + size
        try:
            out += dec(chunk)
        except Exception:
            # The directory table ends before other metadata tables; those
            # blocks are not zstd and are not relevant to path checks.
            break
    return bytes(out)


def has_entry(names, target):
    return any(n == target or n.endswith("/" + target) or target in n
               for n in names)


def check_pkg(path):
    print(f"\n== {os.path.basename(path)} ==")
    names = pkg_payload_strings(path)
    ok = True
    for t in MAC_TARGETS:
        if has_entry(names, t):
            print(f"  OK   {t}")
        else:
            fail(t)
            ok = False
    return ok


def check_appimage(path, arch):
    print(f"\n== {os.path.basename(path)} ==")
    raw = squashfs_metadata(path)
    names = [s.decode("ascii", "replace")
             for s in re.findall(rb"[ -~]{4,}", raw)]
    ok = True
    for t in LINUX_TARGETS:
        if has_entry(names, t):
            print(f"  OK   {t}")
        else:
            fail(t)
            ok = False
    # File names alone are not enough: v1.3.14 had <exe>/ocr/ instead of
    # <exe>/models/ocr/. Require the "models" parent-directory entry too.
    has_models = any(n.startswith("models") and len(n) <= 10 for n in names)
    if has_models:
        print("  OK   models/ parent directory")
    else:
        fail(f"{arch}: models/ parent directory")
        ok = False
    return ok


def check_installed(root):
    print(f"\n== installed tree: {root} ==")
    ok = True
    for t in WIN_TARGETS:
        p = os.path.join(root, *t.split("/"))
        if os.path.isfile(p):
            print(f"  OK   {t}")
        else:
            fail(f"installed: {t}")
            ok = False
    return ok


def one(paths, pattern, label, required=True):
    matches = [p for p in paths if re.search(pattern, os.path.basename(p))]
    if len(matches) == 1:
        return matches[0]
    # With --installed, the dist directory may legitimately contain no
    # macOS/Linux artifacts at all (e.g. the Windows build job verifying its
    # own installer). Do not emit an error annotation for an absent artifact
    # in that case; ambiguity (>1) is still an error.
    if len(matches) > 1 or required:
        fail(f"expected exactly one {label} artifact, found {len(matches)}")
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("dist", help="directory containing release artifacts")
    ap.add_argument("--installed", help="optional installed Windows tree to check")
    args = ap.parse_args()

    if not os.path.isdir(args.dist):
        print(f"::error::not a directory: {args.dist}", file=sys.stderr)
        return 2
    paths = [os.path.join(args.dist, f) for f in os.listdir(args.dist)]
    results = []
    # An installed-tree check may run in a job that produced no pkg/AppImage;
    # missing artifacts are then optional instead of a false ::error::.
    artifacts_required = not args.installed

    pkg = one(paths, r"macos.*\.pkg$", "macOS pkg", required=artifacts_required)
    if pkg:
        try:
            results.append(check_pkg(pkg))
        except Exception as exc:
            fail(f"macOS pkg inspection: {exc}")
            results.append(False)

    for arch in ("x86_64", "aarch64"):
        ap_img = one(paths, rf"linux.*{arch}.*\.AppImage$",
                     f"Linux {arch} AppImage", required=artifacts_required)
        if ap_img:
            try:
                results.append(check_appimage(ap_img, arch))
            except Exception as exc:
                fail(f"Linux {arch} AppImage inspection: {exc}")
                results.append(False)

    if args.installed:
        results.append(check_installed(args.installed))

    if not results:
        print("::error::no release artifacts to verify", file=sys.stderr)
        return 2
    print("\n=== RESULT ===")
    if all(results):
        print("ALL OCR PAYLOADS AT EXPECTED PATHS")
        return 0
    print("OCR PAYLOAD VERIFICATION FAILED")
    return 1


if __name__ == "__main__":
    sys.exit(main())
