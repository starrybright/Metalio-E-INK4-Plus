#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include "infra/ime/zh_TW/zhuyin_table.h"

// 注音組字：把注音符號序列（聲母/介音/韻母/聲調）轉成無聲調拼音鍵，
// 查詞庫方式與拼音輸入相同（PinyinDictionary::Lookup）。
// 音節以對照表驗證：符號只能延伸目前音節的前綴；目前音節已完整時，
// 新符號自動結束該音節並開始新音節（如 ㄉㄨㄚ → ㄉㄨ+ㄚ，因 dua
// 不是音節）。聲調僅作音節結束符（詞庫為無聲調鍵）。
class ZhuyinComposition {
public:
    static constexpr size_t kMaxSymbols = 24;  // 組字符號上限（含聲調與一聲標記）
    static constexpr size_t kMaxKeyBytes = 63;  // 與 PinyinDictionary::kMaxKeyBytes 相同

    enum class Result {
        kAccepted,  // 符號已接受
        kRejected,  // 非法音節順序，忽略
        kFull,      // 組字已達上限
    };

    /** @brief 輸入一個注音符號（0..36，見 zhuyin_table.h） */
    Result TypeSymbol(uint8_t symbol) {
        if (symbol >= 37) {
            return Result::kRejected;
        }
        if (count_ >= kMaxSymbols) {
            return Result::kFull;
        }
        if (current_count_ == 0) {
            if (!HasPrefix(&symbol, 1)) {
                return Result::kRejected;
            }
        } else {
            bool extends = false;
            if (current_count_ < 3) {
                uint8_t extended[3];
                std::memcpy(extended, current_, current_count_);
                extended[current_count_] = symbol;
                extends = HasPrefix(extended, current_count_ + 1);
            }
            const bool restarts = IsSyllable(current_, current_count_) && HasPrefix(&symbol, 1);
            if (!extends && !restarts) {
                return Result::kRejected;
            }
        }
        return Append(symbol);
    }

    /** @brief 輸入聲調（0=ˊ 1=ˇ 2=ˋ 3=˙），目前音節完整才接受 */
    Result TypeTone(uint8_t tone) {
        if (tone >= 4 || !IsSyllable(current_, current_count_)) {
            return Result::kRejected;
        }
        if (count_ >= kMaxSymbols) {
            return Result::kFull;
        }
        return Append(static_cast<uint8_t>(37 + tone));
    }

    /** @brief 空格一聲：目前音節完整時結束之，成功回傳 true */
    bool FinalizeFirstTone() {
        if (!IsSyllable(current_, current_count_) || count_ >= kMaxSymbols) {
            return false;
        }
        return Append(kFirstTone) == Result::kAccepted;
    }

    /** @brief 刪除最後一個符號並重算；回傳是否刪除了顯示字元（一聲標記不顯示） */
    bool Backspace() {
        if (count_ == 0) {
            return false;
        }
        const bool removed_display = sequence_[count_ - 1] != kFirstTone;
        --count_;
        Reparse();
        return removed_display;
    }

    /** @brief 清除候選與組字狀態，不修改宿主輸入框 */
    void Clear() {
        count_ = 0;
        candidates_ = {};
        Reparse();
    }

    bool Empty() const {
        return count_ == 0;
    }

    /** @brief 輸入框內組字佔用的字元數（一聲標記不計） */
    size_t SymbolCount() const {
        size_t display = 0;
        for (size_t i = 0; i < count_; ++i) {
            display += sequence_[i] != kFirstTone;
        }
        return display;
    }

    /** @brief 是否有尚未結束的音節（空格一聲/選字判斷用） */
    bool HasCurrentSyllable() const {
        return current_count_ != 0;
    }

    /** @brief 組字顯示字串（注音符號與聲調，UTF-8） */
    const char* Display() const {
        return display_;
    }

    /** @brief 衍生的無聲調拼音查詢鍵 */
    const char* PinyinKey() const {
        return key_;
    }

    /** @brief 引用已校验的候选块，宿主须持有其内存直到下一次查询（校验同 PinyinComposition） */
    bool SetCandidates(std::string_view data) {
        candidates_ = {};
        if (!ValidWords(data)) {
            return false;
        }
        candidates_ = data;
        return true;
    }

    /** @brief 顺序取得中文候选词条；游标为候选块字节位置（注音模式不回传字面拼音） */
    std::string_view NextCandidate(size_t& cursor) const {
        while (cursor < candidates_.size()) {
            const size_t end = candidates_.find(' ', cursor);
            const size_t next = end == std::string_view::npos ? candidates_.size() : end + 1;
            const size_t word_end = end == std::string_view::npos ? candidates_.size() : end;
            const auto word = candidates_.substr(cursor, word_end - cursor);
            cursor = next;
            if (!word.empty() && static_cast<unsigned char>(word[0]) >= 0x80) {
                return word;
            }
        }
        return {};
    }

private:
    static constexpr uint8_t kFirstTone = 41;  // 一聲結束標記，不顯示

    static const ZhuyinSyllableEntry* FindSyllable(const uint8_t* symbols, size_t count) {
        for (const auto& entry : kZhuyinSyllables) {
            if (entry.count == count && std::memcmp(entry.symbols, symbols, count) == 0) {
                return &entry;
            }
        }
        return nullptr;
    }

