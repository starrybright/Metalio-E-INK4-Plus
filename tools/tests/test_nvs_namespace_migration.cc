// Host test: g++ -std=c++17 -I main tools/tests/test_nvs_namespace_migration.cc -o /tmp/test_nvs_namespace_migration && /tmp/test_nvs_namespace_migration
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include "sysmgmt/storage/nvs_namespace_migration.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

static const NvsMigrationKey* FindKey(const NvsMigrationKey* keys, size_t count, const char* name) {
    for (size_t i = 0; i < count; ++i) {
        if (std::strcmp(keys[i].key, name) == 0) {
            return &keys[i];
        }
    }
    return nullptr;
}

int main() {
    using Action = NvsMigrationAction;

    // 複製判定：舊有新無才複製；新已有值不覆寫；舊無值不複製。
    Check("copy old-only", NvsMigrationDecide(true, false) == Action::Copy);
    Check("skip target exists", NvsMigrationDecide(true, true) == Action::SkipTargetExists);
    Check("skip no source", NvsMigrationDecide(false, false) == Action::SkipNoSource);
    Check("skip no source target exists", NvsMigrationDecide(false, true) == Action::SkipNoSource);

    // setup_done 防攔截：既有裝置（未寫入＋有既有設定）自動標記；
    // 全新裝置不標記；已寫入（完成或恢復原廠的 -1）不標記。
    Check("automark existing device", NvsSetupDoneShouldAutoMark(false, true));
    Check("no automark fresh device", !NvsSetupDoneShouldAutoMark(false, false));
    Check("no automark already done", !NvsSetupDoneShouldAutoMark(true, true));
    Check("no automark after reset", !NvsSetupDoneShouldAutoMark(true, false));

    // 鍵清單覆蓋：語言與 provider/xz/sh 全部在列，型別與 Settings 一致。
    const auto* language = FindKey(kUiMigrationKeys, sizeof(kUiMigrationKeys) / sizeof(kUiMigrationKeys[0]),
                                   "language");
    Check("ui language key", language && language->kind == NvsMigrationKind::String &&
                                 language->counts_as_existing);
    const size_t chat_count = sizeof(kChatCloudMigrationKeys) / sizeof(kChatCloudMigrationKeys[0]);
    const auto* provider = FindKey(kChatCloudMigrationKeys, chat_count, "provider");
    Check("provider key", provider && provider->kind == NvsMigrationKind::Int32 &&
                              provider->counts_as_existing);
    for (const char* url_key : {"xz_ota_url", "sh_ota_url"}) {
        const auto* key = FindKey(kChatCloudMigrationKeys, chat_count, url_key);
        Check(url_key, key && key->kind == NvsMigrationKind::String && key->counts_as_existing);
    }
    for (const char* bool_key : {"xz_tts", "yx_tts", "sh_tts", "sh_migrated"}) {
        const auto* key = FindKey(kChatCloudMigrationKeys, chat_count, bool_key);
        Check(bool_key, key && key->kind == NvsMigrationKind::UInt8 && !key->counts_as_existing);
    }
    // setup_done 是新版鍵，不可出現在遷移清單（否則舊值會覆寫防攔截判定）。
    Check("setup_done not migrated",
          FindKey(kUiMigrationKeys, sizeof(kUiMigrationKeys) / sizeof(kUiMigrationKeys[0]),
                  "setup_done") == nullptr);

    // 清單內無重複鍵。
    for (size_t i = 0; i < chat_count; ++i) {
        for (size_t j = i + 1; j < chat_count; ++j) {
            Check("no duplicate chat keys",
                  std::strcmp(kChatCloudMigrationKeys[i].key, kChatCloudMigrationKeys[j].key) != 0);
        }
    }

    std::printf("%d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
