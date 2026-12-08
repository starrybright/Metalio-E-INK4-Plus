// Host tests for per-person conversation content switching (89.19 fix).
// Covers: SD history person tagging/filtering, content-epoch stale-ingest
// rejection, and the switch sequence A -> B(blank) -> A(restore) ->
// default(own records only), modelled with PersonSnapshotStore.
// Build: g++ -std=c++17 -I main tools/person/test_person_switch_content.cc -o /tmp/test_person_switch_content
#include <cstdio>
#include <string>
#include <vector>
#include "ui/apps/assistant/assistant_history_core.h"
#include "ui/apps/assistant/assistant_snapshot_core.h"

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

static std::string Record(const char* person, const char* text) {
    std::string json = "{\"updateComponents\":{\"root\":\"speech\",\"components\":[{\"id\":\"speech\","
                       "\"component\":\"RichText\",\"spans\":[{\"text\":\"";
    json += text;
    json += "\"}]}]}";
    if (person != nullptr) {
        json += ",\"metalio_person\":\"";
        json += person;
        json += "\"";
    }
    json += "}";
    return json;
}

// Minimal model of the firmware switch path: flow owner + snapshot store +
// SD records + content epoch. Mirrors SaveCurrentSnapshot/RestoreSnapshotFor
// semantics after the 89.19 fix.
struct SwitchModel {
    PersonSnapshotStore<std::vector<std::string>> snapshots;
    std::vector<std::string> records;  // SD store JSON records, in order
    std::vector<std::string> flow;     // visible content items (texts)
    std::string owner;
    uint32_t epoch = 0;

    void Ingest(const std::string& text, uint32_t captured_epoch) {
        if (!ContentEpochAccepts(captured_epoch, epoch)) {
            return;  // stale ingest from previous person: dropped
        }
        flow.push_back(text);
        records.push_back(Record(owner.empty() ? "default" : owner.c_str(), text.c_str()));
    }

    void SaveCurrent() {
        if (!PersonSnapshotSaveable(owner)) {
            if (owner == kPersonGuestId) {
                flow.clear();
                ++epoch;
            }
            return;
        }
        snapshots.Save(owner, std::vector<std::string>(flow), flow.size());
        flow.clear();
        ++epoch;  // ClearSession bump
    }

    void Restore(const std::string& person_id) {
        ++epoch;  // RestoreSnapshotFor bump
        owner = person_id;
        auto snap = snapshots.Take(person_id);
        if (snap.has_value()) {
            flow = *snap;
            return;
        }
        flow.clear();
        if (person_id == kPersonDefaultId) {
            for (const auto& rec : records) {
                if (HistoryRecordMatchesPerson(rec.c_str(), kPersonDefaultId)) {
                    flow.push_back(rec);  // replayed record stands for its content
                }
            }
        }
        // Persons/guest without snapshot: blank (no store seeding).
    }

    void SwitchTo(const std::string& person_id) {
        SaveCurrent();
        Restore(person_id);
    }

    bool FlowContains(const std::string& needle) const {
        for (const auto& item : flow) {
            if (item.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }
};

int main() {
    // --- HistoryRecordPerson extraction ---
    Check("tagged p1", HistoryRecordPerson(Record("p1", "x").c_str()) == "p1");
    Check("tagged p2", HistoryRecordPerson(Record("p2", "x").c_str()) == "p2");
    Check("tagged guest", HistoryRecordPerson(Record("guest", "x").c_str()) == "guest");
    Check("untagged is default", HistoryRecordPerson(Record(nullptr, "x").c_str()) == "default");
    Check("null json is default", HistoryRecordPerson(nullptr) == "default");
    Check("spaced tag", HistoryRecordPerson("{\"metalio_person\" : \"p7\"}") == "p7");
    Check("broken tag falls back default", HistoryRecordPerson("{\"metalio_person\":}") == "default");
    Check("empty tag falls back default", HistoryRecordPerson("{\"metalio_person\":\"\"}") == "default");

    // --- HistoryRecordMatchesPerson filtering ---
    const std::string rec_p1 = Record("p1", "coffee");
    const std::string rec_p2 = Record("p2", "tea");
    const std::string rec_def = Record("default", "hello");
    const std::string rec_old = Record(nullptr, "legacy");
    const std::string rec_guest = Record("guest", "anon");
    Check("p1 matches p1", HistoryRecordMatchesPerson(rec_p1.c_str(), "p1"));
    Check("p1 not match p2", !HistoryRecordMatchesPerson(rec_p1.c_str(), "p2"));
    Check("p2 not match default", !HistoryRecordMatchesPerson(rec_p2.c_str(), "default"));
    Check("default matches default", HistoryRecordMatchesPerson(rec_def.c_str(), "default"));
    Check("legacy matches default", HistoryRecordMatchesPerson(rec_old.c_str(), "default"));
    Check("legacy not match p1", !HistoryRecordMatchesPerson(rec_old.c_str(), "p1"));
    Check("guest record matches nobody", !HistoryRecordMatchesPerson(rec_guest.c_str(), "default") &&
                                             !HistoryRecordMatchesPerson(rec_guest.c_str(), "guest"));
    Check("empty target matches nothing", !HistoryRecordMatchesPerson(rec_def.c_str(), ""));

    // --- Content epoch ---
    Check("epoch accepts same", ContentEpochAccepts(3, 3));
    Check("epoch rejects stale", !ContentEpochAccepts(2, 3));
    Check("epoch rejects future", !ContentEpochAccepts(4, 3));

    // --- Switch sequence: A asks, switch B (blank), B asks, back to A, then default ---
    SwitchModel m;
    m.Restore("p1");  // enter as A
    const uint32_t epoch_a = m.epoch;
    m.Ingest("A:coffee", epoch_a);
    Check("A sees own content", m.FlowContains("A:coffee"));

    // Late ingest from A's session arriving after the switch must be dropped.
    m.SwitchTo("p2");
    Check("B blank after switch", m.flow.empty());
    m.Ingest("A:late-reply", epoch_a);
    Check("stale A ingest dropped in B", m.flow.empty());

    m.Ingest("B:tea", m.epoch);
    Check("B sees only own content", m.FlowContains("B:tea") && !m.FlowContains("coffee"));

    m.SwitchTo("p1");
    Check("A restored own content", m.FlowContains("A:coffee") && !m.FlowContains("B:tea"));

    m.SwitchTo("default");
    Check("default sees neither A nor B", !m.FlowContains("coffee") && !m.FlowContains("tea"));
    m.Ingest("D:hello", m.epoch);
    Check("default sees own content", m.FlowContains("D:hello"));

    // Default re-entry without snapshot seeds only default records.
    SwitchModel m2;
    m2.records = {rec_p1, rec_p2, rec_def, rec_old, rec_guest};
    m2.Restore("default");
    Check("default seeding count", m2.flow.size() == 2);
    Check("default seeding excludes p1/p2/guest",
          !m2.FlowContains("coffee") && !m2.FlowContains("tea") && !m2.FlowContains("anon"));

    // Person re-entry without snapshot stays blank even though store has records.
    SwitchModel m3;
    m3.records = {rec_p1, rec_p2};
    m3.Restore("p2");
    Check("person without snapshot blank (no seeding)", m3.flow.empty());

    // Guest content is discarded on switch and never replayed.
    SwitchModel m4;
    m4.Restore("guest");
    m4.Ingest("G:anon", m4.epoch);
    m4.SwitchTo("p1");
    Check("guest content discarded", m4.flow.empty());
    m4.SwitchTo("default");
    Check("guest record not seeded to default", !m4.FlowContains("anon"));

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
