# ZhTw-Mixed fontpack (Traditional Chinese UI)

Built-in UI fontpack for the zh-TW firmware: Taipei Sans TC UI glyphs,
Noto Emoji 30@2, Latin Modern Math 18/28/36@2, Traditional Chinese
UI/dictionary glyphs, MiSans Latin fallback glyphs, and Zhuyin
(Bopomofo) glyphs for the bookshelf-search keyboard.

| Item | Detail |
|---|---|
| Package | **ZhTw-Mixed** |
| Charset | `tools/epdfont/MiSans-Light/misans_25_2.ef` template (~6009 codepoints) plus zh-TW additions |
| **Production output** | `fonts_zh_tw_25_30.fontpack` (fits the 5 MiB `font_data` partition) |
| Emoji | Noto Emoji **30@2** |
| Math | Latin Modern Math **18/28/36@2** (A2UI formulas) |
| Device lookup | Key = `(unicode<<32)\|(size<<16)\|bpp` |

## Variants and weights

Taipei Sans TC (台北黑體, JT Foundry) ships only Light/Regular/Bold — there
is no Medium weight. Regular is the middle weight and renders normal UI
text; Bold renders emphasis text. The shipped zh-TW firmware uses mode
`taipei` (Taipei Sans TC for all UI text); mode `split` is kept in the
build script as an alternative.

| size | bpp | Weight | Source font | Use |
|------|-----|--------|-------------|-----|
| **25** | **2** | Regular | `TaipeiSansTCBeta-Regular.ttf` | Captions / compact UI |
| **30** | **2** | Regular (mode `taipei`) or Source Han Sans TC Medium (mode `split`) | `TaipeiSansTCBeta-Regular.ttf` / `SourceHanSansTC-Medium.otf` | Body text, controls, titles |
| **30** | **4** | Bold | `TaipeiSansTCBeta-Bold.ttf` | Emphasis / bold text |
| **30** | **2** | Emoji | `NotoEmoji-Regular.ttf` | Emoji |
| **18/28/36** | **2** | Math | `latinmodern-math.otf` | A2UI formulas |

Additional glyphs merged after the base variants:

- Traditional Chinese UI glyphs (`charset_tw.txt`) at 25@2/30@2/30@4.
- Bookshelf-search dictionary glyphs (`charset_tw_dict.txt`) complete at
  25@2 and 30@2, plus a frequency-ranked subset at 30@4 sized to the
  partition budget (650 in `taipei` mode, 430 in `split` mode).
- Latin/Greek/Cyrillic fallback glyphs (`charset_latin_fallback.txt`, 102
  codepoints the TC fonts do not cover) from MiSans Light/Semibold.
- Zhuyin symbols and tone marks (`charset_zhuyin.txt`, U+3105–U+3129
  plus U+02CA/U+02C7/U+02CB/U+02D9) at 25@2 and 30@2 for the
  bookshelf-search Zhuyin keyboard; 30@4 is not used by the keyboard
  and would overflow the partition.

The 30@4 emphasis variant uses `charset_emphasis.txt` (UI catalog strings,
Traditional Chinese UI chars, template glyphs in Big5, and all non-Han
template glyphs) instead of the full template charset. The 1,209 omitted
codepoints are simplified-only glyphs; at emphasis weight they fall back
to the SD extension pack (`extended-fonts.fontpack`) when installed.
Normal-weight variants keep the full template charset.

## Build

```bash
cd tools/fontpack
./build_zh_tw_fontpack.sh taipei   # or: split
```

The script downloads the pinned source fonts into `tools/ttf-fonts/` on
first use (SHA256-verified) and copies the result to
`tools/fontpack/fonts_zh_tw_25_30.fontpack` and
`main/assets/fonts/font.fontpack`.

## Flashing

```bash
cd tools/fontpack
./flash_fontpack.sh /dev/ttyACM0 ./fonts_zh_tw_25_30.fontpack
```

## Sources and licensing

- [Taipei Sans TC Beta](https://sites.google.com/view/jtfoundry/zh-tw),
  JT Foundry (翰字鑄造), derived from Source Han Sans. SIL OFL 1.1;
  see `licenses/TaipeiSansTC-LICENSE.txt`.
- [Source Han Sans TC Medium](https://github.com/adobe-fonts/source-han-sans),
  Adobe. SIL OFL 1.1; see `licenses/SourceHanSans-LICENSE.txt`.
- MiSans Latin fallback glyphs, Xiaomi. See `licenses/MiSans-License.pdf`.
- Noto Emoji, Google. SIL OFL 1.1; see `licenses/NotoEmoji-OFL.txt`.
- Latin Modern Math, GUST. See `licenses/GUST-FONT-LICENSE.txt`.

This fontpack contains bitmap glyphs rendered from these fonts. Source
outlines are not included. Preserve the license files when distributing
the fontpack as part of the application/device.
