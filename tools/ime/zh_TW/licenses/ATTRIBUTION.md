# Traditional Chinese pinyin dictionary / 繁體中文拼音詞庫

This dictionary is derived from the Simplified Chinese pinyin dictionary
v2 by converting every Chinese candidate word from Simplified to
Traditional Chinese with Taiwan phrases (OpenCC `s2twp`), de-duplicating
candidates while preserving ranking order. Pinyin and English lookup
keys are unchanged.

Mapping and phrase pronunciations: pypinyin 0.55.0 and upstream
pinyin-data / phrase-pinyin-data (MIT). Frequency-derived ranking:
wordfreq 3.1.1, Robyn Speer and its data contributors (CC BY-SA 4.0).
SUBTLEX and its authors are credited in wordfreq-3.1.1-data-notice.txt;
SUBTLEX remains freely available. Simplified-to-Traditional conversion:
OpenCC (Apache-2.0), see Apache-2.0.txt.

The derived data is distributed under CC BY-SA 4.0 with the mapping's
MIT notices retained. No font glyphs are redistributed. This does not
relicense the firmware.

本詞庫由簡體中文拼音詞庫 v2 衍生：以 OpenCC `s2twp`（簡轉繁＋臺灣
慣用詞）將每個中文候選詞轉為繁體中文，去重後保留原排序；拼音與英文
查詢鍵不變。詞頻派生資料按 CC BY-SA 4.0 分發，並保留映射部分的 MIT
聲明；不分發字型字形，不改變韌體程式授權。

See dictionary-report.json (base build) and the conversion report, plus
the full licenses in this directory.
