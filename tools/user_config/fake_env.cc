#include "fake_env.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <variant>

#include "boards/common/storage/sd_access.h"
#include "infra/storage/file_write.h"
#include "infra/storage/sd_paths.h"
#include "infra/storage/settings.h"
#include "nvs.h"

namespace {

struct NvsEntry {
    std::variant<int32_t, uint8_t, std::string, std::vector<uint8_t>> value;
};

std::map<std::string, std::map<std::string, NvsEntry>>& NvsStore() {
    static std::map<std::string, std::map<std::string, NvsEntry>> store;
    return store;
}

struct OpenHandle {
    std::string ns;
    bool writable = false;
};

std::map<nvs_handle_t, OpenHandle>& Handles() {
    static std::map<nvs_handle_t, OpenHandle> handles;
    return handles;
}

nvs_handle_t NextHandle() {
    static nvs_handle_t next = 1;
    return next++;
}

bool g_sd_mounted = true;
unsigned g_sd_generation = 1;

}  // namespace

void FakeNvsReset() {
    NvsStore().clear();
    Handles().clear();
}

void FakeNvsSetI32(const char* ns, const char* key, int32_t value) {
    NvsStore()[ns][key].value = value;
}
void FakeNvsSetU8(const char* ns, const char* key, uint8_t value) {
    NvsStore()[ns][key].value = value;
}
void FakeNvsSetStr(const char* ns, const char* key, const char* value) {
    NvsStore()[ns][key].value = std::string(value);
}
bool FakeNvsGetI32(const char* ns, const char* key, int32_t& value) {
    auto ns_it = NvsStore().find(ns);
    if (ns_it == NvsStore().end()) return false;
    auto it = ns_it->second.find(key);
    if (it == ns_it->second.end() || !std::holds_alternative<int32_t>(it->second.value)) return false;
    value = std::get<int32_t>(it->second.value);
    return true;
}
bool FakeNvsGetU8(const char* ns, const char* key, uint8_t& value) {
    auto ns_it = NvsStore().find(ns);
    if (ns_it == NvsStore().end()) return false;
    auto it = ns_it->second.find(key);
    if (it == ns_it->second.end() || !std::holds_alternative<uint8_t>(it->second.value)) return false;
    value = std::get<uint8_t>(it->second.value);
    return true;
}
bool FakeNvsGetStr(const char* ns, const char* key, std::string& value) {
    auto ns_it = NvsStore().find(ns);
    if (ns_it == NvsStore().end()) return false;
    auto it = ns_it->second.find(key);
    if (it == ns_it->second.end() || !std::holds_alternative<std::string>(it->second.value)) return false;
    value = std::get<std::string>(it->second.value);
    return true;
}
bool FakeNvsHasKey(const char* ns, const char* key) {
    auto ns_it = NvsStore().find(ns);
    return ns_it != NvsStore().end() && ns_it->second.count(key) > 0;
}

extern "C" {

esp_err_t nvs_open(const char* name, nvs_open_mode_t mode, nvs_handle_t* handle) {
    if (mode == NVS_READONLY && NvsStore().find(name) == NvsStore().end()) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (mode == NVS_READWRITE) {
        NvsStore()[name];
    }
    const nvs_handle_t h = NextHandle();
    Handles()[h] = OpenHandle{name, mode == NVS_READWRITE};
    *handle = h;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle) { Handles().erase(handle); }
esp_err_t nvs_commit(nvs_handle_t) { return ESP_OK; }

esp_err_t nvs_erase_key(nvs_handle_t handle, const char* key) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    auto& ns = NvsStore()[h->second.ns];
    return ns.erase(key) ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_erase_all(nvs_handle_t handle) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    NvsStore()[h->second.ns].clear();
    return ESP_OK;
}

esp_err_t nvs_get_i32(nvs_handle_t handle, const char* key, int32_t* value) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    auto& ns = NvsStore()[h->second.ns];
    auto it = ns.find(key);
    if (it == ns.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (!std::holds_alternative<int32_t>(it->second.value)) return ESP_ERR_NVS_TYPE_MISMATCH;
    *value = std::get<int32_t>(it->second.value);
    return ESP_OK;
}

