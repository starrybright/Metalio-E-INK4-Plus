// Host tests for Bluetooth fixes (port-94 audit items 6 and 7c):
// firmware version parsing (V1.14.1 / V1.14-beta must not read as
// unsupported) and saved-device JSON per-record tolerance (one bad
// record must not block loading or updating the rest).
//
// Build & run (from repo root; cJSON from managed_components):
//   g++ -std=c++17 -I main -I managed_components/espressif__cjson/cJSON
//       -fsanitize=address,undefined -o /tmp/test_bluetooth_version_devices
//       tools/tests/test_bluetooth_version_devices.cc
//       managed_components/espressif__cjson/cJSON/cJSON.c -lm
//   /tmp/test_bluetooth_version_devices
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "boards/common/audio/bluetooth/bluetooth_version.h"
#include "business/bluetooth/bluetooth_devices_codec.h"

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

static void TestVersion() {
    // Link commands need >= 1.14; device-name config needs >= 1.4.
    Check("V1.14 supports link", BluetoothVersionAtLeast("V1.14", 1, 14));
    Check("V1.14.0 supports link", BluetoothVersionAtLeast("V1.14.0", 1, 14));
    Check("V1.14.1 supports link", BluetoothVersionAtLeast("V1.14.1", 1, 14));
    Check("V1.14.1.2 supports link", BluetoothVersionAtLeast("V1.14.1.2", 1, 14));
    Check("V1.14-beta supports link", BluetoothVersionAtLeast("V1.14-beta", 1, 14));
    Check("V1.14-rc.1 supports link", BluetoothVersionAtLeast("V1.14-rc.1", 1, 14));
    Check("V1.15.0+build5 supports link", BluetoothVersionAtLeast("V1.15.0+build5", 1, 14));
    Check("V1.20 supports link", BluetoothVersionAtLeast("V1.20", 1, 14));
    Check("V2.0 supports link", BluetoothVersionAtLeast("V2.0", 1, 14));
    Check("V2.0-beta supports link", BluetoothVersionAtLeast("V2.0-beta", 1, 14));
    Check("V01.014 supports link", BluetoothVersionAtLeast("V01.014", 1, 14));
    Check("V1.4 supports name config", BluetoothVersionAtLeast("V1.4", 1, 4));
    Check("V1.4.2 supports name config", BluetoothVersionAtLeast("V1.4.2", 1, 4));

    Check("V1.13 no link", !BluetoothVersionAtLeast("V1.13", 1, 14));
    Check("V1.13.9 no link", !BluetoothVersionAtLeast("V1.13.9", 1, 14));
    Check("V1.13-beta no link", !BluetoothVersionAtLeast("V1.13-beta", 1, 14));
    Check("V1.9 numeric not lexical", !BluetoothVersionAtLeast("V1.9", 1, 14));
    Check("V0.99 no link", !BluetoothVersionAtLeast("V0.99", 1, 14));
    Check("V1.3 no name config", !BluetoothVersionAtLeast("V1.3", 1, 4));

    Check("null rejected", !BluetoothVersionAtLeast(nullptr, 1, 14));
    Check("empty rejected", !BluetoothVersionAtLeast("", 1, 14));
    Check("no V rejected", !BluetoothVersionAtLeast("1.14", 1, 14));
    Check("lowercase v rejected", !BluetoothVersionAtLeast("v1.14", 1, 14));
    Check("major only rejected", !BluetoothVersionAtLeast("V1", 1, 14));
    Check("trailing dot rejected", !BluetoothVersionAtLeast("V1.", 1, 14));
    Check("empty patch rejected", !BluetoothVersionAtLeast("V1.14.", 1, 14));
    Check("empty suffix rejected", !BluetoothVersionAtLeast("V1.14-", 1, 14));
    Check("suffix trailing sep rejected", !BluetoothVersionAtLeast("V1.14-beta-", 1, 14));
    Check("glued suffix rejected", !BluetoothVersionAtLeast("V1.14a", 1, 14));
    Check("space rejected", !BluetoothVersionAtLeast("V1.14 beta", 1, 14));
    Check("overflow rejected", !BluetoothVersionAtLeast("V999999.1", 1, 14));
    Check("overflow minor rejected", !BluetoothVersionAtLeast("V1.999999", 1, 14));
}

struct Parsed {
    bool ok = false;
    size_t skipped = 0;
    std::vector<BtDevice> devices;
};

static Parsed Parse(const char* json, size_t max_devices = 16) {
    Parsed result;
    cJSON* root = cJSON_Parse(json);
    if (root == nullptr) {
        return result;
    }
    result.ok = BluetoothParseSavedDevices(root, result.devices, max_devices, &result.skipped);
    cJSON_Delete(root);
    return result;
}

static bool Has(const std::vector<BtDevice>& devices, const char* address) {
    for (const auto& device : devices) {
        if (strcasecmp(device.address, address) == 0) {
            return true;
        }
    }
    return false;
}

