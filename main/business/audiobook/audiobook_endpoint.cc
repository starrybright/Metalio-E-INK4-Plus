#include "audiobook_endpoint.h"

#include "audiobook_url.h"
#include "business/conversation/chat_cloud.h"
#include "infra/network/endpoints/api_endpoints.h"

namespace {

// 自架基底位址：服務商須為小智自架且已儲存有效自架位址，否則空字串。
std::string SelfhostBaseUrl() {
    if (!ChatCloudIsXiaozhiSelfhost()) {
        return {};
    }
    return AudiobookBaseUrlFromXiaozhiOtaUrl(ChatCloudSelfhostOtaUrl());
}

AudiobookEndpoint Resolve(const char* upstream_url, const std::string& selfhost_url) {
    if (upstream_url != nullptr && upstream_url[0] != '\0') {
        return {upstream_url, false};
    }
    if (!selfhost_url.empty()) {
        return {selfhost_url, true};
    }
    return {};
}

}  // namespace

AudiobookEndpoint AudiobookVoicesEndpoint() {
    return Resolve(kApiAudiobookVoicesUrl, AudiobookVoicesUrl(SelfhostBaseUrl()));
}

AudiobookEndpoint AudiobookPreviewEndpoint() {
    return Resolve(kApiAudiobookPreviewUrl, AudiobookPreviewUrl(SelfhostBaseUrl()));
}

AudiobookEndpoint AudiobookWsEndpoint() {
    return Resolve(kApiAudiobookWsUrl, AudiobookWsUrl(SelfhostBaseUrl()));
}
