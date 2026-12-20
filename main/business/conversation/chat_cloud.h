#pragma once
// zh-TW fork 形狀：本檔保留四服務商（0 百問／1 小智／2 網易／3 小智自架），
// 含人員記憶與 xz/sh 位址推導，未吸收上游 v2.0.90 刪小智後的二分重構
// （ChatCloudIsYunxin 二分判斷＋SubmitSettings 統一請求）。下次合併 upstream
// 時以本檔形狀為準，人工逐項吸收上游語意變更，勿整檔取上游版。

#include <atomic>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include "sdkconfig.h"
#include "business/conversation/xiaozhi_url.h"
#include "infra/network/cloud_configuration.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/storage/settings.h"
#include "sysmgmt/storage/user_config.h"

enum class ChatCloudProvider { Baiwen = 0, Xiaozhi = 1, Yunxin = 2, XiaozhiSelfhost = 3 };
inline constexpr int kChatCloudProviderCount = 4;
inline constexpr ChatCloudProvider kChatCloudDefaultProvider =
    static_cast<ChatCloudProvider>(BOARD_CHAT_PROVIDER_DEFAULT);
static_assert(BOARD_CHAT_PROVIDER_DEFAULT >= 0 && BOARD_CHAT_PROVIDER_DEFAULT < kChatCloudProviderCount);

inline std::atomic<ChatCloudProvider> ChatCloudDetailsaved{kChatCloudDefaultProvider};
inline ChatCloudProvider ChatCloudDetailactive = kChatCloudDefaultProvider;
inline std::atomic<bool> chat_cloud_detail_local_tts{true};
inline std::mutex ChatCloudDetailxz_url_mutex;
inline std::string ChatCloudDetailxz_ota_url;
inline std::string ChatCloudDetailsh_ota_url;

/** @brief 各服務商的本地播報開關鍵名 */
inline const char* ChatCloudLocalTtsKey(ChatCloudProvider provider) {
    switch (provider) {
        case ChatCloudProvider::Yunxin:
            return "yx_tts";
        case ChatCloudProvider::XiaozhiSelfhost:
            return "sh_tts";
        default:
            return "xz_tts";
    }
}

/**
 * @brief 複製工作階段設定命名空間的已知鍵（伺服器設定查詢寫入的鍵集合）。
 * @note 來源不存在視為成功（無可複製）；目標鍵已存在時覆寫（遷移目標應為空）。
 *       未知鍵不複製，之後的設定查詢會由伺服器重新寫入。
 */
inline bool ChatCloudCopySessionNamespace(const char* from, const char* to) {
    static constexpr const char* kStringKeys[] = {"url", "token", "endpoint", "client_id", "username",
                                                  "password", "publish_topic", "subscribe_topic"};
    static constexpr const char* kIntKeys[] = {"version", "keepalive"};
    nvs_handle_t src = 0;
    esp_err_t err = nvs_open(from, NVS_READONLY, &src);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true;
    }
    if (err != ESP_OK) {
        return false;
    }
    nvs_handle_t dst = 0;
    if (nvs_open(to, NVS_READWRITE, &dst) != ESP_OK) {
        nvs_close(src);
        return false;
    }
    bool ok = true;
    for (const char* key : kStringKeys) {
        size_t length = 0;
        if (nvs_get_str(src, key, nullptr, &length) != ESP_OK || length == 0) {
            continue;
        }
        std::string value(length, '\0');
        if (nvs_get_str(src, key, value.data(), &length) != ESP_OK ||
            nvs_set_str(dst, key, value.c_str()) != ESP_OK) {
            ok = false;
        }
    }
    for (const char* key : kIntKeys) {
        int32_t value = 0;
        if (nvs_get_i32(src, key, &value) == ESP_OK && nvs_set_i32(dst, key, value) != ESP_OK) {
            ok = false;
        }
    }
    ok = ok && nvs_commit(dst) == ESP_OK;
    nvs_close(src);
    nvs_close(dst);
    return ok;
}

/**
 * @brief 2.0.89.7 遷移：小智＋自架位址 → 小智自架服務商（只做一次）。
 * @note 複製 xz_ota_url 與工作階段設定到自架命名空間，原 xz 設定保留不刪，
 *       切回小智仍可用。任一步失敗回傳 false 且不寫遷移旗標，下次開機重試，
 *       不阻擋本次開機（維持原服務商）。
 */
