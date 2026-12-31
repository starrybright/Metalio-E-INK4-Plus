#pragma once

#include <cstdint>
#include <functional>

// OTA 升级确认弹窗：系统级 Overlay，用于处理升级确认与忽略逻辑。
class OtaConfirmDialog {
public:
    enum class Mode {
        Boot,
        About,
        Sd,      // SD 卡本地韌體：兩鍵確認，文案僅目前版本
        Manual,  // 網路推送升級：兩鍵確認（立即升級／取消），文案僅目前版本
        BtSd,    // SD 卡藍牙晶片韌體：兩鍵確認，文案僅藍牙晶片目前版本
    };

    enum class Choice {
        Failed,  // UI 未能创建或被外部关闭；不能当成用户选择
        Upgrade,
        IgnorePersist,
        RemindLater,
    };

    using ChoiceCallback = std::function<void(Choice)>;

    /** @brief 在頂部顯示提示，允許從背景工作呼叫；text 須為靜態文案。 */
    static void ShowNotice(const char* text);

    /** @brief 在頂部提示未找到藍牙升級包，允許從背景工作呼叫。 */
    static void ShowMissingPackageNotice();

    /**
     * @brief 阻塞等待使用者選擇，適用於開機升級確認流程。
     * @param auto_upgrade_ms 大於 0 時，等待該毫秒數後未取消即自動回傳 Upgrade
     *        （推送通知自動升級模式）；0 表示等待使用者選擇，逾時回傳 RemindLater。
     */
    static Choice ShowBlocking(const char* current_version, const char* new_version, Mode mode,
                               uint32_t auto_upgrade_ms = 0);

    /** @brief 非阻塞展示并在用户选择后回调，适合关于页场景。 */
    static bool ShowAsync(const char* current_version, const char* new_version, Mode mode, ChoiceCallback cb);

    /**
     * @brief 关闭确认框并解锁按键（取消或失败路径）。
     * @note 選擇升級後確認框會保留全屏 backdrop 交接給進度頁（見 CompleteHandoff）；
     *       升級未被接納或進度頁建立前失敗時，呼叫端必須呼叫本函式釋放交接狀態。
     *       可在 LVGL 回調或工作執行緒呼叫。
     */
    static void Dismiss();

    /**
     * @brief 進度 overlay 已在 LVGL 上下文建好，移除保留中的確認框 backdrop。
     * @note 僅供 OtaUpgradeScreen 在同一 LVGL callback 內呼叫，確保確認框與進度頁
     *       之間不曾畫出底層頁面；無交接狀態時為 no-op。
     */
    static void CompleteHandoff();

    /** @brief 是否处于激活/门禁状态（含升級交接中） */
    static bool IsActive();
};


// OTA 全屏升级页：覆盖在当前页面上，显示版本信息和升级进度。
class OtaUpgradeScreen {
public:
    /** @brief 显示全屏升级页并等待首帧完成，超时后仍保持输入锁定。 */
    static bool Show(const char* current_version, const char* new_version);

    /** @brief 更新升级进度，线程安全且允许高频调用。 */
    static void SetProgress(int percent);

    /** @brief 在 LVGL 线程同步当前页面的升级进度，负值仅关闭页面发起的弹窗。 */
    static void SetPageProgress(int percent, const char* title = nullptr, const char* version = nullptr);

    /** @brief 更新底部提示文案。 */
    static void SetHint(const char* hint);

    /** @brief 关闭升级页并解锁按键，适用于失败路径。 */
    static void Dismiss();

    /** @brief 升级过程中是否启用输入门禁。 */
    static bool IsActive();
};
