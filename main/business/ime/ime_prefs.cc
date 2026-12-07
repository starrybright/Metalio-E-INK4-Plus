#include <mutex>
#include <new>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sysmgmt/tasks/task_executor.h"
#include "ime_prefs.h"
#include "infra/storage/settings.h"

static const char* TAG = "ImePrefs";
static std::mutex s_mutex;
static bool s_ready = false;
static ImeEnabled s_enabled;
static bool s_persist_running = false;

static ImeEnabled Normalize(ImeEnabled e) {
    // 至少保留一種：全關時回退全勾（設定層已擋，防鏡像/手改損壞）
    if (!e.zhuyin && !e.pinyin && !e.english) {
        return {};
    }
    return e;
}

static void EnsureReady() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_ready) {
        return;
    }
    Settings settings("ime");
    s_enabled = Normalize({settings.GetBool("zhuyin", true), settings.GetBool("pinyin", true),
                           settings.GetBool("english", true)});
    s_ready = true;
    ESP_LOGI(TAG, "preferences loaded zhuyin=%d pinyin=%d english=%d", s_enabled.zhuyin,
             s_enabled.pinyin, s_enabled.english);
}

static void PersistTask(void*) {
    unsigned failures = 0;
    for (;;) {
        ImeEnabled enabled;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            enabled = s_enabled;
        }
        bool saved = false;
        try {
            Settings settings("ime", true);
            const bool ok = settings.SetBool("zhuyin", enabled.zhuyin) &
                            settings.SetBool("pinyin", enabled.pinyin) &
                            settings.SetBool("english", enabled.english);
            saved = settings.Commit() && ok;
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=save_preferences stage=allocate result=no_memory");
        }
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (enabled.zhuyin != s_enabled.zhuyin || enabled.pinyin != s_enabled.pinyin ||
                enabled.english != s_enabled.english) {
                failures = 0;
                continue;
            }
            if (saved || ++failures >= 3) {
                s_persist_running = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250 * failures));
    }
}

static void SchedulePersist() {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_persist_running) {
        return;
    }
    s_persist_running = true;
    if (TaskExecutor::Schedule([] { PersistTask(nullptr); }, TaskDomain::Storage)) {
        return;
    }
    s_persist_running = false;
    ESP_LOGE(TAG, "operation=save_preferences stage=create_task result=no_memory; RAM retained");
}

ImeEnabled ImePrefsGet() {
    EnsureReady();
    std::lock_guard<std::mutex> lock(s_mutex);
    return s_enabled;
}

void ImePrefsSet(ImeEnabled enabled) {
    EnsureReady();
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_enabled = Normalize(enabled);
    }
    SchedulePersist();
}
