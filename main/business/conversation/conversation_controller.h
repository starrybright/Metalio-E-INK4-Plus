#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <esp_timer.h>
#include "chat_activation.h"
#include "conversation_requests.h"
#include "business/conversation/yunxin/yunxin_text_inbox.h"
#include "infra/protocols/protocol.h"
#include "sysmgmt/device_state.h"

enum class ImageQuestionResult {
    Sent,      // 问题已交付当前会话
    Replaced,  // 问题所属会话已失效
    Failed,    // 当前会话发送失败
};

/**
 * @brief 橋接查詢用會話狀態（voice-c-bridge-lifecycle-design.md §3.4，D2/D3）。
 *
 * 覆蓋頁〔回對話追問〕跳回與 1 秒看門計時器以此為權威依據；不用
 * ConversationPresentation::IsActive() 冒充會話活著（畫面活著≠會話活著）。
 */
enum class BridgeSessionState {
    kStarting,  // 有未兌現的啟動意圖（建立中，視為活著的過渡態）
    kAlive,     // 音訊通道已開且會話標誌仍有效
    kEnded,     // 已停／通道已關／代次已取消
};

/**
 * @brief 看守二：會話結束原因（voice-c-bridge-lifecycle-design.md §3.2）。
 *
 * 原因映射表（不可謊報原因——分不出的路徑映射到最接近者，見各呼叫點註解）：
 *  - kGoodbye：收到伺服器 goodbye 訊息（MQTT；WebSocket 無 goodbye JSON
 *    分支，見設計 U4）。注意：伺服器閒置逾時關閉前若送 goodbye，也落在
 *    此處——裝置只知「伺服器說了 goodbye」，不知其關閉動機。
 *  - kDisconnected：音訊通道關閉（OnAudioChannelClosed）或網路錯誤
 *    （OnNetworkError），且裝置當時仍認為會話活著。伺服器 150 秒閒置關閉
 *    若未送 goodbye，即以此原因呈現——裝置端唯一可觀測的是「通道關了」，
 *    無法區分閒置逾時與網路斷線，故不推測為逾時。
 *  - kStoppedByDevice：裝置端主動停（StopSessionOnTask 收尾：離開對話畫面、
 *    待機、切換人員、系統關閉）。通道在收尾中關閉時不另發 kDisconnected，
 *    以此原因為準（見 conversation_protocol.cc 守門）。
 *  - kTimeout：保留值。目前沒有任何可觀測訊號能把「伺服器閒置逾時關通道」
 *    與「網路斷線」區分開（設計 §3.3：韌體內沒有 150 秒計時器），故不以
 *    「距最後活動 ≥150 秒」之類的推測產生；逾時以 kDisconnected 或
 *    kGoodbye（有 goodbye 時）呈現。狀態行只顯示「對話已結束」，原因僅記 log。
 */
enum class SessionEndedReason {
    kTimeout,         // 保留值：見上表，現無可觀測訊號可產生
    kGoodbye,         // 收到伺服器 goodbye
    kDisconnected,    // 通道關閉／網路錯誤（裝置仍認為會話活著時）
    kStoppedByDevice, // 裝置端主動停（StopSessionOnTask 收尾）
};

/** @brief 看守二回呼：會話結束時（經 ScreenLvAsync 投遞到 LVGL 執行緒後）呼叫 */
using SessionEndedCallback = std::function<void(SessionEndedReason)>;

class ConversationController {
public:
    /** @brief 获取对话会话的唯一所有者 */
    static ConversationController& GetInstance();

    /** @brief 在创建界面前绑定系统唤醒通知，资源创建失败返回 false */
    bool Initialize(void (*wake)());

    /** @brief 由系统分发器交付合并的会话请求，队列满时保持待处理标志 */
    void Poll();

    /** @brief 核心启动完成后兑现仍有效的页面请求 */
    void OnSystemReady();

    /** @brief 在内部 RAM 网络或启动线程刷新云配置并通知当前会话 */
    void RefreshConfiguration();

    /** @brief 查询激活服务是否已明确要求绑定。 */
    bool NeedsBinding() const {
        return activation_.NeedsBinding();
    }

    /** @brief 查询云端配置是否可用于建立协议 */
    bool IsConfigured() const {
        return activation_.IsReady();
    }

    /** @brief 请求建立会话；重试保留聆听参数和代次 */
    void StartSession(bool enter_listening = false);

