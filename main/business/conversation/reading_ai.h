#pragma once

#include <atomic>
#include <memory>
#include <string>

/**
 * @brief 閱讀問 AI 服務（P1）：純文字問答＋語音問的閱讀上下文交接。
 *
 * 比照記憶服務模式：Submit 回傳 shared result，背景執行緒完成後以
 * completed 旗標發布結果，呼叫端以 ScreenUiCompletion 接回 UI 執行緒。
 * 同一時刻只執行一個問答與一個上下文交接。
 * 雙標頭閘門（Device-Id＋Client-Id）比照清單／記憶服務；自架伺服器
 * 的 WAF 以此驗證裝置身分。服務未設定（未填自架小智位址）或連線
 * 失敗時 ok=false，UI 顯示明確提示，不靜默失敗。
 * v1 不存檔、不寫入對話記憶。
 */
enum class ReadingAiError : uint8_t {
    kNone = 0,
    kNotConfigured,  // 未設定自架小智位址
    kNetwork,        // 網路未就緒／連線失敗
    kServer,         // HTTP 非 2xx 或回應格式不符
    kEmpty,          // 伺服器未回答案文字
    kBusy,           // 已有進行中的請求
};

struct ReadingAiResult {
    std::atomic<bool> completed{false};  // 發布後可讀取以下欄位
    bool ok = false;
    ReadingAiError error = ReadingAiError::kNone;
    std::string answer;  // 問答結果；上下文交接時為空
};

using ReadingAiRequest = std::shared_ptr<const ReadingAiResult>;

/** @brief 閱讀問 AI 服務是否已設定（自架小智位址存在） */
bool ReadingAiConfigured();

/** @brief 提交純文字問答（POST /mcp/text/explain）；忙碌或參數無效回傳空 */
ReadingAiRequest ReadingAiAskSubmit(const std::string& question, const std::string& selected_text,
                                    const std::string& book, const std::string& person_id);

/** @brief 提交閱讀上下文暫存（POST /mcp/reading-context，供該次語音會話首輪帶入）；忙碌或參數無效回傳空 */
ReadingAiRequest ReadingAiContextSubmit(const std::string& selected_text, const std::string& book,
                                        const std::string& person_id);
