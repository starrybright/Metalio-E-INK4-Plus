#include <algorithm>
#include <cmath>
#include <vector>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include "bt_audio_codec.h"
#include "bluetooth_audio.h"
#include "infra/storage/settings.h"

#define TAG "BTAudioCodec"

static constexpr unsigned kBtDmaDescNum = 4;  // 每个方向的 DMA 缓冲块数
static constexpr size_t kDmaSamples = AUDIO_CODEC_DMA_FRAME_NUM * 2; // 双声道槽数
static constexpr size_t kDmaBytes = kDmaSamples * sizeof(int32_t);

BTAudioCodec::~BTAudioCodec() {
    ReleaseHardware();
}

bool BTAudioCodec::CheckRateLocked(uint32_t rate) {
    // 协议没有约定应答。跳过已排队的 DMA 块，用外部时钟消耗静音帧的时间区分相邻采样率。
    const unsigned blocks = 3 + rate / 6000;
    const int64_t expected = 1000000LL * blocks * AUDIO_CODEC_DMA_FRAME_NUM / rate;
    // 排除切换尾段或调度抖动，首轮异常时重新测量一次，不重发 AT 命令。
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        int64_t start = 0;
        size_t written = 0;
        esp_err_t err = ESP_OK;
        unsigned i = 0;
        for (; i < kBtDmaDescNum + blocks; ++i) {
            if (i == kBtDmaDescNum) start = esp_timer_get_time();
            err = i2s_channel_write(tx_handle_, write_scratch_.data(), kDmaBytes, &written, 80);
            if (err != ESP_OK || written != kDmaBytes) break;
        }
        const int64_t elapsed = start ? esp_timer_get_time() - start : 0;
        if (i == kBtDmaDescNum + blocks && std::abs(elapsed - expected) <= expected / 25) {
            ESP_LOGI(TAG, "operation=sample_rate rate=%u confirmed attempt=%u", unsigned(rate), attempt + 1);
            return true;
        }
        if (attempt == 0) {
            ESP_LOGW(TAG, "operation=sample_rate stage=clock rate=%u retry err=%d elapsed_us=%lld",
                     unsigned(rate), err, elapsed);
        } else {
            ESP_LOGE(TAG, "operation=sample_rate stage=clock rate=%u block=%u err=%d bytes=%u expected_us=%lld elapsed_us=%lld",
                     unsigned(rate), i, err, unsigned(written), expected, elapsed);
        }
    }
    return false;
}

void BTAudioCodec::ReleaseChannelsLocked() {
    hardware_ready_.store(false);
    output_enabled_.store(false);
    input_enabled_.store(false);
    for (auto* handle : {&rx_handle_, &tx_handle_}) {
        if (!*handle) {
            continue;
        }
        bool& enabled = handle == &rx_handle_ ? rx_enabled_ : tx_enabled_;
        if (enabled) {
            const auto disabled = i2s_channel_disable(*handle);
            if (disabled != ESP_OK && disabled != ESP_ERR_INVALID_STATE)
                ESP_LOGW(TAG, "I2S disable failed: %s", esp_err_to_name(disabled));
            else
                enabled = false;
        }
        const auto deleted = i2s_del_channel(*handle);
        if (deleted == ESP_OK) {
            *handle = nullptr;
        } else
            ESP_LOGE(TAG, "I2S delete failed: %s", esp_err_to_name(deleted));
    }
}

void BTAudioCodec::ReleaseHardware(bool keep_default) {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
    if (keep_default && rate_state_ == RateState::Default) return;
    output_enabled_.store(false);
    std::scoped_lock io(read_mutex_, data_if_mutex_);
    ReleaseChannelsLocked();
    std::vector<int32_t>().swap(write_scratch_);
    BluetoothAudio_SetPa(false);
    if (rate_state_ == RateState::RestoreRequired && BluetoothAudio_SetSampleRate(output_sample_rate_)) {
        rate_state_ = RateState::VerifyDefault;
    }
}

