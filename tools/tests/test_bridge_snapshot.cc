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

static std::string SnapQ(const std::vector<StubItem>& flow, size_t max_bytes = kBridgeMaxQuestionBytes) {
    return BridgeSnapshotLatestUserTurn(flow.begin(), flow.end(), "使用者：", "AI：", Access, max_bytes);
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

    // ── 第 2 項：問題快照（BridgeSnapshotLatestUserTurn）──
    // 單一使用者 turn 在答案前：取問題正文，跳過粗體「使用者：」前綴。
    const std::vector<StubItem> q_single = {
        Rich({{"使用者：", true}, {"這段在講什麼", false}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question single turn", SnapQ(q_single) == "這段在講什麼");

    // 尾端追問（答案未到）不算：取產生最新答案的那一則問題。
    const std::vector<StubItem> q_tail_user = {
        Rich({{"使用者：", true}, {"舊問題", false}}),
        Gap(),
        Rich({{"AI：", true}, {"舊答案。", false}}),
        Gap(),
        Rich({{"使用者：", true}, {"再問一次", false}}),
    };
    Check("question ignores trailing user turn", SnapQ(q_tail_user) == "舊問題");

    // 兩輪：只取最新一輪的問題。
    const std::vector<StubItem> q_two = {
        Rich({{"使用者：", true}, {"第一問", false}}),
        Gap(),
        Rich({{"AI：", true}, {"第一答。", false}}),
        Gap(),
        Rich({{"使用者：", true}, {"第二問", false}}),
        Gap(),
        Rich({{"AI：", true}, {"第二答。", false}}),
    };
    Check("question latest turn only", SnapQ(q_two) == "第二問");

    // 只有使用者 turn、無答案：回傳空（覆蓋頁只在有答案時開）。
    Check("question user only -> empty", SnapQ(user_only).empty());

    // 只有答案、無使用者 turn：回傳空，該行省略。
    const std::vector<StubItem> q_no_user = {Rich({{"AI：", true}, {"答案。", false}})};
    Check("question answer only -> empty", SnapQ(q_no_user).empty());

    // 連續兩則使用者項目串起（句間換行）。
    const std::vector<StubItem> q_multi = {
        Rich({{"使用者：", true}, {"前半句", false}}),
        Gap(),
        Rich({{"使用者：", true}, {"後半句", false}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question multi items joined", SnapQ(q_multi) == "前半句\n後半句");

    // 卡片／其他種類為邊界：答案前不是使用者 turn 時不取更早輪次。
    const std::vector<StubItem> q_card = {
        Rich({{"使用者：", true}, {"舊問題", false}}),
        Gap(),
        Rich({{"卡片標題", true}, {"卡片內文", false}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question card boundary -> empty", SnapQ(q_card).empty());

    // 只有前綴、無正文的項目（照片提問 sender 項）：視為拿不到，省略該行。
    const std::vector<StubItem> q_prefix_only = {
        Rich({{"使用者：", true}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question prefix-only -> empty", SnapQ(q_prefix_only).empty());

    // 非粗體「使用者：」正文 span 不跳過。
    const std::vector<StubItem> q_literal = {
        Rich({{"使用者：", true}, {"他說 使用者：你好", false}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question non-bold prefix literal kept", SnapQ(q_literal) == "他說 使用者：你好");

    // UTF-8 安全截斷：上限 9 bytes 取「第一句」（3 字 × 3 bytes）。
    const std::vector<StubItem> q_long = {
        Rich({{"使用者：", true}, {"第一句第二句第三句", false}}),
        Gap(),
        Rich({{"AI：", true}, {"答案。", false}}),
    };
    Check("question truncation utf8 safe", SnapQ(q_long, 9) == "第一句");

    // 第 3 項：會話狀態行文字（BridgeSessionStatusText）。
    // 格式字串以 stub 傳入（與韌體 LangString_BOOK_AI_SESSION_* 同形）。
    const char* kAlive = "對話進行中";
    const char* kEnded = "對話已結束";
    const char* kMinFmt = "對話進行中（約 %d 分鐘後結束）";
    const char* kSecFmt = "對話進行中（約 %d 秒後結束）";
    auto Status = [&](bool alive, int64_t last_us, int64_t now_us) {
        return BridgeSessionStatusText(alive, last_us, now_us, kAlive, kEnded, kMinFmt, kSecFmt);
    };
    const int64_t kNow = 1000000000LL;  // 微秒
    Check("status ended", Status(false, kNow - 10000000LL, kNow) == "對話已結束");
    Check("status ended ignores last activity", Status(false, 0, kNow) == "對話已結束");
    Check("status alive no activity -> plain", Status(true, 0, kNow) == "對話進行中");
    Check("status alive 10s ago -> about 2 min",
          Status(true, kNow - 10000000LL, kNow) == "對話進行中（約 2 分鐘後結束）");
    Check("status alive 89s ago -> about 1 min",
          Status(true, kNow - 89000000LL, kNow) == "對話進行中（約 1 分鐘後結束）");
    Check("status alive 90s ago -> 60 sec boundary",
          Status(true, kNow - 90000000LL, kNow) == "對話進行中（約 60 秒後結束）");
    Check("status alive 100s ago -> 50 sec",
          Status(true, kNow - 100000000LL, kNow) == "對話進行中（約 50 秒後結束）");
    Check("R15 countdown buckets to 10s", Status(true, kNow - 93000000LL, kNow) == "對話進行中（約 60 秒後結束）");
    Check("status alive 149s ago -> 1 sec",
          Status(true, kNow - 149000000LL, kNow) == "對話進行中（約 10 秒後結束）");
    Check("status estimate exhausted -> plain, not ended",
          Status(true, kNow - 150000000LL, kNow) == "對話進行中");
    Check("status long exhausted -> plain, not ended",
          Status(true, kNow - 200000000LL, kNow) == "對話進行中");
    Check("status future last activity clamped",
          Status(true, kNow + 5000000LL, kNow) == "對話進行中（約 2 分鐘後結束）");

    // 第 5 項：朗讀／停止鈕顯示閘門（BridgeShowReadAloudStopButton）。
    // 預設（後端未完成）不顯示；播音進行中才顯示〔停止播音〕；播完／停播隱藏。
    Check("readaloud gate default hidden", !BridgeShowReadAloudStopButton(false));
    Check("readaloud gate playing shows stop", BridgeShowReadAloudStopButton(true));
    Check("readaloud gate stopped hides again", !BridgeShowReadAloudStopButton(false));

    // 第 6 項：C2 常駐提示行顯示判斷（BridgeShowPttHoldHint）。
    // 閱讀語音問會話的聆聽（S3）／待命等待說話（S7）時顯示；播音中不顯示
    // （參數皆 false＝非聆聽非待命）；一般語音對話不立旗→不顯示；
    // 覆蓋頁開著時不顯示（覆蓋頁是閱讀狀態、PTT 已停用）。
    auto Hint = [](bool reading, bool overlay, bool listening, bool idle) {
        return BridgeShowPttHoldHint(reading, overlay, listening, idle, BridgeContextClaim::kClaimed);
    };
    Check("hint reading listening shows", Hint(true, false, true, false));
    Check("hint reading idle-waiting shows", Hint(true, false, false, true));
    Check("hint reading speaking hides", !Hint(true, false, false, false));
    Check("hint general conversation hidden", !Hint(false, false, true, false));
    Check("hint general idle hidden", !Hint(false, false, false, true));
    Check("hint overlay open hides", !Hint(true, true, true, false));
    // S8：會話結束後 PTT 提示行隱藏（結束文案已含按住指示）；
    // 新對話開始（kGone）同樣不顯示。
    Check("S8 hint ended hides",
          !BridgeShowPttHoldHint(true, false, false, true, BridgeContextClaim::kEnded));
    Check("S8 hint ended-idle hides",
          !BridgeShowPttHoldHint(true, false, false, true, BridgeContextClaim::kEndedIdle));
    Check("S8 hint gone hides",
          !BridgeShowPttHoldHint(true, false, true, false, BridgeContextClaim::kGone));

    // 帶入內容指示行顯示判斷（BridgeShowContextHint，Abel 2026-12-12 定案）。
    // 閱讀語音問會話常駐顯示；一般對話不顯示；
    // 覆蓋頁開著時不顯示（覆蓋頁自有原文／範圍標示）。
    // S8：結束後改文案仍顯示（kEnded／kEndedIdle），新對話開始後隱藏。
    Check("context hint reading session shows",
          BridgeShowContextHint(true, false, BridgeContextClaim::kClaimed));
    Check("context hint general conversation hidden",
          !BridgeShowContextHint(false, false, BridgeContextClaim::kClaimed));
    Check("context hint overlay open hides",
          !BridgeShowContextHint(true, true, BridgeContextClaim::kClaimed));
    Check("context hint general overlay hidden",
          !BridgeShowContextHint(false, true, BridgeContextClaim::kClaimed));
    Check("S8 context hint ended shows ended text",
          BridgeShowContextHint(true, false, BridgeContextClaim::kEnded));
    Check("S8 context hint ended-idle shows ended text",
          BridgeShowContextHint(true, false, BridgeContextClaim::kEndedIdle));
    Check("S8 context hint gone hides", !BridgeShowContextHint(true, false, BridgeContextClaim::kGone));
    Check("S8 context hint ended overlay hides",
          !BridgeShowContextHint(true, true, BridgeContextClaim::kEnded));

    // S8：帶入宣稱狀態機（BridgeContextClaimOnSessionEnded／OnDeviceState）。
    {
        using Claim = BridgeContextClaim;
        Check("S8 claim ended from claimed",
              BridgeContextClaimOnSessionEnded(Claim::kClaimed) == Claim::kEnded);
        Check("S8 claim ended idempotent",
              BridgeContextClaimOnSessionEnded(Claim::kEnded) == Claim::kEnded);
        Check("S8 claim gone stays gone",
              BridgeContextClaimOnSessionEnded(Claim::kGone) == Claim::kGone);
        // goodbye 到達但舊答案還在播音：結束提示不立刻收掉。
        Check("S8 ended while speaking stays ended",
              BridgeContextClaimOnDeviceState(Claim::kEnded, false, true) == Claim::kEnded);
        Check("S8 ended then idle", BridgeContextClaimOnDeviceState(Claim::kEnded, true, false) ==
                                        Claim::kEndedIdle);
        Check("S8 ended-idle stays idle",
              BridgeContextClaimOnDeviceState(Claim::kEndedIdle, true, false) == Claim::kEndedIdle);
        // 結束後按住說話（聆聽）＝新對話，結束文案收掉。
        Check("S8 ended-idle then listening gone",
              BridgeContextClaimOnDeviceState(Claim::kEndedIdle, false, true) == Claim::kGone);
        // 宣稱成立期間裝置狀態翻轉不影響宣稱。
        Check("S8 claimed idle stays claimed",
              BridgeContextClaimOnDeviceState(Claim::kClaimed, true, false) == Claim::kClaimed);
        Check("S8 claimed speaking stays claimed",
              BridgeContextClaimOnDeviceState(Claim::kClaimed, false, true) == Claim::kClaimed);
        // 序列：逾時（結束→待命）→按住新對話（聆聽→播音）全程不宣稱帶入。
        Claim c = Claim::kClaimed;
        c = BridgeContextClaimOnSessionEnded(c);
        c = BridgeContextClaimOnDeviceState(c, true, false);
        Check("S8 timeout sequence ended-idle", c == Claim::kEndedIdle);
        c = BridgeContextClaimOnDeviceState(c, false, true);
        Check("S8 timeout sequence new chat gone", c == Claim::kGone);
    }

    // S10：串流判斷（BridgeAnswerStreamingLikely）與覆蓋頁尾綴種類。
    {
        const int64_t t0 = 100000000LL;
        Check("S10 speaking is streaming", BridgeAnswerStreamingLikely(true, 0, t0));
        Check("S10 no append not speaking complete", !BridgeAnswerStreamingLikely(false, 0, t0));
        Check("S10 recent append streaming", BridgeAnswerStreamingLikely(false, t0, t0 + 1000000LL));
        Check("S10 quiet boundary complete",
              !BridgeAnswerStreamingLikely(false, t0, t0 + kBridgeStreamingQuietUs));
        Check("S10 long quiet complete",
              !BridgeAnswerStreamingLikely(false, t0, t0 + kBridgeStreamingQuietUs + 5000000LL));
        Check("S10 notice none", BridgeOverlayContentNotice(false, false) == BridgeOverlayNotice::kNone);
        Check("S10 notice generating",
              BridgeOverlayContentNotice(true, false) == BridgeOverlayNotice::kGenerating);
        Check("S10 notice generating wins over new",
              BridgeOverlayContentNotice(true, true) == BridgeOverlayNotice::kGenerating);
        Check("S10 notice new content",
              BridgeOverlayContentNotice(false, true) == BridgeOverlayNotice::kNewContent);
    }

    // S9：提示帶設計高度＝鈕帶 60＋PTT 行 40＋指示行 40。
    Check("S9 hint band design height", kBridgeHintBandDesignH == 140);

    // 〔看全文〕鈕顯示判斷（BridgeShowFullTextButton，Abel 2026-12-12 定案：
    // 限閱讀語音問會話）。一般對話即使有答案 turn 也不出現。
    Check("fulltext reading with answer shows", BridgeShowFullTextButton(true, true));
    Check("fulltext reading without answer hidden", !BridgeShowFullTextButton(true, false));
    Check("fulltext general with answer hidden", !BridgeShowFullTextButton(false, true));
    Check("fulltext general without answer hidden", !BridgeShowFullTextButton(false, false));

    // ── 看守二（設計 §3.2）：BridgeSessionEndedShouldTransition ──
    // 轉 S6 的閘門＋冪等判定（純函式）。註冊／註銷與原因映射走控制器／
    // LVGL（ESP-IDF），主機無法編譯該層，列入實機測卡；此處測決策本體。
    auto ShouldTransition = [](bool overlay_open, bool already_ended) {
        return BridgeSessionEndedShouldTransition(overlay_open, already_ended);
    };
    // 覆蓋頁開著、尚未轉 S6 → 轉 S6。
    Check("watchdog2 overlay open transitions to S6", ShouldTransition(true, false));
    // 覆蓋頁沒開 → 什麼都不做（對話畫面自己的狀態列本來就會回到待命）。
    Check("watchdog2 overlay closed does nothing", !ShouldTransition(false, false));
    // 已是 S6 → 重複投遞不重複轉態（冪等）。
    Check("watchdog2 already S6 ignores repeat", !ShouldTransition(true, true));
    // 覆蓋頁沒開且已是 S6 → 什麼都不做。
    Check("watchdog2 closed and ended does nothing", !ShouldTransition(false, true));
    // 序列模擬：同一會話結束多路到達（網路錯誤→通道關閉→裝置端收尾），
    // 只有第一次轉態，之後皆丟棄；關頁後到達亦丟棄。
    {
        bool overlay_open = true;
        bool ended = false;
        bool first = ShouldTransition(overlay_open, ended);
        if (first) {
            ended = true;  // BridgeOnSessionEnded 立旗
        }
        Check("watchdog2 first delivery transitions", first && ended);
        Check("watchdog2 second delivery dropped", !ShouldTransition(overlay_open, ended));
        Check("watchdog2 third delivery dropped", !ShouldTransition(overlay_open, ended));
        overlay_open = false;  // 關頁後到達的在途投遞
        Check("watchdog2 delivery after close dropped", !ShouldTransition(overlay_open, ended));
    }
    // 新一輪開頁：旗標歸零後同一判定重新生效（開頁即重新註冊）。
    Check("watchdog2 reopened overlay transitions again", ShouldTransition(true, false));

    std::printf("bridge snapshot: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
