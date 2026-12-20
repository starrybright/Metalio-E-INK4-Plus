// Host round-trip tests for UserConfig SD mirror export/import.
//
// Build & run (from repo root):
//   g++ -std=c++17 -fsanitize=address,undefined \
//       -I tools/user_config/host_stubs -I tools/user_config \
//       -I main -I main/sysmgmt/storage \
//       -I managed_components/espressif__cjson/cJSON \
//       -o /tmp/test_user_config_roundtrip \
//       tools/user_config/test_user_config_roundtrip.cc \
//       tools/user_config/fake_env.cc \
//       main/sysmgmt/storage/user_config.cc \
//       managed_components/espressif__cjson/cJSON/cJSON.c
//   /tmp/test_user_config_roundtrip <scenario>
//
// Scenarios: export_fresh, import_missing_keys, import_corrected,
//            corrupt_defaults, export_backfill, ime_prefs, ime_missing_keys,
//            migration_existing, migration_fresh, migration_target_exists
//
// v2.0.94: language/setup_done/provider/xz/sh moved to Board scope with
// renamed NVS namespaces (ui_global/chat_cloud_gl on GLOBAL). PreloadGoodNvs
// writes the OLD namespaces, simulating a pre-94 device: UserConfigInitialize
// must copy them over (old values retained) and auto-mark setup_done.
#include <cstdio>
#include <cstring>
#include <string>

#include <cJSON.h>

#include "config.h"
#include "fake_env.h"
#include "infra/storage/sd_paths.h"
#include "user_config.h"

static int failures = 0;

static void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    } else {
        std::printf("ok: %s\n", what);
    }
}

static const char* kUrl = "https://xz-58jqye.msdo.app/xiaozhi/ota/";

static void PreloadGoodNvs() {
    FakeNvsSetStr("ui", "language", "zh-TW");
    FakeNvsSetI32("chat_cloud", "provider", 1);
    FakeNvsSetStr("chat_cloud", "xz_ota_url", kUrl);
    FakeNvsSetU8("ota", "manual_confirm", 0);  // non-default: detects overwrite
    FakeNvsSetStr("reader", "font", "shseriftc-medium_40_2.ef");
    FakeNvsSetI32("frontlight", "warmth", 100);
    FakeNvsSetI32("audio", "output_volume", 50);
}

static cJSON* LoadSysConfig() {
    std::string content;
    if (!FakeSdReadFile(SD_PATH_SYS_CONFIG, content)) return nullptr;
    return cJSON_Parse(content.c_str());
}

static cJSON* Shared(cJSON* root, const char* ns, const char* key) {
    cJSON* shared = cJSON_GetObjectItemCaseSensitive(root, "shared");
    cJSON* group = cJSON_GetObjectItemCaseSensitive(shared, ns);
    return cJSON_GetObjectItemCaseSensitive(group, key);
}

static cJSON* BoardGroup(cJSON* root, const char* ns, const char* key) {
    cJSON* boards = cJSON_GetObjectItemCaseSensitive(root, "boards");
    cJSON* board = cJSON_GetObjectItemCaseSensitive(boards, BOARD_TYPE);
    cJSON* group = cJSON_GetObjectItemCaseSensitive(board, ns);
    return cJSON_GetObjectItemCaseSensitive(group, key);
}

static bool JsonBoardStrEq(cJSON* root, const char* ns, const char* key, const char* expected) {
    cJSON* v = BoardGroup(root, ns, key);
    return cJSON_IsString(v) && std::strcmp(v->valuestring, expected) == 0;
}

static bool JsonBoardIntEq(cJSON* root, const char* ns, const char* key, int expected) {
    cJSON* v = BoardGroup(root, ns, key);
    return cJSON_IsNumber(v) && v->valueint == expected;
}

static bool JsonStrEq(cJSON* root, const char* ns, const char* key, const char* expected) {
    cJSON* v = Shared(root, ns, key);
    return cJSON_IsString(v) && std::strcmp(v->valuestring, expected) == 0;
}

static bool JsonIntEq(cJSON* root, const char* ns, const char* key, int expected) {
    cJSON* v = Shared(root, ns, key);
    return cJSON_IsNumber(v) && v->valueint == expected;
}

static bool JsonBoolEq(cJSON* root, const char* ns, const char* key, bool expected) {
    cJSON* v = Shared(root, ns, key);
    return cJSON_IsBool(v) && (cJSON_IsTrue(v) != 0) == expected;
}

