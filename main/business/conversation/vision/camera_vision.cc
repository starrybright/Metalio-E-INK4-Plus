#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <esp_log.h>
#include "business/conversation/vision/camera_vision.h"
#include "business/conversation/vision/vision_http.h"
#include "boards/common/camera/camera.h"
#include "lang_literals.h"

static const char* TAG = "CameraVision";

void CameraVision::Configure(const std::string& url, const std::string& token) {
    // 两项均准备完成后再发布，分配失败时保留上一组完整配置。
    std::string next_url(url);
    std::string next_token(token);
    std::lock_guard<std::mutex> lock(mutex_);
    url_.swap(next_url);
    token_.swap(next_token);
}

std::string CameraVision::TakePhoto(Camera& camera, const std::string& question) {
    std::string url, token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        url = url_;
        token = token_;
    }
    if (url.empty()) {
        return LangLiteral_VISION_SERVICE_NOT_CONFIGURED;
    }
    uint8_t* data = nullptr;
    size_t length = 0;
    const bool captured = camera.CaptureStillJpeg(&data, &length);
    std::unique_ptr<uint8_t, decltype(&std::free)> jpeg(data, std::free);
    if (!captured || !jpeg || length == 0) {
        return LangLiteral_VISION_CAMERA_CAPTURE_UNAVAILABLE_RETRY;
    }
    // 傳輸段與頁面圖整頁問共用（vision_http）；相機路徑不帶
    // book／person_id，表單與抽共用前逐字相同，逾時維持 30 秒。
    const VisionHttpResult result =
        VisionHttpPostMultipart(url, token, question, "", "", "camera.jpg", jpeg.get(), length, 30000);
    jpeg.reset();
    if (!result.ok) {
        ESP_LOGE(TAG, "request failed: stage=%s status=%d", result.stage, result.status);
        throw std::runtime_error(LangLiteral_VISION_REQUEST_FAILED);
    }
    return result.body;
}
