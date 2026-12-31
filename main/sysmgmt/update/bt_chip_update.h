#pragma once

/**
 * @brief 蓝牙芯片升级：SD 卡包（主路徑）與聯網查詢（端點未設定時不可用）併存
 * @note BH1098 晶片 V1.03 低於聯網升級門檻且聯網端點為空，SD 是唯一升級路；
 *       兩條路共用同一 busy 旗標，不會同時進行。
 */
class BtChipUpdate {
public:
    /**
     * @brief 在后台任务检查 SD 卡根目录的蓝牙升级包，合法时弹出确认框
     * @return false 表示已有升级在进行或任务创建失败；true 不代表存在升级包
     */
    static bool RequestFromSd();

    /**
     * @brief 开机入口：SD 卡有升级包时，等待蓝牙模式初始化结束并查询版本后走 RequestFromSd 相同流程
     * @return false 表示无升级包、已有升级在进行或任务创建失败
     */
    static bool RequestOnBoot();

    /** @brief 仅在能确认芯片版本低于升级门槛时返回 true */
    static bool IsVersionTooLow(const char* current);

    /** @brief 查询是否正在检查或升级蓝牙固件（SD 與聯網共用）。 */
    static bool IsBusy();

    /**
     * @brief 在后台任务查询新固件，满足版本要求时弹出确认框
     * @return false 表示已有升级在进行或任务创建失败；true 不代表存在新版本
     */
    static bool RequestOnline();

private:
    enum class Stage { Checking, Downloading, Flashing };
    enum class Source { Online, SdManual, SdBoot };

    static bool StartTask(Source source);
    static const char* CheckAndUpgrade(Stage& stage);
    static void CheckAndUpgradeSd(bool manual);
    static void UpdateTask(void* argument);
};
