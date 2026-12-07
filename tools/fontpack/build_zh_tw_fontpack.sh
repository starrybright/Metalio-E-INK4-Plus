#!/usr/bin/env bash
# zh-TW fontpack: Taipei Sans TC UI glyphs (+ optional Source Han Sans TC
# body text), Noto Emoji 30@2, Latin Modern Math 18/28/36@2, Traditional
# Chinese UI/dictionary glyphs, MiSans Latin fallback, Zhuyin glyphs
# (25@2 + 30@2) for the bookshelf-search Zhuyin keyboard.
#
# Usage (in tools/fontpack/):
#   ./build_zh_tw_fontpack.sh [taipei|split]
#     taipei  25@2/30@2 Taipei Sans TC Regular, 30@4 Taipei Sans TC Bold
#     split   25@2 Taipei Sans TC Regular, 30@2 Source Han Sans TC Medium,
#             30@4 Taipei Sans TC Bold
# Taipei Sans TC has no Medium weight (Light/Regular/Bold only); Regular is
# the middle weight and is used for normal UI text.
set -euo pipefail

MODE="${1:-taipei}"
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"
REPO="$(cd "$ROOT/../.." && pwd)"

PY="${ROOT}/.venv/bin/python"
if [[ ! -x "$PY" ]]; then
  PY="python3"
fi

TTF_DIR="${REPO}/tools/ttf-fonts"
TAIPEI_DIR="${TTF_DIR}/TaipeiSansTC"
SH_DIR="${TTF_DIR}/SourceHanTC"
mkdir -p "$TAIPEI_DIR" "$SH_DIR"

fetch() { # url dest sha256
  if [[ -f "$2" ]] && echo "$3  $2" | sha256sum -c - >/dev/null 2>&1; then
    return 0
  fi
  echo "fetching $2"
  curl -sL -A "Mozilla/5.0" "$1" -o "$2.tmp"
  echo "$3  $2.tmp" | sha256sum -c -
  mv "$2.tmp" "$2"
}

# Taipei Sans TC Beta (JT Foundry, SIL OFL 1.1) via the official download page's Drive files
fetch "https://drive.usercontent.google.com/download?id=1eGAsTN1HBpJAkeVM57_C7ccp7hbgSz3_&export=download&confirm=t" \
  "${TAIPEI_DIR}/TaipeiSansTCBeta-Regular.ttf" 8cc967e1e428c552701c461e8169e6ae76c7a23694ea1a6a786d6746adec53c4
fetch "https://drive.usercontent.google.com/download?id=1Om8izPz02Msc15onhS_ki1lrlAIf05Pd&export=download&confirm=t" \
  "${TAIPEI_DIR}/TaipeiSansTCBeta-Bold.ttf" 5249d3bdda9c9f4c62840e804b4d2530b7f4dfab6d68fb508c120b0e7e600419
# Source Han Sans TC Medium (Adobe, SIL OFL 1.1)
fetch "https://raw.githubusercontent.com/adobe-fonts/source-han-sans/release/OTF/TraditionalChinese/SourceHanSansTC-Medium.otf" \
  "${SH_DIR}/SourceHanSansTC-Medium.otf" bd70262de8795ffd38f7f8320efca63c7b6c3a0b8b5cc559bbc961b6f6e92750

EF="${REPO}/tools/epdfont/MiSans-Light/misans_25_2.ef"
TAIPEI_R="${TAIPEI_DIR}/TaipeiSansTCBeta-Regular.ttf"
TAIPEI_B="${TAIPEI_DIR}/TaipeiSansTCBeta-Bold.ttf"
SANS_M="${SH_DIR}/SourceHanSansTC-Medium.otf"
MISANS_L="${TTF_DIR}/MiSans/MiSans-Light.ttf"
MISANS_SB="${TTF_DIR}/MiSans/MiSans-Semibold.ttf"
EMOJI_TTF="${TTF_DIR}/Noto_Emoji/static/NotoEmoji-Regular.ttf"
MATH_TTF="${TTF_DIR}/LatinModernMath/latinmodern-math.otf"

OUT_DIR="${ROOT}/fonts/ZhTw-Mixed"
FINAL="${OUT_DIR}/fonts_zh_tw_25_30.fontpack"
mkdir -p "$OUT_DIR"

BODY30="$TAIPEI_R"
DICT_30_4_N=650
if [[ "$MODE" == "split" ]]; then
  BODY30="$SANS_M"
  DICT_30_4_N=430