BTAudioCodecDuplex::BTAudioCodecDuplex(int input_sample_rate, int output_sample_rate, gpio_num_t bclk, gpio_num_t ws,
                                       gpio_num_t dout, gpio_num_t din) {
    duplex_ = true;
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    // 与 397 一致：参考输入开 → 双声道（麦 + 回采）
    input_reference_ = true;
    input_channels_ = input_reference_ ? 2 : 1;

    bclk_ = bclk;
    ws_ = ws;
    dout_ = dout;
    din_ = din;
}

bool BTAudioCodecDuplex::Start(uint32_t playback_rate) {
    std::lock_guard<std::mutex> lifecycle(lifecycle_mutex_);
    std::scoped_lock io(read_mutex_, data_if_mutex_);
    const auto rate = playback_rate ? playback_rate : static_cast<uint32_t>(output_sample_rate_);
    const bool temporary = rate != static_cast<uint32_t>(output_sample_rate_);
    if (hardware_ready_.load() && !temporary) return rate_state_ == RateState::Default;
    Settings settings("audio", false);
    output_volume_.store(std::clamp<int>(settings.GetInt("output_volume", output_volume_.load()), 0, 100));
    if (rx_handle_ || tx_handle_) {
        ReleaseChannelsLocked();
        BluetoothAudio_SetPa(false);
    }
    if (rx_handle_ || tx_handle_) {
        return false;
    }
    if (temporary || rate_state_ != RateState::Default) write_scratch_.assign(kDmaSamples, 0);
    // 模块切换采样率期间可能停掉 BCLK/WS，先等待切换完成，再启用从机 DMA。
    if (temporary || rate_state_ == RateState::RestoreRequired) {
        rate_state_ = RateState::RestoreRequired;
        if (!BluetoothAudio_SetSampleRate(rate)) return false;
        if (!temporary) rate_state_ = RateState::VerifyDefault;
    }
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_SLAVE,
        .dma_desc_num = kBtDmaDescNum,
        .dma_frame_num = AUDIO_CODEC_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .allow_pd = false,
        .intr_priority = 0,
        .tx_destination = I2S_DESTINATION_DMA,
        .rx_destination = I2S_DESTINATION_DMA,
    };
    const auto created = i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_);
    if (created != ESP_OK) {
        ESP_LOGE(TAG, "I2S channel creation failed: %s", esp_err_to_name(created));
        ReleaseChannelsLocked();
        return false;
    }

    i2s_std_config_t std_cfg = {};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    #if CONFIG_IDF_TARGET_ESP32S31
    // BCLK/WS 由蓝牙芯片提供。双声道 32 位槽在 44.1 kHz 及以上需要高于 40 MHz 的内部时钟源。
    if (rate >= 44100) std_cfg.clk_cfg.clk_src = I2S_CLK_SRC_APLL;
    #endif
    std_cfg.slot_cfg.data_bit_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO;
    std_cfg.slot_cfg.slot_mode = I2S_SLOT_MODE_STEREO;
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
    std_cfg.slot_cfg.ws_width = I2S_DATA_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.ws_pol = false;
    std_cfg.slot_cfg.bit_shift = true;
    #if SOC_I2S_HW_VERSION_2
    std_cfg.slot_cfg.left_align = true;
    std_cfg.slot_cfg.big_endian = false;
    std_cfg.slot_cfg.bit_order_lsb = false;
    #endif
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = bclk_;
    std_cfg.gpio_cfg.ws = ws_;
    std_cfg.gpio_cfg.dout = dout_;
    std_cfg.gpio_cfg.din = din_;

    const char* stage = "tx_init";
    auto err = i2s_channel_init_std_mode(tx_handle_, &std_cfg);
    if (err == ESP_OK) {
        stage = "rx_init";
        err = i2s_channel_init_std_mode(rx_handle_, &std_cfg);
    }
    if (err == ESP_OK) {
        stage = "tx_enable";
        err = i2s_channel_enable(tx_handle_);
        tx_enabled_ = err == ESP_OK;
    }
    if (err == ESP_OK) {
        stage = "rx_enable";
        err = i2s_channel_enable(rx_handle_);
        rx_enabled_ = err == ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "operation=i2s_start stage=%s rate=%u clk_src=%d code=0x%x", stage, unsigned(rate),
                 int(std_cfg.clk_cfg.clk_src), unsigned(err));
        ReleaseChannelsLocked();
        return false;
    }
    if (rate_state_ != RateState::Default) {
        if (!CheckRateLocked(rate)) {
            rate_state_ = RateState::RestoreRequired;
            ReleaseChannelsLocked();
            return false;
        }
        if (!temporary) rate_state_ = RateState::Default;
    }
    EnableInput(true);
    EnableOutput(true);
    hardware_ready_.store(true);
    return true;
}

