#include "business/conversation/person_store.h"
#include <esp_log.h>
#include "infra/storage/settings.h"

static constexpr const char* TAG = "PersonStore";
static constexpr const char* kPersonNamespace = "person";
static constexpr const char* kPersonKey = "store";

PersonStore& PersonStore::GetInstance() {
    static PersonStore instance;
    return instance;
}

void PersonStore::EnsureLoadedLocked() {
    if (loaded_) {
        return;
    }
    loaded_ = true;
    Settings settings(kPersonNamespace, false);
    const std::string text = settings.GetString(kPersonKey);
    if (!text.empty() && !core_.Deserialize(text)) {
        ESP_LOGW(TAG, "operation=load result=invalid_store; using empty person list");
        core_ = PersonStoreCore{};
    }
}

PersonStoreCore PersonStore::Snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    return core_;
}

bool PersonStore::Save(const PersonStoreCore& core) {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    core_ = core;
    Settings settings(kPersonNamespace, true);
    const bool ok = settings.SetString(kPersonKey, core_.Serialize()) && settings.Commit();
    if (!ok) {
        ESP_LOGW(TAG, "operation=save result=nvs_write_failed");
    }
    return ok;
}

void PersonStore::BeginEntry() {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    // 每次進對話重新解析：固定預設直接落入預設；每次詢問先以預設占位，
    // 選人覆蓋層完成（或逾時）後由 SelectCurrent 更新。
    current_id_ = core_.ResolveProtocolPersonId("");
}

std::string PersonStore::SelectCurrent(const std::string& person_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    current_id_ = core_.ResolveProtocolPersonId(person_id);
    return current_id_;
}

std::string PersonStore::CurrentProtocolPersonId() {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureLoadedLocked();
    return core_.ResolveProtocolPersonId(current_id_);
}

std::string PersonStore::CurrentPersonId() {
    return CurrentProtocolPersonId();
}
