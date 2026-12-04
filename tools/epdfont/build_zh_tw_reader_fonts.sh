#!/usr/bin/env bash
# zh-TW reader .ef fonts: Source Han Sans TC Medium (general text) and
# Source Han Serif TC Medium (ebooks), sizes 20-50 step 5 at 2bpp.
# Output: tools/epdfont/SourceHanTC/*.ef — copy to SD metalio/e-ink/fonts/.
# The source OTFs can also be copied to SD metalio/e-ink/fonts_ttf/ for
# direct vector loading at any size 20-80.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$ROOT/../.." && pwd)"
PY="${ROOT}/.venv/bin/python"
if [[ ! -x "$PY" ]]; then
  PY="python3"
fi

SH_DIR="${REPO}/tools/ttf-fonts/SourceHanTC"
OUT_DIR="${ROOT}/SourceHanTC"
mkdir -p "$SH_DIR" "$OUT_DIR"

fetch() { # url dest sha256
  if [[ -f "$2" ]] && echo "$3  $2" | sha256sum -c - >/dev/null 2>&1; then
    return 0
  fi
  echo "fetching $2"
  curl -sL -A "Mozilla/5.0" "$1" -o "$2.tmp"
  echo "$3  $2.tmp" | sha256sum -c -
  mv "$2.tmp" "$2"
}

# Source Han Sans/Serif TC Medium (Adobe, SIL OFL 1.1)
fetch "https://raw.githubusercontent.com/adobe-fonts/source-han-sans/release/OTF/TraditionalChinese/SourceHanSansTC-Medium.otf" \
  "${SH_DIR}/SourceHanSansTC-Medium.otf" bd70262de8795ffd38f7f8320efca63c7b6c3a0b8b5cc559bbc961b6f6e92750
fetch "https://raw.githubusercontent.com/adobe-fonts/source-han-serif/release/OTF/TraditionalChinese/SourceHanSerifTC-Medium.otf" \
  "${SH_DIR}/SourceHanSerifTC-Medium.otf" 8025c5b5747d56e0359b076a27958ea07e24d1189fca3e4f48ff51e47a3ba272

# Reading charset: reading_zh plus Latin Extended, spacing modifiers, Greek,
# Cyrillic, letterlike/arrows/math/technical symbols, enclosed alphanumerics,
# box/block/geometric shapes, misc symbols, kana, bopomofo, enclosed CJK,
# CJK compat units, CJK Ext-A, compatibility ideographs and CJK compat forms.
INTERVALS="reading_zh,(0x0100-0x024F),(0x02B0-0x02FF),(0x0370-0x03FF),(0x0400-0x04FF),(0x2100-0x218F),(0x2190-0x21FF),(0x2200-0x22FF),(0x2300-0x23FF),(0x2460-0x24FF),(0x2500-0x257F),(0x2580-0x259F),(0x25A0-0x25FF),(0x2600-0x26FF),(0x3040-0x30FF),(0x3100-0x312F),(0x31A0-0x31BF),(0x3200-0x32FF),(0x3300-0x33FF),(0x3400-0x4DBF),(0xF900-0xFAFF),(0xFE30-0xFE6F)"

for sz in 20 25 30 35 40 45 50; do
  "$PY" "${ROOT}/fontconvert.py" --from-ttf "${SH_DIR}/SourceHanSansTC-Medium.otf" \
    --size "$sz" --bpp 2 --intervals "$INTERVALS" \
    -o "${OUT_DIR}/shsanstc-medium_${sz}_2.ef"
  "$PY" "${ROOT}/fontconvert.py" --from-ttf "${SH_DIR}/SourceHanSerifTC-Medium.otf" \
    --size "$sz" --bpp 2 --intervals "$INTERVALS" \
    -o "${OUT_DIR}/shseriftc-medium_${sz}_2.ef"
done

ls -la "$OUT_DIR"
echo "DONE: copy *.ef to SD metalio/e-ink/fonts/; default reader font is shseriftc-medium_40_2.ef"