static bool JsonHasKey(cJSON* root, const char* ns, const char* key) {
    return Shared(root, ns, key) != nullptr;
}

static void CheckNvsGood(const char* stage) {
    std::string s;
    int32_t i = -1;
    uint8_t u = 255;
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%s: NVS language zh-TW (ui_global)", stage);
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW", buf);
    std::snprintf(buf, sizeof(buf), "%s: NVS provider 1 (chat_cloud_gl)", stage);
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 1, buf);
    std::snprintf(buf, sizeof(buf), "%s: NVS xz_ota_url preserved (chat_cloud_gl)", stage);
    Check(FakeNvsGetStr("chat_cloud_gl", "xz_ota_url", s) && s == kUrl, buf);
    std::snprintf(buf, sizeof(buf), "%s: old namespaces retained", stage);
    Check(FakeNvsGetStr("ui", "language", s) && s == "zh-TW" &&
              FakeNvsGetI32("chat_cloud", "provider", i) && i == 1,
          buf);
    std::snprintf(buf, sizeof(buf), "%s: NVS manual_confirm 0 preserved", stage);
    Check(FakeNvsGetU8("ota", "manual_confirm", u) && u == 0, buf);
    std::snprintf(buf, sizeof(buf), "%s: NVS reader font shseriftc", stage);
    Check(FakeNvsGetStr("reader", "font", s) && s == "shseriftc-medium_40_2.ef", buf);
}

// All Shared-scope kFields keys expected in sys_config.json.
static const char* kExpectedShared[][2] = {
    {"ime", "zhuyin"}, {"ime", "pinyin"}, {"ime", "english"},
    {"display", "dark"}, {"display", "card_style"},
    {"display", "system_font"}, {"display", "haptic"}, {"display", "haptic_lvl"},
    {"display", "sd_log"}, {"frontlight", "brightness"}, {"frontlight", "warmth"},
    {"frontlight", "cct"}, {"audio", "output_volume"}, {"reader", "font"},
    {"reader", "font_size"}, {"reader", "spacing"}, {"reader", "para_gap"},
    {"reader", "margin"}, {"reader", "para_px"}, {"reader", "letter_px"},
    {"reader", "line_px"}, {"reader", "margin_px"}, {"reader", "margin_top"},
    {"reader", "margin_bottom"}, {"reader", "margin_left"}, {"reader", "margin_right"},
    {"reader", "indent_ch"}, {"reader", "aa"}, {"reader", "aa_strength"},
    {"reader", "underline"}, {"reader", "ul_offset"}, {"reader", "writing_mode"},
    {"reader", "text_dir"}, {"reader", "text_align"}, {"reader", "orient"},
    {"reader", "inline_images"}, {"reader", "background"}, {"reader", "foot_msk"},
    {"reader", "foot_layout"}, {"reader", "foot_positions"}, {"reader", "hide_prog"},
    {"reader", "page_turn"}, {"reader", "auto_turn_s"}, {"reader", "auto_turn"},
    {"reader", "shake_turn"},
    {"reader", "shake_level5"}, {"reader", "tap_zones"}, {"reader", "shelf_view"},
    {"reader", "shelf_pct"}, {"power", "cpu_mode"}, {"power", "net_grace_s"},
    {"power", "standby_off_s"}, {"wifi", "user_enabled"}, {"network", "type"},
    {"network", "cell_enabled"}, {"network", "sim_slot"}, {"network", "hardware"},
    {"pager", "enabled"}, {"pager", "devices"}, {"wallpaper", "shutdown"},
    {"wallpaper", "standby"}, {"wallpaper", "reading"}, {"wallpaper", "off_overlay"},
    {"wallpaper", "stb_overlay"}, {"clock", "offset"}, {"clock", "timezone"},
    {"ota", "skip_ver"}, {"ota", "manual_confirm"},
    {"app_store", "server"},
};

static void CheckExportComplete(cJSON* root) {
    int missing = 0;
    for (const auto& e : kExpectedShared) {
        if (!JsonHasKey(root, e[0], e[1])) {
            ++missing;
            std::printf("FAIL: export missing %s.%s\n", e[0], e[1]);
        }
    }
    Check(missing == 0, "export contains all shared kFields keys");
}

