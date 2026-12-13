// Host tests for status-bar pulse fixes: change bbox + top-strip predicate
// (epd_prepare.h) and Wi-Fi signal hysteresis (network_signal.h).
// Build: g++ -std=c++17 -I main tools/tests/test_status_pulse.cc -o /tmp/test_status_pulse
#include <cstdio>
#include <cstring>
#include <vector>
#include "ui/common/drawing/rendering/epd_prepare.h"
#include "ui/common/drawing/rendering/network_signal.h"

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

// 4bpp framebuffer helpers: pixel (x,y), 0=black 15=white.
struct Frame {
    int w, h;
    std::vector<uint8_t> px;
    Frame(int width, int height, uint8_t fill = 0xff)
        : w(width), h(height), px(static_cast<size_t>(width / 2) * height, fill) {}
    void Set(int x, int y, int color) {
        uint8_t& v = px[static_cast<size_t>(y) * (w / 2) + x / 2];
        v = x & 1 ? (v & 15) | (color << 4) : (v & 240) | color;
    }
    EpdChangeAnalysis Analyze(const Frame& target) const {
        return EpdAnalyzeChanges(px.data(), target.px.data(), w, h);
    }
};

static void TestBbox() {
    // 470 panel physical size.
    Frame base(1216, 684);
    Frame same = base;
    auto a = base.Analyze(same);
    Check("bbox empty: changed=0", a.changed == 0);
    Check("bbox empty: min>max", a.min_x > a.max_x && a.min_y > a.max_y);
    Check("bbox empty: binary, no gray", a.binary && !a.writes_gray);

    Frame one = base;
    one.Set(100, 50, 0);
    a = base.Analyze(one);
    Check("bbox single px: changed=1", a.changed == 1);
    Check("bbox single px: byte-aligned x", a.min_x == 100 && a.max_x == 101);
    Check("bbox single px: y", a.min_y == 50 && a.max_y == 50);

    Frame odd = base;
    odd.Set(101, 50, 0);
    a = base.Analyze(odd);
    Check("bbox odd px: expands to byte", a.min_x == 100 && a.max_x == 101 && a.changed == 1);

    Frame span = base;
    span.Set(10, 600, 0);
    span.Set(1200, 3, 0);
    span.Set(500, 300, 7);  // gray target
    a = base.Analyze(span);
    Check("bbox span: changed=3", a.changed == 3);
    Check("bbox span: x range", a.min_x == 10 && a.max_x == 1201);
    Check("bbox span: y range", a.min_y == 3 && a.max_y == 600);
    Check("bbox span: writes_gray, not binary", a.writes_gray && !a.binary);

    // Gray present but unchanged: binary must still be false.
    Frame gray_base(1216, 684);
    gray_base.Set(200, 200, 7);
    Frame gray_same = gray_base;
    a = gray_base.Analyze(gray_same);
    Check("unchanged gray: not binary", !a.binary && a.changed == 0);

    // Changed from gray to black: binary false, writes_gray false.
    Frame to_black = gray_base;
    to_black.Set(200, 200, 0);
    a = gray_base.Analyze(to_black);
    Check("gray->black: not binary, no gray write", !a.binary && !a.writes_gray && a.changed == 1);

    // Small odd row width (row_bytes not multiple of 4): byte tail path.
    Frame small(14, 5);
    Frame small_target = small;
    small_target.Set(13, 4, 0);
    small_target.Set(0, 0, 0);
    a = small.Analyze(small_target);
    Check("small frame bbox", a.changed == 2 && a.min_x == 0 && a.max_x == 13 && a.min_y == 0 && a.max_y == 4);
}

