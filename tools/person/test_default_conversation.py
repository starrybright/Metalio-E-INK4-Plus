#!/usr/bin/env python3
"""Static contract checks for the selectable default conversation (89.9)
and the PIN pad press-to-input fix.

Pins: core default_id=="default" semantics (resolve/fallback/PIN gate/
deserialize repair), picker default row with last-topic registration,
settings three-mode rows + chooser option + readonly management row with
memory view/clear, and PIN keys on LV_EVENT_PRESSED with cancel on CLICKED.
"""
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
failures = []


def check(name, cond):
    print(("PASS: " if cond else "FAIL: ") + name)
    if not cond:
        failures.append(name)


core = (ROOT / "main/business/conversation/person_store_core.h").read_text(encoding="utf-8")
check("DefaultIsConversation helper", "bool DefaultIsConversation() const" in core)
check("explicit default resolves", "if (current == kPersonDefaultId)" in core)
check("SetDefault accepts default", "id != kPersonDefaultId && Find(id) == nullptr" in core)
check("fallback fixed conversation", "if (DefaultIsConversation())" in core)
check("pin gate excludes default conversation",
      "ask_each_time_ || default_id_.empty() || DefaultIsConversation()" in core)
check("deserialize keeps default id", "parsed.default_id_ != kPersonDefaultId" in core)

picker = (ROOT / "main/ui/apps/assistant/assistant_person.cc").read_text(encoding="utf-8")
check("picker default row picks default", "PickPerson(kPersonDefaultId)" in picker)
check("picker default topic registered", "s_topic_labels.emplace_back(kPersonDefaultId, topic);" in picker)
check("picker default row current state", "current == kPersonDefaultId" in picker)
check("strip name default fallback", "return LangString_PERSON_DEFAULT_NAME;" in picker)

tab = (ROOT / "main/ui/apps/settings/settings_person_tab.cc").read_text(encoding="utf-8")
check("three mode rows", "LangString_PERSON_MODE_FIXED_DEFAULT" in tab and "OnModeClicked, 2" in tab)
check("fixed conversation mode sets default", "core.SetDefault(kPersonDefaultId);" in tab)
check("chooser offers default conversation", "OpenDefaultConversationActions" in tab)
check("management readonly default row", "OpenDefaultConversationActions(); }" in tab)
check("memory name helper allows default", "SelectedDisplayName" in tab and
      "s_selected_id == kPersonDefaultId" in tab)
check("default row badge when fixed", "core.DefaultIsConversation() ? LangString_PERSON_DEFAULT_BADGE" in tab)

pin = (ROOT / "main/ui/common/widgets/pin_pad.cc").read_text(encoding="utf-8")
check("pin keys pressed", "lv_obj_add_event_cb(btn, OnKey, LV_EVENT_PRESSED, state);" in pin)
check("pin keys not clicked", "OnKey, LV_EVENT_CLICKED" not in pin)
check("cancel stays clicked", pin.count("LV_EVENT_CLICKED") == 1)
check("no long-press repeat path", "LV_EVENT_LONG_PRESSED" not in pin)
check("complete deferred async", "lv_async_call(CompleteAsync, args)" in pin)
check("completed flag guards reentry", "state->completed = true;" in pin and "state->completed = false;" in pin)

lang = (ROOT / "main/assets/lang_home.cc").read_text(encoding="utf-8")
check("lang fixed default mode", "X(PERSON_MODE_FIXED_DEFAULT," in lang)

print(f"{'ALL PASS' if not failures else 'FAILURES: ' + ', '.join(failures)}")
sys.exit(1 if failures else 0)
