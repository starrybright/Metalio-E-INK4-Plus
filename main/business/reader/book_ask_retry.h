#pragma once

#include <string>
#include <utility>

/**
 * @file book_ask_retry.h
 * @brief S12：問 AI「重送上一題」狀態（純狀態機，主機可測）。
 *
 * 每次送出（快捷／翻譯含目標語言／自訂問題／語音問）原樣記錄，
 * 失敗後 failed=true，問題頁狀態行常駐錯誤並出現〔重送上一題〕；
 * 重送即以記錄原樣再送（翻譯語言不需重選）。成功或新一輪問答
 * （開面板／關面板）清除失敗標記，不跨工作階段殘留。
 */
struct BookAskRetry {
    bool has_last = false;   // 已送出過至少一題
    bool failed = false;     // 上一題失敗，可重送
    bool voice = false;      // 上一題為語音問（重送走上下文路徑）
    std::string question;    // 上一題原文（語音問為空字串）

    /** @brief 記錄一次送出；新送出取代上一題並清除失敗標記。 */
    void RecordSubmit(bool is_voice, std::string asked) {
        has_last = true;
        failed = false;
        voice = is_voice;
        question = std::move(asked);
    }

    /** @brief 上一題失敗（無記錄時不成立，避免憑空出現重送入口）。 */
    void MarkFailed() {
        if (has_last) {
            failed = true;
        }
    }

    /** @brief 上一題成功，失敗標記清除。 */
    void MarkSucceeded() { failed = false; }

    /** @brief 新一輪問答／關面板：全部清除。 */
    void Clear() { *this = BookAskRetry{}; }

    /** @brief 此刻可否重送（忙碌中不可，避免與進行中請求重疊）。 */
    bool CanResend(bool busy) const { return has_last && failed && !busy; }
};
