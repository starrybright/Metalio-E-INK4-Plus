#!/usr/bin/env python3
"""Pre-build glyph audit: fail if any UI string character is missing
from the zh-TW fontpack (would render as a missing-glyph box on device).

Usage:
    python3 tools/checks/glyph_audit.py [--repo PATH] [--fontpack PATH]

Scans C/C++ string literals under main/assets, main/ui and
main/business, and checks every non-ASCII character against the EFNT
fontpack index (key = codepoint<<32 | size<<16 | bpp).

Exit code 1 when a character is absent at every size (definite box).
Symbols present at some sizes but missing 25@2 or 30@2 are reported
as warnings only (some are legitimately used at a single size, e.g.
emoji at 30@2). Private Use Area codepoints (Font Awesome icons use
their own font) and U+FEFF (BOM) are ignored.

Run this after rebuilding the fontpack (tools/fontpack/
build_zh_tw_fontpack.sh) and before building firmware, so new UI
strings cannot introduce missing glyphs unnoticed. Background: the
2.0.89.2 Drive multi-select mark "✓" (U+2713) shipped without this
check and rendered as a small box on device (fixed by using "√").
"""
import argparse
import re
import struct
import sys
import unicodedata
from collections import defaultdict
from pathlib import Path

STR = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


def unescape(s: str) -> str:
    try:
        return bytes(s, "utf-8").decode("unicode_escape").encode("latin1").decode("utf-8")
    except Exception:
        return s


def load_fontpack(path: Path):
    data = path.read_bytes()
    magic, _ver, _flags, total, ioff, _doff, _res = struct.unpack_from("<4sHHIQQI", data, 0)
    if magic != b"EFNT":
        raise SystemExit(f"not an EFNT fontpack: {path}")
    sizes_by_cp = defaultdict(set)
    for i in range(total):
        key, _off, _sz, _r = struct.unpack_from("<QIHH", data, ioff + i * 16)
        sizes_by_cp[key >> 32].add(((key >> 16) & 0xFFFF, key & 0xFFFF))
    return total, sizes_by_cp


def is_cjk(ch: str) -> bool:
    o = ord(ch)
    return (
        0x4E00 <= o <= 0x9FFF
        or 0x3400 <= o <= 0x4DBF
        or 0x3100 <= o <= 0x31BF
        or 0xF900 <= o <= 0xFAFF
    )


def ignored(ch: str) -> bool:
    o = ord(ch)
    return o == 0xFEFF or 0xE000 <= o <= 0xF8FF  # BOM; Font Awesome PUA


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[2])
    ap.add_argument("--fontpack", type=Path, default=None)
    args = ap.parse_args()
    repo = args.repo
    fp = args.fontpack or repo / "main/assets/fonts/font.fontpack"

    total, sizes_by_cp = load_fontpack(fp)
    print(f"fontpack: {fp} ({total} glyphs, {len(sizes_by_cp)} codepoints)")

    char_files = defaultdict(set)
    files = []
    for d in (repo / "main/assets", repo / "main/ui", repo / "main/business"):
        if d.is_dir():
            files += list(d.rglob("*.cc")) + list(d.rglob("*.h"))
    for f in files:
        text = f.read_text(encoding="utf-8", errors="ignore")
        for m in STR.finditer(text):
            for ch in unescape(m.group(1)):
                if ord(ch) >= 0x80 and not ignored(ch):
                    char_files[ch].add(str(f.relative_to(repo)))
    print(f"scanned {len(files)} files, {len(char_files)} distinct non-ASCII chars in string literals")

    missing, partial = [], []
    for ch, fs in sorted(char_files.items(), key=lambda kv: ord(kv[0])):
        cov = sizes_by_cp.get(ord(ch), set())
        if not cov:
            missing.append((ch, fs))
        elif not is_cjk(ch) and ((25, 2) not in cov or (30, 2) not in cov):
            partial.append((ch, cov, fs))

    if partial:
        print("\nWARNING: symbols with partial coverage (missing 25@2 or 30@2):")
        for ch, cov, fs in partial:
            print(f"  U+{ord(ch):04X} {ch!r} {unicodedata.name(ch, '?')} has={sorted(cov)} in: {sorted(fs)[:3]}")

    if missing:
        print("\nFAIL: characters missing at every size (would render as a box):")
        for ch, fs in missing:
            print(f"  U+{ord(ch):04X} {ch!r} {unicodedata.name(ch, '?')} in: {sorted(fs)[:4]}")
        print("\nFix: replace the character with one the fontpack has, or add it to a")
        print("tools/fontpack/charset_*.txt and rebuild the fontpack (USB flash).")
        return 1

    print("\nPASS: every UI string character is present in the fontpack.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
