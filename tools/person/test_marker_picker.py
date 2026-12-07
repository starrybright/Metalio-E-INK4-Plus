#!/usr/bin/env python3
"""Static contract checks for shape person markers (89.9).

Regression context: the UI runs at LV_COLOR_DEPTH=1, so the previous
6-shade grayscale markers collapsed to black/white on device. Markers are
now 8 shapes rendered through the single PersonMarkerRender() seam, picked
directly from a 4x2 card instead of blind cycling. These checks pin:
core marker count/clamp/SetMarker, the render seam (8 cases), picker card
wiring (grid, current highlight, apply+save+rebuild), and call sites.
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


core = (ROOT / "main/business/conversation/person_store_core.h").read_text(encoding="utf-8")
check("marker count is 8", "constexpr int kPersonMarkerCount = 8;" in core)
check("clamp helper modulo 8", "ClampPersonMarker" in core and "% kPersonMarkerCount" in core)
check("SetMarker exists", "bool SetMarker(const std::string& id, int marker)" in core)
check("CycleColor removed", "CycleColor" not in core)
check("field renamed to marker", "int marker = 0;" in core and "int color" not in core)
check("deserialize clamps marker", "entry.marker = ClampPersonMarker(entry.marker);" in core)

marker = (ROOT / "main/ui/common/widgets/person_marker.h").read_text(encoding="utf-8")
check("render seam exists", "inline void PersonMarkerRender(lv_obj_t* dot, int index)" in marker)
check("create delegates to render", "PersonMarkerRender(dot, index);" in marker)
check("set-index re-renders in place", "inline void PersonMarkerSetIndex" in marker)
check("no grayscale shades left", "kShades" not in marker and "PersonMarkerColor" not in marker)
for i in range(8):
    check(f"shape case {i}", re.search(rf"case {i}:", marker) is not None)
check("hollow uses border", "Hollow(dot, LV_RADIUS_CIRCLE, border)" in marker)
check("diamond rotates 45deg", "lv_obj_set_style_transform_rotation(diamond, 450, 0)" in marker)
check("half circle clips child", "lv_obj_set_style_clip_corner(dot, true, 0)" in marker)
check("marker names wired", all(f"LangString_PERSON_MARKER_{i}" in marker for i in range(8)))

tab = (ROOT / "main/ui/apps/settings/settings_person_tab.cc").read_text(encoding="utf-8")
check("action opens picker", "OpenMarkerPicker();" in tab)
check("picker loops 8 markers", "for (int i = 0; i < kPersonMarkerCount; ++i)" in tab)
check("picker highlights current", "i == current ? UiSx(3) : UiSx(1)" in tab)
check("picker renders marker glyph", "PersonMarkerCreate(cell, i);" in tab)
check("picker labels marker name", "PersonMarkerName(i)" in tab)
check("pick applies SetMarker", "core.SetMarker(s_selected_id, marker)" in tab)
check("pick saves and rebuilds", "SaveCore(core);" in tab and "Rebuild();" in tab)
check("no CycleColor call site", "CycleColor" not in tab)

strip = (ROOT / "main/ui/apps/assistant/assistant_person.cc").read_text(encoding="utf-8")
check("strip re-renders marker", "PersonMarkerSetIndex(s_strip_dot, person->marker);" in strip)
check("picker rows use marker field", "PersonMarkerCreate(row, person.marker)" in strip)
check("no color field refs in UI", ".color" not in strip and ".color" not in tab)

lang = (ROOT / "main/assets/lang_home.cc").read_text(encoding="utf-8")
for i in range(8):
    check(f"lang string PERSON_MARKER_{i}", f"X(PERSON_MARKER_{i}," in lang)

print(f"{'ALL PASS' if not failures else 'FAILURES: ' + ', '.join(failures)}")
sys.exit(1 if failures else 0)
