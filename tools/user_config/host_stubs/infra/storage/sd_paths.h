#pragma once
#include <cstddef>
#include <cstring>
// Host fake SD root (test creates this directory).
#define SD_TEST_ROOT "/tmp/metalio_uc_test"
#define SD_MOUNT_POINT SD_TEST_ROOT
#define SD_APP_ROOT SD_TEST_ROOT "/metalio"
#define SD_PATH_SETTINGS SD_APP_ROOT "/settings"
#define SD_PATH_SYS_CONFIG SD_PATH_SETTINGS "/sys_config.json"
#define SD_PATH_READER_DATA SD_PATH_SETTINGS "/reader_data.json"
#define SD_PATH_KEY_BINDINGS SD_PATH_SETTINGS "/key_bindings.json"
#define SD_PATH_BT_AUDIO_DEVICES SD_PATH_SETTINGS "/bluetooth_audio_devices.json"
#define SD_PATH_WIFI_CONFIG SD_PATH_SETTINGS "/wificonfig.json"
#define SD_PATH_SYSTEM SD_PATH_SETTINGS "/system"
#define SD_PATH_TELEPHONY SD_PATH_SYSTEM "/telephony"
#define SD_PATH_PHONE_CONTACTS SD_PATH_TELEPHONY "/contacts.json"
#define SD_PATH_SMS SD_PATH_SYSTEM "/sms"
#define SD_PATH_CALL_LOG SD_PATH_TELEPHONY "/call_log.json"
#define SD_PATH_BWCHAT_TEMP SD_APP_ROOT "/bwchat_temp"
#define SD_PATH_A2UI_CACHE SD_PATH_BWCHAT_TEMP "/images"
#define SD_PATH_CHAT_LOG SD_PATH_BWCHAT_TEMP "/messages"
#define SD_PATH_BOOKS SD_APP_ROOT "/books"
#define SD_FILE_NAME_MAX_BYTES 246
#define SD_FILE_NAME_CAPACITY (SD_FILE_NAME_MAX_BYTES + 1)
#define SD_WEB_PATH_CAPACITY 512
#define SD_FILE_PATH_CAPACITY (SD_WEB_PATH_CAPACITY + sizeof(SD_MOUNT_POINT))

static inline int SdIsValidFileName(const char* name) {
    if (name == nullptr || name[0] == '\0') return 0;
    const size_t len = std::strlen(name);
    if (len > SD_FILE_NAME_MAX_BYTES || name[len - 1] == '.' || name[len - 1] == ' ') return 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        if (*p < 32 || *p == 127 || std::strchr("/\\:*?\"<>|", *p) != nullptr) return 0;
    }
    return 1;
}

static inline int SdIsValidRelativePath(const char* path, size_t max_bytes) {
    if (path == nullptr || path[0] == '\0' || path[0] == '/' || std::strlen(path) > max_bytes ||
        std::strchr(path, '\\') != nullptr || std::strchr(path, ':') != nullptr) {
        return 0;
    }
    const char* part = path;
    for (;;) {
        const char* end = std::strchr(part, '/');
        const size_t length = end ? static_cast<size_t>(end - part) : std::strlen(part);
        if (length == 0 || (length == 1 && part[0] == '.') ||
            (length == 2 && part[0] == '.' && part[1] == '.')) {
            return 0;
        }
        if (end == nullptr) return 1;
        part = end + 1;
    }
}

int SdEnsureDirectory(const char* path);