inline bool ChatCloudMigrateToSelfhost(const std::string& xz_ota_url, bool xz_tts) {
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetString("sh_ota_url", XiaozhiOtaUrlTrim(xz_ota_url)) ||
        !settings.SetBool("sh_tts", xz_tts) ||
        !settings.SetInt("provider", static_cast<int>(ChatCloudProvider::XiaozhiSelfhost)) ||
        !settings.SetBool("sh_migrated", true) || !settings.Commit()) {
        return false;
    }
    // 工作階段複製失敗不回滾遷移：設定查詢會向自架伺服器重新取得工作階段。
    if (!ChatCloudCopySessionNamespace("xz_websocket", "sh_websocket") ||
        !ChatCloudCopySessionNamespace("xz_mqtt", "sh_mqtt")) {
        ESP_LOGW("ChatCloud", "operation=migrate_selfhost stage=copy_session result=failed");
    }
    ESP_LOGI("ChatCloud", "operation=migrate_selfhost result=ok");
    return true;
}

/** @brief 在内部 RAM 启动任务中加载云服务配置，须先于界面和网络任务执行 */
inline void ChatCloudInitializeFromNvs() {
    Settings settings(kChatCloudNvsNamespace);
    int stored = settings.GetInt("provider", static_cast<int>(kChatCloudDefaultProvider));
    std::string xz_ota_url = settings.GetString("xz_ota_url", "");
    if (SelfhostMigrationNeeded(stored, xz_ota_url, settings.GetBool("sh_migrated", false))) {
        if (ChatCloudMigrateToSelfhost(xz_ota_url, settings.GetBool("xz_tts", true))) {
            stored = static_cast<int>(ChatCloudProvider::XiaozhiSelfhost);
        } else {
            ESP_LOGW("ChatCloud", "operation=migrate_selfhost result=failed action=keep_provider");
        }
    }
    const auto provider = stored >= 0 && stored < kChatCloudProviderCount ? static_cast<ChatCloudProvider>(stored)
                                                                          : kChatCloudDefaultProvider;
    ChatCloudDetailactive = provider;
    ChatCloudDetailsaved.store(provider, std::memory_order_release);
    chat_cloud_detail_local_tts.store(settings.GetBool(ChatCloudLocalTtsKey(provider), true),
                                      std::memory_order_release);
    std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
    ChatCloudDetailxz_ota_url = xz_ota_url;
    ChatCloudDetailsh_ota_url = settings.GetString("sh_ota_url", "");
}

/** @brief 获取已成功保存的云服务选择 */
inline ChatCloudProvider ChatCloudSavedProvider() {
    return ChatCloudDetailsaved.load(std::memory_order_acquire);
}

/** @brief 获取本次启动正在使用的云服务 */
inline ChatCloudProvider ChatCloudActiveProvider() {
    return ChatCloudDetailactive;
}

/**
 * @brief 在内部 RAM 任务中保存云服务选择，成功提交后发布内存快照
 * @return 成功返回 true；失败保留原选择，本次启动的服务直到重启前保持不变。
 */
inline bool ChatCloudSaveProvider(ChatCloudProvider provider) try {
    if (static_cast<int>(provider) < 0 || static_cast<int>(provider) >= kChatCloudProviderCount) {
        return false;
    }
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetInt("provider", static_cast<int>(provider)) || !settings.Commit()) {
        return false;
    }
    ChatCloudDetailsaved.store(provider, std::memory_order_release);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ChatCloud", "operation=save_provider result=no_memory");
    return false;
}

/** @brief 查询当前服务是否为小智 */
inline bool ChatCloudIsXiaozhi() {
    return ChatCloudActiveProvider() == ChatCloudProvider::Xiaozhi;
}

/** @brief 查询当前服务是否为网易云信 */
inline bool ChatCloudIsYunxin() {
    return ChatCloudActiveProvider() == ChatCloudProvider::Yunxin;
}

