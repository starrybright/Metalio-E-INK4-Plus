// Host regression tests for port-96 "mines": fork invariants that an
// upstream merge can silently break. BookFormat is checked by including
// the real header; the rest are static source checks because the owning
// translation units pull in LVGL/ESP-IDF and cannot host-compile.
//
// Mines covered:
//   * BookFormat numbering: kCbz=4 (fork, predates upstream), kMobi=5,
//     kFb2=6. POS/BKM/RSI sidecars store the format as uint32, so any
//     renumbering corrupts existing SD data.
//   * BookPrefsPersistKind numbering: kBookmarkSort=21, kAutoTurn=22,
//     kHyphenation=23 (append-only; pending-slot array indexed by kind).
//   * Hyphenation defaults OFF in both reader prefs (s_hyphenation /
//     NVS GetInt default) and user_config (CFG_INT default), so merging
//     upstream hyphenation must not repaginate existing books.
//   * checklist_screen has no !ApiHasHost gate in code (fork checklist
//     source is Google/self-hosted; the upstream gate silently kills
//     refresh). Comments mentioning it are stripped before checking.
//   * user_config language whitelist contains zh-TW.
//   * home_screen does not exclude Checklist under GLOBAL (no
//     CONFIG_PRODUCT_GLOBAL guard / special-case skip in
//     AppendBuiltinApps, and Checklist stays in the app lists).
//   * settings_language_tab hides ru-RU under GLOBAL (the ru-RU row is
//     inside #if !CONFIG_PRODUCT_GLOBAL; GLOBAL does not bundle ru).
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main tools/tests/test_port96_mines.cc -o /tmp/test_port96_mines
//   /tmp/test_port96_mines [repo-root]   // default: current directory
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "infra/storage/sd_data_layout.h"

// Compile-time mine: exact BookFormat numbering (append-only).
static_assert(static_cast<int>(BookFormat::kUnknown) == 0, "kUnknown must stay 0");
static_assert(static_cast<int>(BookFormat::kTxt) == 1, "kTxt must stay 1");
static_assert(static_cast<int>(BookFormat::kEpub) == 2, "kEpub must stay 2");
static_assert(static_cast<int>(BookFormat::kEbook) == 3, "kEbook must stay 3");
static_assert(static_cast<int>(BookFormat::kCbz) == 4, "kCbz must stay 4 (fork, predates MOBI/FB2)");
static_assert(static_cast<int>(BookFormat::kMobi) == 5, "kMobi must stay 5");
static_assert(static_cast<int>(BookFormat::kFb2) == 6, "kFb2 must stay 6");

static int g_pass = 0;
static int g_fail = 0;
static std::string g_root = ".";

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