static int ScenarioExportFresh() {
    PreloadGoodNvs();
    UserConfigInitialize();
    cJSON* root = LoadSysConfig();
    Check(root != nullptr, "sys_config.json created");
    if (root) {
        CheckExportComplete(root);
        Check(JsonBoardStrEq(root, "ui", "language", "zh-TW"), "export board language zh-TW");
        Check(JsonBoardIntEq(root, "ui", "setup_done", 0), "export board setup_done auto-marked 0");
        Check(JsonBoardIntEq(root, "chat_cloud", "provider", 1), "export board provider 1");
        Check(JsonBoardStrEq(root, "chat_cloud", "xz_ota_url", kUrl), "export board xz_ota_url");
        Check(JsonBoolEq(root, "ota", "manual_confirm", false), "export manual_confirm false");
        Check(JsonStrEq(root, "reader", "font", "shseriftc-medium_40_2.ef"), "export reader font");
        Check(JsonIntEq(root, "frontlight", "warmth", 100), "export warmth 100");
        cJSON_Delete(root);
    }
    CheckNvsGood("after first sync");
    // Simulate reboot: fresh mount generation re-imports the mirror.
    FakeSdBumpGeneration();
    UserConfigRetry();
    CheckNvsGood("after reboot import");
    return failures;
}

static const char* kAbelLikeJson = R"JSON({
  "version": 1,
  "shared": {
    "ui": {"language": "zh-CN"},
    "chat_cloud": {"provider": 0, "xz_tts": true, "yx_tts": true},
    "ota": {"skip_ver": ""},
    "reader": {"font": "misans_40_2.ef", "font_size": 0}
  }
})JSON";

static int ScenarioImportMissingKeys() {
    PreloadGoodNvs();
    Check(FakeSdWriteFile(SD_PATH_SYS_CONFIG, kAbelLikeJson), "write abel-like json");
    UserConfigInitialize();
    std::string s;
    uint8_t u = 255;
    int32_t i = -1;
    Check(FakeNvsGetStr("chat_cloud_gl", "xz_ota_url", s) && s == kUrl,
          "missing xz_ota_url key does not erase NVS url");
    Check(FakeNvsGetU8("ota", "manual_confirm", u) && u == 0,
          "missing manual_confirm key does not overwrite NVS");
    // v2.0.94: shared ui/chat_cloud groups are stripped on sync; the
    // migrated NVS values win over the stale shared JSON values.
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 1,
          "stale shared provider 0 does not overwrite migrated provider 1");
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW",
          "stale shared language zh-CN does not overwrite migrated zh-TW");
    return failures;
}

static const char* kCorrectedJson = R"JSON({
  "version": 1,
  "shared": {
    "ota": {"skip_ver": "", "manual_confirm": true},
    "reader": {"font": "shseriftc-medium_40_2.ef", "font_size": 0}
  },
  "boards": {
    "metalio-e-ink4-plus-global": {
      "ui": {"language": "zh-TW", "setup_done": 0},
      "chat_cloud": {"provider": 3, "xz_ota_url": "https://xz-58jqye.msdo.app/xiaozhi/ota/", "sh_ota_url": "https://xz-58jqye.msdo.app/xiaozhi/ota/", "xz_tts": true, "yx_tts": true, "sh_tts": false}
    }
  }
})JSON";

static int ScenarioImportCorrected() {
    Check(FakeSdWriteFile(SD_PATH_SYS_CONFIG, kCorrectedJson), "write corrected json");
    UserConfigInitialize();
    std::string s;
    int32_t i = -1;
    uint8_t u = 255;
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW", "import language zh-TW");
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 3, "import provider 3 (selfhost)");
    Check(FakeNvsGetStr("chat_cloud_gl", "xz_ota_url", s) && s == kUrl, "import xz_ota_url");
    Check(FakeNvsGetStr("chat_cloud_gl", "sh_ota_url", s) && s == kUrl, "import sh_ota_url");
    Check(FakeNvsGetU8("ota", "manual_confirm", u) && u == 1, "import manual_confirm true");
    Check(FakeNvsGetStr("reader", "font", s) && s == "shseriftc-medium_40_2.ef", "import reader font");
    return failures;
}

