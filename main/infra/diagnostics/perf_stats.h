#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 效能量測埋點（feat/perf-instrumentation）：聚合計數、定期摘要，不逐幀輸出。
// 所有函式皆可從任意任務呼叫；計時單位微秒，呼叫端以 esp_timer_get_time() 取樣。

enum PerfStage {
    PERF_UI_TICK = 0,       // UI tick 整輪（取鎖後）
    PERF_LV_TIMERS,         // lv_timer_handler
    PERF_RENDER,            // lv_display_refr_timer（含 flush）
    PERF_BLIT,              // flush 內 I1/L8 -> 面板 fb 轉換
    PERF_SUBMIT_COPY,       // EpdSubmit 的 fb 複製與信箱操作
    PERF_NAV_WAIT,          // 導航請求 -> 開始建頁（等波形/重試）
    PERF_NAV_BUILD,         // 建頁工廠 + 載入
    PERF_QUEUE_WAIT,        // 提交 -> worker 取出（含 coalesce 等待）
    PERF_ANALYSIS,          // 前後幀差異分析
    PERF_DRAW_DU,           // DU 波形（含供數與掃描）
    PERF_DRAW_GL,           // GL16 波形
    PERF_DRAW_GC,           // GC16 波形
    PERF_DRAW_WIPE,         // 推白切頁/翻頁複合波形
    PERF_WORKER_FRAME,      // worker 取出 -> 本幀完成
    PERF_TOUCH_DOWN_SUBMIT, // 觸控按下 -> 下一次提交
    PERF_TOUCH_UP_SUBMIT,   // 觸控放開 -> 下一次提交
    PERF_NAV_SUBMIT,        // 導航請求 -> 目標頁提交
    PERF_NAV_DONE,          // 導航請求 -> 目標頁波形完成
    PERF_GLYPH_SD_READ,     // SD 擴展字庫單字讀取（含開檔）
    PERF_DRAW_POWERON,      // 面板上電序列（TPS65185）
    PERF_TOUCH_DURATION,    // 觸控按下到放開
    PERF_STAGE_COUNT
};

enum PerfCounter {
    PERF_CNT_SUBMITS = 0,
    PERF_CNT_COALESCED,      // 提交時前一幀尚未完成（被合併覆蓋）
    PERF_CNT_FRAMES,         // worker 實際處理的幀
    PERF_CNT_SCREEN_CHANGES, // 切頁幀
    PERF_CNT_GRAY_FRAMES,    // writes_gray 而走 GL16 的幀
    PERF_CNT_GC_PROMOTES,    // 升級為 GC16 全刷的幀
    PERF_CNT_RENDER_DEFERRED,// 面板忙碌而延後的渲染嘗試
    PERF_CNT_NAV_RETRIES,    // 導航等待波形的重試次數
    PERF_CNT_GLYPH_LOOKUPS,  // flash 字庫查詢次數
    PERF_CNT_GLYPH_SD_HITS,  // SD 字形快取命中
    PERF_CNT_GLYPH_SD_MISSES,// SD 字形快取未命中（實際讀卡）
    PERF_CNT_CHANGED_PIXELS, // 變化像素總數（除以幀數得平均）
    PERF_COUNTER_COUNT
};

void PerfRecord(int stage, int64_t duration_us);
void PerfCount(int counter, uint32_t amount);

// 事件時間戳：供跨階段延遲計算，逾時未配對自動丟棄。
void PerfNoteTouchDown(void);
void PerfNoteTouchUp(void);
void PerfNoteNavRequest(void);
// 每次 EpdSubmit 呼叫；screen_change 表示此提交為切頁目標幀。
void PerfNoteSubmit(uint32_t sequence, int screen_change);
// worker 完成一幀時呼叫，配對導航完成延遲。
void PerfNoteFrameDone(uint32_t sequence);

// 摘要脈絡（刷新檔位、全刷間隔），顯示於每組摘要首行。
void PerfSetContext(int refresh_profile, int full_refresh_n);

// 達到幀數或時間窗口時輸出摘要並重置；其餘呼叫近乎零成本。
// 不可在波形掃描期間或持有顯示鎖時呼叫（會寫 log）。
void PerfMaybeReport(void);

#ifdef __cplusplus
}
#endif
