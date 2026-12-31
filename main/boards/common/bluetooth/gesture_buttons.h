#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>

constexpr uint8_t kHbtrGestureButtonsStandbyKey = 3;  // 固定待机键，不参与翻页学习
constexpr uint8_t kGestureButtonsInvalid = 0xff;      // 无完整按键事件
constexpr uint8_t kFreeMGestureReportId = 3;          // Free-M 六字节轨迹报告

/** @brief 判断 HBTR002-X、HBTR002-XT 和 HBTR003-X 的待机和轨迹输入报告 */
inline bool HbtrGestureButtonsIsButtonReport(uint8_t id, uint8_t type) {
    return type == 1 && (id == 1 || id == 2);
}

class GestureButtonsDecoder {
public:
    /** @brief 断开、切换设备或取消输入时清理未完成轨迹 */
    void Reset() {
        phase_ = Phase::Idle;
        standby_down_ = false;
    }

    /** @brief 将已按机型筛选的 HBTR 或 Free-M 报告解码为单次按键事件 */
    uint8_t Decode(uint8_t id, const uint8_t* data, size_t size) {
        if (id == kFreeMGestureReportId) {
            if (!data || size != 6 || (data[0] != 2 && data[0] != 3)) {
                Reset();
                return kGestureButtonsInvalid;
            }
            const int x = data[2] | (data[3] << 8);
            const int y = data[4] | (data[5] << 8);
            // Free-M 在滑动前用最后一个 02 更新起点，滑动后的 02 才是终点。
            if (data[0] == 2 && phase_ != Phase::Moving) {
                start_x_ = x;
                start_y_ = y;
                phase_ = Phase::Ready;
                return kGestureButtonsInvalid;
            }
            return Track(x, y, data[0] == 3);
        }
        if (!data) {
            return kGestureButtonsInvalid;
        }
        if (id == 1 && size == 2) {
            if (data[0] == 0 && data[1] == 0) {
                standby_down_ = false;
            } else if (data[0] == 0 && data[1] == 0x10 && !standby_down_) {
                standby_down_ = true;
                return kHbtrGestureButtonsStandbyKey;
            }
            return kGestureButtonsInvalid;
        }
        if (id != 2) {
            return kGestureButtonsInvalid;
        }
        if (size != 4 || (data[0] != 0 && data[0] != 2 && data[0] != 7)) {
            phase_ = Phase::Idle;
            return kGestureButtonsInvalid;
        }
        const int x = data[1] | ((data[2] & 0x0f) << 8);
        const int y = (data[2] >> 4) | (data[3] << 4);
        return Track(x, y, data[0] == 7);
    }

private:
    enum class Phase : uint8_t { Idle, Ready, Moving };

    uint8_t Track(int x, int y, bool moving) {
        if (moving) {
            if (phase_ == Phase::Idle) {
                start_x_ = x;
                start_y_ = y;
            }
            phase_ = Phase::Moving;
            return kGestureButtonsInvalid;
        }
        if (phase_ != Phase::Moving) {
            return kGestureButtonsInvalid;
        }
        phase_ = Phase::Idle;
        const int dx = x - start_x_;
        const int dy = y - start_y_;
        // 完整横向轨迹才产生事件，忽略轻微抖动和纵向移动。
        if (std::abs(dx) < 100 || std::abs(dy) > std::abs(dx)) {
            return kGestureButtonsInvalid;
        }
        return dx > 0 ? 1 : 2;
    }

    Phase phase_ = Phase::Idle;  // 等待起点、已有起点或正在滑动
    bool standby_down_ = false;  // HBTR 待机键按下状态
    uint16_t start_x_ = 0;       // 轨迹起点横坐标
    uint16_t start_y_ = 0;       // 轨迹起点纵坐标
};
