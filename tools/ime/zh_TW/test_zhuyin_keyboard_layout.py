#!/usr/bin/env python3
"""Static layout-contract checks for zhuyin keyboard v3 (89.8 rebuild).

Pins: 10-column phone-order grid, bottom row ?123|lang|space|er|backspace|
confirm, no alt/clear keys, long-press backspace clear with visual feedback,
next-language switch label wiring, first-tap guard removal (ViewReady kept).
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
failures = []


def check(name, cond):
    print(("PASS: " if cond else "FAIL: ") + name)
    if not cond:
        failures.append(name)


kb = (ROOT / "main/ui/common/widgets/screen_keyboard.cc").read_text(encoding="utf-8")
kbh = (ROOT / "main/ui/common/widgets/screen_keyboard.h").read_text(encoding="utf-8")
pin = (ROOT / "main/ui/common/widgets/ime/zh_CN/screen_pinyin_input.cc").read_text(encoding="utf-8")

# --- grid: 4x10 codes map to phone-order symbols ---
m = re.search(r"kZhuyinGrid\[4\]\[10\] = \{(.+?)\};", kb, re.S)
check("grid is 4x10", m is not None)
SYMBOLS = ["ㄅ", "ㄆ", "ㄇ", "ㄈ", "ㄉ", "ㄊ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ", "ㄐ", "ㄑ", "ㄒ",
           "ㄓ", "ㄔ", "ㄕ", "ㄖ", "ㄗ", "ㄘ", "ㄙ", "ㄧ", "ㄨ", "ㄩ", "ㄚ", "ㄛ", "ㄜ", "ㄝ",
           "ㄞ", "ㄟ", "ㄠ", "ㄡ", "ㄢ", "ㄣ", "ㄤ", "ㄥ", "ㄦ"]
TONES = ["ˊ", "ˇ", "ˋ", "˙"]  # codes 37..40
EXPECTED = [
    ["ㄅ", "ㄉ", "ˇ", "ˋ", "ㄓ", "ˊ", "˙", "ㄚ", "ㄞ", "ㄢ"],
    ["ㄆ", "ㄊ", "ㄍ", "ㄐ", "ㄔ", "ㄗ", "ㄧ", "ㄛ", "ㄟ", "ㄣ"],
    ["ㄇ", "ㄋ", "ㄎ", "ㄑ", "ㄕ", "ㄘ", "ㄨ", "ㄜ", "ㄠ", "ㄥ"],
    ["ㄈ", "ㄌ", "ㄏ", "ㄒ", "ㄖ", "ㄙ", "ㄩ", "ㄝ", "ㄡ", "ㄤ"],
]
if m:
    rows = re.findall(r"\{([\d,\s]+)\}", m.group(1))
    check("grid has 4 rows", len(rows) == 4)
    for r, row in enumerate(rows):
        codes = [int(x) for x in row.split(",")]
        got = [TONES[c - 37] if c >= 37 else SYMBOLS[c] for c in codes]
        check(f"grid row {r} phone order", got == EXPECTED[r])

check("cols max 10", "kKbColsMax = 10" in kb)
check("zhuyin cols 10", "return 10;" in kb and "? 11" not in kb)

# --- bottom row composition ---
check("bottom ?123 at 0", 'put(4, 0, "?123", ScreenKeyboardKbAction::kModeSym);' in kb)
check("bottom language at 1", "put(4, 1, language_label" in kb and "kLanguage" in kb)
check("bottom space at 2", "put(4, 2, LangString_BT_HID_SPACE" in kb)
check("bottom er at 3", "put(4, 3, kZhuyinSymbolUtf8[36]" in kb)
check("bottom backspace at 4", 'put(4, 4, "", ScreenKeyboardKbAction::kBackspace);' in kb)
check("bottom confirm at 5", 'put(4, 5, "", ScreenKeyboardKbAction::kConfirm);' in kb)
check("bottom weights v3", "kBottomWeights[6] = {140, 140, 320, 100, 120, 140}" in kb)

# --- removed alt / clear keys ---
for token in ("kAltLanguage", "kClearKey", "alt_label", "switch_alt", "SwitchToPinyin"):
    check(f"no {token} in keyboard", token not in kb and token not in kbh)
    check(f"no {token} in pinyin input", token not in pin)

# --- long-press clear with visual feedback ---
check("long-press clears", "LV_EVENT_LONG_PRESSED" in kb and "ScreenKeyboardEvent::kClear" in kb)
check("long-press visual border", "lv_obj_set_style_border_width(lv_event_get_target_obj(e), UiSx(3), 0)" in kb)
check("release restores border", "LV_EVENT_RELEASED" in kb and "LV_EVENT_PRESS_LOST" in kb)
check("pinyin kClear keeps composition guard", "backspace_composition" in pin and "lv_textarea_set_text(textarea, \"\")" in pin)

# --- next-language label + sym return label ---
check("sym return uses return_label", "zhuyin_layout && return_label ? return_label" in kb)
check("pinyin input uses cycle label helper", "ImeSwitchKeyLabel(" in pin)
check("english label string wired", "LangString_IME_MODE_ENGLISH" in pin)
check("return label zhuyin", "key.return_label = zhuyin_mode ? LangString_IME_MODE_ZHUYIN" in pin)

# --- first-tap guard: debounce in SwitchLanguage, EPD guard only in ViewReady ---
sw = re.search(r"void ScreenPinyinInput::SwitchLanguage\(\) \{(.+?)\n\}", pin, re.S)
check("SwitchLanguage found", sw is not None)
if sw:
    check("SwitchLanguage uses debounce", "switch_debounce.Accept(lv_tick_get())" in sw.group(1))
    check("SwitchLanguage has no EPD guard", "EpdGetStats" not in sw.group(1))
    check("SwitchLanguage uses cycle helper", "ImeCycleNext(" in sw.group(1))
check("ViewReady EPD guard retained", "EpdGetStats().completed - changed_after_submit) > 0" in pin)

# --- tall height retained ---
check("tall height 16/40 retained", "ScreenKeyboardTallPreferredHeight" in kb and "* 16 / 40" in kb)
check("tall set for traditional", "key.tall = LangIsTraditional();" in pin)

# --- IME selection: switch-key hiding ---
check("show_switch in header", "bool show_switch = true;" in kbh)
check("zhuyin bottom hides switch slot", "if (show_switch) {" in kb and "kBottomWeightsNoSwitch[5] = {140, 460, 100, 120, 140}" in kb)
check("en layout blank slot when hidden", "kDisabled" in kb and "LV_OPA_TRANSP" in kb)
check("plain keyboard keeps shift", "ScreenKeyboardKbAction::kShift" in kb)
check("pinyin input wires visibility", "key.show_switch = ImeSwitchKeyVisible(" in pin)
check("pinyin input loads prefs", "state->enabled = ImePrefsGet();" in pin)
check("pinyin input resolves initial mode", "ImeResolveEnabled(" in pin)
lang_tab = (ROOT / "main/ui/apps/settings/settings_language_tab.cc").read_text(encoding="utf-8")
check("settings IME section", "LangString_SETTINGS_IME_TITLE" in lang_tab)
check("settings zhuyin row zh-TW only", "if (LangIsTraditional())" in lang_tab and "ime_zhuyin" in lang_tab)
check("settings at-least-one guard", "if (count == 0)" in lang_tab)
uc = (ROOT / "main/sysmgmt/storage/user_config.cc").read_text(encoding="utf-8")
check("mirror ime fields", 'CFG_BOOL("ime", "zhuyin", true)' in uc and 'CFG_BOOL("ime", "pinyin", true)' in uc
      and 'CFG_BOOL("ime", "english", true)' in uc)

print(f"TOTAL: {len(failures)} failures")
sys.exit(1 if failures else 0)