int BTAudioCodec::Write(const int16_t* data, int samples) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (!hardware_ready_.load() || !tx_handle_ || samples <= 0 || data == nullptr) {
        return 0;
    }
    // 双声道：每个采样点输出左右两个声道（与 397 一致）
    write_scratch_.resize(static_cast<size_t>(samples) * 2);
    int32_t volume_factor = static_cast<int32_t>(pow(static_cast<double>(output_volume_.load()) / 100.0, 2) * 65536);

    for (int i = 0; i < samples; i++) {
        int64_t temp = int64_t(data[i]) * volume_factor;
        int32_t processed = temp > INT32_MAX ? INT32_MAX : temp < INT32_MIN ? INT32_MIN : static_cast<int32_t>(temp);
        write_scratch_[static_cast<size_t>(i) * 2] = processed;
        write_scratch_[static_cast<size_t>(i) * 2 + 1] = processed;
    }

    // 播放路径不经 BluetoothAudio_WriteSpk，这里补拉 PA（PowerPolicy 亦会按状态开）
    BluetoothAudio_SetPa(true);

    // 短写后从未发送的位置续写；外部时钟停摆或停止请求不应永久占有通道锁。
    const auto* bytes_data = reinterpret_cast<const uint8_t*>(write_scratch_.data());
    size_t total_written = 0;
    const size_t bytes = static_cast<size_t>(samples) * 2 * sizeof(int32_t);
    int64_t progress_at = esp_timer_get_time();
    while (total_written < bytes && output_enabled_.load()) {
        size_t written = 0;
        const size_t chunk = std::min(bytes - total_written, kDmaBytes);
        const auto err = i2s_channel_write(tx_handle_, bytes_data + total_written, chunk, &written, 50);
        total_written += written;
        if (written > 0) {
            progress_at = esp_timer_get_time();
        }
        if ((err != ESP_OK && err != ESP_ERR_TIMEOUT) || esp_timer_get_time() - progress_at >= 250000) {
            ESP_LOGE(TAG, "operation=i2s_write result=failed code=%d written=%u expected=%u", err,
                     static_cast<unsigned>(total_written), static_cast<unsigned>(bytes));
            break;
        }
    }
    return static_cast<int>(total_written / (2 * sizeof(int32_t)));
}

int BTAudioCodec::Read(int16_t* dest, int samples) {
    std::lock_guard<std::mutex> lock(read_mutex_);
    if (!hardware_ready_.load() || !rx_handle_) {
        return 0;
    }
    // 与 397 一致：samples 已含 input_channels_，按 slot 1:1 读，勿再 *2
    size_t bytes_read = 0;
    std::vector<int32_t> bit32_buffer(static_cast<size_t>(samples));
    const auto err =
        i2s_channel_read(rx_handle_, bit32_buffer.data(), size_t(samples) * sizeof(int32_t), &bytes_read, 250);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "I2S read failed: %s (0x%x)", esp_err_to_name(err), unsigned(err));
        return 0;
    }

    samples = static_cast<int>(bytes_read / sizeof(int32_t));
    for (int i = 0; i < samples; i++) {
        int32_t value = bit32_buffer[static_cast<size_t>(i)] >> 12;
        dest[i] = (value > INT16_MAX) ? INT16_MAX : (value < -INT16_MAX) ? -INT16_MAX : static_cast<int16_t>(value);
    }
    return samples;
}
