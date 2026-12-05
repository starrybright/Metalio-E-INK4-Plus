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
- UI wording audited against a Taiwan terminology set built from
  NAER （國家教育研究院） term bases and OpenCC Taiwan phrases
  (e.g. 藍牙， 雲端服務， 指令， 參數）; context-dependent terms
  （綁定， 回呼， 序列化） follow Taiwan product usage.

## Fonts / 字型

Font binaries are not stored in this branch; build them from the
committed scripts before building firmware. The scripts download the
pinned source fonts and verify SHA256:

```bash
cd tools/fontpack && ./build_zh_tw_fontpack.sh taipei   # UI fontpack
cd tools/epdfont && ./build_zh_tw_reader_fonts.sh       # reader .ef sets
```

The UI fontpack build is deterministic: mode `taipei` produces
5,236,557 bytes with SHA256
`1c2e920b4cbfb97624f012c2ad074a9e014d9f5f5b63b2969264969a2befff65`
(21,439 glyphs) and installs it at `main/assets/fonts/font.fontpack`.
Building firmware from a fresh checkout without this step would use
the upstream fontpack and miss Traditional glyphs. The legacy MiSans
TW fontpack can likewise be rebuilt with
`tools/fontpack/build_misans_mixed.sh` (see
`tools/fontpack/fonts/MiSans-Mixed/README.md`).

The zh-TW build uses Taiwan typefaces in three roles:

- **System UI**: Taipei Sans TC （台北黑體， JT Foundry) in the flash
  fontpack — Regular at 25/30px, Bold for 30px emphasis. Taipei Sans
  TC ships only Light/Regular/Bold, so Regular is the middle weight.
  The shipped firmware uses Taipei Sans TC for all UI text
  (`build_zh_tw_fontpack.sh taipei`). A `split` mode that renders the
  30px body text in Source Han Sans TC Medium remains available in
  the build script for anyone who prefers it; it changes only the
  fontpack segment.
- **General text reading**: Source Han Sans TC Medium （思源黑體 TC
  Medium) reader fonts.
- **Ebook reading**: Source Han Serif TC Medium （思源宋體 TC Medium)
  reader fonts; `shseriftc-medium_40_2.ef` is the default reader font.

The flash fontpack covers the full legacy UI charset at normal weight,
every Traditional UI glyph, and the bookshelf-dictionary characters
(25px and 30px complete for the shipped dictionary; 30px emphasis
covers a frequency-ranked subset). Zhuyin symbols and tone marks
(U+3105–U+3129, U+02CA/U+02C7/U+02CB/U+02D9) are included at 25px and
30px for the Zhuyin keyboard. At emphasis weight, 1,209
simplified-only glyphs are omitted for partition space and fall back
to the SD extended-fonts pack when present. Latin, Greek and Cyrillic
glyphs the TC fonts lack (102 codepoints) are filled from MiSans.

Reader fonts ship as SD packages: `.ef` sets (20–50px) under
`metalio/e-ink/fonts/`, plus the source OTFs under
`metalio/e-ink/fonts_ttf/` for vector loading at any size and for
Settings → System font selection. Each `.ef` size holds ~29k glyphs
(Big5 complete except ˍ‾∼, plus kana, bopomofo, CJK Ext-A and symbol
blocks). `*_{size}_2.ef` reader fonts support same-size fallback to
the SD extended-fonts pack. When the default Serif TC font is absent,
the reader falls back to the legacy MiSans reader fonts, then to the
built-in UI font. See `tools/epdfont/SourceHanTC/README.md`.

## Bookshelf search / 書架搜尋

Install the Traditional dictionary on the SD card at
`metalio/e-ink/fonts_ime/zh-TW/pinyin-dictionary.bin` (keep
`pinyin-licenses` beside it). Without it, search falls back to the
Simplified dictionary. See `tools/ime/zh_TW/README.md` for building
and licensing.

In Traditional Chinese, bookshelf search opens with a Zhuyin （注音）
keyboard in the standard Dachen （大千式） layout. Composition converts
each syllable to its toneless pinyin key and queries the same
dictionary as pinyin input, so no separate Zhuyin dictionary is
needed; tone marks act as syllable terminators (space = first tone)
and do not affect ranking. The language key cycles
注音 → 拼音 → abc → ABC, and the 注音 keyboard carries a 拼音 key for
direct switching. Simplified Chinese and English keep the pinyin
keyboard unchanged. The Zhuyin→pinyin syllable table is generated by
`tools/ime/zh_TW/build_zhuyin_table.py` (419 syllables, verified
against every Chinese key in the shipped dictionary) and covered by
`tools/ime/zh_TW/test_zhuyin_composition.cc`.

## Xiaozhi self-hosting / 小智自架伺服器

The conversation cloud service can be switched on-device under
Settings → Conversation （對話） → Cloud service （雲端服務）:
Baiwen （百問AI), Xiaozhi （小智AI) or NetEase （網易AI). Tapping
another provider saves the choice and restarts the device; the
current provider is marked with a dot.

The **Xiaozhi server address** row in the same section edits the
Xiaozhi OTA endpoint the device queries for its chat configuration
(websocket/mqtt endpoints and activation state). Leave it empty to
use the official Xiaozhi cloud
(`https://api.tenclass.net/xiaozhi/ota/`). For a self-hosted
[xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server),
enter the server's OTA address, e.g.
`http://192.168.1.10:8003/xiaozhi/ota/` (minimal deployment:
WebSocket on port 8000, HTTP/OTA on port 8003). The address must
start with `http://` or `https://`; saving restarts the device and
clears the previous server's cached session configuration. The
endpoint is used only for the chat configuration query — firmware
update checks never go to the Xiaozhi server.

Activation depends on the server:

- Official cloud, or a self-hosted server with authentication
  enabled: the device shows an activation code （驗證碼） on the
  assistant screen. Bind it in the server console （智能體 → 添加裝置
  → 輸入驗證碼）; the device then picks up its websocket
  configuration automatically. With a custom address configured,
  the on-device hint points to your server console instead of
  xiaozhi.me.
- Minimal self-hosted server (`auth.enabled=false`, the default):
  the OTA response returns the websocket configuration directly,
  so no binding step is needed — switch the provider to Xiaozhi,
  set the address, and the assistant connects after the restart.

To use ChatGPT, configure the LLM on the server (provider + OpenAI
API key in the xiaozhi-esp32-server configuration); the API key
never lives on the device. A ChatGPT subscription is not API
access — an OpenAI API key (usage-billed) is required.

Endpoint validation and selection logic live in
`main/business/conversation/xiaozhi_url.h` and are covered by
`tools/conversation/test_xiaozhi_url.cc`
(`XIAOZHI_URL_HOST_TEST PASS`).

## Known limitations / 已知限制

- Public-source builds keep the upstream empty cloud endpoints for
  Baiwen and NetEase, so those providers still need compatible
  service configuration and device binding, exactly as in the
  Global build. Xiaozhi is the exception: its endpoint defaults to
  the official cloud and can be pointed at a self-hosted server
  (see above).
- The shutdown artwork reuses the Chinese image; a Traditional
  variant is future polish.
- Speech recognition and synthesis language behavior depends on the
  configured cloud provider; the Global provider default is kept.
- Zhuyin tone marks end syllables but do not affect candidate
  ranking (the dictionary is keyed by toneless pinyin, same as
  pinyin input).