static std::string ReadFile(const std::string& rel) {
    std::ifstream in(g_root + "/" + rel, std::ios::binary);
    if (!in) {
        std::printf("FAIL: cannot open %s (run from repo root or pass repo-root)\n", rel.c_str());
        ++g_fail;
        return {};
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static bool Contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

static size_t CountOccurrences(const std::string& hay, const std::string& needle) {
    size_t count = 0;
    for (size_t pos = hay.find(needle); pos != std::string::npos; pos = hay.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

// Strip // and /* */ comments while preserving string/char literals, so a
// comment explaining a removed gate does not trip the code check.
static std::string StripComments(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    enum State { kCode, kString, kChar, kLineComment, kBlockComment } state = kCode;
    for (size_t i = 0; i < src.size(); ++i) {
        const char c = src[i];
        const char next = i + 1 < src.size() ? src[i + 1] : '\0';
        switch (state) {
            case kCode:
                if (c == '"') { state = kString; out += c; }
                else if (c == '\'') { state = kChar; out += c; }
                else if (c == '/' && next == '/') { state = kLineComment; ++i; }
                else if (c == '/' && next == '*') { state = kBlockComment; ++i; }
                else { out += c; }
                break;
            case kString:
                out += c;
                if (c == '\\' && next != '\0') { out += next; ++i; }
                else if (c == '"') { state = kCode; }
                break;
            case kChar:
                out += c;
                if (c == '\\' && next != '\0') { out += next; ++i; }
                else if (c == '\'') { state = kCode; }
                break;
            case kLineComment:
                if (c == '\n') { state = kCode; out += c; }
                break;
            case kBlockComment:
                if (c == '*' && next == '/') { state = kCode; ++i; }
                else if (c == '\n') { out += c; }
                break;
        }
    }
    return out;
}

// Extract a function body by signature substring (brace matching on
// comment-stripped source; string literals may contain braces in theory,
// none do in the functions checked here).
static std::string ExtractBody(const std::string& code, const std::string& signature) {
    const size_t sig = code.find(signature);
    if (sig == std::string::npos) return {};
    const size_t brace = code.find('{', sig);
    if (brace == std::string::npos) return {};
    int depth = 0;
    for (size_t i = brace; i < code.size(); ++i) {
        if (code[i] == '{') ++depth;
        else if (code[i] == '}' && --depth == 0) return code.substr(brace, i - brace + 1);
    }
    return {};
}

int main(int argc, char** argv) {
    if (argc > 1) g_root = argv[1];

    // BookFormat: runtime mirror of the static_asserts so the count shows.
    Check("BookFormat kCbz=4", static_cast<int>(BookFormat::kCbz) == 4);
    Check("BookFormat kMobi=5", static_cast<int>(BookFormat::kMobi) == 5);
    Check("BookFormat kFb2=6", static_cast<int>(BookFormat::kFb2) == 6);

    // BookPrefsPersistKind numbering (enum lives in a .cc, check source).
    const std::string prefs = ReadFile("main/business/reader/book_reader_prefs.cc");
    Check("BookPrefsPersistKind kBookmarkSort=21", Contains(prefs, "kBookmarkSort = 21"));
    Check("BookPrefsPersistKind kAutoTurn=22", Contains(prefs, "kAutoTurn = 22"));
    Check("BookPrefsPersistKind kHyphenation=23", Contains(prefs, "kHyphenation = 23"));
    Check("BookPrefsPersistKind kCount after kHyphenation",
          prefs.find("kHyphenation = 23") < prefs.find("kCount,", prefs.find("kHyphenation = 23")));

    // Hyphenation default OFF: prefs (static init + NVS default).
    Check("prefs s_hyphenation defaults 0", Contains(prefs, "s_hyphenation = 0"));
    Check("prefs hyphenation NVS default 0", Contains(prefs, "GetInt(\"hyphenation\", 0)"));
    Check("prefs hyphenation not defaulted on", !Contains(prefs, "GetInt(\"hyphenation\", 1)"));

    // Hyphenation default OFF + language whitelist: user_config.
    const std::string user_config = ReadFile("main/sysmgmt/storage/user_config.cc");
    Check("user_config hyphenation CFG_INT default 0",
          Contains(user_config, "CFG_INT(\"reader\", \"hyphenation\", 0,"));
    const size_t lang_pos = user_config.find("HasKey(field, \"language\")");
    const std::string lang_block =
        lang_pos == std::string::npos ? "" : user_config.substr(lang_pos, 400);
    Check("user_config language whitelist has zh-TW",
          Contains(lang_block, "strcmp(text, \"zh-TW\")"));

    // Reader TextStyle default (extra guard, same mine).
    const std::string reader_types = ReadFile("main/business/reader/reader_types.h");
    Check("TextStyle hyphenation defaults false", Contains(reader_types, "bool hyphenation = false"));

    // checklist_screen: no ApiHasHost gate in code (comments stripped).
    const std::string checklist = StripComments(ReadFile("main/ui/apps/checklist/checklist_screen.cc"));
    Check("checklist_screen code has no !ApiHasHost gate", !Contains(checklist, "!ApiHasHost"));
    Check("checklist_screen code has no ApiHasHost at all", !Contains(checklist, "ApiHasHost"));

    // home_screen: GLOBAL must not exclude Checklist.
    const std::string home = StripComments(ReadFile("main/ui/home/home_screen.cc"));
    const std::string append_body = ExtractBody(home, "AppendBuiltinApps(std::vector<AppEntry>& apps");
    Check("home AppendBuiltinApps found", !append_body.empty());
    Check("home AppendBuiltinApps has no CONFIG_PRODUCT_GLOBAL guard",
          !Contains(append_body, "CONFIG_PRODUCT_GLOBAL"));
    Check("home AppendBuiltinApps has no Checklist special-case skip",
          !Contains(append_body, "UiAppId::Checklist"));
    Check("home app lists still include Checklist (>=3 entries)",
          CountOccurrences(home, "UiAppId::Checklist") >= 3);

    // settings_language_tab: ru-RU row hidden under GLOBAL.
    const std::string lang_tab = ReadFile("main/ui/apps/settings/settings_language_tab.cc");
    bool ru_guarded = false;
    bool zh_tw_present = Contains(lang_tab, "{\"zh-TW\"");
    {
        std::istringstream lines(lang_tab);
        std::string line;
        std::vector<std::string> pp_stack;
        while (std::getline(lines, line)) {
            const size_t first = line.find_first_not_of(" \t");
            const std::string trimmed = first == std::string::npos ? "" : line.substr(first);
            if (trimmed.rfind("#if", 0) == 0) {
                pp_stack.push_back(trimmed);
            } else if (trimmed.rfind("#endif", 0) == 0) {
                if (!pp_stack.empty()) pp_stack.pop_back();
            } else if (Contains(line, "{\"ru-RU\"")) {
                for (const auto& cond : pp_stack) {
                    if (Contains(cond, "!CONFIG_PRODUCT_GLOBAL")) ru_guarded = true;
                }
            }
        }
    }
    Check("settings_language_tab zh-TW row present", zh_tw_present);
    Check("settings_language_tab ru-RU hidden under GLOBAL (!CONFIG_PRODUCT_GLOBAL)", ru_guarded);

    std::printf("port96 mines: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
