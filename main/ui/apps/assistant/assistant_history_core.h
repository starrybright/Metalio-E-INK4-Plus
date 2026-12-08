#pragma once

/**
 * @file assistant_history_core.h
 * @brief SD 會話歷史的人員標記與內容世代純邏輯（無 LVGL/ESP 依賴，可主機測試）。
 *
 * 背景（89.19 修復）：SD chat store 原本不分人記錄所有 A2UI 訊息，
 * default 無快照播種時把 A、B 全部內容一起回放。修復後每筆紀錄在
 * 寫入時帶 "metalio_person" 欄位標記寫入當下的人員；回放依目標
 * 人員過濾。無標記的舊紀錄（修復前同一開機週期寫入）視為 default，
 * 屬一次性相容行為：store 於開機清空，舊紀錄至多存在一個開機週期。
 *
 * 內容世代（epoch）：切換人員/清除內容時遞增。非同步 ingest 在訊息
 * 進入時擷取世代，追加 flow 前比對；世代不符表示訊息屬切換前的
 * 舊人員工作階段，直接丟棄，避免舊人員內容串入新人員畫面。
 */

#include <cstdint>
#include <cstring>
#include <string>

#include "business/conversation/person_store_core.h"

/** @brief SD 紀錄人員標記欄位名（寫入 A2UI 物件頂層，回放時讀取；ingest 忽略未知欄位） */
constexpr const char* kHistoryPersonField = "metalio_person";

/**
 * @brief 從一筆 SD 紀錄 JSON 取出人員標記；無標記回傳 default（舊紀錄相容）。
 * @note 輕量掃描：找 "metalio_person" 鍵後的第一個字串值，不做完整 JSON 解析。
 *       標記由本韌體以 cJSON 寫入，格式固定；掃描失敗一律回 default，
 *       不會把標記紀錄誤判給其他人員（值需完整讀出才採用）。
 */
inline std::string HistoryRecordPerson(const char* json) {
    if (json == nullptr) {
        return kPersonDefaultId;
    }
    const char* key = std::strstr(json, kHistoryPersonField);
    if (key == nullptr) {
        return kPersonDefaultId;
    }
    const char* p = key + std::strlen(kHistoryPersonField);
    // 結構化跳過：鍵的閉引號 → 空白 → 冒號 → 空白 → 值的開引號。
    auto skip_ws = [&p]() {
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
    };
    if (*p != '"') {
        return kPersonDefaultId;
    }
    ++p;
    skip_ws();
    if (*p != ':') {
        return kPersonDefaultId;
    }
    ++p;
    skip_ws();
    if (*p != '"') {
        return kPersonDefaultId;
    }
    ++p;
    std::string value;
    while (*p != '\0' && *p != '"') {
        if (*p == '\\' && *(p + 1) != '\0') {
            ++p;  // 跳脫字元取原字元（人員 ID 為 [A-Za-z0-9_-]，實務上無跳脫）
        }
        value.push_back(*p);
        ++p;
    }
    if (*p != '"' || value.empty()) {
        return kPersonDefaultId;
    }
    return value;
}

/** @brief 該筆紀錄是否屬於目標人員（回放過濾用；訪客紀錄不屬於任何可回放身分） */
inline bool HistoryRecordMatchesPerson(const char* json, const std::string& target_person_id) {
    if (target_person_id.empty() || target_person_id == kPersonGuestId) {
        return false;
    }
    return HistoryRecordPerson(json) == target_person_id;
}

/** @brief 內容世代是否仍有效（訊息擷取世代與目前世代相同才可追加） */
inline bool ContentEpochAccepts(uint32_t captured_epoch, uint32_t current_epoch) {
    return captured_epoch == current_epoch;
}
