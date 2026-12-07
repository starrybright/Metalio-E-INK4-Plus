// Host tests for PersonSnapshotStore (per-person conversation content retention, 89.8).
// Build: g++ -std=c++17 -I main tools/person/test_person_snapshots.cc -o /tmp/test_person_snapshots
#include <cstdio>
#include <string>
#include <vector>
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

using Payload = std::vector<int>;

static Payload MakePayload(int base, size_t n) {
    Payload p;
    for (size_t i = 0; i < n; ++i) {
        p.push_back(base + static_cast<int>(i));
    }
    return p;
}

int main() {
    // Saveable decisions: guest and empty rejected, default and persons accepted.
    Check("guest not saveable", !PersonSnapshotSaveable("guest"));
    Check("empty not saveable", !PersonSnapshotSaveable(""));
    Check("default saveable", PersonSnapshotSaveable("default"));
    Check("person saveable", PersonSnapshotSaveable("p1"));

    // Strip switch visibility: hidden with no people, shown with >=1.
    Check("switch hidden no people", !PersonStripSwitchVisible(0));
    Check("switch shown one person", PersonStripSwitchVisible(1));
    Check("switch shown many", PersonStripSwitchVisible(8));

    PersonSnapshotStore<Payload> store;

    // Save + take round-trip (move semantics: take removes).
    Check("save p1", store.Save("p1", MakePayload(100, 3), 3));
    Check("has p1", store.Has("p1"));
    Check("total items 3", store.TotalItems() == 3);
    auto taken = store.Take("p1");
    Check("take p1 content", taken.has_value() && taken->size() == 3 && (*taken)[0] == 100 && (*taken)[2] == 102);
    Check("take removes", !store.Has("p1") && store.TotalItems() == 0);
    Check("take missing empty", !store.Take("p1").has_value());

    // Guest save rejected, nothing stored.
    Check("guest save rejected", !store.Save("guest", MakePayload(0, 5), 5));
    Check("guest not stored", !store.Has("guest") && store.Count() == 0);

    // Default conversation snapshot (89.9): switch person -> default -> person
    // restores each side's content; default is retained like a person.
    Check("save default", store.Save("default", MakePayload(200, 2), 2));
    Check("save p1 again", store.Save("p1", MakePayload(300, 4), 4));
    auto default_taken = store.Take("default");
    Check("take default content", default_taken.has_value() && (*default_taken)[0] == 200);
    Check("p1 retained while on default", store.Has("p1"));
    auto p1_taken = store.Take("p1");
    Check("take p1 after default", p1_taken.has_value() && (*p1_taken)[0] == 300);

    // Re-save replaces items accounting.
    store.Save("p2", MakePayload(0, 10), 10);
    store.Save("p2", MakePayload(0, 4), 4);
    Check("resave items replaced", store.TotalItems() == 4 && store.Count() == 1);

    // Discard removes and accounts.
    store.Discard("p2");
    Check("discard removes", !store.Has("p2") && store.TotalItems() == 0);
    store.Discard("p2");  // no-op, must not crash
    Check("discard missing ok", store.Count() == 0);

    // LRU eviction by total items cap: fill beyond cap, oldest evicted, newest kept.
    PersonSnapshotStore<Payload> capped;
    const size_t chunk = kPersonSnapshotMaxTotalItems / 2 + 100;  // two chunks exceed cap
    capped.Save("p1", MakePayload(0, 1), chunk);
    capped.Save("p2", MakePayload(0, 1), chunk);
    Check("lru evicts oldest over cap", !capped.Has("p1") && capped.Has("p2"));
    Check("cap total respected", capped.TotalItems() <= kPersonSnapshotMaxTotalItems);

    // Touch order: re-saving refreshes LRU position.
    PersonSnapshotStore<Payload> lru;
    lru.Save("p1", MakePayload(0, 1), 1900);
    lru.Save("p2", MakePayload(0, 1), 100);
    lru.Save("p1", MakePayload(0, 1), 1900);  // refresh p1 (total 2000)
    lru.Save("p3", MakePayload(0, 1), 2100);  // total 4100 > 4000 -> evict LRU (p2, 100) -> 4000
    Check("lru evicts least recent", !lru.Has("p2") && lru.Has("p1") && lru.Has("p3"));

    // Single oversized snapshot kept (never evict just-saved).
    PersonSnapshotStore<Payload> big;
    big.Save("p1", MakePayload(0, 1), kPersonSnapshotMaxTotalItems + 500);
    Check("oversized single kept", big.Has("p1"));

    // Entry-count cap: more than max entries evicts oldest.
    PersonSnapshotStore<Payload> many;
    for (size_t i = 1; i <= kPersonSnapshotMaxEntries + 2; ++i) {
        many.Save("p" + std::to_string(i), MakePayload(0, 1), 1);
    }
    Check("entry cap respected", many.Count() == kPersonSnapshotMaxEntries);
    Check("entry cap evicts oldest", !many.Has("p1") && !many.Has("p2") && many.Has("p11"));

    // Default snapshot independent from persons.
    PersonSnapshotStore<Payload> mixed;
    mixed.Save("default", MakePayload(7, 2), 2);
    mixed.Save("p1", MakePayload(9, 2), 2);
    auto def = mixed.Take("default");
    Check("default independent", def.has_value() && (*def)[0] == 7 && mixed.Has("p1"));

    std::printf("TOTAL: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
