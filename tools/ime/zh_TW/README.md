# Traditional Chinese (zh-TW) bookshelf-search dictionary

Bookshelf search in zh-TW uses a Traditional Chinese candidate
dictionary at `metalio/e-ink/fonts_ime/zh-TW/pinyin-dictionary.bin` on
the SD card. When that file is absent, the firmware falls back to the
Simplified dictionary at `fonts_ime/zh-CN/pinyin-dictionary.bin`, so
search keeps working with Simplified candidates.

The dictionary keeps the PINYIN2 format and the same toneless-pinyin
lookup keys as the Simplified dictionary; only the Chinese candidates
are converted to Traditional Chinese (OpenCC `s2twp`). Typing pinyin
therefore offers Traditional candidates, e.g. `yuedu` → 閱讀，
`xiaoshuo` → 小說， `taiwan` → 臺灣.

## Build

1. Build the Simplified dictionary with the pinned sources (see
   `tools/ime/zh_CN/build_dictionary.py` and `docs/book-search.md`).
   Font coverage decides which characters can appear; use a coverage
   pack built from the MiSans TTF charset plus the firmware fontpack
   for near-official coverage.
2. Convert it:

   ```bash
   pip install opencc-python-reimplemented
   python3 tools/ime/zh_TW/convert_dictionary_tw.py \
       pinyin-dictionary-cn.bin pinyin-dictionary-tw.bin \
       --report tw-convert-report.json
   python3 tools/ime/zh_TW/convert_dictionary_tw.py \
       --verify pinyin-dictionary-tw.bin --lookup yuedu
   ```

   The converter also works directly on the official Simplified
   dictionary from an SD card, which carries the widest character
   coverage (built with the extended-fonts inventory).

3. Install on the SD card:

   ```text
   metalio/e-ink/fonts_ime/zh-TW/pinyin-dictionary.bin
   metalio/e-ink/fonts_ime/zh-TW/pinyin-licenses/   (keep beside it)
   ```

   Copy the `pinyin-licenses` directory produced by the base build and
   replace its `ATTRIBUTION.md` with `licenses/ATTRIBUTION.md` here.

## Rendering coverage

The firmware fontpack covers all Traditional UI characters plus the
dictionary characters ranked highest by candidate frequency (25px for
every dictionary character in the shipped build, 30px for the top
subset). Candidates containing rarer characters render through the SD
extended-fonts pack (`metalio/e-ink/fonts/extended-fonts.fontpack`)
when present; search itself works either way because selecting a
candidate inserts its UTF-8 text.

## Zhuyin input

In zh-TW, bookshelf search defaults to a Zhuyin （注音， Dachen layout)
keyboard. Zhuyin composition converts each syllable to its toneless
pinyin key and queries this same dictionary, so no Zhuyin dictionary
build is needed. The syllable table
(`main/infra/ime/zh_TW/zhuyin_table.h`, 419 syllables) is generated
from pypinyin data:

```bash
pip install pypinyin==0.55.0
python3 tools/ime/zh_TW/build_zhuyin_table.py \
    --dict pinyin-dictionary-tw.bin \
    -o main/infra/ime/zh_TW/zhuyin_table.h
```

The generator verifies that every Chinese key in the dictionary
segments into table syllables (last syllable may be a prefix key).
Host tests cover the composition state machine, the full table
round-trip, and end-to-end dictionary lookups:

```bash
g++ -std=c++17 -I main -o /tmp/test_zhuyin \
    tools/ime/zh_TW/test_zhuyin_composition.cc
/tmp/test_zhuyin pinyin-dictionary-tw.bin
```

## Licensing

Derived data: CC BY-SA 4.0 (wordfreq ranking) with MIT notices for the
pypinyin mapping retained; conversion by OpenCC (Apache-2.0). See
`licenses/ATTRIBUTION.md`. Preserve the license directory when
redistributing the dictionary.
