#!/usr/bin/env python3
"""Convert a PINYIN2 pinyin dictionary (zh-CN) to Traditional Chinese (zh-TW).

Parses the SD dictionary format used by Metalio E-Ink4 Plus
(main/infra/ime/zh_CN/pinyin_dictionary.h), converts every Chinese
candidate word from Simplified to Traditional (OpenCC s2twp, i.e.
Traditional + Taiwan phrases), de-duplicates while preserving ranking
order, and rebuilds a byte-compatible PINYIN2 file.

Pinyin/English lookup keys are kept unchanged: Traditional candidates
share the same toneless pinyin key as their Simplified counterparts in
almost all cases. Polyphonic splits (e.g. 干 -> 幹/乾, 发 -> 發/髮)
stay reachable under the original key. English candidates pass through.

Format (all integers little-endian u32):
  header 32B: magic "PINYIN2\\0", version=2, count@12, index@16 (=32),
              data@20 (=32 + count*72), size@24, reserved@28
  index: count * 72B records, sorted by strcmp(key):
         key 64B NUL-terminated ASCII, offset u32@64, length u32@68
  payload: per key, space-separated UTF-8 candidates, <= 32768 bytes

Candidate validity mirrors PinyinComposition::ValidWords
(main/infra/ime/zh_CN/pinyin_composition.h): each word is 1..64
characters; characters are lowercase a-z (1 byte) or 3/4-byte UTF-8.
Words violating this after conversion are dropped and reported.

Usage:
  python3 convert_pinyin_dict_tw.py INPUT.bin OUTPUT.bin [--report R.json]
  python3 convert_pinyin_dict_tw.py --verify FILE.bin [--lookup KEY ...]

Requires: pip install opencc-python-reimplemented
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HEADER = struct.Struct('<8s6I')   # 32 bytes
RECORD = struct.Struct('<64sII')  # 72 bytes
MAGIC = b'PINYIN2\0'
VERSION = 2
MAX_KEY_BYTES = 63
MAX_CANDIDATE_BYTES = 32768
MAX_COUNT = 2000000
MAX_WORD_CHARS = 64


class DictError(ValueError):
    pass


def parse(data: bytes):
    """Parse and validate exactly like PinyinDictionary::Lookup."""
    if len(data) < HEADER.size:
        raise DictError('file shorter than 32-byte header')
    magic, version, count, index, data_off, size, _reserved = HEADER.unpack_from(data)
    if magic != MAGIC:
        raise DictError(f'bad magic {magic!r}')
    if version != VERSION:
        raise DictError(f'unsupported version {version}')
    if index != HEADER.size:
        raise DictError(f'index offset {index} != 32')
    if count > MAX_COUNT:
        raise DictError(f'count {count} > {MAX_COUNT}')
    if data_off != index + count * RECORD.size:
        raise DictError(f'data offset {data_off} != 32 + count*72')
    if size < data_off:
        raise DictError('size < data offset')
    if size != len(data):
        raise DictError(f'header size {size} != actual file size {len(data)}')
    entries = []  # (key:str, candidates:list[str])
    prev_key = None
    for i in range(count):
        raw_key, offset, length = RECORD.unpack_from(data, index + i * RECORD.size)
        nul = raw_key.find(b'\0')
        if nul < 0:
            raise DictError(f'index {i}: key not NUL-terminated within 64 bytes')
        try:
            key = raw_key[:nul].decode('ascii')
        except UnicodeDecodeError as e:
            raise DictError(f'index {i}: key not ASCII') from e
        if len(key) > MAX_KEY_BYTES:
            raise DictError(f'index {i}: key longer than {MAX_KEY_BYTES}')
        if prev_key is not None and not (prev_key < key):
            raise DictError(f'index {i}: keys not strictly strcmp-sorted ({prev_key!r} !< {key!r})')
        prev_key = key
        if offset < data_off or length > MAX_CANDIDATE_BYTES or offset + length > size:
            raise DictError(f'index {i} ({key}): payload bounds invalid '
                            f'offset={offset} length={length} size={size}')
        payload = data[offset:offset + length]
        try:
            text = payload.decode('utf-8')
        except UnicodeDecodeError as e:
            raise DictError(f'index {i} ({key}): payload not UTF-8') from e
        candidates = text.split(' ') if text else []
        entries.append((key, candidates))
    return entries


def valid_word(word: str) -> bool:
    """Mirror PinyinComposition::ValidWords for a single word."""
    if not word or len(word) > MAX_WORD_CHARS:
        return False
    for ch in word:
        cp = ord(ch)
        if 0x61 <= cp <= 0x7A:            # a-z only
            continue
        if 0x800 <= cp <= 0xFFFF and not (0xD800 <= cp <= 0xDFFF):
            continue                      # 3-byte UTF-8
        if 0x10000 <= cp <= 0x10FFFF:
            continue                      # 4-byte UTF-8
        return False
    return True


def build(entries) -> bytes:
    """Serialize entries [(key, [candidates])] as PINYIN2. Keys must be sorted."""
    payload_start = HEADER.size + len(entries) * RECORD.size
    out = bytearray()
    out.extend(b'\0' * payload_start)
    records = []
    for key, candidates in entries:
        encoded = ' '.join(candidates).encode('utf-8')
        if len(encoded) > MAX_CANDIDATE_BYTES:
            raise DictError(f'key {key}: payload {len(encoded)} > {MAX_CANDIDATE_BYTES}')
        records.append((key.encode('ascii'), len(out), len(encoded)))
        out.extend(encoded)
    HEADER.pack_into(out, 0, MAGIC, VERSION, len(entries), HEADER.size,
                     payload_start, len(out), 0)
    for i, rec in enumerate(records):
        RECORD.pack_into(out, HEADER.size + i * RECORD.size, *rec)
    return bytes(out)


def lookup(entries, key: str):
    table = dict(entries)
    return table.get(key)


def convert(entries, converter):
    """Convert candidates to Traditional. Returns (new_entries, stats)."""
    stats = dict(keys=0, candidates_in=0, candidates_out=0, changed=0,
                 deduped=0, dropped_invalid=0, truncated_keys=0,
                 truncated_words=0, english_kept=0)
    new_entries = []
    for key, candidates in entries:
        stats['keys'] += 1
        stats['candidates_in'] += len(candidates)
        seen = set()
        converted = []
        for word in candidates:
            if all(ord(c) < 0x80 for c in word):
                new = word
                stats['english_kept'] += 1
            else:
                new = converter.convert(word)
                if new != word:
                    stats['changed'] += 1
            if not valid_word(new):
                stats['dropped_invalid'] += 1
                continue
            if new in seen:
                stats['deduped'] += 1
                continue
            seen.add(new)
            converted.append(new)
        # Enforce per-key payload cap by dropping lowest-ranked tail words.
        encoded_len = len(' '.join(converted).encode('utf-8')) if converted else 0
        if encoded_len > MAX_CANDIDATE_BYTES:
            stats['truncated_keys'] += 1
            while converted and len(' '.join(converted).encode('utf-8')) > MAX_CANDIDATE_BYTES:
                converted.pop()
                stats['truncated_words'] += 1
        stats['candidates_out'] += len(converted)
        new_entries.append((key, converted))
    return new_entries, stats


def load_converter(config: str):
    try:
        import opencc
    except ImportError:
        sys.exit('opencc not installed; run: pip install opencc-python-reimplemented')
    return opencc.OpenCC(config)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('input', nargs='?', type=Path)
    ap.add_argument('output', nargs='?', type=Path)
    ap.add_argument('--config', default='s2twp',
                    help='OpenCC config (default s2twp: Simplified -> Traditional + Taiwan phrases)')
    ap.add_argument('--report', type=Path, help='write JSON conversion report')
    ap.add_argument('--verify', type=Path, help='only verify a PINYIN2 file')
    ap.add_argument('--lookup', action='append', default=[],
                    help='with --verify: print candidates for this key (repeatable)')
    args = ap.parse_args()

    if args.verify:
        data = args.verify.read_bytes()
        entries = parse(data)
        total = sum(len(c) for _, c in entries)
        print(f'OK: {args.verify} keys={len(entries)} candidates={total} bytes={len(data)}')
        for key in args.lookup:
            found = lookup(entries, key)
            print(f'{key}: {found if found is not None else "<no such key>"}')
        return

    if not args.input or not args.output:
        ap.error('INPUT and OUTPUT are required unless --verify is used')
    data = args.input.read_bytes()
    entries = parse(data)
    converter = load_converter(args.config)
    new_entries, stats = convert(entries, converter)
    out = build(new_entries)
    # Round-trip: the rebuilt file must pass the same strict parser.
    parse(out)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(out)
    stats.update(input=str(args.input), output=str(args.output),
                 input_bytes=len(data), output_bytes=len(out), config=args.config)
    print(json.dumps(stats, ensure_ascii=False, indent=2))
    if args.report:
        args.report.write_text(json.dumps(stats, ensure_ascii=False, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