/** @brief 查詢目前服務是否為小智自架（自架伺服器專屬擴充功能閘門） */
inline bool ChatCloudIsXiaozhiSelfhost() {
    return ChatCloudActiveProvider() == ChatCloudProvider::XiaozhiSelfhost;
}

/** @brief 查询当前服务是否使用小智兼容协议 */
inline bool ChatCloudUsesXiaozhiProtocol() {
    return ChatCloudIsXiaozhi() || ChatCloudIsYunxin() || ChatCloudIsXiaozhiSelfhost();
}

/** @brief 读取当前服务已成功保存的本地播报开关 */
inline bool ChatCloudLocalTtsEnabled() {
    return chat_cloud_detail_local_tts.load(std::memory_order_acquire);
}

/** @brief 查询当前服务是否允许语音播报 */
inline bool ChatCloudSpeechPlaybackEnabled() {
    return !ChatCloudUsesXiaozhiProtocol() || ChatCloudLocalTtsEnabled();
}

/**
 * @brief 在内部 RAM 任务中保存本地播报开关，成功提交后才更新内存状态
 * @return 成功返回 true；失败保留原开关，百问服务的播报设置由远端管理。
 */
inline bool ChatCloudSaveLocalTtsEnabled(bool enabled) try {
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetBool(ChatCloudLocalTtsKey(ChatCloudActiveProvider()), enabled) || !settings.Commit()) {
        return false;
    }
    chat_cloud_detail_local_tts.store(enabled, std::memory_order_release);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ChatCloud", "operation=save_local_tts result=no_memory");
    return false;
}

/** @brief 讀取已儲存的小智自架服務商位址（空字串表示未設定） */
inline std::string ChatCloudSelfhostStoredOtaUrl() {
    std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
    return ChatCloudDetailsh_ota_url;
}

/** @brief 查询当前服务是否具备建立会话所需的配置 */
inline bool ChatCloudAvailable() {
    if (ChatCloudIsXiaozhiSelfhost()) {
        // 小智自架必須有有效自架位址才建立工作階段，不默默連官方雲端。
        return XiaozhiOtaUrlValid(XiaozhiOtaUrlTrim(ChatCloudSelfhostStoredOtaUrl()));
    }
    return ChatCloudUsesXiaozhiProtocol() || ApiHasHost();
}

/** @brief 获取当前服务的 WebSocket 配置域 */
inline const char* ChatCloudWebsocketNamespace() {
    return ChatCloudIsYunxin() ? "yx_websocket"
           : ChatCloudIsXiaozhiSelfhost() ? "sh_websocket"
           : ChatCloudIsXiaozhi() ? "xz_websocket"
                                  : "websocket";
}

/** @brief 获取当前服务的 MQTT 配置域 */
inline const char* ChatCloudMqttNamespace() {
    return ChatCloudIsYunxin() ? "yx_mqtt"
           : ChatCloudIsXiaozhiSelfhost() ? "sh_mqtt"
           : ChatCloudIsXiaozhi() ? "xz_mqtt"
                                  : "mqtt";
}

/** @brief 根据当前设备标识生成云信实时服务入口，仅用于网络请求 */
inline std::string ChatCloudYunxinWebsocketUrl(const std::string& mac) {
    return std::string(yunxin_websocket_url) + "?device_id=" + mac + "&app_key=" + yunxin_app_key;
}

/** @brief 获取云信请求所需凭证，调用方不得记录其内容 */
inline const char* ChatCloudYunxinToken() {
    return yunxin_token;
}

/** @brief 讀取已儲存的小智自架伺服器位址（空字串表示未設定，使用官方雲端） */
inline std::string ChatCloudXiaozhiStoredOtaUrl() {
    std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
    return ChatCloudDetailxz_ota_url;
}

/** @brief 取得小智實際生效的 OTA 位址：已儲存的自架位址，否則官方雲端 */
inline std::string ChatCloudXiaozhiEffectiveOtaUrl() {
    return XiaozhiEffectiveOtaUrl(ChatCloudXiaozhiStoredOtaUrl());
}

/** @brief 小智是否已設定自架伺服器位址 */
inline bool ChatCloudXiaozhiUsesCustomOtaUrl() {
    return XiaozhiOtaUrlIsCustom(ChatCloudXiaozhiStoredOtaUrl());
}

