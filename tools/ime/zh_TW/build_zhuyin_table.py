#!/usr/bin/env python3
"""Generate the Zhuyin->pinyin syllable table for zh-TW bookshelf search.

Enumerates toneless pinyin syllables from pypinyin's single-character data,
converts each syllable to its Zhuyin (Bopomofo) symbol sequence with the
standard mapping rules, and emits a C++ header consumed by
main/infra/ime/zh_TW/zhuyin_composition.h.

Pinyin keys follow the bookshelf dictionary convention (PINYIN2 keys built
with pypinyin Style.NORMAL): u-umlaut is written "v" after n/l (nv, lv)
and "u" after j/q/x/y (ju, yu).

Self-checks (fail the build on error):
- every syllable converts and Zhuyin sequences are unique (bijection);
- every Chinese key in the shipped zh-TW dictionary (if --dict is given)
  segments into table syllables, except keys needing the syllabic
  consonants m/n/ng/hm which Zhuyin cannot type (reported, whitelisted).

Usage:
  PYTHONPATH=<pypinyin libs> python3 build_zhuyin_table.py \
      [--dict path/to/pinyin-dictionary.bin] \
      [-o ../../main/infra/ime/zh_TW/zhuyin_table.h]
"""
import argparse
import struct
import sys
import unicodedata
from pathlib import Path

# Symbol codes shared with zhuyin_composition.h.
INITIALS = "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ"  # 0..20
MEDIALS = "ㄧㄨㄩ"  # 21..23
FINALS = "ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ"  # 24..36
SYMBOLS = INITIALS + MEDIALS + FINALS
SYM = {c: i for i, c in enumerate(SYMBOLS)}

INITIAL_PINYIN = ["b", "p", "m", "f", "d", "t", "n", "l", "g", "k", "h",
                  "j", "q", "x", "zh", "ch", "sh", "r", "z", "c", "s"]
INITIAL_OF = {p: SYMBOLS[i] for i, p in enumerate(INITIAL_PINYIN)}

PLAIN_FINALS = {"a": "ㄚ", "o": "ㄛ", "e": "ㄜ", "ai": "ㄞ", "ei": "ㄟ",
                "ao": "ㄠ", "ou": "ㄡ", "an": "ㄢ", "en": "ㄣ", "ang": "ㄤ",
                "eng": "ㄥ", "er": "ㄦ"}
I_FINALS = {"i": "ㄧ", "ia": "ㄧㄚ", "io": "ㄧㄛ", "ie": "ㄧㄝ", "iao": "ㄧㄠ",
            "iu": "ㄧㄡ", "ian": "ㄧㄢ", "in": "ㄧㄣ", "iang": "ㄧㄤ",
            "ing": "ㄧㄥ", "iong": "ㄩㄥ"}
U_FINALS = {"u": "ㄨ", "ua": "ㄨㄚ", "uo": "ㄨㄛ", "uai": "ㄨㄞ", "ui": "ㄨㄟ",
            "uan": "ㄨㄢ", "un": "ㄨㄣ", "uang": "ㄨㄤ", "ong": "ㄨㄥ"}
V_FINALS = {"v": "ㄩ", "ve": "ㄩㄝ", "van": "ㄩㄢ", "vn": "ㄩㄣ"}
EMPTY_RHYME_INITIALS = {"zh", "ch", "sh", "r", "z", "c", "s"}
JQX = {"j", "q", "x"}
# Syllabic consonants Zhuyin cannot type (嗯/呣 readings); dictionary keys
# needing them stay reachable only from pinyin input.
NO_ZHUYIN = {"m", "n", "ng", "hm", "hng"}


def split_initial(syllable):
    for ini in ("zh", "ch", "sh"):
        if syllable.startswith(ini):
            return ini, syllable[len(ini):]
    if syllable and syllable[0] in "bpmfdtnlgkhjqxrzcs":
        return syllable[0], syllable[1:]
    return "", syllable