elif [[ "$MODE" != "taipei" ]]; then
  echo "usage: $0 [taipei|split]" >&2
  exit 1
fi

echo "==> 1/9 base 25@2/30@2 (${MODE})"
"$PY" build_fontpack.py --from-ef "$EF" \
  --variant-map "25:2=${TAIPEI_R},30:2=${BODY30}" \
  -o "${OUT_DIR}/.build_base.fontpack" --verify

echo "==> 2/9 emphasis 30@4 Taipei Bold (charset_emphasis.txt)"
"$PY" merge_glyphs_into_fontpack.py --base "${OUT_DIR}/.build_base.fontpack" \
  --chars-file "${ROOT}/charset_emphasis.txt" \
  --variant-map "30:4=${TAIPEI_B}" --allow-missing \
  -o "${OUT_DIR}/.build_emphasis.fontpack" --verify

echo "==> 3/9 merge Noto Emoji 30@2"
"$PY" merge_emoji_into_fontpack.py --base "${OUT_DIR}/.build_emphasis.fontpack" \
  --emoji-ttf "$EMOJI_TTF" -o "${OUT_DIR}/.build_emoji.fontpack" --verify

echo "==> 4/9 merge Latin Modern Math 18/28/36@2"
"$PY" merge_math_into_fontpack.py --base "${OUT_DIR}/.build_emoji.fontpack" \
  --math-ttf "$MATH_TTF" --chars-file "${ROOT}/charset_math.txt" \
  --sizes 18,28,36 --bpp 2 -o "$FINAL" --verify

echo "==> 5/9 Traditional Chinese UI glyphs"
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${ROOT}/charset_tw.txt" \
  --variant-map "25:2=${TAIPEI_R},30:2=${BODY30},30:4=${TAIPEI_B}" \
  -o "$FINAL" --verify

echo "==> 6/9 dictionary glyphs 25@2 + 30@2 (complete)"
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${ROOT}/charset_tw_dict.txt" \
  --variant-map "25:2=${TAIPEI_R}" -o "$FINAL" --verify
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${ROOT}/charset_tw_dict.txt" \
  --variant-map "30:2=${BODY30}" -o "$FINAL" --verify

echo "==> 7/9 dictionary glyphs 30@4 (frequency-ranked subset, N=${DICT_30_4_N})"
"$PY" - "${ROOT}/charset_tw_dict.txt" "$DICT_30_4_N" "${OUT_DIR}/.charset_dict_30_4.txt" <<'PYEOF'
import sys
chars = [c for c in open(sys.argv[1], encoding="utf-8").read() if ord(c) > 0x7F]
open(sys.argv[3], "w", encoding="utf-8").write("".join(chars[: int(sys.argv[2])]) + "\n")
PYEOF
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${OUT_DIR}/.charset_dict_30_4.txt" \
  --variant-map "30:4=${TAIPEI_B}" -o "$FINAL" --verify

echo "==> 8/9 Latin fallback glyphs from MiSans"
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${ROOT}/charset_latin_fallback.txt" \
  --variant-map "25:2=${MISANS_L},30:2=${MISANS_L},30:4=${MISANS_SB}" \
  -o "$FINAL" --verify

echo "==> 9/9 Zhuyin glyphs 25@2 + 30@2 (bookshelf-search Zhuyin keyboard)"
"$PY" merge_glyphs_into_fontpack.py --base "$FINAL" \
  --chars-file "${ROOT}/charset_zhuyin.txt" \
  --variant-map "25:2=${TAIPEI_R},30:2=${BODY30}" \
  -o "$FINAL" --verify

rm -f "${OUT_DIR}/.build_base.fontpack" "${OUT_DIR}/.build_emphasis.fontpack" \
      "${OUT_DIR}/.build_emoji.fontpack" "${OUT_DIR}/.charset_dict_30_4.txt"
cp -f "$FINAL" "${ROOT}/fonts_zh_tw_25_30.fontpack"
mkdir -p "${REPO}/main/assets/fonts"
cp -f "$FINAL" "${REPO}/main/assets/fonts/font.fontpack"

SZ=$(stat -c%s "$FINAL")
echo "DONE ${FINAL} (${SZ} bytes, mode=${MODE})"
echo "    -> fonts_zh_tw_25_30.fontpack"
echo "    -> ../../main/assets/fonts/font.fontpack (idf / merge_firmware)"
