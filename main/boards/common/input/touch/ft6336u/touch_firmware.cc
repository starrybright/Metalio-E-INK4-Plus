#include <cstring>
#include <memory>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <zlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sdkconfig.h"
#include "touch_firmware.h"
#include "boards/common/bus/i2c/shared_i2c_bus.h"
#include "boards/common/display/epdiy/panel/epd_board_adapter.h"
#include "config.h"
#include "ft6336u_upgrade_protocol.h"

static constexpr const char* TAG = "touch_upgrade";

using TouchFirmwareBuffer = std::unique_ptr<uint8_t, decltype(&heap_caps_free)>;

#if BOARD_TOUCH_UPGRADE_ON_BOOT
extern const uint8_t firmware_start[] asm("_binary_ft6336u_v04_app_bin_z_start");
extern const uint8_t firmware_end[] asm("_binary_ft6336u_v04_app_bin_z_end");

static TouchFirmwareBuffer LoadTouchFirmware() {
    TouchFirmwareBuffer image(nullptr, heap_caps_free);
    uint32_t size = 0;
    const size_t packed = firmware_end - firmware_start;
    if (packed >= sizeof(size)) {
        std::memcpy(&size, firmware_start, sizeof(size));
    }
    if (size != kFt6336uUpgradeFileSize) {
        ESP_LOGE(TAG, "operation=unpack stage=header size=%u; skipping upgrade", static_cast<unsigned>(size));
        return image;
    }
    image.reset(static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
    if (!image) {
        ESP_LOGW(TAG, "operation=unpack stage=allocate result=no_memory; skipping upgrade");
        return image;
    }
    uLongf decoded = size;
    const int result = uncompress(image.get(), &decoded, firmware_start + sizeof(size), packed - sizeof(size));
    if (result != Z_OK || decoded != size) {
        ESP_LOGE(TAG, "operation=unpack stage=inflate zlib=%d bytes=%lu; skipping upgrade", result, decoded);
        image.reset();
    }
    return image;
}
#endif

struct TouchFirmwareTransport {
    uint8_t reported_ids = 0;

    bool Write(const uint8_t* bytes, size_t size) {
        return shared_i2c_bus_transmit_locked(I2C_NUM_1, TOUCH_I2C_ADDR, bytes, size, 500) == ESP_OK;
    }

    bool Read(const uint8_t* command, size_t command_size, uint8_t* output, size_t size) {
        const esp_err_t err =
            shared_i2c_bus_transmit_receive_locked(I2C_NUM_1, TOUCH_I2C_ADDR, command, command_size, output, size, 500);
        const uint8_t bit = command[0] == 0xa3   ? 1
                            : command[0] == 0x9f ? 2
                            : command[0] == 0xa6 ? 4
                            : command[0] == 0x90 ? 8
                                                 : 0;
        if (bit && !(reported_ids & bit)) {
            reported_ids |= bit;
            ESP_LOGI(TAG, "ID reg=0x%02X result=%s byte0=0x%02X byte1=0x%02X", command[0],
                     esp_err_to_name(err), err == ESP_OK ? output[0] : 0, err == ESP_OK && size > 1 ? output[1] : 0);
        }
        return err == ESP_OK;
    }

    void Delay(int ms) {
        vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(ms)));
    }
};

static bool CheckController(TouchFirmwareTransport& io, const uint8_t* image) {
    #if BOARD_TOUCH_UPGRADE_ON_BOOT
    if (image) {
        int attempts = 0;
        const auto result = Ft6336uUpgradeRun(io, image, kFt6336uUpgradeFileSize, &attempts);
        if (result != Ft6336uUpgradeResult::Current && result != Ft6336uUpgradeResult::Updated) {
            ESP_LOGW(TAG, "upgrade failed result=%d attempts=%d", static_cast<int>(result), attempts);
            return false;
        }
        ESP_LOGI(TAG, "touch firmware %s; attempts=%d",
                 result == Ft6336uUpgradeResult::Updated ? "updated and verified V04" : "already current; skipped",
                 attempts);
        return true;
    }
    #else
    (void)image;
    #endif
    // 关闭升级或异常恢复时只确认应用可用，不重新刷写。ID 只读探测按升级
    // 路径相同的节奏重试（5 次、间隔 200ms），单次 I²C 瞬断或芯片启动
    // 较慢不应直接停用触控；仍读不到才判定应用不可用。
    const uint8_t id_reg = 0xa3, id2_reg = 0x9f;
    for (int i = 0; i < 5; ++i) {
        uint8_t chip = 0, chip2 = 0;
        if (io.Read(&id_reg, 1, &chip, 1) && chip == 0x64 && io.Read(&id2_reg, 1, &chip2, 1) && chip2 == 0x26) {
            if (i > 0) {
                ESP_LOGI(TAG, "touch ID recovered after %d retries", i);
            }
            return true;
        }
        if (i < 4) {
            io.Delay(200);
        }
    }
    return false;
}

bool TouchFirmware_PrepareOnBoot() {
    // 解压在复位和取得 I2C 锁前完成，升级流程仍在擦除前验证完整镜像。
    #if BOARD_TOUCH_UPGRADE_ON_BOOT
    auto image = LoadTouchFirmware();
    #else
    TouchFirmwareBuffer image(nullptr, heap_caps_free);
    #endif
    // 复位线与 4G 共用，所有硬件复位均在网络初始化前完成。
    // 第 1 次尝试升级（协议内含一次强制重试），其后两次只做硬件复位加
    // ID 探测恢复、不重新刷写；多一次复位覆盖瞬断后芯片未就绪的情况，
    // 失败路径最坏多约 2 秒开机时间，成功路径不受影响。
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt) {
            ESP_LOGW(TAG, "touch init failed, resetting before retry %d", attempt);
            if (attempt > 1) {
                vTaskDelay(pdMS_TO_TICKS(500));
            }
        }
        epd_board_adapter_tp_reset();
        if (!shared_i2c_bus_lock(1000)) {
            ESP_LOGW(TAG, "touch init I2C lock timeout");
            continue;
        }
        TouchFirmwareTransport io;
        bool ready = CheckController(io, attempt == 0 ? image.get() : nullptr);
        if (ready) {
            // 按下期间 INT 保持低电平，下降沿启动采样。
            const uint8_t mode = 0;
            const esp_err_t err = shared_i2c_bus_write_reg_locked(I2C_NUM_1, TOUCH_I2C_ADDR, 0xa4, &mode, 1, 50);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "touch INT mode write failed (%s)", esp_err_to_name(err));
                ready = false;
            }
        }
        shared_i2c_bus_unlock();
        if (ready) {
            return true;
        }
    }
    ESP_LOGE(TAG, "touch recovery failed, input disabled");
    return false;
}