def final_to_zhuyin(initial, final):
    if final == "i" and initial in EMPTY_RHYME_INITIALS:
        return ""
    if initial in JQX and final.startswith("u"):
        return V_FINALS["v" + final[1:]]
    for table in (PLAIN_FINALS, I_FINALS, U_FINALS, V_FINALS):
        if final in table:
            return table[final]
    raise ValueError(f"unmapped final {final!r} after initial {initial!r}")


def pinyin_to_zhuyin(syllable):
    if syllable in NO_ZHUYIN:
        return None
    initial, final = split_initial(syllable)
    if initial:
        return INITIAL_OF[initial] + final_to_zhuyin(initial, final)
    # Zero-initial syllables.
    if syllable.startswith("y"):
        rest = syllable[1:]
        if rest.startswith("u"):
            return V_FINALS["v" + rest[1:]]
        if rest == "ong":
            return "ㄩㄥ"
        if rest == "ou":
            return I_FINALS["iu"]
        if rest in I_FINALS:
            return I_FINALS[rest]
        return I_FINALS["i" + rest]
    if syllable.startswith("w"):
        rest = syllable[1:]
        if rest == "u":
            return U_FINALS["u"]
        if rest == "ei":
            return U_FINALS["ui"]
        if rest == "en":
            return U_FINALS["un"]
        if rest == "eng" or rest == "ong":
            return "ㄨㄥ"
        return U_FINALS["u" + rest]
    return PLAIN_FINALS[syllable]


def toneless(toned):
    # Map u-umlaut to "v" before stripping tone marks: NFD would decompose
    # ü into u + combining diaeresis and lose the distinction.
    toned = toned.replace("ü", "v").replace("u:", "v")
    for toned_v in "ǖǘǚǜ":
        toned = toned.replace(toned_v, "v")
    decomposed = unicodedata.normalize("NFD", toned)
    return "".join(c for c in decomposed if not unicodedata.combining(c))


def enumerate_syllables():
    from pypinyin.pinyin_dict import pinyin_dict
    syllables = set()
    for readings in pinyin_dict.values():
        for reading in readings.split(","):
            s = toneless(reading.strip())
            if s and all("a" <= c <= "z" for c in s):
                syllables.add(s)
    # Attested syllables pypinyin single-char data may miss but the
    # dictionary builder (lazy_pinyin over phrases) can emit.
    syllables |= {"o", "yo", "dia", "lia", "nun", "kei", "den", "zhei",
                  "shei", "dei", "fou", "pou", "mou", "nou", "cou", "rua",
                  "chua", "shua", "zhua", "nve", "lve", "sen", "tei"}
    return syllables


def segmentable(key, syllables, prefixes, max_len):
    """Dictionary keys are syllable concatenations whose last syllable may
    be truncated to a proper prefix (incremental-typing prefix keys)."""
    reachable = [False] * (len(key) + 1)
    reachable[0] = True
    for i in range(len(key)):
        if not reachable[i]:
            continue
        for j in range(i + 1, min(len(key), i + max_len) + 1):
            if key[i:j] in syllables:
                reachable[j] = True
    if reachable[len(key)]:
        return True
    return any(reachable[i] and key[i:] in prefixes for i in range(len(key)))


