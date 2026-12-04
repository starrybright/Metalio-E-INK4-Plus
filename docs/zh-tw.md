# Traditional Chinese (zh-TW) / 繁體中文

The firmware supports Traditional Chinese as a third UI language
(`zh-TW`) next to Simplified Chinese (`zh-CN`) and English (`en-US`).
繁體中文是第三種介面語言，與簡體中文、英文並列。

## Build profile / 建置設定

```bash
python tools/firmware/build_board.py 470-tw
```

`470-tw` is the International (Global) variant with
`CONFIG_DEFAULT_LANGUAGE_ZH_TW=y`: a device without a saved language
preference starts in Traditional Chinese. The same `-tw` suffix works
for the 3.97-inch board (`397-tw`). In every build, Traditional Chinese
can also be selected manually under Settings → Language （繁體中文）;
the choice persists in NVS like the other languages. Segmented
flashing preserves a previously saved preference, so switch the
language in Settings after flashing, or flash the merged image to
reset preferences.

## What is localized / 在地化範圍

- All UI strings (home, settings, reader, store, cloud apps, standby)
  and the AP file-transfer web page.
- Weather phenomenon names and the lunar calendar display.
- App-store and installed-app names use the Chinese fields; store
  language labels include 繁體中文.
- SD upload readme: `檔案上傳前必讀說明.txt` is written next to the
  Simplified and English readmes.
- TXT chapter detection accepts Traditional headings （第X節、緒論、
  後記、尾聲、終章、外傳、附錄、導讀） and Traditional numerals
  （萬、億、兩、拾、佰、仟、壹…玖）.
- Accept-Language headers and the AP page `Content-Language` report
  `zh-TW` automatically.

## Fonts / 字型

The flash fontpack includes every Traditional UI glyph plus the
bookshelf-dictionary characters ranked highest by candidate frequency
(25px complete for the shipped dictionary, 30px for the top subset).
Rarer characters in book titles and candidates render through the SD
extended-fonts pack when present. MiSans glyph shapes follow mainland
conventions for shared code points; the pack solves missing-glyph
(tofu) coverage, not regional glyph styling.

## Bookshelf search / 書架搜尋

Install the Traditional dictionary on the SD card at
`metalio/e-ink/fonts_ime/zh-TW/pinyin-dictionary.bin` (keep
`pinyin-licenses` beside it). Without it, search falls back to the
Simplified dictionary. See `tools/ime/zh_TW/README.md` for building
and licensing. Zhuyin （注音） input is not included yet; pinyin input
with Traditional candidates is the current input method.

## Known limitations / 已知限制

- Public-source builds keep the upstream empty cloud endpoints, so
  cloud AI, OTA and push services still need compatible service
  configuration and device binding, exactly as in the Global build.
- The shutdown artwork reuses the Chinese image; a Traditional
  variant is future polish.
- Speech recognition and synthesis language behavior depends on the
  configured cloud provider; the Global provider default is kept.
