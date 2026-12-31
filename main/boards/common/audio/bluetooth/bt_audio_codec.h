#pragma once

#include <mutex>
#include <atomic>
#include <vector>
#include <driver/gpio.h>
#include "boards/common/audio/audio_codec.h"

/**
 * @brief 外置蓝牙音频芯片 I2S duplex（ESP 为 Slave）
 */
class BTAudioCodec : public AudioCodec {
protected:
    std::mutex data_if_mutex_;
    std::mutex read_mutex_;                    // 保护接收操作与资源释放
    std::mutex lifecycle_mutex_;               // 串行化初始化和释放
    std::atomic<bool> hardware_ready_{false};  // 双工通道均已启用
    bool tx_enabled_ = false;                  // 发送通道已启用
    bool rx_enabled_ = false;                  // 接收通道已启用
    std::vector<int32_t> write_scratch_;       // 复用立体声扩写缓冲，避免每帧分配
    enum class RateState { Default, RestoreRequired, VerifyDefault };
    RateState rate_state_ = RateState::Default; // 释放后已无 I2S 通道，默认时钟留到下次启动校验
    bool CheckRateLocked(uint32_t rate);
    void ReleaseChannelsLocked();

    int Write(const int16_t* data, int samples) override;
    int Read(int16_t* dest, int samples) override;

public:
    ~BTAudioCodec() override;

    /** @brief 查询双工硬件是否已初始化并启用 */
    bool HardwareReady() const override {
        return hardware_ready_.load();
    }

    /** @brief 释放 I2S 和 DMA，系统接管时仅保留默认采样率的通道 */
    void ReleaseHardware(bool keep_default = false) override;
};

/**
 * @brief 全双工 I2S 通道
 */
class BTAudioCodecDuplex : public BTAudioCodec {
public:
    /** @brief 记录双工 I2S 采样率和引脚配置，实际通道由 Start 按需申请 */
    BTAudioCodecDuplex(int input_sample_rate, int output_sample_rate, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout,
                       gpio_num_t din);

    /** @brief 按播放采样率启动双工 I2S，零表示使用板级默认值。 */
    bool Start(uint32_t playback_rate = 0) override;

private:
    gpio_num_t bclk_, ws_, dout_, din_;
};
