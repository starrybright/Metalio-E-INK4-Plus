#!/usr/bin/env python3
"""Source-contract tests for the 89.19 per-person content-switch fix.

Asserts the wiring that host C++ tests cannot reach (LVGL/A2UI/ingest):
- SD records are tagged with the current person at persist time.
- Replay filters records by person tag.
- Ingest captures the content epoch and stale chunks are dropped.
- Switch/clear resets the A2UI component registry.
- RestoreSnapshotFor explicitly repaints blank for no-snapshot persons.
Run: python3 tools/person/test_switch_content.py
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
failures = []


def check(name, condition):
    print(("PASS: " if condition else "FAIL: ") + name)
    if not condition:
        failures.append(name)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


ingest = read("main/ui/apps/assistant/assistant_ingest.cc")
flow = read("main/ui/apps/assistant/assistant_flow.cc")
person = read("main/ui/apps/assistant/assistant_person.cc")
render = read("main/ui/apps/assistant/assistant_render.cc")
a2ui_h = read("main/ui/common/drawing/a2ui/a2ui.h")
a2ui_render_c = read("main/ui/common/drawing/a2ui/a2ui_render.c")

# Persist-time person tagging.
check("persist tags metalio_person", "kHistoryPersonField" in ingest and "AssistantPerson_HistoryOwner" in ingest)
check("persist removes tag after print", "cJSON_DeleteItemFromObject(msg, kHistoryPersonField)" in ingest)
check("history owner accessor defined", "std::string AssistantPerson_HistoryOwner()" in person)

# Replay filtering.
check("replay filters by person", "HistoryRecordMatchesPerson(json, a->person_id)" in flow)
check("replay takes person_id", "Assistant_ReplayHistoryFromStore(const std::string& person_id)" in flow)
check("default branch replays default only", "Assistant_ReplayHistoryFromStore(kPersonDefaultId)" in person)

# Content epoch stale-ingest rejection.
check("ingest captures epoch at entry", "const uint32_t epoch = Assistant_ContentEpoch();" in ingest)
check("queue drops stale epoch", "ContentEpochAccepts(epoch, Assistant_State().stream.content_epoch)" in flow)
check("coalesce timer drops stale epoch", "ContentEpochAccepts(Assistant_State().stream.coalesce_epoch" in flow)
check("clear bumps epoch", "Assistant_BumpContentEpoch();" in flow.split("void Assistant_ClearSession()")[1][:400])
check("restore bumps epoch", "Assistant_BumpContentEpoch();" in person.split("static void RestoreSnapshotFor")[1][:400])

# A2UI registry reset on clear/switch.
check("a2ui_reset_surface declared", "void a2ui_reset_surface(void);" in a2ui_h)
check("a2ui render reset clears nodes", "void a2ui_render_reset(void)" in a2ui_render_c and "clear_nodes();" in a2ui_render_c.split("void a2ui_render_reset(void)")[1][:200])
check("clear session resets surface", "a2ui_reset_surface();" in flow.split("void Assistant_ClearSession()")[1][:3000])
check("empty render resets surface", "a2ui_reset_surface();" in render)

# Explicit blank repaint for no-snapshot restore branches.
restore_body = person.split("static void RestoreSnapshotFor")[1].split("void AssistantPerson_OnSessionCleared")[0]
check("no-snapshot person repaints blank", restore_body.count("Assistant_RenderCurrentPage();") >= 3)
check("no-snapshot branch renders after idle hint", "Assistant_ShowIdleHint();\n    Assistant_RenderCurrentPage();" in restore_body)

print()
if failures:
    print(f"{len(failures)} FAILED: {failures}")
    sys.exit(1)
print("ALL PASS")
