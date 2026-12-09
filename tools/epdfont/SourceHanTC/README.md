# Source Han TC reader fonts (zh-TW)

Reader `.ef` fonts for Traditional Chinese reading:

- **Source Han Serif TC Medium** （思源宋體 TC Medium) — ebook reading;
  `shseriftc-medium_40_2.ef` was the firmware default reader font until
  2.0.89.23 (89.24 restores the factory default MiSans).
- **Source Han Sans TC Medium** （思源黑體 TC Medium) — general text reading.

Each family ships sizes 20/25/30/35/40/45/50 at 2bpp
(`{family}_{size}_2.ef`). Files named `*_{size}_2.ef` with size 20–50 in
steps of 5 support same-size missing-glyph fallback to the SD extension
pack (`metalio/e-ink/fonts/extended-fonts.fontpack`) when installed.

## Coverage

Each size contains ~29k glyphs: `reading_zh` plus Latin Extended, spacing
modifiers, Greek, Cyrillic, letterlike/arrows/math/technical symbols,
enclosed alphanumerics, box/block/geometric shapes, misc symbols, kana,
bopomofo (including extensions), enclosed CJK, CJK compat units, CJK
Ext-A, compatibility ideographs and CJK compat forms, intersected with
the source font cmap. Big5 coverage is complete except ˍ (U+02CD),
‾ (U+203E) and ∼ (U+223C), which the source fonts do not contain.

## Installation

Copy the `.ef` files to the SD card at:

```text
metalio/e-ink/fonts/
```

Then select the font in the reader font settings. Since 2.0.89.24 the
firmware default reader font is the factory default `misans_40_2.ef`;
font lookup order is preference → `misans_40_2.ef` → `font_misans_regular_25_2.ef` →
built-in UI font (these Source Han files remain selectable when present
on SD).

For arbitrary sizes (20–80px) with full font coverage, copy the source
OTFs to `metalio/e-ink/fonts_ttf/` instead and select them as vector
reader fonts, or convert them to `.ef` on the device.

## Build

```bash
cd tools/epdfont
./build_zh_tw_reader_fonts.sh
```

The script downloads the pinned Source Han TC Medium OTFs into
`tools/ttf-fonts/SourceHanTC/` on first use (SHA256-verified).

## Sources and licensing

- [Source Han Sans](https://github.com/adobe-fonts/source-han-sans) and
  [Source Han Serif](https://github.com/adobe-fonts/source-han-serif),
  Adobe. SIL OFL 1.1; see `licenses/`.

These files contain bitmap glyphs rendered from the source fonts.
Source outlines are not included. Preserve the license files when
distributing them as part of the application/device.
