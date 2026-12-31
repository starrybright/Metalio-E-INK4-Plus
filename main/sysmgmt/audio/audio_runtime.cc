#include <utility>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "audio_runtime.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/board/board.h"
#include "sysmgmt/system_state.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "AudioRuntime";
static constexpr uint32_t kNetworkClients =
    static_cast<uint32_t>(AudioClient::Assistant) | static_cast<uint32_t>(AudioClient::WorkBuddy);

AudioRuntime& AudioRuntime::GetInstance() {
    static AudioRuntime instance;
    return instance;
}

void AudioRuntime::Configure(AudioServiceCallbacks callbacks) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    service_.SetCallbacks(callbacks);
}

bool AudioRuntime::Acquire(AudioClient client, std::function<bool()> still_needed) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (still_needed && !still_needed()) {
        return false;
    }
    const auto bit = static_cast<uint32_t>(client);
    release_pending_.fetch_and(~bit, std::memory_order_acq_rel);
    clients_ |= bit;
    EnsureStarted();
    if (!running_ || (still_needed && !still_needed())) {
        ReleaseClients(bit);
        return false;
    }
    return true;
}

void AudioRuntime::Release(AudioClient client) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ReleaseClients(static_cast<uint32_t>(client));
}

void AudioRuntime::ReleaseClients(uint32_t clients) {
    // 调用方持锁；保留联网标记，直到采集与编解码任务真正退出。
    const auto previous = clients_.load();
    const auto remaining = previous & ~clients;
    clients_.store(remaining | (previous & clients & kNetworkClients));
    if (remaining == 0) {
        StopIfRunning();
    }
    clients_.store(remaining, std::memory_order_release);
}

void AudioRuntime::RequestRelease(AudioClient client) {
    release_pending_.fetch_or(static_cast<uint32_t>(client), std::memory_order_release);
    RetryPendingReleases();
}

void AudioRuntime::RetryPendingReleases() {
    if (release_pending_.load(std::memory_order_acquire) == 0 || release_queued_.exchange(true)) {
        return;
    }
    if (!TaskExecutor::Schedule(
            [this]() {
                {
                    // 重新申请会在同一把锁内清除该调用方的旧释放请求。
                    std::lock_guard<std::recursive_mutex> lock(mutex_);
                    const auto released = release_pending_.exchange(0, std::memory_order_acq_rel);
                    if (released != 0) {
                        ReleaseClients(released);
                    }
                }
                release_queued_.store(false, std::memory_order_release);
                RetryPendingReleases();
            },
            TaskDomain::Audio)) {
        release_queued_.store(false, std::memory_order_release);
    }
}

void AudioRuntime::DropLocalPlayback(bool keep_default) {
    if (!local_playback_owner_.exchange(nullptr)) {
        return;
    }
    if (auto* codec = Board::GetInstance().GetAudioCodec()) {
        codec->ReleaseHardware(keep_default);
    }
    clients_.fetch_and(~static_cast<uint32_t>(AudioClient::AppPlayback), std::memory_order_acq_rel);
}

LocalPlaybackResult AudioRuntime::AcquireLocalPlayback(void* owner, bool skip_idle_check, uint32_t sample_rate,
                                                       void* previous) {
    // 启动硬件读取 NVS，必须在内部 RAM 栈执行。投递后等到结果写回再释放会话。
    std::atomic<LocalPlaybackResult> result{LocalPlaybackResult::Pending};
    auto acquire = [&] {
        try {
            result.store(TryAcquireLocalPlayback(owner, skip_idle_check, sample_rate, previous));
        } catch (...) {
            ESP_LOGE(TAG, "operation=local_acquire result=exception");
            result.store(LocalPlaybackResult::Failed);
        }
    };
    if (TaskExecutor::IsCurrent(TaskDomain::Audio)) {
        acquire();
    } else if (!TaskExecutor::Schedule(acquire, TaskDomain::Audio)) {
        return LocalPlaybackResult::Busy;
    }
    while (result.load() == LocalPlaybackResult::Pending) vTaskDelay(pdMS_TO_TICKS(10));
    return result.load();
}