    /** @brief 使旧会话及照片请求失效，并请求串行收尾 */
    void StopSession();

    /**
     * @brief 切換對話人員：更新目前人員並以新 person_id 重建工作階段。
     * 舊工作階段先收尾（伺服器據此保存舊人員記憶），再以新人員連線；
     * person_id 為人員 ID 或 "guest"。僅在對話畫面使用。
     */
    void SwitchPerson(const std::string& person_id);

    /** @brief 请求开始聆听，不在调用线程访问协议 */
    void StartListening();

    /** @brief 请求停止聆听，队列满时保留停止责任 */
    void StopListening();

    /** @brief 请求停止播报并回到空闲状态 */
    void AbortSpeakingToIdle();

    /** @brief 橋接查詢：目前會話對橋接而言是建立中／活著／已結束（§3.4） */
    BridgeSessionState SessionStateForBridge() const;

    /**
     * @brief 看守二（設計 §3.2）：註冊／註銷會話結束回呼。
     *
     * 橋接覆蓋頁開頁時註冊（傳入回呼）、關頁／BridgeReset() 時傳 nullptr
     * 註銷。現成 presentation 回呼機制（ConversationPresentation）無合適
     * 掛點可複用：其 Dispatch 只接受無參數的函式指標、無法攜帶原因，且
     * 其餘回呼（狀態／訊息）皆非「會話已結束」事件，故新增本專用回呼。
     * 回呼本身不在語音任務執行緒執行：NotifySessionEnded() 經表現層
     * ConversationPresentation::PostSessionEnded() 投遞到 LVGL 執行緒，
     * 再由 InvokeSessionEndedCallback() 呼叫（業務層不可直接 include
     * ui 層標頭，check_dependencies 的 business_ui 規則無例外）。重複投遞由
     * 橋接收端冪等處理。註冊／註銷可由 LVGL 執行緒呼叫，投遞可由任何
     * 執行緒觸發，內部以 session_ended_mutex_ 保護。
     */
    void SetSessionEndedCallback(SessionEndedCallback callback);

    /**
     * @brief 看守二：由表現層投遞呼叫（限 LVGL 執行緒）。
     *
     * ConversationPresentation::PostSessionEnded() 的 trampoline 在 LVGL
     * 執行緒呼叫本函式；本函式在 mutex 下拷貝當下註冊的回呼並呼叫（若
     * 已註銷則什麼都不做，在途投遞即丟棄）。業務層其他位置不得直接呼叫。
     */
    void InvokeSessionEndedCallback(SessionEndedReason reason);

    /**
     * @brief 橋接查詢：會話最後活動時間（esp_timer_get_time()，微秒）。
     *
     * 設計 §3.3：由控制器集中維護，不由橋接在 UI 層猜測。更新點：
     * StartSession()（會話建立）、StartListening()／StopListening()
     * （使用者按住／放開）、OnAudioChannelOpened（通道建立）、
     * OnIncomingJson（任何伺服器來訊：stt／tts sentence_start／stop 等）。
     * 從未記錄時回傳 0——呼叫端顯示不帶剩餘時間的「對話進行中」，
     * 絕不編造數字。原子變數，LVGL 執行緒可直接讀。
     */
    int64_t LastActivityUs() const;

    /** @brief 保存播报开关；会话线程返回提交结果，其他线程返回请求是否成功接纳 */
    bool SetLocalTtsEnabled(bool enabled);

    /** @brief 请求准备单张照片问题；返回是否成功接纳 */
    bool AskImage();

    /**
     * @brief 请求提交或取消当前照片问题
     * @note completed 在会话线程执行；入队失败时不调用，接纳后的失效请求返回 Replaced。
     */
    bool CompleteQuestion(uint32_t turn, bool recorded, const std::string& image_id,
                          std::function<void(ImageQuestionResult)> completed = {});

    /** @brief 将 MCP 响应发送到仍有效的会话 */
    void SendMcpMessage(const std::string& payload);

