#include "business/conversation/vision/vision_http.h"

#include <algorithm>
#include <esp_timer.h>
#include "boards/common/board/board.h"
#include "business/conversation/page_vision_plan.h"
#include "infra/platform/system_info.h"

static constexpr const char* kBoundary = "----ESP32_CAMERA_BOUNDARY";
static constexpr size_t kMaxResponseBytes = 64 * 1024;

static bool WriteAll(Http& http, const char* data, size_t length) {
    while (length > 0) {
        const size_t chunk = std::min(length, size_t(4096));
        const int written = http.Write(data, chunk);
        if (written <= 0 || size_t(written) > chunk) {
            return false;
        }
        data += written;
        length -= size_t(written);
    }
    return true;
}

VisionHttpResult VisionHttpPostMultipart(const std::string& url, const std::string& token,
                                         const std::string& question, const std::string& book,
                                         const std::string& person_id, const std::string& filename,
                                         const uint8_t* jpeg, size_t jpeg_len, int timeout_ms) {
    VisionHttpResult result;
    if (url.empty() || jpeg == nullptr || jpeg_len == 0) {
        result.stage = "network";
        return result;
    }
    auto& board = Board::GetInstance();
    auto network = board.GetNetwork();
    auto http = network ? network->CreateHttp(3) : nullptr;
    if (!http) {
        result.stage = "network";
        return result;
    }
    result.stage = "connect";
    http->SetTimeout(timeout_ms);
    http->SetRequestDeadline(esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000);
    http->SetHeader("Device-Id", SystemInfo::GetMacAddress());
    http->SetHeader("Client-Id", board.GetUuid());
    if (!token.empty()) {
        http->SetHeader("Authorization", "Bearer " + token);
    }
    http->SetHeader("Content-Type", std::string("multipart/form-data; boundary=") + kBoundary);
    http->SetHeader("Transfer-Encoding", "chunked");
    if (!http->Open("POST", url)) {
        return result;
    }
    const std::string header = BuildVisionMultipartHeader(kBoundary, question, book, person_id, filename);
    const std::string footer = BuildVisionMultipartFooter(kBoundary);
    result.stage = "upload";
    if (!WriteAll(*http, header.data(), header.size()) ||
        !WriteAll(*http, reinterpret_cast<const char*>(jpeg), jpeg_len) ||
        !WriteAll(*http, footer.data(), footer.size()) || http->Write("", 0) < 0) {
        http->Close();
        return result;
    }
    result.status = http->GetStatusCode();
    if (result.status != 200) {
        http->Close();
        return result;
    }
    // 持續消費接收佇列，避免較長識別結果觸發 HTTP 接收背壓。
    result.stage = "response";
    std::string body;
    char buffer[1024];
    int received = 0;
    while ((received = http->Read(buffer, sizeof(buffer))) > 0) {
        if (body.size() + size_t(received) > kMaxResponseBytes) {
            http->Close();
            return result;
        }
        body.append(buffer, size_t(received));
    }
    const size_t expected = http->GetBodyLength();
    http->Close();
    if (received < 0 || body.empty() || (expected && expected != body.size())) {
        return result;
    }
    result.body = std::move(body);
    result.ok = true;
    return result;
}