esp_err_t nvs_set_i32(nvs_handle_t handle, const char* key, int32_t value) {
    auto h = Handles().find(handle);
    if (h == Handles().end() || !h->second.writable) return ESP_ERR_NVS_NOT_FOUND;
    NvsStore()[h->second.ns][key].value = value;
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t handle, const char* key, uint8_t* value) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    auto& ns = NvsStore()[h->second.ns];
    auto it = ns.find(key);
    if (it == ns.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (!std::holds_alternative<uint8_t>(it->second.value)) return ESP_ERR_NVS_TYPE_MISMATCH;
    *value = std::get<uint8_t>(it->second.value);
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t handle, const char* key, uint8_t value) {
    auto h = Handles().find(handle);
    if (h == Handles().end() || !h->second.writable) return ESP_ERR_NVS_NOT_FOUND;
    NvsStore()[h->second.ns][key].value = value;
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char* key, char* value, size_t* length) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    auto& ns = NvsStore()[h->second.ns];
    auto it = ns.find(key);
    if (it == ns.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (!std::holds_alternative<std::string>(it->second.value)) return ESP_ERR_NVS_TYPE_MISMATCH;
    const std::string& s = std::get<std::string>(it->second.value);
    if (value == nullptr) {
        *length = s.size() + 1;
        return ESP_OK;
    }
    if (*length < s.size() + 1) return ESP_ERR_NVS_TYPE_MISMATCH;
    std::memcpy(value, s.c_str(), s.size() + 1);
    *length = s.size() + 1;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char* key, const char* value) {
    auto h = Handles().find(handle);
    if (h == Handles().end() || !h->second.writable) return ESP_ERR_NVS_NOT_FOUND;
    NvsStore()[h->second.ns][key].value = std::string(value);
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char* key, void* value, size_t* length) {
    auto h = Handles().find(handle);
    if (h == Handles().end()) return ESP_ERR_NVS_NOT_FOUND;
    auto& ns = NvsStore()[h->second.ns];
    auto it = ns.find(key);
    if (it == ns.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (!std::holds_alternative<std::vector<uint8_t>>(it->second.value)) return ESP_ERR_NVS_TYPE_MISMATCH;
    const auto& blob = std::get<std::vector<uint8_t>>(it->second.value);
    if (value == nullptr) {
        *length = blob.size();
        return ESP_OK;
    }
    if (*length < blob.size()) return ESP_ERR_NVS_TYPE_MISMATCH;
    std::memcpy(value, blob.data(), blob.size());
    *length = blob.size();
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char* key, const void* value, size_t length) {
    auto h = Handles().find(handle);
    if (h == Handles().end() || !h->second.writable) return ESP_ERR_NVS_NOT_FOUND;
    const auto* bytes = static_cast<const uint8_t*>(value);
    NvsStore()[h->second.ns][key].value = std::vector<uint8_t>(bytes, bytes + length);
    return ESP_OK;
}

}  // extern "C"

// --- Fake SD / storage helpers ---

unsigned SdAccessMountGeneration() { return g_sd_generation; }

SdAccessTransaction::SdAccessTransaction() : admitted_(g_sd_mounted) {}

// Upstream v2.0.93 reset-flow additions.
StorageError SdAccessStatus() {
    return g_sd_mounted ? StorageError{} : StorageError{StorageErrorCode::NotReady};
}
void SdAccessQuiesce() {}
void SdAccessResume() {}
SdAccessTransition::SdAccessTransition(unsigned) : admitted_(g_sd_mounted) {}

int SdEnsureDirectory(const char* path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return ec ? 0 : 1;
}

bool WriteFileAtomic(const char* path, const uint8_t* data, size_t len) {
    const std::string tmp = std::string(path) + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

void SettingsConfigureMirror(bool (*)(nvs_handle_t, const char*, const char*),
                             void (*)(nvs_handle_t), void (*)(nvs_handle_t)) {}

void FakeSdReset() {
    std::error_code ec;
    std::filesystem::remove_all(SD_TEST_ROOT, ec);
    std::filesystem::create_directories(SD_PATH_SETTINGS, ec);
    g_sd_mounted = true;
    g_sd_generation = 1;
}

void FakeSdSetMounted(bool mounted) { g_sd_mounted = mounted; }
void FakeSdBumpGeneration() { ++g_sd_generation; }

bool FakeSdWriteFile(const char* path, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << content;
    return static_cast<bool>(out);
}

bool FakeSdReadFile(const char* path, std::string& content) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    content = ss.str();
    return true;
}

// Upstream v2.0.93 reset-flow additions.
#include "business/transfer/sd_files.h"
SdFileStatus SdFileDelete(const char* path, bool recursive, uint32_t* deleted,
                          const std::atomic<bool>*, SdFileDeletePolicy) {
    std::error_code ec;
    const auto removed = recursive ? std::filesystem::remove_all(path, ec)
                                   : std::filesystem::remove(path, ec);
    if (deleted) *deleted = static_cast<uint32_t>(removed);
    return ec ? SdFileStatus::Failed : SdFileStatus::Ok;
}
bool SystemRequestReboot() { return true; }

// Upstream v2.0.94 reset-flow addition.
bool DeviceProfileReset(bool) { return true; }