/**
 * @brief 在内部 RAM 任务中保存小智自架伺服器位址
 * @param url 已通過 XiaozhiOtaUrlValid 檢查的位址；空字串表示清除設定、回到官方雲端。
 * @return 成功返回 true；成功後清除舊伺服器的工作階段設定，避免沿用失效憑證。
 */
inline bool ChatCloudSaveXiaozhiOtaUrl(const std::string& url) try {
    if (!url.empty() && !XiaozhiOtaUrlValid(url)) {
        return false;
    }
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetString("xz_ota_url", url) || !settings.Commit()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
        ChatCloudDetailxz_ota_url = url;
    }
    // 清除舊伺服器的工作階段設定；清除失敗不影響位址保存，查詢流程會再覆寫或清除。
    for (const char* ns : {"xz_websocket", "xz_mqtt"}) {
        Settings session(ns, true);
        if (!session.EraseAll() || !session.Commit()) {
            ESP_LOGW("ChatCloud", "operation=save_xz_url stage=clear_session result=failed");
        }
    }
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ChatCloud", "operation=save_xz_url result=no_memory");
    return false;
}

/** @brief 取得小智自架實際生效的 OTA 位址：已儲存的有效自架位址，否則官方雲端（僅供設定查詢） */
inline std::string ChatCloudSelfhostEffectiveOtaUrl() {
    return XiaozhiEffectiveOtaUrl(ChatCloudSelfhostStoredOtaUrl());
}

/**
 * @brief 自架相關服務（記憶/清單/Drive/天氣）推導位址用的已儲存 OTA 位址。
 * @note 優先 sh_ota_url，否則沿用舊 xz_ota_url（未遷移裝置相容）。
 */
inline std::string ChatCloudSelfhostOtaUrl() {
    std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
    return SelfhostStoredOtaUrl(ChatCloudDetailsh_ota_url, ChatCloudDetailxz_ota_url);
}

/**
 * @brief 保存小智自架服務商位址（空字串表示清除設定）。
 * @return 成功返回 true；成功後清除舊自架伺服器的工作階段設定。
 */
inline bool ChatCloudSaveSelfhostOtaUrl(const std::string& url) try {
    if (!url.empty() && !XiaozhiOtaUrlValid(url)) {
        return false;
    }
    Settings settings(kChatCloudNvsNamespace, true);
    if (!settings.SetString("sh_ota_url", url) || !settings.Commit()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(ChatCloudDetailxz_url_mutex);
        ChatCloudDetailsh_ota_url = url;
    }
    for (const char* ns : {"sh_websocket", "sh_mqtt"}) {
        Settings session(ns, true);
        if (!session.EraseAll() || !session.Commit()) {
            ESP_LOGW("ChatCloud", "operation=save_sh_url stage=clear_session result=failed");
        }
    }
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGE("ChatCloud", "operation=save_sh_url result=no_memory");
    return false;
}

/** @brief 获取当前兼容协议的配置更新入口 */
inline std::string ChatCloudChatOtaUrl() {
    if (ChatCloudIsYunxin()) {
        return yunxin_ota_url;
    }
    if (ChatCloudIsXiaozhiSelfhost()) {
        return ChatCloudSelfhostEffectiveOtaUrl();
    }
    if (ChatCloudIsXiaozhi()) {
        return ChatCloudXiaozhiEffectiveOtaUrl();
    }
    return xiaozhi_ota_url;
}

/** @brief 为基础设施提供本次会话的产品配置快照，不记录凭据。 */
inline CloudConfiguration ChatCloudConfiguration(const std::string& device_id) {
    CloudConfiguration config;
    config.available = ChatCloudAvailable();
    config.separate_chat_configuration = ChatCloudUsesXiaozhiProtocol();
    config.websocket_namespace = ChatCloudWebsocketNamespace();
    config.mqtt_namespace = ChatCloudMqttNamespace();
    config.chat_configuration_url = ChatCloudChatOtaUrl();
    if (ChatCloudIsYunxin()) {
        config.websocket_url = ChatCloudYunxinWebsocketUrl(device_id);
        config.websocket_token = ChatCloudYunxinToken();
        config.websocket_version = 1;
    }
    return config;
}
