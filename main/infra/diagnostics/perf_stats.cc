#include "infra/diagnostics/perf_stats.h"

#include <atomic>
#include <cstdint>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

namespace {

constexpr const char* kTag = "Perf";
constexpr uint32_t kReportFrames = 30;
constexpr int64_t kReportIntervalUs = 30 * 1000 * 1000;
constexpr int64_t kPairTimeoutUs = 10 * 1000 * 1000;

const char* const kStageNames[PERF_STAGE_COUNT] = {
    "ui_tick",   "lv_timers", "render",     "blit",       "submit_copy", "nav_wait",  "nav_build",
    "queue_wait", "analysis", "draw_du",    "draw_gl",    "draw_gc",     "draw_wipe", "worker_frame",
    "touch_down_submit", "touch_up_submit", "nav_submit", "nav_done", "glyph_sd_read",
    "draw_poweron", "touch_duration",
};

struct StageStat {
    std::atomic<uint32_t> count{0};
    std::atomic<uint64_t> sum_us{0};
    std::atomic<uint32_t> max_us{0};
};

StageStat g_stages[PERF_STAGE_COUNT];
std::atomic<uint32_t> g_counters[PERF_COUNTER_COUNT];

std::atomic<int64_t> g_touch_down_us{0};
std::atomic<int64_t> g_touch_press_us{0};  // 點按時長量測（不被提交配對消耗）
std::atomic<int64_t> g_touch_up_us{0};
std::atomic<int64_t> g_nav_request_us{0};
std::atomic<int64_t> g_nav_pending_us{0};  // 已提交、等波形完成的導航請求時刻
std::atomic<uint32_t> g_nav_pending_seq{0};

std::atomic<int> g_profile{-1};
std::atomic<int> g_full_n{-1};
std::atomic<int64_t> g_last_report_us{0};
std::atomic<bool> g_reporting{false};

void RecordLatency(int stage, std::atomic<int64_t>& stamp, int64_t now) {
    const int64_t start = stamp.exchange(0, std::memory_order_acq_rel);
    if (start > 0 && now > start && now - start < kPairTimeoutUs) {
        PerfRecord(stage, now - start);
    }
}

}  // namespace

extern "C" void PerfRecord(int stage, int64_t duration_us) {
    if (stage < 0 || stage >= PERF_STAGE_COUNT || duration_us < 0) {
        return;
    }
    auto& stat = g_stages[stage];
    stat.count.fetch_add(1, std::memory_order_relaxed);
    stat.sum_us.fetch_add(static_cast<uint64_t>(duration_us), std::memory_order_relaxed);
    uint32_t max = stat.max_us.load(std::memory_order_relaxed);
    const auto value = static_cast<uint32_t>(duration_us > UINT32_MAX ? UINT32_MAX : duration_us);
    while (value > max &&
           !stat.max_us.compare_exchange_weak(max, value, std::memory_order_relaxed)) {
    }
}

extern "C" void PerfCount(int counter, uint32_t amount) {
    if (counter < 0 || counter >= PERF_COUNTER_COUNT) {
        return;
    }
    g_counters[counter].fetch_add(amount, std::memory_order_relaxed);
}

extern "C" void PerfNoteTouchDown(void) {
    const int64_t now = esp_timer_get_time();
    g_touch_down_us.store(now, std::memory_order_release);
    g_touch_press_us.store(now, std::memory_order_release);
}

extern "C" void PerfNoteTouchUp(void) {
    const int64_t now = esp_timer_get_time();
    g_touch_up_us.store(now, std::memory_order_release);
    RecordLatency(PERF_TOUCH_DURATION, g_touch_press_us, now);
}

extern "C" void PerfNoteNavRequest(void) {
    g_nav_request_us.store(esp_timer_get_time(), std::memory_order_release);
}

extern "C" void PerfNoteSubmit(uint32_t sequence, int screen_change) {
    const int64_t now = esp_timer_get_time();
    RecordLatency(PERF_TOUCH_DOWN_SUBMIT, g_touch_down_us, now);
    RecordLatency(PERF_TOUCH_UP_SUBMIT, g_touch_up_us, now);
    if (screen_change) {
        const int64_t request = g_nav_request_us.exchange(0, std::memory_order_acq_rel);
        if (request > 0 && now > request && now - request < kPairTimeoutUs) {
            PerfRecord(PERF_NAV_SUBMIT, now - request);
            g_nav_pending_us.store(request, std::memory_order_release);
            g_nav_pending_seq.store(sequence, std::memory_order_release);
        }
    }
}

