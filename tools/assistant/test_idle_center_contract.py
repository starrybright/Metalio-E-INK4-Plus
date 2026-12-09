#!/usr/bin/env python3
"""Source contract checks for the idle-hint talk alignment (89.28).

89.21 root cause: after lv_obj_set_y, lv_obj_get_y returns stale coords
(LVGL9 set_y only writes the style; coords refresh on next layout), so the
indicator-rule center was computed from the pre-move position. The fix
computes the center arithmetically from (talk_y, talk_h). This contract
fails if the production code regresses to reading coords for the center.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = ROOT / "main/ui/apps/assistant/assistant_idle.cc"
ANCHOR = ROOT / "main/ui/apps/assistant/assistant_idle_anchor.h"

failures = 0


def check(name, ok):
    global failures
    print(("PASS" if ok else "FAIL") + f": {name}")
    if not ok:
        failures += 1


src = SRC.read_text(encoding="utf-8")
anchor = ANCHOR.read_text(encoding="utf-8")

check("no lv_obj_get_y(talk) read-back in idle hint", "lv_obj_get_y(talk)" not in src)
check("no lv_obj_get_height(talk) after set_y for center",
      src.count("lv_obj_get_height(talk)") == 1 and "const int talk_h = lv_obj_get_height(talk);" in src)
check("center computed arithmetically", "AssistantIdleTalkCenterY(talk_y, talk_h)" in src)
check("both rules use AssistantIdleRuleTopY", src.count("AssistantIdleRuleTopY(talk_center") == 2)
check("prompt_top uses arithmetic talk bottom", "talk_y + talk_h" in src)
check("talk_y from anchor helper", "AssistantIdleTalkY(LV_VER_RES, host_top, height, talk_h" in src)
check("anchor ref calibrated to 126", "kAssistantIdleTalkRefY = 126" in anchor)
check("anchor documents stale-coords root cause", "coords" in anchor and "89.21" in anchor)
check("set_y happens after height measurement",
      src.index("const int talk_h") < src.index("lv_obj_set_y(talk, talk_y)"))
check("update_layout before height measurement",
      src.index("lv_obj_update_layout(talk)") < src.index("const int talk_h"))

print(f"{'ALL PASS' if failures == 0 else str(failures) + ' FAILURES'}")
sys.exit(0 if failures == 0 else 1)