static int ScenarioCorruptDefaults() {
    PreloadGoodNvs();
    Check(FakeSdWriteFile(SD_PATH_SYS_CONFIG, "{broken json"), "write corrupt json");
    UserConfigInitialize();
    int32_t i = -1;
    std::string s;
    // Damaged file keeps the original defaults-recovery behavior.
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 2, "corrupt file applies provider default 2");
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW", "corrupt file applies language default zh-TW");
    cJSON* root = LoadSysConfig();
    Check(root != nullptr, "corrupt file rewritten");
    if (root) {
        CheckExportComplete(root);
        cJSON_Delete(root);
    }
    return failures;
}

static int ScenarioExportBackfill() {
    PreloadGoodNvs();
    Check(FakeSdWriteFile(SD_PATH_SYS_CONFIG, kAbelLikeJson), "write abel-like json");
    UserConfigInitialize();
    cJSON* root = LoadSysConfig();
    Check(root != nullptr, "sys_config.json readable after sync");
    if (root) {
        Check(BoardGroup(root, "chat_cloud", "xz_ota_url") != nullptr, "backfill adds board xz_ota_url key");
        Check(JsonBoardStrEq(root, "chat_cloud", "xz_ota_url", kUrl), "backfill board xz_ota_url from NVS");
        Check(!JsonHasKey(root, "chat_cloud", "provider"), "stale shared chat_cloud group stripped");
        Check(JsonHasKey(root, "ota", "manual_confirm"), "backfill adds manual_confirm key");
        Check(JsonBoolEq(root, "ota", "manual_confirm", false), "backfill manual_confirm from NVS");
        cJSON_Delete(root);
    }
    std::string s;
    Check(FakeNvsGetStr("chat_cloud_gl", "xz_ota_url", s) && s == kUrl, "backfill keeps NVS url");
    return failures;
}

static int ScenarioImePrefs() {
    PreloadGoodNvs();
    // Non-default IME selection: zhuyin+english only (pinyin off).
    FakeNvsSetU8("ime", "zhuyin", 1);
    FakeNvsSetU8("ime", "pinyin", 0);
    FakeNvsSetU8("ime", "english", 1);
    UserConfigInitialize();
    cJSON* root = LoadSysConfig();
    Check(root != nullptr, "ime: sys_config.json created");
    if (root) {
        Check(JsonBoolEq(root, "ime", "zhuyin", true), "ime: export zhuyin true");
        Check(JsonBoolEq(root, "ime", "pinyin", false), "ime: export pinyin false");
        Check(JsonBoolEq(root, "ime", "english", true), "ime: export english true");
        cJSON_Delete(root);
    }
    // Reboot import: mirror values round-trip back into NVS.
    FakeSdBumpGeneration();
    UserConfigRetry();
    uint8_t u = 255;
    Check(FakeNvsGetU8("ime", "pinyin", u) && u == 0, "ime: reboot import keeps pinyin off");
    Check(FakeNvsGetU8("ime", "zhuyin", u) && u == 1, "ime: reboot import keeps zhuyin on");
    return failures;
}

static const char* kImeMissingJson = R"JSON({
  "version": 1,
  "shared": {
    "ui": {"language": "zh-TW"},
    "ime": {"english": false}
  }
})JSON";

static int ScenarioImeMissingKeys() {
    PreloadGoodNvs();
    FakeNvsSetU8("ime", "zhuyin", 1);
    FakeNvsSetU8("ime", "pinyin", 0);
    FakeNvsSetU8("ime", "english", 1);
    Check(FakeSdWriteFile(SD_PATH_SYS_CONFIG, kImeMissingJson), "ime: write partial json");
    UserConfigInitialize();
    uint8_t u = 255;
    // Missing ime keys preserve NVS (89.1 rule); present english=false imports.
    Check(FakeNvsGetU8("ime", "zhuyin", u) && u == 1, "ime: missing zhuyin key preserves NVS");
    Check(FakeNvsGetU8("ime", "pinyin", u) && u == 0, "ime: missing pinyin key preserves NVS off");
    Check(FakeNvsGetU8("ime", "english", u) && u == 0, "ime: present english false imports");
    cJSON* root = LoadSysConfig();
    Check(root != nullptr, "ime: sys_config.json readable after sync");
    if (root) {
        Check(JsonBoolEq(root, "ime", "zhuyin", true), "ime: backfill zhuyin from NVS");
        Check(JsonBoolEq(root, "ime", "pinyin", false), "ime: backfill pinyin from NVS");
        cJSON_Delete(root);
    }
    return failures;
}

