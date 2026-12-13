// Host test: g++ -std=c++17 -I main tools/tests/test_page_vision_plan.cc -o /tmp/test_page_vision_plan && /tmp/test_page_vision_plan
#include <cstdio>
#include <string>
#include <vector>
#include "business/conversation/page_vision_plan.h"
#include "business/conversation/reading_ai_url.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

int main() {
    // Sniff by magic, not extension.
    const uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00};
    const uint8_t png[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0x00};
    const uint8_t webp[] = {'R', 'I', 'F', 'F', 0x00, 0x00, 0x00, 0x00, 'W', 'E', 'B', 'P'};
    Check("sniff jpeg", SniffPageImageKind(jpeg, sizeof(jpeg)) == PageImageKind::kJpeg);
    Check("sniff png", SniffPageImageKind(png, sizeof(png)) == PageImageKind::kPng);
    Check("sniff webp unknown", SniffPageImageKind(webp, sizeof(webp)) == PageImageKind::kUnknown);
    Check("sniff empty", SniffPageImageKind(nullptr, 0) == PageImageKind::kUnknown);
    Check("sniff short jpeg", SniffPageImageKind(jpeg, 2) == PageImageKind::kUnknown);

    // Send strategy: raw JPEG up to 4MB, PNG/oversized re-encode,
    // entry over 8MB too large, unknown unsupported.
    Check("jpeg small raw", PlanPageVision(PageImageKind::kJpeg, 200 * 1024) ==
                                PageVisionAction::kSendRawJpeg);
    Check("jpeg 4mb raw", PlanPageVision(PageImageKind::kJpeg, kPageVisionRawJpegMaxBytes) ==
                              PageVisionAction::kSendRawJpeg);
    Check("jpeg over 4mb reencode",
          PlanPageVision(PageImageKind::kJpeg, kPageVisionRawJpegMaxBytes + 1) ==
              PageVisionAction::kReencodeGray);
    Check("png reencode", PlanPageVision(PageImageKind::kPng, 500 * 1024) ==
                              PageVisionAction::kReencodeGray);
    Check("jpeg over 8mb too large",
          PlanPageVision(PageImageKind::kJpeg, kPageVisionEntryMaxBytes + 1) ==
              PageVisionAction::kTooLarge);
    Check("png over 8mb too large",
          PlanPageVision(PageImageKind::kPng, kPageVisionEntryMaxBytes + 1) ==
              PageVisionAction::kTooLarge);
    Check("webp unsupported", PlanPageVision(PageImageKind::kUnknown, 1000) ==
                                  PageVisionAction::kUnsupported);
    Check("empty unsupported", PlanPageVision(PageImageKind::kJpeg, 0) ==
                                   PageVisionAction::kUnsupported);

    // MCU alignment padding.
    Check("pad aligned", PageVisionPaddedDim(1368) == 1368);
    Check("pad odd", PageVisionPaddedDim(1367) == 1368 && PageVisionPaddedDim(1) == 8);
    Check("pad invalid", PageVisionPaddedDim(0) == 0 && PageVisionPaddedDim(-5) == 0);

    // Question composition carries book/page context and zh-TW instruction.
    const std::string q = ComposePageVisionQuestion("這頁在講什麼", "測試漫畫", 12);
    Check("question context", q.find("《測試漫畫》") != std::string::npos &&
                                  q.find("第 12 頁") != std::string::npos &&
                                  q.find("這頁在講什麼") != std::string::npos &&
                                  q.find("繁體中文") != std::string::npos);
    const std::string q2 = ComposePageVisionQuestion("翻譯這頁文字", "", 0);
    Check("question no context", q2.rfind("翻譯這頁文字", 0) == 0);

    // Multipart: camera shape unchanged when book/person empty.
    const std::string cam =
        BuildVisionMultipartHeader("----ESP32_CAMERA_BOUNDARY", "what", "", "", "camera.jpg");
    Check("multipart camera shape",
          cam == "------ESP32_CAMERA_BOUNDARY\r\n"
                 "Content-Disposition: form-data; name=\"question\"\r\n\r\n"
                 "what\r\n"
                 "------ESP32_CAMERA_BOUNDARY\r\n"
                 "Content-Disposition: form-data; name=\"file\"; filename=\"camera.jpg\"\r\n"
                 "Content-Type: image/jpeg\r\n\r\n");
    const std::string page = BuildVisionMultipartHeader("B", "q", "書", "p1", "page.jpg");
    Check("multipart page fields",
          page.find("name=\"book\"\r\n\r\n書\r\n") != std::string::npos &&
              page.find("name=\"person_id\"\r\n\r\np1\r\n") != std::string::npos &&
              page.find("filename=\"page.jpg\"") != std::string::npos);
    Check("multipart footer", BuildVisionMultipartFooter("B") == "\r\n--B--\r\n");

    // Vision URL derivation from selfhost base.
    Check("vision url", ReadingAiVisionUrl("https://xz.example/mcp") ==
                            "https://xz.example/mcp/vision/explain");
    Check("vision url empty base", ReadingAiVisionUrl("").empty());

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
