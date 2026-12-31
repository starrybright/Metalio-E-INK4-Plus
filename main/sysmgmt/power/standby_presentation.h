#pragma once

#include <cstdint>
#include "business/wallpaper/reading_standby_cover.h"

// 待机 Overlay：叠加在当前页面之上，不销毁底层页面。
class StandbyPresentation {
public:
    /** @brief 在当前 active screen 上叠加全屏待机页；须在 LVGL 线程调用 */
    static void Show();

    /** @brief 关闭待机 Overlay，并恢复进入前页面 */
    static void Dismiss();

    /** @brief Overlay 是否处于显示状态 */
    static bool IsActive();

    /** @brief 已退出待机但唤醒画面尚未物理完成；期间前台业务保持暂停 */
    static bool IsResuming();

    /** @brief 获取累计待机毫秒数，包含当前尚未结束的待机区间；须在界面上下文调用 */
    static uint64_t TotalDurationMs();

    /** @brief 保存唤醒请求，assistant 指定恢复后是否进入百问；请求保留至硬件恢复完成。 */
    static void RequestWake(bool assistant = false);

    /** @brief 查询是否存在尚未消费的唤醒请求。 */
    static bool HasWakeRequest();

    /** @brief 硬件及 SD 恢复后，在 LVGL 上下文消费唤醒请求并关闭待机页面。 */
    static void FinishWake();

    /** @brief 面板恢复后提前刷新底层页面，仍由 FinishWake 恢复输入和存储。 */
    static void QueueWakeFrame();

    /** @brief 待机内容是否已就绪（经典页：至少完成一帧 flush；壁纸：解码就绪） */
    static bool IsPaintReady();

    /** @brief LVGL flush 末包完成时调用（供 epdiy flush_cb） */
    static void NotifyFlushCompleted();

    /** @brief 待机 UI 就绪后推白定格画面，成功返回 true */
    static bool EnterEpdSleep();

    /** @brief 退出待机前恢复 EPD flush；未冻结则为空操作 */
    static void ExitEpdSleep();

    /** @brief BOOT 短按：待机中忽略，不退出 Overlay */
    static bool HandleBootClick();

    /** @brief BOOT 长按：满时长后摘掉 Overlay 并打开百问 */
    static bool HandleBootLongPress();

    /** @brief 目前是否為資訊疊加待機變體（89.12） */
    static bool InfoOverlayActive();

    /** @brief 目前是否為閱讀待機封面變體（A/B/C 任一版面） */
    static bool CoverActive();

    /** @brief 閱讀待機封面版面；非封面變體回傳 Off */
    static ReadingStandbyCoverMode CoverMode();

    /** @brief 是否有逐卡落墨的卡片 overlay（資訊卡 B／封面＋資訊卡／封面＋書名進度文字區） */
    static bool CardOverlayActive();

    /** @brief 單張卡片的精確矩形（逐卡落墨裁剪用）；資訊卡 index 0=上卡、1=下卡，封面 C 文字區 index 0，
     *  卡片不存在或隱藏時回傳 false。不可用聯集矩形近似：LVGL 重畫矩形內的
     *  非卡片像素會整片寫回緩衝並洗掉桌布（89.13 實機 bug）。 */
    static bool InfoOverlayCardArea(int index, int* x1, int* y1, int* x2, int* y2);

    /** @brief 標記單張卡片待重畫（Park 逐卡落墨前呼叫） */
    static void InfoOverlayInvalidateCard(int index);

    /** @brief 卡片圓角半徑（落墨後還原圓角外像素用；封面 C 文字區為 0） */
    static int InfoOverlayCardRadius();

    /** @brief 資訊模式桌布／封面解碼失敗時重建經典待機；成功回傳 true（呼叫端再渲染送出） */
    static bool InfoOverlayFallbackToClassic();

    /** @brief 資訊卡重畫期間隱藏/還原底層畫面物件（89.13）：桌布已直接寫入緩衝，
     *  LVGL 重畫卡片時若不隱藏底層，底層 App 物件會一併重畫並覆蓋桌布。
     *  hidden=true 時隱藏底層畫面（除待機 overlay 外）的子物件與 top/sys layer 子物件，
     *  並暫時把底層畫面背景改透明；hidden=false 只還原本函式隱藏過的物件與背景。
     *  須在 LVGL 線程呼叫；重畫失敗路徑也必須呼叫還原。 */
    static void InfoOverlaySetUnderlyingHidden(bool hidden);
};

/** @brief 关机失败后恢复输入及首页，界面任务调用。 */
void UiRollbackPowerOff();

/** @brief 准备待机底图并暂停校准，界面任务调用。 */
void UiPrepareStandbyOverlay();

/** @brief 在关闭存储准入前暂停应用活动，界面任务调用。 */
void UiPauseStandbyApplications();

/** @brief 存储准入关闭后暂停界面后台任务，界面任务调用。 */
void UiPauseStandbyViews();

/** @brief 恢复待机前的校准状态，界面任务调用。 */
void UiResumeStandbyCalibration();

/** @brief 恢复应用活动，界面任务调用。 */
void UiResumeStandbyApplications();

/** @brief 存储恢复后更新页面并恢复界面后台任务。 */
void UiResumeStandbyViews();

/** @brief 设置壁纸解码暂停状态，界面任务调用。 */
void UiPauseWallpaperDecode(bool paused);

/** @brief 完成唤醒后恢复壁纸及传输视图。 */
void UiFinishStandbyResume();

/** @brief 进入待机前停止传输视图。 */
void UiStopTransferForStandby();