LocalPlaybackResult AudioRuntime::TryAcquireLocalPlayback(void* owner, bool skip_idle_check, uint32_t sample_rate,
                                                          void* previous) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto playback = static_cast<uint32_t>(AudioClient::AppPlayback);
    const auto clients = clients_.load();
    const bool replacing = previous && local_playback_owner_.load() == previous && clients == playback;
    if (!owner || (clients && !replacing) || running_.load() ||
        (!skip_idle_check && SystemState::GetInstance().Device() != kDeviceStateIdle) ||
        !BluetoothAudio_ModeReady()) {
        return LocalPlaybackResult::Busy;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->output_channels() != 1) {
        return LocalPlaybackResult::Failed;
    }
    // 切换和恢复外部时钟期间也计入音频占用，防止待机提前断电。
    if (!replacing) clients_.fetch_or(playback, std::memory_order_acq_rel);
    local_playback_owner_.store(owner);
    try {
        if (codec->Start(sample_rate)) return LocalPlaybackResult::Ready;
    } catch (...) {
        DropLocalPlayback();
        throw;
    }
    DropLocalPlayback();
    return LocalPlaybackResult::Failed;
}

bool AudioRuntime::AcquireLocalRecording(void* owner) {
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || codec->input_sample_rate() != 16000 ||
        (codec->input_channels() != 1 && !(codec->input_channels() == 2 && codec->input_reference()))) {
        return false;
    }
    return AcquireLocalPlayback(owner) == LocalPlaybackResult::Ready;
}

bool AudioRuntime::ReadLocalRecording(void* owner, std::vector<int16_t>& pcm) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner || !BluetoothAudio_ModeReady()) {
        return false;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    if (!codec || !codec->HardwareReady()) {
        return false;
    }
    const size_t channels = codec->input_channels();
    pcm.resize(320 * channels);
    if (!codec->InputData(pcm)) {
        return false;
    }
    if (channels == 2) {
        for (size_t i = 0; i < 320; ++i) {
            pcm[i] = pcm[i * 2];
        }
        pcm.resize(320);
    }
    return true;
}

bool AudioRuntime::WriteLocalPlayback(void* owner, std::vector<int16_t>& pcm) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner || !BluetoothAudio_ModeReady()) {
        return false;
    }
    auto* codec = Board::GetInstance().GetAudioCodec();
    return codec && codec->HardwareReady() && codec->OutputData(pcm);
}

void AudioRuntime::ReleaseLocalPlayback(void* owner, bool replacing) {
    // 等待期间不持锁，允许新会话或系统音频接管。新任务启动失败时仍按原路径释放。
    if (replacing) {
        for (int i = 0; i < 25 && local_playback_owner_.load() == owner; ++i) vTaskDelay(pdMS_TO_TICKS(10));
    }
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!owner || local_playback_owner_.load() != owner) {
        return;
    }
    DropLocalPlayback();
}

void AudioRuntime::EnsureStarted() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    DropLocalPlayback(true); // 系统音频可直接接管默认采样率的通道
    if (!BluetoothAudio_ModeReady()) {
        BluetoothAudio_RequestModeInit();
        return;
    }
    if (!initialized_) {
        auto* codec = Board::GetInstance().GetAudioCodec();
        if (codec == nullptr) {
            ESP_LOGE(TAG, "operation=start stage=codec result=unavailable");
            return;
        }
        if (!service_.Initialize(codec)) {
            return;
        }
        initialized_ = true;
    }
    if (!running_) {
        service_.Start();
        if (!service_.IsStarted()) {
            ESP_LOGE(TAG, "operation=start stage=service result=failed");
            return;
        }
        running_.store(true, std::memory_order_release);
        TaskExecutor::SetRetained(TaskDomain::Audio, true);
        ESP_LOGI(TAG, "service started");
    }
}

void AudioRuntime::StopIfRunning(bool force) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    DropLocalPlayback();
    // 重启前必须退出音频任务并停止 I2S DMA，不能被老化占用保护跳过。
    if (!force && (clients_ & static_cast<uint32_t>(AudioClient::AgingTest))) {
        ESP_LOGW(TAG, "operation=stop result=deferred reason=aging_test");
        return;
    }
    if (!running_) {
        if (force) {
            service_.Stop();
        }
        return;
    }
    service_.EnableVoiceCapture(false);
    service_.Stop();
    running_.store(false, std::memory_order_release);
    TaskExecutor::SetRetained(TaskDomain::Audio, false);
    ESP_LOGI(TAG, "service stopped");
}

void AudioRuntime::StopIfUnused() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (clients_.load() == 0) {
        StopIfRunning();
    }
}

bool AudioRuntime::HasWork() const {
    return clients_.load(std::memory_order_acquire) != 0 || running_.load(std::memory_order_acquire) ||
           release_pending_.load(std::memory_order_acquire) != 0 || release_queued_.load(std::memory_order_acquire);
}