    /** @brief 升级或重启前同步收尾，仅由语音控制线程或未就绪的启动线程调用 */
    bool CloseForSystem();

private:
    enum Event : uint32_t {
        MAIN_EVENT_SEND_AUDIO = 1 << 1,        // 编码输出待发送
        MAIN_EVENT_ERROR = 1 << 4,             // 会话错误待处理
        MAIN_EVENT_STOP_VOICE = 1 << 8,        // 旧会话待收尾
        MAIN_EVENT_STOP_LISTENING = 1 << 9,    // 停止聆听意图
        MAIN_EVENT_PREPARE_VOICE = 1 << 10,    // 包含参数的准备请求
        MAIN_EVENT_START_LISTENING = 1 << 11,  // 开始聆听意图
        MAIN_EVENT_ABORT_SPEAKING = 1 << 12,   // 打断播报意图
    };
    ConversationController() = default;
    void PostEvents(uint32_t bits);
    void NoteBridgeActivity();  // 記一筆橋接用最後活動時間（設計 §3.3）
    void NotifySessionEnded(SessionEndedReason reason);  // 看守二：收尾時經 ScreenLvAsync 投遞到 LVGL 執行緒
    void DispatchVoiceEvents();
    void StartSessionOnTask(bool enter_listening, uint32_t generation);
    void StopSessionOnTask();
    void StartListeningOnTask();
    void StopListeningOnTask();
    void AbortSpeakingOnTask();
    void AbortSpeaking();
    bool ApplyLocalTtsEnabled(bool enabled);
    bool RejectUnactivatedListening();
    void OnAudioModeReady(uint32_t generation, bool ready);
    void EnsureProtocolReady();
    void TeardownProtocol();
    bool EnterContinuousListening();
    void SetListeningMode(ListeningMode mode);
    void SetDeviceState(DeviceState state);
    bool EnsureNetworkReady(const std::function<bool()>& still_needed = {});
    void ReceiveYunxinText(const char* text);
    // 放開 PTT 後至回覆到達前的「思考中...」狀態提示（逾時自動清除）
    void ShowThinkingIndicator();
    void ClearThinkingIndicator(bool restore_status);
    void QueueYunxinTextUpdate();
    void QueueYunxinTextBoundary(std::function<void()> after);
    void ApplyYunxinText(const YunxinTextInbox::Snapshot& snapshot);

    ChatActivation activation_;           // 配置请求与绑定状态
    std::unique_ptr<Protocol> protocol_;  // 仅会话控制线程创建、访问及释放
    std::mutex error_mutex_;              // 保护网络回调交付的错误快照
    std::mutex session_ended_mutex_;      // 保護看守二回呼（LVGL 執行緒註冊／註銷、語音任務投遞）
    SessionEndedCallback session_ended_callback_;  // 看守二：橋接覆蓋頁開頁時註冊，關頁／BridgeReset() 時清掉
    std::string last_error_message_;
    uint32_t last_error_generation_ = 0;  // 错误所属会话
    void (*wake_)() = nullptr;            // 启动时绑定，运行期间不更换
    esp_timer_handle_t yunxin_text_timer_handle_ = nullptr;
    esp_timer_handle_t thinking_timer_handle_ = nullptr;
    bool thinking_active_ = false;   // 僅語音任務執行緒存取
    uint32_t thinking_ticks_ = 0;    // 思考中提示已持續的計時器週期數
    YunxinTextInbox yunxin_text_inbox_;
    ListeningMode listening_mode_ = kListeningModeAutoStop;
    struct PhotoQuestion {
        uint32_t turn = 0;          // 单个录音或照片问题的代次
        std::string image_id;       // 当前已提交图片标识
        bool stop_waiting = false;  // 已松手，等待上传后提交结束消息
    } question_;
    ConversationRequests requests_;                     // 启动、聆听参数与取消代次的复合所有者
    std::atomic<bool> audio_channel_open_{false};     // 音訊通道開關鏡像：協定回呼
                                                      // （OnAudioChannelOpened／Closed）與
                                                      // TeardownProtocol 維護；protocol_ 只
                                                      // 活在語音任務執行緒，LVGL 執行緒不可
                                                      // 直接讀它，橋接改讀此鏡像（§3.4）。
    std::atomic<int64_t> last_activity_us_{0};  // 橋接用最後活動時間（設計 §3.3）：
                                                      // 會話建立／按住／放開／通道建立／
                                                      // 任何伺服器來訊時更新；LVGL 執行緒
                                                      // 經 LastActivityUs() 讀，不碰 protocol_。
    std::atomic<bool> audio_mode_wait_pending_{false};  // 合并硬件就绪等待
    uint32_t voice_session_generation_ = 0;             // 当前协议所属会话，控制线程访问
    std::atomic<uint32_t> voice_events_{0};             // 合并待处理命令
    std::atomic<bool> voice_events_queued_{false};      // 合并队列投递
};
