#!/usr/bin/env python3
"""Merge missing glyphs from a character list into a fontpack.

Generalizes merge_tw_glyphs_into_fontpack.py: the source font for each
size/bpp variant comes from --variant-map instead of hardcoded MiSans
filenames. Only glyphs missing from the base pack are rendered and
appended; existing glyphs are never touched. Used to fill Traditional
Chinese UI/dictionary glyphs and Latin fallback glyphs into the zh-TW
fontpack variants.
"""

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "epdfont"))
from build_fontpack import GLYPH_META_SIZE, GlyphItem, make_key, parse_variant_map, render_glyph, write_fontpack  # noqa: E402


def load_items(path: Path):
    data = path.read_bytes()
    magic, ver, _flags, total, index_off, _data_off, _res = struct.unpack_from("<4sHHIQQI", data, 0)
    if magic != b"EFNT" or ver != 1:
        raise ValueError(f"not an EFNT v1 fontpack: {path}")
    items = []
    for i in range(total):
        key, doff, dsize, _ = struct.unpack_from("<QIHH", data, index_off + i * 16)
        cp, size, bpp = key >> 32, (key >> 16) & 0xFFFF, key & 0xFFFF
        w, h, ox, oy, adv = struct.unpack_from("<HHhhH", data, doff)
        items.append(GlyphItem(cp, size, bpp, w, h, ox, oy, adv, data[doff + GLYPH_META_SIZE:doff + dsize]))
    return items


def load_chars(path: Path):
    chars = set()
    for line in path.read_text(encoding="utf-8").splitlines():
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        if s.startswith("U+") and len(s) <= 8:
            chars.add(chr(int(s[2:], 16)))
            continue
        for ch in s:
            if not ch.isspace():
                chars.add(ch)
    return sorted(chars)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--chars-file", type=Path, required=True, help="UTF-8 file listing required characters")
    parser.add_argument("--variant-map", required=True,
                        help="Comma-separated size:bpp=/path/to/font entries, e.g. 25:2=a.ttf,30:4=b.ttf")
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--max-size", type=int, default=5242880, help="font_data partition size limit")
    parser.add_argument("--allow-missing", action="store_true",
                        help="Skip characters the variant font cannot render (filled by a later fallback merge)")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()

    import freetype

    chars = load_chars(args.chars_file)
    variants = parse_variant_map(args.variant_map)
    items = load_items(args.base)
    have = {g.key for g in items}
    faces = {}

    def face_for(path: Path, size: int):
        if path not in faces:
            faces[path] = freetype.Face(str(path))
        face = faces[path]
        face.set_pixel_sizes(0, size)
        return face

    added = 0
    skipped = []
    for ch in chars:
        cp = ord(ch)
        for size, bpp, ttf in variants:
            if make_key(cp, size, bpp) in have:
                continue
            glyph = render_glyph(face_for(ttf, size), cp, size, bpp)
            if glyph is None or (not ch.isspace() and (glyph.width == 0 or glyph.height == 0 or not any(glyph.bitmap))):
                if args.allow_missing:
                    skipped.append((ch, size, bpp))
                    continue
                raise ValueError(f"cannot render {ch} U+{cp:04X} {size}@{bpp} from {ttf}")
            items.append(glyph)
            have.add(glyph.key)
            added += 1
            print(f"added {ch} U+{cp:04X} {size}@{bpp} from {ttf.name}")
    if skipped:
        print(f"skipped {len(skipped)} unrenderable glyphs: {''.join(sorted({c for c, _, _ in skipped}))}")
    write_fontpack(items, args.output)
    size = args.output.stat().st_size
    print(f"added {added} glyphs; size={size} limit={args.max_size} headroom={args.max_size - size}")
    if size > args.max_size:
        raise ValueError("fontpack exceeds partition size limit")
    if args.verify:
        reloaded = load_items(args.output)
        keys = [g.key for g in reloaded]
        assert keys == sorted(keys) and len(keys) == len(set(keys)), "index not strictly increasing"
        have = set(keys)
        missing = [c for c in chars if any(make_key(ord(c), s, b) not in have for s, b, _ in variants)]
        if args.allow_missing:
            skipped_chars = {c for c, _, _ in skipped}
            missing = [c for c in missing if c not in skipped_chars]
        assert not missing, f"still missing: {missing}"
        print(f"verify OK: {len(reloaded)} glyphs, charset complete")
    return 0


if __name__ == "__main__":
    sys.exit(main())