static void TestStrip() {
    Check("strip px 397 (content_h=800)", EpdTopStripPx(800) == 96);
    Check("strip px 470 (content_h=1212)", EpdTopStripPx(1212) == 144);

    // 470: panel 1216x684, strip 144. Portrait: logical top = physical left.
    Frame base(1216, 684);
    Frame clock = base;  // clock digit area: physical x = logical y ~10..60
    clock.Set(20, 300, 0);
    clock.Set(60, 380, 0);
    auto a = base.Analyze(clock);
    Check("470 portrait clock within strip", EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    Frame person = base;  // person strip bottom ~ logical y 133
    person.Set(132, 100, 0);
    a = base.Analyze(person);
    Check("470 portrait person strip within", EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    Frame edge = base;  // last byte column inside strip: x=142,143
    edge.Set(143, 100, 0);
    a = base.Analyze(edge);
    Check("470 portrait strip edge inside", EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    Frame outside = base;  // one pixel beyond strip
    outside.Set(144, 100, 0);
    a = base.Analyze(outside);
    Check("470 portrait one px outside", !EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    Frame mixed = base;  // status + content change: must keep equalize
    mixed.Set(20, 300, 0);
    mixed.Set(600, 300, 0);
    a = base.Analyze(mixed);
    Check("470 portrait mixed outside", !EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    Frame empty = base;
    a = base.Analyze(empty);
    Check("empty change not within strip", !EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    // PortraitDown (3): logical top = physical right.
    Frame down = base;
    down.Set(1216 - 20, 300, 0);
    a = base.Analyze(down);
    Check("470 portrait-down within", EpdChangesWithinTopStrip(a, 1216, 684, 3, 144));
    Check("470 portrait-down not portrait strip", !EpdChangesWithinTopStrip(a, 1216, 684, 0, 144));

    // LandLeft (1): logical top = physical top rows.
    Frame land_left = base;
    land_left.Set(600, 20, 0);
    a = base.Analyze(land_left);
    Check("470 land-left within", EpdChangesWithinTopStrip(a, 1216, 684, 1, 144));
    Frame land_left_out = base;
    land_left_out.Set(600, 200, 0);
    a = base.Analyze(land_left_out);
    Check("470 land-left outside", !EpdChangesWithinTopStrip(a, 1216, 684, 1, 144));

    // LandRight (2): logical top = physical bottom rows.
    Frame land_right = base;
    land_right.Set(600, 684 - 20, 0);
    a = base.Analyze(land_right);
    Check("470 land-right within", EpdChangesWithinTopStrip(a, 1216, 684, 2, 144));
    Check("470 land-right not land-left strip", !EpdChangesWithinTopStrip(a, 1216, 684, 1, 144));

    // 397 geometry (800x480 physical, strip 96) for formula coverage;
    // the SSD1677 path does not use equalize, predicate stays correct.
    Frame base397(800, 480);
    Frame clock397 = base397;
    clock397.Set(30, 240, 0);
    a = base397.Analyze(clock397);
    Check("397 portrait clock within strip", EpdChangesWithinTopStrip(a, 800, 480, 0, EpdTopStripPx(800)));
    Frame out397 = base397;
    out397.Set(96, 240, 0);
    a = base397.Analyze(out397);
    Check("397 portrait one px outside", !EpdChangesWithinTopStrip(a, 800, 480, 0, EpdTopStripPx(800)));
}

static void TestHysteresis() {
    using Level = WifiSignalLevel;
    WifiSignalHysteresis s;
    Check("initial raw strong", WifiSignalLevelStep(s, -50) == Level::Strong);
    // Jitter around -60 must not flip Strong->Fair.
    bool stable = true;
    for (int rssi : {-61, -59, -62, -58, -63, -60, -61}) {
        stable &= WifiSignalLevelStep(s, rssi) == Level::Strong;
    }
    Check("strong jitter at -60 no flip", stable);
    Check("strong drops at -64", WifiSignalLevelStep(s, -64) == Level::Fair);
    // Jitter back around -60 must not flip Fair->Strong until -57.
    stable = true;
    for (int rssi : {-59, -61, -58, -62, -60}) {
        stable &= WifiSignalLevelStep(s, rssi) == Level::Fair;
    }
    Check("fair jitter at -60 no flip", stable);
    Check("fair rises at -57", WifiSignalLevelStep(s, -57) == Level::Strong);

    WifiSignalHysteresisReset(s);
    Check("initial raw fair", WifiSignalLevelStep(s, -65) == Level::Fair);
    stable = true;
    for (int rssi : {-71, -69, -72, -68, -73, -70}) {
        stable &= WifiSignalLevelStep(s, rssi) == Level::Fair;
    }
    Check("fair jitter at -70 no flip", stable);
    Check("fair drops at -74", WifiSignalLevelStep(s, -74) == Level::Weak);
    stable = true;
    for (int rssi : {-69, -71, -68, -72, -70}) {
        stable &= WifiSignalLevelStep(s, rssi) == Level::Weak;
    }
    Check("weak jitter at -70 no flip", stable);
    Check("weak rises at -67", WifiSignalLevelStep(s, -67) == Level::Fair);

    // Big changes are immediate, including two-level jumps.
    WifiSignalHysteresisReset(s);
    WifiSignalLevelStep(s, -45);
    Check("strong->weak immediate", WifiSignalLevelStep(s, -85) == Level::Weak);
    Check("weak->strong immediate", WifiSignalLevelStep(s, -45) == Level::Strong);

    // Reset (disconnect/reconnect) shows raw level at once, no stale hold.
    WifiSignalHysteresisReset(s);
    Check("after reset raw weak", WifiSignalLevelStep(s, -75) == Level::Weak);
    WifiSignalHysteresisReset(s);
    Check("after reset raw at threshold", WifiSignalLevelStep(s, -60) == Level::Strong);
    WifiSignalHysteresisReset(s);
    Check("after reset raw fair at -70", WifiSignalLevelStep(s, -70) == Level::Fair);
}

int main() {
    TestBbox();
    TestStrip();
    TestHysteresis();
    std::printf("status pulse: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