def check_dictionary(dict_path, syllables):
    data = Path(dict_path).read_bytes()
    count, index, data_off, _size = struct.unpack_from("<IIII", data, 12)
    max_len = max(len(s) for s in syllables)
    prefixes = {s[:n] for s in syllables for n in range(1, len(s))}
    unsegmentable = []
    chinese_keys = 0
    for i in range(count):
        rec = data[index + i * 72: index + (i + 1) * 72]
        key = rec[:64].split(b"\0")[0].decode()
        off, ln = struct.unpack_from("<II", rec, 64)
        payload = data[off:off + ln]
        if not any(b >= 0x80 for b in payload):
            continue  # English-only key
        chinese_keys += 1
        if not segmentable(key, syllables, prefixes, max_len):
            unsegmentable.append(key)
    return chinese_keys, unsegmentable


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dict", type=Path, default=None,
                        help="zh-TW pinyin-dictionary.bin for coverage check")
    parser.add_argument("-o", "--output", type=Path, default=None)
    args = parser.parse_args()

    syllables = enumerate_syllables()
    # Rare pypinyin heteronym readings that share a Zhuyin spelling with the
    # standard syllable; the standard key wins (e.g. wong -> weng, both ㄨㄥ).
    collision_preference = {"weng"}
    table = {}
    for syllable in sorted(syllables):
        zhuyin = pinyin_to_zhuyin(syllable)
        if zhuyin is None:
            continue
        if zhuyin in table:
            keep, drop = (syllable, table[zhuyin]) if syllable in collision_preference else (table[zhuyin], syllable)
            if keep not in collision_preference:
                raise SystemExit(f"zhuyin collision: {zhuyin} <- {table[zhuyin]} and {syllable}")
            print(f"collision: {zhuyin} keeps {keep}, drops {drop}")
            table[zhuyin] = keep
            continue
        table[zhuyin] = syllable
    print(f"syllables: {len(syllables)}, zhuyin table entries: {len(table)}")

    if args.dict:
        chinese_keys, bad = check_dictionary(args.dict, syllables)
        print(f"dictionary chinese keys: {chinese_keys}, unsegmentable: {len(bad)}")
        # Whitelist: keys segmentable only with syllabic consonants.
        with_no_zhuyin = syllables | NO_ZHUYIN
        max_len = max(len(s) for s in with_no_zhuyin)
        prefixes = {s[:n] for s in with_no_zhuyin for n in range(1, len(s))}
        real_bad = [k for k in bad if not segmentable(k, with_no_zhuyin, prefixes, max_len)]
        print(f"unsegmentable even with m/n/ng whitelist: {len(real_bad)}")
        for key in real_bad[:30]:
            print("  BAD", key)
        if real_bad:
            raise SystemExit("dictionary keys not covered by syllable table")

    entries = sorted(table.items(), key=lambda kv: ([SYM[c] for c in kv[0]], kv[1]))
    lines = []
    lines.append("// Generated by tools/ime/zh_TW/build_zhuyin_table.py; do not edit.")
    lines.append("// Zhuyin syllable -> toneless pinyin dictionary key (v = u-umlaut).")
    lines.append("#pragma once")
    lines.append("#include <cstdint>")
    lines.append("")
    lines.append("// Symbol codes: 0-20 initials, 21-23 medials, 24-36 finals.")
    lines.append("inline constexpr const char* kZhuyinSymbolUtf8[37] = {")
    for i in range(0, 37, 7):
        chunk = ", ".join(f'"{c}"' for c in SYMBOLS[i:i + 7])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("inline constexpr const char* kZhuyinToneUtf8[4] = {\"ˊ\", \"ˇ\", \"ˋ\", \"˙\"};")
    lines.append("")
    lines.append("// Pinyin letters of each initial alone (partial-syllable key prefix).")
    lines.append("inline constexpr const char* kZhuyinInitialPinyin[21] = {")
    for i in range(0, 21, 7):
        chunk = ", ".join(f'"{p}"' for p in INITIAL_PINYIN[i:i + 7])
        lines.append(f"    {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("struct ZhuyinSyllableEntry {")
    lines.append("    uint8_t symbols[3];  // symbol codes, zero-padded")
    lines.append("    uint8_t count;       // number of symbols (1-3)")
    lines.append("    const char* pinyin;  // toneless dictionary key")
    lines.append("};")
    lines.append("")
    lines.append(f"inline constexpr ZhuyinSyllableEntry kZhuyinSyllables[{len(entries)}] = {{")
    for zhuyin, pinyin in entries:
        codes = [SYM[c] for c in zhuyin] + [0] * (3 - len(zhuyin))
        lines.append(f'    {{{{{codes[0]}, {codes[1]}, {codes[2]}}}, {len(zhuyin)}, "{pinyin}"}},  // {zhuyin}')
    lines.append("};")
    content = "\n".join(lines) + "\n"

    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(content, encoding="utf-8")
        print(f"wrote {args.output} ({len(content)} bytes)")
    else:
        sys.stdout.write(content)


if __name__ == "__main__":
    main()