// Pre-94 device without SD: migration runs before (and independent of) sync.
static int ScenarioMigrationExisting() {
    FakeSdSetMounted(false);
    FakeNvsSetStr("ui", "language", "zh-TW");
    FakeNvsSetI32("chat_cloud", "provider", 3);
    FakeNvsSetStr("chat_cloud", "xz_ota_url", kUrl);
    FakeNvsSetStr("chat_cloud", "sh_ota_url", kUrl);
    FakeNvsSetU8("chat_cloud", "xz_tts", 0);
    FakeNvsSetU8("chat_cloud", "sh_tts", 0);
    FakeNvsSetU8("chat_cloud", "sh_migrated", 1);
    UserConfigInitialize();
    std::string s;
    int32_t i = -1;
    uint8_t u = 255;
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW", "migrate language");
    Check(FakeNvsGetI32("ui_global", "setup_done", i) && i == 0, "existing device setup_done auto-marked");
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 3, "migrate provider 3");
    Check(FakeNvsGetStr("chat_cloud_gl", "sh_ota_url", s) && s == kUrl, "migrate sh_ota_url");
    Check(FakeNvsGetStr("chat_cloud_gl", "xz_ota_url", s) && s == kUrl, "migrate xz_ota_url");
    Check(FakeNvsGetU8("chat_cloud_gl", "xz_tts", u) && u == 0, "migrate xz_tts off");
    Check(FakeNvsGetU8("chat_cloud_gl", "sh_migrated", u) && u == 1, "migrate sh_migrated");
    Check(FakeNvsGetI32("chat_cloud", "provider", i) && i == 3, "old namespace retained");
    return failures;
}

static int ScenarioMigrationFresh() {
    FakeSdSetMounted(false);
    UserConfigInitialize();
    Check(!FakeNvsHasKey("ui_global", "setup_done"), "fresh device setup_done not auto-marked");
    Check(!FakeNvsHasKey("chat_cloud_gl", "provider"), "fresh device provider not created");
    return failures;
}

// Already on new namespaces (or post-reset defaults): never overwrite,
// and setup_done=-1 (reset) must not be auto-marked despite stale old values.
static int ScenarioMigrationTargetExists() {
    FakeSdSetMounted(false);
    FakeNvsSetStr("ui", "language", "zh-CN");
    FakeNvsSetI32("chat_cloud", "provider", 1);
    FakeNvsSetStr("ui_global", "language", "zh-TW");
    FakeNvsSetI32("ui_global", "setup_done", -1);
    FakeNvsSetI32("chat_cloud_gl", "provider", 3);
    UserConfigInitialize();
    std::string s;
    int32_t i = -1;
    Check(FakeNvsGetStr("ui_global", "language", s) && s == "zh-TW", "target language not overwritten");
    Check(FakeNvsGetI32("chat_cloud_gl", "provider", i) && i == 3, "target provider not overwritten");
    Check(FakeNvsGetI32("ui_global", "setup_done", i) && i == -1, "post-reset setup_done not auto-marked");
    return failures;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <scenario>\n", argv[0]);
        return 2;
    }
    FakeNvsReset();
    FakeSdReset();
    const std::string scenario = argv[1];
    int result = 2;
    if (scenario == "export_fresh") result = ScenarioExportFresh();
    else if (scenario == "import_missing_keys") result = ScenarioImportMissingKeys();
    else if (scenario == "import_corrected") result = ScenarioImportCorrected();
    else if (scenario == "corrupt_defaults") result = ScenarioCorruptDefaults();
    else if (scenario == "export_backfill") result = ScenarioExportBackfill();
    else if (scenario == "ime_prefs") result = ScenarioImePrefs();
    else if (scenario == "ime_missing_keys") result = ScenarioImeMissingKeys();
    else if (scenario == "migration_existing") result = ScenarioMigrationExisting();
    else if (scenario == "migration_fresh") result = ScenarioMigrationFresh();
    else if (scenario == "migration_target_exists") result = ScenarioMigrationTargetExists();
    else std::printf("unknown scenario: %s\n", argv[1]);
    std::printf("%s: %s (%d failures)\n", argv[1], result == 0 ? "PASS" : "FAIL", result);
    return result == 0 ? 0 : 1;
}