    static bool IsSyllable(const uint8_t* symbols, size_t count) {
        return count != 0 && FindSyllable(symbols, count) != nullptr;
    }

    static bool HasPrefix(const uint8_t* symbols, size_t count) {
        for (const auto& entry : kZhuyinSyllables) {
            if (entry.count >= count && std::memcmp(entry.symbols, symbols, count) == 0) {
                return true;
            }
        }
        return false;
    }

    Result Append(uint8_t code) {
        sequence_[count_++] = code;
        Reparse();
        if (key_overflow_) {
            --count_;
            Reparse();
            return Result::kFull;
        }
        return Result::kAccepted;
    }

    // 由符號序列重算顯示字串、拼音鍵與目前音節；序列僅經 Type* 驗證後寫入。
    void Reparse() {
        display_[0] = '\0';
        key_[0] = '\0';
        key_overflow_ = false;
        size_t key_length = 0;
        uint8_t syllable[3] = {};
        size_t syllable_count = 0;
        auto append_key = [&](const char* pinyin) {
            const size_t length = std::strlen(pinyin);
            if (key_length + length > kMaxKeyBytes) {
                key_overflow_ = true;
                return;
            }
            std::memcpy(key_ + key_length, pinyin, length + 1);
            key_length += length;
        };
        auto finalize = [&]() {
            if (const auto* entry = FindSyllable(syllable, syllable_count)) {
                append_key(entry->pinyin);
            }
            syllable_count = 0;
        };
        for (size_t i = 0; i < count_; ++i) {
            const uint8_t code = sequence_[i];
            if (code >= 37) {  // 聲調（含一聲標記）結束音節
                finalize();
                if (code != kFirstTone) {
                    std::strcat(display_, kZhuyinToneUtf8[code - 37]);
                }
                continue;
            }
            std::strcat(display_, kZhuyinSymbolUtf8[code]);
            if (syllable_count != 0) {
                bool extends = false;
                if (syllable_count < 3) {
                    uint8_t extended[3];
                    std::memcpy(extended, syllable, syllable_count);
                    extended[syllable_count] = code;
                    extends = HasPrefix(extended, syllable_count + 1);
                }
                if (!extends) {
                    finalize();
                }
            }
            syllable[syllable_count++] = code;
        }
        current_count_ = syllable_count;
        std::memcpy(current_, syllable, syllable_count);
        // 未結束音節：完整音節用其拼音，僅聲母時用聲母字母作前綴鍵。
        if (const auto* entry = FindSyllable(syllable, syllable_count)) {
            append_key(entry->pinyin);
        } else if (syllable_count == 1 && syllable[0] < 21) {
            append_key(kZhuyinInitialPinyin[syllable[0]]);
        }
    }

    // 候选块校验与 PinyinComposition::ValidWords 相同（空格分隔的完整词条）。
    static bool ValidWords(std::string_view data) {
        size_t characters = 0;
        for (size_t i = 0; i < data.size();) {
            const auto first = static_cast<unsigned char>(data[i]);
            if (first == ' ') {
                if (characters == 0) {
                    return false;
                }
                characters = 0;
                ++i;
                continue;
            }
            uint32_t cp;
            size_t width;
            if (first >= 'a' && first <= 'z') {
                cp = first;
                width = 1;
            } else if (first >= 0xe0 && first <= 0xef) {
                cp = first & 0x0f;
                width = 3;
            } else if (first >= 0xf0 && first <= 0xf4) {
                cp = first & 7;
                width = 4;
            } else {
                return false;
            }
            if (width > data.size() - i || ++characters > 64) {
                return false;
            }
            for (size_t j = 1; j < width; ++j) {
                const auto byte = static_cast<unsigned char>(data[i + j]);
                if ((byte & 0xc0) != 0x80) {
                    return false;
                }
                cp = (cp << 6) | (byte & 0x3f);
            }
            if ((width == 3 && (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))) ||
                (width == 4 && (cp < 0x10000 || cp > 0x10ffff))) {
                return false;
            }
            i += width;
        }
        return data.empty() || characters != 0;
    }

    uint8_t sequence_[kMaxSymbols] = {};  // 符號 0..36、聲調 37..40、一聲標記 41
    size_t count_ = 0;
    uint8_t current_[3] = {};  // 目前未結束音節的符號
    size_t current_count_ = 0;
    char display_[kMaxSymbols * 3 + 1] = {};
    char key_[kMaxKeyBytes + 1] = {};
    bool key_overflow_ = false;
    std::string_view candidates_;  // 查询结果按空格分隔，保持词条边界
};

/** @brief 由 UTF-8 字串查符號代碼：0..36 符號、37..40 聲調、-1 非注音鍵 */
inline int ZhuyinSymbolCode(const char* utf8) {
    if (utf8 == nullptr) {
        return -1;
    }
    for (int i = 0; i < 37; ++i) {
        if (std::strcmp(utf8, kZhuyinSymbolUtf8[i]) == 0) {
            return i;
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (std::strcmp(utf8, kZhuyinToneUtf8[i]) == 0) {
            return 37 + i;
        }
    }
    return -1;
}
