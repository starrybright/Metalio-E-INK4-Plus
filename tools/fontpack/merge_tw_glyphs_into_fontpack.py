#!/usr/bin/env python3
"""Merge Traditional Chinese (zh-TW) UI glyphs into a fontpack.

The production MiSans-Mixed pack takes its charset from the legacy .ef
font, which covers Simplified UI text. Traditional UI strings need a few
extra glyphs (e.g. 螢, 籤, 韌). This step renders any glyph from
charset_tw.txt that is missing at the UI specs (25@2, 30@2, 30@4) from
the MiSans TTFs, using the same weights as the base pack, and rewrites
the pack without touching existing glyphs.
"""

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "epdfont"))
from build_fontpack import GLYPH_META_SIZE, GlyphItem, make_key, render_glyph, write_fontpack  # noqa: E402

ALL_VARIANTS = [(25, 2, "MiSans-Light.ttf"), (30, 2, "MiSans-Light.ttf"), (30, 4, "MiSans-Semibold.ttf")]
TTF_BY_SPEC = {(s, b): t for s, b, t in ALL_VARIANTS}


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


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, required=True)
    parser.add_argument("--chars-file", type=Path, required=True, help="UTF-8 file listing required characters")
    parser.add_argument("--ttf-dir", type=Path, required=True, help="Directory containing MiSans-Light.ttf / MiSans-Semibold.ttf")
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--max-size", type=int, default=5242880, help="font_data partition size limit")
    parser.add_argument("--variants", default="25:2,30:2,30:4",
                        help="Comma-separated size:bpp specs to fill (default all UI specs)")
    parser.add_argument("--verify", action="store_true")
    args = parser.parse_args()

    import freetype

    chars = sorted({c for c in args.chars_file.read_text(encoding="utf-8") if ord(c) > 0x7F})
    variants = []
    for spec in args.variants.split(","):
        size, bpp = (int(x) for x in spec.split(":"))
        variants.append((size, bpp, TTF_BY_SPEC[(size, bpp)]))
    items = load_items(args.base)
    have = {g.key for g in items}
    faces = {}

    def face_for(name: str, size: int):
        if name not in faces:
            faces[name] = freetype.Face(str(args.ttf_dir / name))
        face = faces[name]
        face.set_pixel_sizes(0, size)
        return face

    added = 0
    for ch in chars:
        cp = ord(ch)
        for size, bpp, ttf in variants:
            if make_key(cp, size, bpp) in have:
                continue
            glyph = render_glyph(face_for(ttf, size), cp, size, bpp)
            if glyph is None or glyph.width == 0 or glyph.height == 0 or not any(glyph.bitmap):
                raise ValueError(f"cannot render {ch} U+{cp:04X} {size}@{bpp} from {ttf}")
            items.append(glyph)
            added += 1
            print(f"added {ch} U+{cp:04X} {size}@{bpp} from {ttf}")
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
        assert not missing, f"still missing: {missing}"
        print(f"verify OK: {len(reloaded)} glyphs, TW charset complete")
    return 0


if __name__ == "__main__":
    sys.exit(main())