extern "C" void PerfNoteFrameDone(uint32_t sequence) {
    const uint32_t pending_seq = g_nav_pending_seq.load(std::memory_order_acquire);
    if (sequence == 0 || pending_seq == 0 || sequence < pending_seq) {
        return;
    }
    g_nav_pending_seq.store(0, std::memory_order_release);
    RecordLatency(PERF_NAV_DONE, g_nav_pending_us, esp_timer_get_time());
}

extern "C" void PerfSetContext(int refresh_profile, int full_refresh_n) {
    g_profile.store(refresh_profile, std::memory_order_relaxed);
    g_full_n.store(full_refresh_n, std::memory_order_relaxed);
}

extern "C" void PerfMaybeReport(void) {
    const int64_t now = esp_timer_get_time();
    int64_t last = g_last_report_us.load(std::memory_order_acquire);
    if (last == 0) {
        // 首次呼叫只建立窗口起點，避免開機即輸出空摘要。
        g_last_report_us.compare_exchange_strong(last, now, std::memory_order_acq_rel);
        return;
    }
    const uint32_t frames = g_counters[PERF_CNT_FRAMES].load(std::memory_order_relaxed);
    const uint32_t submits = g_counters[PERF_CNT_SUBMITS].load(std::memory_order_relaxed);
    if (frames < kReportFrames && (submits == 0 || now - last < kReportIntervalUs)) {
        return;
    }
    bool expected = false;
    if (!g_reporting.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }
    g_last_report_us.store(now, std::memory_order_release);

    uint32_t counters[PERF_COUNTER_COUNT];
    for (int i = 0; i < PERF_COUNTER_COUNT; ++i) {
        counters[i] = g_counters[i].exchange(0, std::memory_order_acq_rel);
    }
    const uint32_t done_frames = counters[PERF_CNT_FRAMES];
    ESP_LOGI(kTag,
             "PERF win=%lld prof=%d full_n=%d frames=%u submits=%u coal=%u screen=%u gray=%u gc=%u "
             "rdef=%u nretry=%u chg=%u glyph=%u sdh=%u sdm=%u heap=%u psram=%u hmin=%u",
             static_cast<long long>((now - last) / 1000), g_profile.load(std::memory_order_relaxed),
             g_full_n.load(std::memory_order_relaxed), done_frames, counters[PERF_CNT_SUBMITS],
             counters[PERF_CNT_COALESCED], counters[PERF_CNT_SCREEN_CHANGES], counters[PERF_CNT_GRAY_FRAMES],
             counters[PERF_CNT_GC_PROMOTES], counters[PERF_CNT_RENDER_DEFERRED],
             counters[PERF_CNT_NAV_RETRIES],
             done_frames ? counters[PERF_CNT_CHANGED_PIXELS] / done_frames : 0,
             counters[PERF_CNT_GLYPH_LOOKUPS], counters[PERF_CNT_GLYPH_SD_HITS],
             counters[PERF_CNT_GLYPH_SD_MISSES],
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
    for (int i = 0; i < PERF_STAGE_COUNT; ++i) {
        auto& stat = g_stages[i];
        const uint32_t count = stat.count.exchange(0, std::memory_order_acq_rel);
        const uint64_t sum = stat.sum_us.exchange(0, std::memory_order_acq_rel);
        const uint32_t max = stat.max_us.exchange(0, std::memory_order_acq_rel);
        if (count == 0) {
            continue;
        }
        ESP_LOGI(kTag, "PERF stage=%s n=%u avg_ms=%llu.%u max_ms=%u.%u", kStageNames[i], count,
                 static_cast<unsigned long long>(sum / count / 1000),
                 static_cast<unsigned>((sum / count % 1000) / 100), max / 1000, (max % 1000) / 100);
    }
    g_reporting.store(false, std::memory_order_release);
}
