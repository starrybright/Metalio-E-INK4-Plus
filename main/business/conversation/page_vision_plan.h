#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// 頁面圖整頁問 AI 的純邏輯（無 ESP-IDF 相依，可主機測試）：
// 條目格式嗅探、送圖策略（原始 JPEG 直送／解碼重編／拒絕）、
// 硬體 JPEG 編碼的 MCU 對齊尺寸、vision multipart 表單組裝與
// 問題脈絡組裝。實際讀檔、解碼、編碼與 HTTP 在
// business/reader/page_vision_image.cc 與 vision/vision_http.cc。

/** @brief 原始 JPEG 直送上限；超過改解碼降採樣重編，不整檔上傳 */
inline constexpr size_t kPageVisionRawJpegMaxBytes = 4 * 1024 * 1024;
/** @brief 條目讀入上限（PNG／超大 JPEG 解碼路徑）；超過提示經 Drive 轉換 */
inline constexpr size_t kPageVisionEntryMaxBytes = 8 * 1024 * 1024;
/** @brief 重編目標框：寬比照伺服器正規化頁寬 1368，高留長頁空間 */
inline constexpr int kPageVisionReencodeMaxW = 1368;
inline constexpr int kPageVisionReencodeMaxH = 2048;

enum class PageImageKind : uint8_t {
    kUnknown = 0,
    kJpeg,
    kPng,
};

/** @brief 以魔數嗅探頁面圖條目格式（不信任副檔名） */
inline PageImageKind SniffPageImageKind(const uint8_t* data, size_t size) {
    if (data == nullptr) {
        return PageImageKind::kUnknown;
    }
    if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
        return PageImageKind::kJpeg;
    }
    static constexpr uint8_t kPngMagic[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (size >= sizeof(kPngMagic)) {
        bool png = true;
        for (size_t i = 0; i < sizeof(kPngMagic); ++i) {
            png = png && data[i] == kPngMagic[i];
        }
        if (png) {
            return PageImageKind::kPng;
        }
    }
    return PageImageKind::kUnknown;
}

enum class PageVisionAction : uint8_t {
    kSendRawJpeg = 0,  // 原始 JPEG 條目直送（彩色亦同，不經灰階化）
    kReencodeGray,     // 解碼 L8（fit 重編目標框）後硬體 JPEG 編碼再送
    kTooLarge,         // 條目超過讀入上限，提示經 Drive 轉換
    kUnsupported,      // 非 JPEG／PNG（如 WebP），提示經 Drive 轉換
};

/** @brief 依格式與條目大小決定送圖策略 */
inline PageVisionAction PlanPageVision(PageImageKind kind, size_t entry_bytes) {
    if (entry_bytes == 0) {
        return PageVisionAction::kUnsupported;
    }
    if (entry_bytes > kPageVisionEntryMaxBytes) {
        return PageVisionAction::kTooLarge;
    }
    switch (kind) {
        case PageImageKind::kJpeg:
            return entry_bytes <= kPageVisionRawJpegMaxBytes ? PageVisionAction::kSendRawJpeg
                                                              : PageVisionAction::kReencodeGray;
        case PageImageKind::kPng:
            return PageVisionAction::kReencodeGray;
        case PageImageKind::kUnknown:
        default:
            return PageVisionAction::kUnsupported;
    }
}

/**
 * @brief 硬體 JPEG 編碼（灰階、MCU 8×8）對齊後的尺寸。
 *
 * 非 8 倍數的寬高以白邊補齊到 8 的倍數再編碼（右／下最多 7px
 * 白邊），不依賴驅動對非對齊尺寸的未文件化行為。
 */
inline int PageVisionPaddedDim(int dim) {
    return dim <= 0 ? 0 : ((dim + 7) / 8) * 8;
}

/**
 * @brief 組裝送往 vision 端點的問題文字：附書名、頁碼與繁中回覆指示。
 *
 * 伺服器端繁中指示尚未確認，先在問題內明示，伺服器有自己的
 * system prompt 時兩者不衝突。書名或頁碼缺失時省略對應段。
 */
inline std::string ComposePageVisionQuestion(const std::string& question, const std::string& book,
                                             int page_number) {
    std::string composed;
    if (!book.empty() || page_number > 0) {
        composed += "（";
        if (!book.empty()) {
            composed += "書名《" + book + "》";
        }
        if (page_number > 0) {
            if (!book.empty()) {
                composed += "，";
            }
            composed += "第 " + std::to_string(page_number) + " 頁";
        }
        composed += "）";
    }
    composed += question;
    composed += "（請以繁體中文回答）";
    return composed;
}

/**
 * @brief vision multipart 表單標頭（檔案內容之前段）。
 *
 * 欄位順序比照相機路徑：question 在前、file 在後；book／person_id
 * 非空才加欄位（相機路徑兩者皆空，表單與抽共用前逐字相同）。
 * person_id 沿用文字問答的傳法供伺服器辨識，不寫分人記憶。
 */
inline std::string BuildVisionMultipartHeader(const std::string& boundary, const std::string& question,
                                              const std::string& book, const std::string& person_id,
                                              const std::string& filename) {
    std::string header = "--" + boundary +
                         "\r\n"
                         "Content-Disposition: form-data; name=\"question\"\r\n\r\n" +
                         question + "\r\n";
    if (!book.empty()) {
        header += "--" + boundary +
                  "\r\n"
                  "Content-Disposition: form-data; name=\"book\"\r\n\r\n" +
                  book + "\r\n";
    }
    if (!person_id.empty()) {
        header += "--" + boundary +
                  "\r\n"
                  "Content-Disposition: form-data; name=\"person_id\"\r\n\r\n" +
                  person_id + "\r\n";
    }
    header += "--" + boundary +
              "\r\n"
              "Content-Disposition: form-data; name=\"file\"; filename=\"" +
              filename +
              "\"\r\n"
              "Content-Type: image/jpeg\r\n\r\n";
    return header;
}

/** @brief vision multipart 表單結尾（檔案內容之後段） */
inline std::string BuildVisionMultipartFooter(const std::string& boundary) {
    return "\r\n--" + boundary + "--\r\n";
}
