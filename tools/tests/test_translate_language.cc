// Host tests for translate target-language source detection (Abel 2026-12-11).
// Build: g++ -std=c++17 -I main tools/tests/test_translate_language.cc -o /tmp/test_translate_language
#include <cstdio>
#include <string>
#include "business/reader/translate_language.h"

static int g_pass = 0;
static int g_fail = 0;
static void Check(const char* name, const std::string& text, TextLanguage want) {
    const TextLanguage got = DetectTextLanguage(text);
    if (got == want) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=%d want=%d\n", name, static_cast<int>(got), static_cast<int>(want));
    }
}

int main() {
    Check("traditional chinese", "紫藤花開的時候，他站在院子裡看著遠方的山，心裡想著故鄉的人。",
          TextLanguage::kChineseTraditional);
    Check("simplified chinese", "这个国家的人们为了生活，每天都要面对很多问题。",
          TextLanguage::kChineseSimplified);
    Check("english", "The quick brown fox jumps over the lazy dog near the river bank.",
          TextLanguage::kEnglish);
    Check("japanese kana+kanji", "今日は良い天気ですね。明日も晴れるでしょう。",
          TextLanguage::kJapanese);
    Check("japanese katakana", "コンピュータの画面にカタカナが表示されています。",
          TextLanguage::kJapanese);
    Check("korean", "오늘은 날씨가 좋습니다. 내일도 맑을 것입니다.", TextLanguage::kKorean);
    Check("mixed zh+en terms", "他用電腦寫程式，偶爾查一下 API 文件和 SDK 範例。",
          TextLanguage::kChineseTraditional);
    Check("english with a name", "Mr. Tanaka said the meeting starts at nine tomorrow morning.",
          TextLanguage::kEnglish);
    Check("too short", "你好", TextLanguage::kUnknown);
    Check("numbers only", "2026-12-11 17:52:10", TextLanguage::kUnknown);
    Check("mixed no dominant", "中文 English 日本語 한국어", TextLanguage::kUnknown);
    Check("empty", "", TextLanguage::kUnknown);
    Check("single kana in chinese", "他說了一句「ありがとう」就離開了，留下眾人面面相覷。",
          TextLanguage::kChineseTraditional);
    std::printf("translate language: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
