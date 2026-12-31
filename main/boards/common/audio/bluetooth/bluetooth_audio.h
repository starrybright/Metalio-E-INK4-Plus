#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>
#include <driver/uart.h>
#include <esp_err.h>

struct BluetoothAudioConfig {
    uart_port_t uart_port;                                        // 板级 UART 端口
    bool reset_on_boot;                                           // 启动时是否执行独立音频电源复位
    esp_err_t (*set_pa)(bool);                                    // 直接执行功放硬件控制，禁止回调本模块
    void (*on_uart_data)(const std::vector<uint8_t>&) = nullptr;  // 共享串口的附加接收处理
    const char* device_name = nullptr;                            // 新版模块使用的设备名称
    bool shared_gpio_uart = false;                                // 与 GPIO 扩展器共用串口，由板级探测后启动音频
    bool (*wake_ready)() = nullptr;                               // 共享串口恢复时等待首帧，并确认 GPIO 可用
    void (*restore_pins)() = nullptr;                             // 模式切换后恢复扩展引脚电平
};

class AudioCodec;

/** @brief 从模块应答提取模式号，未识别时返回零。 */
unsigned BluetoothAudio_ParseMode(const char* reply);

/** @brief 查询音频模块与 GPIO 扩展器是否共用串口。 */
bool BluetoothAudio_SharesGpioUart();

/** @brief 切换工作模式，按需等待应答。模式 4 始终等待休眠应答。 */
esp_err_t BluetoothAudio_SendMode(unsigned mode, bool wait_ack = false);

/**
 * @brief 返回板级 AudioCodec（转发 Board::GetAudioCodec）
 */
AudioCodec* BluetoothAudio_GetCodec();

/**
 * @brief 初始化 UART，按板级配置执行启动复位并在后台确认模式
 * @param config UART、复位策略及板级硬件操作
 * @param on_boot_reset_done 启动复位结束、无需复位时 UART 就绪或初始化失败时调用一次，释放板级等待方
 */
void BluetoothAudio_Init(const BluetoothAudioConfig& config, void (*on_boot_reset_done)());

/**
 * @brief 请求后台初始化；同一电源周期重试耗尽后不重复启动
 */
void BluetoothAudio_RequestModeInit();
constexpr int kBluetoothAudioInitWaitMs = 20000;  // 后台调用方等待初始化的最长时间

/**
 * @brief 电源关闭时使已确认的音频模式失效
 */
void BluetoothAudio_OnPowerOff();

/**
 * @brief 记录恢复供电时间，供后台初始化等待电源稳定
 * @param resume_mode 手动复位或待机唤醒时恢复原工作模式，其他上电路径使用默认模式
 */
void BluetoothAudio_OnPowerRestored(bool resume_mode = false);

/**
 * @brief 等待目标音频模式就绪
 * @param timeout_ms 最长等待毫秒；等待操作仅供后台任务使用
 * @param still_needed 可选继续等待条件，失效时立即结束等待
 * @return true 已就绪且继续等待条件仍成立
 */
bool BluetoothAudio_WaitModeReady(int timeout_ms = 2000, std::function<bool()> still_needed = {});

/**
 * @brief 模式已就绪时启动 codec，否则请求后台初始化并立即返回
 * @return true 已启动；false 尚未就绪或启动失败
 */
bool BluetoothAudio_EnsureStarted();

/**
 * @brief 当前电源周期已确认目标音频模式
 */
bool BluetoothAudio_ModeReady();

/** @brief 在模式 1 下发送采样率命令并等待模块切换，实际时钟由 I2S 启动后校验 */
bool BluetoothAudio_SetSampleRate(uint32_t rate);

enum class BluetoothAudioState {
    NotReady,      // 未开始初始化或硬件尚未供电
    Initializing,  // 正在复位或等待模式应答
    Ready,         // 已确认当前电源周期的模式
    Failed         // 当前电源周期初始化已失败
};

/** @brief 查询当前电源周期的音频初始化状态，不触发初始化或复位。 */
BluetoothAudioState BluetoothAudio_GetState();

/** @brief 非阻塞下发蓝牙版本查询；串口事务忙时返回 ESP_ERR_TIMEOUT。 */
esp_err_t BluetoothAudio_QueryVersion();

/**
 * @brief 版本未知（开机查询逾时或应答丢失）时非阻塞重查，已知时不下发。
 * @return ESP_OK 版本已知或查询已下发；ESP_ERR_TIMEOUT 上一轮查询未逾时或串口事务忙，稍后再试。
 */
esp_err_t BluetoothAudio_RefreshVersionIfUnknown();

/** @brief 复制最近收到的有效蓝牙版本；新查询会清除旧值，尚未收到或缓冲区不足时返回 false。 */
bool BluetoothAudio_GetVersion(char* version, size_t capacity);

/** @brief 判断已确认的固件版本是否支持模式二断开与清除配对命令。 */
bool BluetoothAudio_SupportsLinkCommands();

/** @brief 读取最近两秒的电量应答，返回到期时间（微秒），无有效数据时返回零 */
int64_t BluetoothAudio_GetBattery(uint16_t& percent, uint16_t& voltage_mv);

/**
 * @brief 由电量任务异步查询电量，获取最近两秒内的百分比和毫伏值，无有效应答时电压为零。
 * @return 最近一次有效应答的到期时间，单位为微秒。
 */
int64_t BluetoothAudio_PollBattery(uint16_t& percent, uint16_t& voltage_mv);

/**
 * @brief 设置板级功放使能状态
 * @return 成功返回 ESP_OK，失败返回板级驱动错误
 */
esp_err_t BluetoothAudio_SetPa(bool on);

/**
 * @brief 写喇叭 PCM（单声道 int16）；内部开 PA
 * @return 写入采样点数；失败 ≤0
 */
int BluetoothAudio_WriteSpk(const int16_t* data, int samples);
