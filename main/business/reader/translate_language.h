#pragma once

#include <cstdint>
#include <string>

/**
 * @brief 依字元組成判斷文字語言（翻譯目標選單排除原文語言用）。
 *
 * 純函式、主機可測。用主導字元比例判斷，不看單一字元：
 *  - 諺文佔比過半 → 韓文
 *  - 假名達一定與比例（日文漢字＋假名混排）→ 日文
 *  - 漢字佔比過半 → 中文；含簡體專用字達門檻 → 簡體中文來源
 *    （簡轉繁是有意義的翻譯，選單保留「繁體中文」）
 *  - 拉丁字母佔比七成以上 → 英文
 *  - 太短（可分類字元 < 4）、混雜、只有數字符號 → kUnknown，
 *    選單四個選項全顯示，不誤排除。
 */
enum class TextLanguage {
    kUnknown,
    kChineseTraditional,  // 繁體（或無法區分簡繁的漢字文本）
    kChineseSimplified,   // 含簡體專用字達門檻
    kEnglish,
    kJapanese,
    kKorean,
};

namespace translate_language_detail {

// 常用簡體專用字（繁體不用此字形）：只取高頻字做來源偵測，
// 不做簡繁對照轉換，體積約 300 bytes。繁體文本正常不會出現這些字；
// 要求至少 2 個才判簡體，避免引文單字誤判。
inline const char* SimplifiedOnlyChars() {
    return "这国时们个为来对说过还进远运连选适达边邓郑刘张陈杨黄吴孙罗谢韩冯萧许吕苏卢蒋贾叶阎钟谭邹陆顾龙万钱汤贺赖龚书长门问间关开关闭闻阅队阳阴阵阶际随隐难雾页顶项顺须顿颁颂预领频题颜额风飞饭饮馆马验骑骗鱼鸟鸡鸭鹅黑齐齿龟让认议记讲论设访证评识诉诊词译试诗诚话诞询该详语误谁课调谈请诸读东车转轮轻载较辅辆辈辉辑输辞农辽迁迈违迟逊递逻遗遥邻郁邮都针钉钢铁铃铅银铜铝铭镇镜闪闯闽" "见观规视览觉触订计订让认议记讲论设访证评识诉诊词译试诗诚话诞询该详语误谁课调谈请诸读";
}

inline bool IsSimplifiedOnly(uint32_t cp) {
    // 逐字解碼比對（表小，線性掃描即可；呼叫端只對漢字呼叫）。
    const char* p = SimplifiedOnlyChars();
    while (*p != '\0') {
        const auto* u = reinterpret_cast<const unsigned char*>(p);
        uint32_t value = 0;
        int len = 0;
        if (u[0] < 0x80) {
            value = u[0];
            len = 1;
        } else if ((u[0] & 0xE0) == 0xC0) {
            value = u[0] & 0x1F;
            len = 2;
        } else if ((u[0] & 0xF0) == 0xE0) {
            value = u[0] & 0x0F;
            len = 3;
        } else {
            value = u[0] & 0x07;
            len = 4;
        }
        for (int i = 1; i < len; ++i) {
            value = (value << 6) | (u[i] & 0x3F);
        }
        if (value == cp) {
            return true;
        }
        p += len;
    }
    return false;
}

}  // namespace translate_language_detail

inline TextLanguage DetectTextLanguage(const std::string& text) {
    int kana = 0, hangul = 0, han = 0, latin = 0, simplified = 0;
    const auto* u = reinterpret_cast<const unsigned char*>(text.data());
    const size_t n = text.size();
    for (size_t i = 0; i < n;) {
        uint32_t cp = 0;
        int len = 0;
        if (u[i] < 0x80) {
            cp = u[i];
            len = 1;
        } else if ((u[i] & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((u[i] & 0x1F) << 6) | (u[i + 1] & 0x3F);
            len = 2;
        } else if ((u[i] & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((u[i] & 0x0F) << 12) | ((u[i + 1] & 0x3F) << 6) | (u[i + 2] & 0x3F);
            len = 3;
        } else if ((u[i] & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((u[i] & 0x07) << 18) | ((u[i + 1] & 0x3F) << 12) | ((u[i + 2] & 0x3F) << 6) |
                 (u[i + 3] & 0x3F);
            len = 4;
        } else {
            ++i;  // 無效位元組跳過，不計入分類
            continue;
        }
        i += static_cast<size_t>(len);
        if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0x31F0 && cp <= 0x31FF)) {
            ++kana;  // 平假名／片假名（含長音符）
        } else if ((cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0x1100 && cp <= 0x11FF) ||
                   (cp >= 0x3130 && cp <= 0x318F)) {
            ++hangul;  // 諺文音節／字母
        } else if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF)) {
            ++han;
            if (translate_language_detail::IsSimplifiedOnly(cp)) {
                ++simplified;
            }
        } else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') ||
                   (cp >= 0x00C0 && cp <= 0x00FF && cp != 0x00D7 && cp != 0x00F7)) {
            ++latin;
        }
    }
    const int total = kana + hangul + han + latin;
    if (total < 4) {
        return TextLanguage::kUnknown;  // 太短，不誤排除
    }
    if (hangul >= 3 && hangul * 2 >= total) {
        return TextLanguage::kKorean;
    }
    // 日文：假名至少 2 個且佔假名＋漢字的四分之一以上（漢字多的標題
    // 也涵蓋；中文引一兩個假名不會誤判）。
    if (kana >= 2 && kana * 4 >= kana + han && kana * 2 >= latin) {
        return TextLanguage::kJapanese;
    }
    if (han * 2 >= total) {
        return simplified >= 2 ? TextLanguage::kChineseSimplified
                               : TextLanguage::kChineseTraditional;
    }
    if (latin * 10 >= total * 7) {
        return TextLanguage::kEnglish;
    }
    return TextLanguage::kUnknown;  // 混雜，無主導語言
}
