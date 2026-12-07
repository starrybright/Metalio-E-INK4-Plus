// Host test for ZhuyinComposition and the generated syllable table.
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -o /tmp/test_zhuyin \
//       tools/ime/zh_TW/test_zhuyin_composition.cc
//   /tmp/test_zhuyin [path/to/pinyin-dictionary.bin]
//
// Without a dictionary argument only composition tests run. With the
// zh-TW dictionary, candidate lookups are verified end to end.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "infra/ime/zh_CN/pinyin_dictionary.h"
#include "infra/ime/zh_TW/zhuyin_composition.h"

static int failures = 0;

static void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

static void CheckKey(const ZhuyinComposition& comp, const char* key, const char* what) {
    if (std::strcmp(comp.PinyinKey(), key) != 0) {
        ++failures;
        std::printf("FAIL: %s: key=%s expected=%s display=%s\n", what, comp.PinyinKey(), key, comp.Display());
    }
}

// Type a UTF-8 zhuyin string symbol by symbol (tones included).
static ZhuyinComposition::Result Type(ZhuyinComposition& comp, const char* utf8) {
    auto result = ZhuyinComposition::Result::kAccepted;
    for (const char* p = utf8; *p;) {
        char symbol[5] = {};
        size_t length = 1;
        const auto first = static_cast<unsigned char>(*p);
        if (first >= 0xf0) {
            length = 4;
        } else if (first >= 0xe0) {
            length = 3;
        } else if (first >= 0xc0) {
            length = 2;
        }
        std::memcpy(symbol, p, length);
        const int code = ZhuyinSymbolCode(symbol);
        if (code < 0) {
            std::printf("FAIL: test input has non-zhuyin symbol %s\n", symbol);
            ++failures;
            return ZhuyinComposition::Result::kRejected;
        }
        result = code >= 37 ? comp.TypeTone(static_cast<uint8_t>(code - 37))
                            : comp.TypeSymbol(static_cast<uint8_t>(code));
        if (result != ZhuyinComposition::Result::kAccepted) {
            return result;
        }
        p += length;
    }
    return result;
}

static std::string Lookup(FILE* dict, const char* key) {
    static char buffer[PinyinDictionary::kMaxCandidateBytes + 1];
    size_t bytes = 0;
    const auto result = PinyinDictionary::Lookup(dict, key, buffer, bytes);
    if (result != PinyinDictionary::Result::Ready) {
        return {};
    }
    return {buffer, bytes};
}

static bool HasCandidate(const std::string& payload, const char* word) {
    return payload.find(word) != std::string::npos;
}

