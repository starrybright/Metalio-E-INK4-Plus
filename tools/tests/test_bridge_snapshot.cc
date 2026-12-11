// Host tests for the C voice-bridge answer snapshot pure functions (89.36).
// Build: g++ -std=c++17 -I main tools/tests/test_bridge_snapshot.cc -o /tmp/test_bridge_snapshot
#include <cstdio>
#include <string>
#include <vector>
#include "ui/apps/book/reader/book_voice_bridge_snapshot.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

// Stub flow item: kind + spans (text, bold).
struct StubItem {
    BridgeFlowItemView::Kind kind = BridgeFlowItemView::Kind::kOther;
    std::vector<BridgeSpanView> spans;
};

static StubItem Rich(const std::vector<std::pair<const char*, bool>>& spans) {
    StubItem item;
    item.kind = BridgeFlowItemView::Kind::kRichText;
    for (const auto& span : spans) {
        item.spans.push_back(BridgeSpanView{span.first, span.second});
    }
    return item;
}

static StubItem Gap() {
    StubItem item;
    item.kind = BridgeFlowItemView::Kind::kGap;
    return item;
}

static StubItem Other() {
    return StubItem{};
}

static BridgeFlowItemView Access(const StubItem& item) {
    BridgeFlowItemView view;
    view.kind = item.kind;
    view.spans = item.spans;
    return view;
}

static std::string Snap(const std::vector<StubItem>& flow, const char* prefix = "AI：") {
    return BridgeSnapshotLatestAssistantTurn(flow.begin(), flow.end(), prefix, Access);
}

static bool Has(const std::vector<StubItem>& flow, const char* prefix = "AI：") {
    return BridgeHasAssistantTurn(flow.begin(), flow.end(), prefix, Access);
}

int main() {
    const std::vector<StubItem> empty;
    Check("empty flow -> empty", Snap(empty).empty());
    Check("empty flow -> no turn", !Has(empty));

    // 單一 assistant turn：跳過粗體 "AI：" 前綴，只取正文。
    const std::vector<StubItem> single = {Rich({{"AI：", true}, {"這是答案。", false}})};
    Check("single turn skips AI prefix", Snap(single) == "這是答案。");
    Check("single turn has turn", Has(single));

    // 多句同一輪（MsgGap 分隔）：依序串起，句間換行。
    const std::vector<StubItem> multi = {
        Rich({{"AI：", true}, {"第一句。", false}}),
        Gap(),
        Rich({{"AI：", true}, {"第二句。", false}}),
    };
    Check("multi-sentence turn joined", Snap(multi) == "第一句。\n第二句。");
    Check("multi-sentence turn has turn", Has(multi));

    // 使用者 turn 在後：只取其前的最新 assistant turn，不含更早輪次。
    const std::vector<StubItem> two_turns = {
        Rich({{"AI：", true}, {"舊答案。", false}}),
        Gap(),
        Rich({{"使用者：", true}, {"你好", false}}),
        Gap(),
        Rich({{"AI：", true}, {"新答案。", false}}),
        Gap(),
        Rich({{"使用者：", true}, {"再問一次", false}}),
    };
    Check("latest turn only", Snap(two_turns) == "新答案。");
    Check("latest turn has turn", Has(two_turns));

    // 只有使用者 turn：無答案。
    const std::vector<StubItem> user_only = {Rich({{"使用者：", true}, {"你好", false}})};
    Check("user only -> empty", Snap(user_only).empty());
    Check("user only -> no turn", !Has(user_only));

    // 無前綴 RichText（卡片類）：視為邊界，停止收集。
    const std::vector<StubItem> card = {
        Rich({{"AI：", true}, {"舊答案。", false}}),
        Gap(),
        Rich({{"卡片標題", true}, {"卡片內文", false}}),
        Gap(),
        Rich({{"AI：", true}, {"新答案。", false}}),
    };
    Check("card boundary stops collection", Snap(card) == "新答案。");

    // Header／其他種類為邊界。
    const std::vector<StubItem> header = {
        Rich({{"AI：", true}, {"舊答案。", false}}),
        Other(),
        Rich({{"AI：", true}, {"新答案。", false}}),
    };
    Check("other kind boundary stops collection", Snap(header) == "新答案。");

    // 非粗體 "AI：" 正文 span 不跳過（只有粗體前綴才跳）。
    const std::vector<StubItem> literal = {Rich({{"AI：", true}, {"他說 AI：你好", false}})};
    Check("non-bold AI literal kept", Snap(literal) == "他說 AI：你好");

    // spans 為空的 assistant 項目：不 crash，貢獻空字串。
    const std::vector<StubItem> empty_spans = {Rich({{"AI：", true}})};
    Check("prefix-only item -> empty answer", Snap(empty_spans).empty());
    Check("prefix-only item counts as turn", Has(empty_spans));

    // 同一項目多 span 串接。
    const std::vector<StubItem> spans = {Rich({{"AI：", true}, {"甲", false}, {"乙", true}, {"丙", false}})};
    Check("spans concatenated", Snap(spans) == "甲乙丙");

    // UTF-8 截斷：不切半個字元（"。" 為 3 bytes；上限 5 時取 "甲。"... 驗整數邊界）。
    const std::string long_text(20000, 'x');  // ASCII：截斷點整齊
    std::vector<StubItem> long_flow = {Rich({{"AI：", true}, {long_text.c_str(), false}})};
    Check("ascii truncation to 16384", Snap(long_flow).size() == 16384);
    // 多位元組：每字 3 bytes，上限 16384 不是 3 的倍數 → 結尾不可為半個字。
    std::string cjk_text;
    for (int i = 0; i < 6000; ++i) {
        cjk_text += "中";  // U+4E2D，3 bytes
    }
    std::vector<StubItem> cjk_flow = {Rich({{"AI：", true}, {cjk_text.c_str(), false}})};
    const std::string cjk_out = Snap(cjk_flow);
    Check("cjk truncation multiple of 3", cjk_out.size() % 3 == 0);
    Check("cjk truncation within limit", cjk_out.size() <= 16384 && cjk_out.size() > 16384 - 3);
    Check("truncate helper keeps whole chars",
          BridgeTruncateUtf8("中文測試", 5) == "中");  // 5 bytes: 中(3)+文前 2 bytes 退回

    // 自訂上限：小上限仍正確截斷。
    const std::vector<StubItem> small = {Rich({{"AI：", true}, {"第一句。第二句。", false}})};
    Check("custom max bytes",
          BridgeSnapshotLatestAssistantTurn(small.begin(), small.end(), "AI：", Access, 9) == "第一句");

    std::printf("bridge snapshot: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