static void TestDevices() {
    const auto good = Parse(
        R"({"version":1,"devices":[{"address":"AABBCCDDEEFF","name":"Buds"},)"
        R"({"address":"112233445566","name":"Speaker"}]})");
    Check("good list loads", good.ok && good.devices.size() == 2 && good.skipped == 0);
    Check("good order kept", good.devices.size() == 2 && std::strcmp(good.devices[0].name, "Buds") == 0);

    // One bad record must not take the rest down with it.
    const auto mixed = Parse(
        R"({"version":1,"devices":[)"
        R"({"address":"AABBCCDDEEFF","name":"Buds"},)"
        R"({"address":"ZZZZ","name":"Bad address"},)"
        R"({"name":"No address"},)"
        R"("not an object",)"
        R"(42,)"
        R"({"address":"112233445566","name":"Speaker"},)"
        R"({"address":"aabbccddeeff","name":"Duplicate"}]})");
    Check("mixed list loads good records", mixed.ok && mixed.devices.size() == 2);
    Check("mixed keeps both good", Has(mixed.devices, "AABBCCDDEEFF") && Has(mixed.devices, "112233445566"));
    Check("mixed skipped counted", mixed.skipped == 5);
    Check("duplicate keeps first", mixed.devices.size() == 2 && std::strcmp(mixed.devices[0].name, "Buds") == 0);

    // Name damage keeps the pairing record (address is the identity).
    const auto bad_name = Parse(
        R"({"version":1,"devices":[{"address":"AABBCCDDEEFF","name":123},)"
        R"({"address":"112233445566"}]})");
    Check("bad/missing name keeps device",
          bad_name.ok && bad_name.devices.size() == 2 && bad_name.devices[0].name[0] == '\0' &&
              bad_name.devices[1].name[0] == '\0');

    // Over-long name truncates on a UTF-8 boundary instead of dropping.
    std::string long_name_json = R"({"version":1,"devices":[{"address":"AABBCCDDEEFF","name":")";
    for (int i = 0; i < 30; ++i) {
        long_name_json += "\xE8\x80\xB3";  // 耳, 3 bytes each; 90 bytes total
    }
    long_name_json += R"("}]})";
    const auto long_name = Parse(long_name_json.c_str());
    Check("long name truncated not dropped", long_name.ok && long_name.devices.size() == 1);
    Check("long name fits buffer", long_name.devices.size() == 1 && std::strlen(long_name.devices[0].name) == 63);
    Check("long name utf8 boundary",
          long_name.devices.size() == 1 && std::strlen(long_name.devices[0].name) % 3 == 0);

    // Structural damage still fails closed (write-back would lose data).
    Check("future version rejected", !Parse(R"({"version":2,"devices":[]})").ok);
    Check("devices not array rejected", !Parse(R"({"version":1,"devices":{}})").ok);
    Check("root not object rejected", !Parse(R"([1,2,3])").ok);
    Check("missing devices is empty", Parse(R"({"version":1})").ok);
    Check("missing version tolerated",
          Parse(R"({"devices":[{"address":"AABBCCDDEEFF","name":"Buds"}]})").devices.size() == 1);
    Check("empty list loads", Parse(R"({"version":1,"devices":[]})").ok);

    // Over the cap: keep the first good records, skip the rest.
    std::string many = R"({"version":1,"devices":[)";
    for (int i = 0; i < 20; ++i) {
        char item[64];
        std::snprintf(item, sizeof(item), "%s{\"address\":\"AABBCCDDEE%02X\",\"name\":\"D%d\"}", i ? "," : "", i, i);
        many += item;
    }
    many += "]}";
    const auto capped = Parse(many.c_str());
    Check("over cap keeps first 16", capped.ok && capped.devices.size() == 16 && capped.skipped == 4);

    // Write-back after a mixed load: good records survive, bad ones are gone,
    // and updates (remember/remove) are no longer blocked.
    std::vector<BtDevice> devices = mixed.devices;
    BtDevice fresh{};
    std::strcpy(fresh.address, "FFEEDDCCBBAA");
    std::strcpy(fresh.name, "New Buds");
    Check("remember after mixed load", BluetoothRememberDevice(devices, fresh, 16));
    Check("remember puts new first", devices.size() == 3 && std::strcmp(devices[0].address, "FFEEDDCCBBAA") == 0);
    cJSON* written = BluetoothBuildSavedDevicesJson(devices);
    Check("build json", written != nullptr);
    char* text = written != nullptr ? cJSON_PrintUnformatted(written) : nullptr;
    const auto roundtrip = Parse(text != nullptr ? text : "");
    Check("roundtrip keeps good plus new",
          roundtrip.ok && roundtrip.devices.size() == 3 && roundtrip.skipped == 0 &&
              Has(roundtrip.devices, "AABBCCDDEEFF") && Has(roundtrip.devices, "112233445566") &&
              Has(roundtrip.devices, "FFEEDDCCBBAA"));
    cJSON_free(text);
    cJSON_Delete(written);

    // Remember existing: rename + move to front; unchanged front is a no-op.
    BtDevice renamed{};
    std::strcpy(renamed.address, "112233445566");
    std::strcpy(renamed.name, "Living Speaker");
    Check("remember existing changes", BluetoothRememberDevice(devices, renamed, 16));
    Check("remember existing front+renamed",
          std::strcmp(devices[0].address, "112233445566") == 0 && std::strcmp(devices[0].name, "Living Speaker") == 0);
    Check("remember unchanged front no-op", !BluetoothRememberDevice(devices, renamed, 16));

    // Remove is case-insensitive; removing a missing device is a no-op.
    BtDevice remove{};
    std::strcpy(remove.address, "ffeeddccbbaa");
    Check("remove existing", BluetoothRemoveDevice(devices, remove) && !Has(devices, "FFEEDDCCBBAA"));
    Check("remove missing no-op", !BluetoothRemoveDevice(devices, remove));

    // Remember at cap evicts the oldest.
    std::vector<BtDevice> full = capped.devices;
    Check("remember at cap", BluetoothRememberDevice(full, fresh, 16) && full.size() == 16 &&
                                 std::strcmp(full[0].address, "FFEEDDCCBBAA") == 0 &&
                                 !Has(full, "AABBCCDDEE0F"));
}

int main() {
    TestVersion();
    TestDevices();
    std::printf("bluetooth version/devices: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