int main(int argc, char** argv) {
    // Basic syllables and tones.
    {
        ZhuyinComposition comp;
        Check(Type(comp, "ㄩㄝˋ") == ZhuyinComposition::Result::kAccepted, "type yue4");
        CheckKey(comp, "yue", "yue4 key");
        Check(std::strcmp(comp.Display(), "ㄩㄝˋ") == 0, "yue4 display");
        Check(comp.SymbolCount() == 3, "yue4 symbol count");
        Check(Type(comp, "ㄉㄨˊ") == ZhuyinComposition::Result::kAccepted, "type du2");
        CheckKey(comp, "yuedu", "yuedu key");
        Check(std::strcmp(comp.Display(), "ㄩㄝˋㄉㄨˊ") == 0, "yuedu display");
    }
    // Tone 1 via space finalization; second finalize is a no-op signal.
    {
        ZhuyinComposition comp;
        Type(comp, "ㄉㄨ");
        CheckKey(comp, "du", "du partial key");
        Check(comp.FinalizeFirstTone(), "space finalizes du");
        CheckKey(comp, "du", "du finalized key");
        Check(comp.SymbolCount() == 2, "tone1 marker not displayed");
        Check(!comp.FinalizeFirstTone(), "second space has nothing to finalize");
        Check(Type(comp, "ㄚ") == ZhuyinComposition::Result::kAccepted, "a after finalize");
        CheckKey(comp, "dua", "dua key after finalize+a");
        Check(comp.Backspace(), "backspace removes a display char");
        CheckKey(comp, "du", "backspace to finalized du");
        Check(!comp.Backspace(), "backspace over tone1 marker removes no display char");
        CheckKey(comp, "du", "unfinalized du key");
        Check(comp.HasCurrentSyllable(), "du current again");
    }
    // Backspace recompute across syllable boundaries.
    {
        ZhuyinComposition comp;
        Type(comp, "ㄩㄝˋㄉㄨˊ");
        comp.Backspace();
        CheckKey(comp, "yuedu", "bs1 key");
        comp.Backspace();
        CheckKey(comp, "yued", "bs2 key (initial prefix)");
        comp.Backspace();
        CheckKey(comp, "yue", "bs3 key");
        comp.Backspace();
        CheckKey(comp, "yue", "bs4 key (tone removed)");
        comp.Backspace();
        CheckKey(comp, "yu", "bs5 key");
        comp.Backspace();
        Check(comp.Empty(), "bs6 empty");
        CheckKey(comp, "", "empty key");
    }
    // Illegal orders are rejected without changing state.
    {
        ZhuyinComposition comp;
        Check(comp.TypeTone(1) == ZhuyinComposition::Result::kRejected, "tone first rejected");
        Type(comp, "ㄉ");
        Check(Type(comp, "ㄩ") == ZhuyinComposition::Result::kRejected, "d+ue rejected");
        CheckKey(comp, "d", "state unchanged after reject");
        ZhuyinComposition comp2;
        Type(comp2, "ㄍ");
        Check(Type(comp2, "ㄧ") == ZhuyinComposition::Result::kRejected, "g+i rejected");
        ZhuyinComposition comp3;
        Type(comp3, "ㄈ");
        Check(Type(comp3, "ㄩ") == ZhuyinComposition::Result::kRejected, "f+ue rejected");
        Check(Type(comp3, "ㄧㄠ") == ZhuyinComposition::Result::kAccepted, "fiao accepted");
        CheckKey(comp3, "fiao", "fiao key");
        ZhuyinComposition comp4;
        Type(comp4, "ㄐ");
        Check(comp4.TypeTone(0) == ZhuyinComposition::Result::kRejected, "tone after bare j rejected");
    }
    // Empty-rhyme initials and er.
    {
        ZhuyinComposition comp;
        Type(comp, "ㄓ");
        CheckKey(comp, "zhi", "zhi empty rhyme");
        Type(comp, "ㄉㄠˋ");
        CheckKey(comp, "zhidao", "zhidao key");
        ZhuyinComposition comp2;
        Type(comp2, "ㄗˋ");
        CheckKey(comp2, "zi", "zi key");
        ZhuyinComposition comp3;
        Type(comp3, "ㄦˊ");
        CheckKey(comp3, "er", "er key");
        ZhuyinComposition comp4;
        Type(comp4, "ㄏㄨㄚㄦ");
        CheckKey(comp4, "huaer", "huaer key");
    }
    // U-umlaut conventions match dictionary keys (nv/lv, ju/yu).
    {
        ZhuyinComposition comp;
        Type(comp, "ㄋㄩˇ");
        CheckKey(comp, "nv", "nv key");
        ZhuyinComposition comp2;
        Type(comp2, "ㄌㄩˋㄙㄜˋ");
        CheckKey(comp2, "lvse", "lvse key");
        ZhuyinComposition comp3;
        Type(comp3, "ㄐㄩㄝˊ");
        CheckKey(comp3, "jue", "jue key");
        ZhuyinComposition comp4;
        Type(comp4, "ㄒㄩㄝˊ");
        CheckKey(comp4, "xue", "xue key");
    }
    // Auto-finalize: a symbol that cannot extend a complete syllable
    // starts the next syllable.
    {
        ZhuyinComposition comp;
        Type(comp, "ㄓㄨㄥㄨㄣˊ");
        CheckKey(comp, "zhongwen", "zhongwen key");
        ZhuyinComposition comp2;
        Type(comp2, "ㄍㄨㄚ");
        CheckKey(comp2, "gua", "gua extends gu");
        ZhuyinComposition comp3;
        Type(comp3, "ㄉㄨㄚ");
        CheckKey(comp3, "dua", "dua auto-finalizes du");
    }
    // Symbol cap.
    {
        ZhuyinComposition comp;
        ZhuyinComposition::Result result = ZhuyinComposition::Result::kAccepted;
        for (int i = 0; i < 40 && result == ZhuyinComposition::Result::kAccepted; ++i) {
            result = Type(comp, "ㄚ");
        }
        Check(result == ZhuyinComposition::Result::kFull, "symbol cap reports full");
    }
    // Every table entry round-trips through the state machine.
    {
        int roundtrip_failures = 0;
        for (const auto& entry : kZhuyinSyllables) {
            ZhuyinComposition comp;
            bool ok = true;
            for (int i = 0; i < entry.count; ++i) {
                ok &= comp.TypeSymbol(entry.symbols[i]) == ZhuyinComposition::Result::kAccepted;
            }
            ok &= comp.TypeTone(1) == ZhuyinComposition::Result::kAccepted;
            ok &= std::strcmp(comp.PinyinKey(), entry.pinyin) == 0;
            if (!ok) {
                ++roundtrip_failures;
                std::printf("FAIL: roundtrip %s -> %s\n", entry.pinyin, comp.PinyinKey());
            }
        }
        Check(roundtrip_failures == 0, "table roundtrip");
        std::printf("table roundtrip: %zu entries, %d failures\n",
                    sizeof(kZhuyinSyllables) / sizeof(kZhuyinSyllables[0]), roundtrip_failures);
    }
    // Candidate iteration: Chinese words only, no literal pinyin.
    {
        ZhuyinComposition comp;
        Type(comp, "ㄩㄝˋㄉㄨˊ");
        Check(comp.SetCandidates("閱讀 月度 yuedu 悅讀"), "set candidates");
        size_t cursor = 0;
        const auto first = comp.NextCandidate(cursor);
        Check(first == "閱讀", "first candidate is reading");
        const auto second = comp.NextCandidate(cursor);
        Check(second == "月度", "second candidate");
        const auto third = comp.NextCandidate(cursor);
        Check(third == "悅讀", "english literal skipped");
        Check(comp.NextCandidate(cursor).empty(), "candidates exhausted");
        Check(!comp.SetCandidates("bad  payload"), "invalid payload rejected");
    }
    // End-to-end dictionary lookups.
    if (argc > 1) {
        FILE* dict = std::fopen(argv[1], "rb");
        Check(dict != nullptr, "open dictionary");
        if (dict != nullptr) {
            const struct {
                const char* zhuyin;
                const char* word;
            } probes[] = {
                {"ㄩㄝˋㄉㄨˊ", "閱讀"}, {"ㄕㄨ", "書"}, {"ㄊㄞˊㄨㄢ", "臺灣"},
                {"ㄋㄩˇ", "女"}, {"ㄌㄩˋㄙㄜˋ", "綠色"}, {"ㄦˊ", "兒"},
                {"ㄓ", "知"}, {"ㄗˋ", "字"}, {"ㄐㄩㄝˊ", "決"}, {"ㄒㄩㄝˊ", "學"},
                {"ㄓㄨㄥㄨㄣˊ", "中文"}, {"ㄒㄧㄠˇㄕㄨㄛ", "小說"},
            };
            for (const auto& probe : probes) {
                ZhuyinComposition comp;
                Type(comp, probe.zhuyin);
                const std::string payload = Lookup(dict, comp.PinyinKey());
                if (!HasCandidate(payload, probe.word)) {
                    ++failures;
                    std::printf("FAIL: lookup %s (%s) lacks %s\n", probe.zhuyin, comp.PinyinKey(), probe.word);
                }
            }
            std::fclose(dict);
        }
    }
    if (failures == 0) {
        std::printf("ZHUYIN_HOST_TEST PASS\n");
        return 0;
    }
    std::printf("ZHUYIN_HOST_TEST FAIL failures=%d\n", failures);
    return 1;
}
