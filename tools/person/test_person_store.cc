// Host tests for PersonStoreCore (person picker phase 2).
// Build: g++ -std=c++17 -I main tools/person/test_person_store.cc -o /tmp/test_person_store
#include <cstdio>
#include <string>
#include "business/conversation/person_store_core.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

int main() {
    PersonStoreCore store;

    // Empty store: protocol id falls back to "default", no entry picker.
    Check("empty fallback default", store.ResolveProtocolPersonId("") == "default");
    Check("empty no picker", !store.NeedsEntryPicker());
    Check("guest default enabled", store.ResolveProtocolPersonId("guest") == "guest");

    // Add persons: stable sequential ids, first becomes default.
    const std::string p1 = store.AddPerson("Abel");
    const std::string p2 = store.AddPerson(" 媽媽 ");
    Check("add p1", p1 == "p1");
    Check("add p2 trimmed", p2 == "p2" && store.Find("p2")->name == "媽媽");
    Check("first is default", store.DefaultId() == "p1");
    Check("colors cycle", store.Find("p1")->color == 0 && store.Find("p2")->color == 1);

    // Rename + sanitize.
    Check("rename ok", store.RenamePerson("p2", "阿母") && store.Find("p2")->name == "阿母");
    Check("rename empty rejected", !store.RenamePerson("p2", "   "));
    Check("rename missing rejected", !store.RenamePerson("p9", "x"));
    Check("sanitize strips controls", PersonStoreCore::SanitizeName("a\tb\nc") == "abc");

    // Default switching + resolution.
    Check("set default", store.SetDefault("p2") && store.ResolveProtocolPersonId("") == "p2");
    Check("current wins", store.ResolveProtocolPersonId("p1") == "p1");
    Check("unknown current falls back", store.ResolveProtocolPersonId("p9") == "p2");

    // Ask-each-time + guest toggle.
    store.SetAskEachTime(true);
    Check("picker needed", store.NeedsEntryPicker());
    store.SetGuestEnabled(false);
    Check("guest disabled falls back", store.ResolveProtocolPersonId("guest") == "p2");
    store.SetGuestEnabled(true);

    // Color cycling wraps.
    for (int i = 0; i < kPersonColorCount; ++i) {
        store.CycleColor("p1");
    }
    Check("color wraps", store.Find("p1")->color == 0);

    // Remove default: default falls to first remaining; ids never reused.
    Check("remove default", store.RemovePerson("p2") && store.DefaultId() == "p1");
    const std::string p3 = store.AddPerson("小明");
    Check("id not reused", p3 == "p3");

    // Serialize/deserialize round-trip.
    const std::string text = store.Serialize();
    PersonStoreCore restored;
    Check("roundtrip parses", restored.Deserialize(text));
    Check("roundtrip persons", restored.Persons().size() == 2 && restored.Find("p3")->name == "小明");
    Check("roundtrip flags", restored.AskEachTime() && restored.GuestEnabled() && restored.DefaultId() == "p1");
    Check("roundtrip next seq", restored.AddPerson("新") == "p4");

    // Corrupt inputs rejected without clobbering.
    PersonStoreCore keep;
    keep.AddPerson("Abel");
    Check("bad header rejected", !keep.Deserialize("v9\nnext=2\n"));
    Check("bad line rejected", !keep.Deserialize("v1\nbroken-line\n"));
    Check("state kept after reject", keep.Persons().size() == 1 && keep.DefaultId() == "p1");

    // v1 payloads (phase 2, no PIN field) still parse after the v2 upgrade.
    PersonStoreCore legacy;
    Check("v1 parses", legacy.Deserialize("v1\nnext=2\ndefault=p1\nask=0\nguest=1\np1\t0\tAbel\n"));
    Check("v1 has no pin", !legacy.HasPin("p1"));
    Check("v1 reserializes as v2", legacy.Serialize().rfind("v2\n", 0) == 0);

    // PIN: format, set/verify, salt separation, clear.
    Check("pin format digits", PersonStoreCore::PinFormatValid("0123"));
    Check("pin format short rejected", !PersonStoreCore::PinFormatValid("123"));
    Check("pin format long rejected", !PersonStoreCore::PinFormatValid("12345"));
    Check("pin format alpha rejected", !PersonStoreCore::PinFormatValid("12a4"));
    Check("pin format empty rejected", !PersonStoreCore::PinFormatValid(""));
    PersonStoreCore pins;
    pins.AddPerson("Abel");
    pins.AddPerson("媽媽");
    Check("no pin initially", !pins.HasPin("p1") && !pins.VerifyPin("p1", "1234"));
    Check("set pin bad format rejected", !pins.SetPin("p1", "12"));
    Check("set pin ok", pins.SetPin("p1", "1234") && pins.HasPin("p1"));
    Check("verify correct pin", pins.VerifyPin("p1", "1234"));
    Check("verify wrong pin", !pins.VerifyPin("p1", "1235"));
    Check("verify malformed pin", !pins.VerifyPin("p1", "123"));
    Check("pin not stored plaintext", pins.Find("p1")->pin_hash != "1234" && pins.Find("p1")->pin_hash.size() == 64);
    Check("same pin different person different hash",
          pins.SetPin("p2", "1234") && pins.Find("p1")->pin_hash != pins.Find("p2")->pin_hash);
    Check("sha256 known vector", PersonStoreCore::PinHashFor("p1", "1234") ==
                                      "120af3f5779f911b4e3c564e335fbcacd2d3efc8372ba42f36e11585afbe7c62");
    Check("change pin", pins.SetPin("p1", "9876") && pins.VerifyPin("p1", "9876") && !pins.VerifyPin("p1", "1234"));
    Check("clear pin", pins.ClearPin("p1") && !pins.HasPin("p1") && !pins.VerifyPin("p1", "9876"));
    Check("set pin missing person rejected", !pins.SetPin("p9", "1234"));

    // PIN survives serialization round-trip; corrupt hash degrades to no-PIN.
    PersonStoreCore pin_restored;
    Check("pin roundtrip parses", pin_restored.Deserialize(pins.Serialize()));
    Check("pin roundtrip verifies", pin_restored.VerifyPin("p2", "1234"));
    PersonStoreCore pin_corrupt;
    Check("corrupt hash parses", pin_corrupt.Deserialize(
                                     "v2\nnext=2\ndefault=p1\nask=0\nguest=1\np1\t0\tAbel\tnot-a-hash\n"));
    Check("corrupt hash becomes no pin", !pin_corrupt.HasPin("p1"));

    // Entry PIN gate: fixed default with PIN requires verification; ask mode defers to picker.
    PersonStoreCore entry;
    entry.AddPerson("Abel");
    Check("entry no pin no gate", !entry.EntryRequiresPin());
    entry.SetPin("p1", "1234");
    Check("entry pin gate on", entry.EntryRequiresPin());
    entry.SetAskEachTime(true);
    Check("ask mode defers gate to picker", !entry.EntryRequiresPin());
    entry.SetAskEachTime(false);
    entry.ClearPin("p1");
    Check("entry gate off after clear", !entry.EntryRequiresPin());

    // Attempt tracker: third failure exhausts, reset restores.
    PinAttemptTracker tracker;
    Check("attempt 1 not exhausted", !tracker.RegisterFailure() && tracker.Remaining() == 2);
    Check("attempt 2 not exhausted", !tracker.RegisterFailure() && tracker.Remaining() == 1);
    Check("attempt 3 exhausted", tracker.RegisterFailure() && tracker.Remaining() == 0);
    tracker.Reset();
    Check("attempt reset", tracker.Remaining() == 3 && !tracker.RegisterFailure());

    // Dangling default repaired; next_seq raised above existing ids.
    PersonStoreCore repaired;
    Check("repair parses", repaired.Deserialize("v1\nnext=1\ndefault=p9\nask=0\nguest=1\np7\t2\t七\n"));
    Check("dangling default repaired", repaired.DefaultId() == "p7");
    Check("next seq raised", repaired.AddPerson("八") == "p8");

    // Name truncation keeps UTF-8 boundary.
    const std::string long_name = PersonStoreCore::SanitizeName(std::string(40, 'a') + "媽媽媽媽");
    Check("truncate ascii+utf8", long_name.size() <= kPersonNameMaxBytes);
    const std::string utf8_name = PersonStoreCore::SanitizeName("媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽媽");
    Check("truncate utf8 boundary", utf8_name.size() == 36 && utf8_name.size() % 3 == 0);

    // Capacity cap.
    PersonStoreCore full;
    for (size_t i = 0; i < kPersonMaxCount; ++i) {
        full.AddPerson("人" + std::to_string(i));
    }
    Check("cap enforced", full.AddPerson("超額").empty() && full.Persons().size() == kPersonMaxCount);

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
