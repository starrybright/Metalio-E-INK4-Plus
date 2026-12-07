#!/usr/bin/env python3
"""Static layout-contract checks for settings keyboards (89.8 keyboard fix).

Regression: ScreenKeyboardCreate(non-embedded) returns a FLOATING card;
callers that then set height 0 + flex_grow made the keyboard invisible.
These checks pin the contract: embedded creation returns kb->root with
user_data=kb (so ScreenKeyboardReset works), and the two settings call
sites use embedded / IME creation without zeroing a floating card.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
failures = []


def check(name, cond):
    print(("PASS: " if cond else "FAIL: ") + name)
    if not cond:
        failures.append(name)


kb = (ROOT / "main/ui/common/widgets/screen_keyboard.cc").read_text(encoding="utf-8")
check("card is floating", "LV_OBJ_FLAG_FLOATING" in kb)
check("embedded returns kb->root", "return embedded ? kb->root : card;" in kb)
check("root user_data holds kb", "lv_obj_set_user_data(kb->root, kb);" in kb)
check("reset reads user_data", "lv_obj_get_user_data(root)" in kb)
check("embedded uses parent as card", "auto* card = embedded ? parent : ScreenKeyboardCardCreate(parent);" in kb)

person = (ROOT / "main/ui/apps/settings/settings_person_tab.cc").read_text(encoding="utf-8")
check("person editor uses IME input", "ScreenPinyinInputCreate(mask, s_name_input" in person)
check("person editor uses textarea", "lv_textarea_create(s_name_box)" in person)
check("person editor no floating zero-height", "lv_obj_set_height(keyboard, 0)" not in person)

conv = (ROOT / "main/ui/apps/settings/settings_conversation_tab.cc").read_text(encoding="utf-8")
check("url editor embedded", re.search(r"ScreenKeyboardCreate\(panel,.*?nullptr, true\)", conv, re.S) is not None)
reset_at = conv.find("ScreenKeyboardReset(s_url_keyboard);")
grow_at = conv.find("lv_obj_set_flex_grow(s_url_keyboard, 1);")
check("url reset before flex sizing", 0 <= reset_at < grow_at)

# No remaining call site zeroes a ScreenKeyboardCreate result height
# without embedded=true in the same call.
for path in (ROOT / "main").rglob("*.cc"):
    text = path.read_text(encoding="utf-8", errors="ignore")
    for m in re.finditer(r"lv_obj_set_height\((\w*(?:keyboard|kb)\w*), 0\)", text):
        window = text[max(0, m.start() - 2000):m.start()]
        check(f"{path.name}: zero-height only after embedded create",
              "true)" in window or "ScreenPinyinInputCreate" in window)

print(f"TOTAL: {len(failures)} failures")
sys.exit(1 if failures else 0)
