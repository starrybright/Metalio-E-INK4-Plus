#include <cstring>
#include <new>
#include <esp_app_desc.h>
#include <esp_log.h>
#include "sysmgmt/power/power_lifecycle.h"
#include "business/conversation/conversation_presentation.h"
#include "conversation_controller.h"
#include "assets/lang_config.h"
#include "boards/common/audio/audio_codec.h"
#include "boards/common/board/board.h"
#include "business/conversation/activation_polling.h"
#include "business/conversation/chat_cloud.h"
#include "business/conversation/person_store.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "infra/diagnostics/firmware_memory.h"
#include "infra/platform/system_info.h"
#include "infra/protocols/mcp/mcp_server.h"
#include "infra/protocols/mqtt_protocol.h"
#include "infra/protocols/websocket_protocol.h"
#include "infra/storage/settings.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/system_state.h"
#include "sysmgmt/tasks/task_executor.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/system_notice.h"

static constexpr const char* TAG = "ConversationProtocol";

static bool ValidConversationEnvelope(const cJSON* root) {
    const auto* type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsObject(root) || !cJSON_IsString(type) || type->valuestring == nullptr) {
        ESP_LOGW(TAG, "operation=receive_json stage=type result=invalid");
        return false;
    }
    if (strcmp(type->valuestring, "tts") == 0) {
        const auto* state = cJSON_GetObjectItemCaseSensitive(root, "state");
        if (!cJSON_IsString(state) || state->valuestring == nullptr) {
            ESP_LOGW(TAG, "operation=receive_json stage=tts_state result=invalid");
            return false;
        }
    }
    return true;
}

void ConversationController::EnsureProtocolReady() {
    if (!ChatCloudAvailable()) {
        ESP_LOGI(TAG, "EnsureProtocolReady skipped: blank cloud endpoints");
        protocol_.reset();
        return;
    }
    if (protocol_) {
        // 通道未開時同步最新人員；通道已開的人員切換走 Stop→Start 重建，不在此變更。
        // person_id 僅小智自架送出；其他服務商送空字串（不帶標頭）。
        if (!protocol_->IsAudioChannelOpened()) {
            protocol_->SetPersonId(ChatCloudIsXiaozhiSelfhost()
                                       ? PersonStore::GetInstance().CurrentProtocolPersonId()
                                       : std::string{});
        }
        return;
    }
    // Activation is checked during startup/background retries, never on chat entry.
    if (!activation_.IsReady() || activation_.NeedsBinding()) {
        ESP_LOGI(TAG, "Chat protocol deferred: ready=%d activation_pending=%d", activation_.IsReady(),
                 activation_.NeedsBinding());
        ActivationPolling::GetInstance().RequestCheck();
        if (ActivationPolling::GetInstance().HasCode()) {
            UiRestoreIdleStatus();
        }
        return;
    }

    ConversationPresentation::SetStatus(LangString_LOADING_PROTOCOL);

    Settings ws(ChatCloudWebsocketNamespace());
    Settings mqtt(ChatCloudMqttNamespace());
    if (!ChatCloudIsYunxin() && ws.GetString("url").empty() && !mqtt.GetString("endpoint").empty()) {
        protocol_ = std::make_unique<MqttProtocol>(
            [this](std::function<void()> task) { return TaskExecutor::Schedule(std::move(task)); },
            [this]() { return SystemState::GetInstance().Device() == kDeviceStateIdle; },
            ChatCloudConfiguration(SystemInfo::GetMacAddress()));
    } else {
        protocol_ = std::make_unique<WebsocketProtocol>(ChatCloudConfiguration(SystemInfo::GetMacAddress()));
    }
    // 分人記憶：連線前注入目前人員（標頭＋hello 雙路徑由協定層送出）；僅小智自架送出。
    protocol_->SetPersonId(ChatCloudIsXiaozhiSelfhost() ? PersonStore::GetInstance().CurrentProtocolPersonId()
                                                        : std::string{});

    const auto generation = requests_.Generation();
    const auto current_session = [this, generation]() {
        return generation == requests_.Generation() && ConversationPresentation::IsActive() && !PowerLifecycleIsStandby();
    };
    protocol_->OnConnected([this, current_session]() {
        if (current_session()) {
            UiDismissSystemAlert();
        }
    });

    protocol_->OnNetworkError([this, generation, current_session](const std::string& message) {
        if (!current_session()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(error_mutex_);
            last_error_message_ = message;
            last_error_generation_ = generation;
        }
        PostEvents(MAIN_EVENT_ERROR);
        // 看守二（設計 §3.2 (b)）：網路錯誤視為會話結束（設計 U9：斷線即
        // 轉 S6，不自動重連）。只在裝置仍認為會話活著時發：裝置端收尾中
        // （StopSessionOnTask 已清 IsVoiceActive）不發，收尾的
        // kStoppedByDevice 才是正確原因。
        if (SystemState::GetInstance().IsVoiceActive()) {
            NotifySessionEnded(SessionEndedReason::kDisconnected);
        }
    });
    protocol_->OnIncomingAudio([this, current_session](std::unique_ptr<AudioStreamPacket> packet) {
        if (current_session() && SystemState::GetInstance().Device() == kDeviceStateSpeaking &&
            ChatCloudSpeechPlaybackEnabled()) {
            AudioRuntime::GetInstance().Service().PushPacketToDecodeQueue(std::move(packet));
        }
    });
    auto* session = protocol_.get();
    protocol_->OnAudioChannelOpened([this, session]() {
        // 橋接鏡像（§3.4）：通道開了才算會話活著；供 LVGL 執行緒的
        // SessionStateForBridge() 讀，不直接碰 protocol_。
        audio_channel_open_.store(true, std::memory_order_release);
        NoteBridgeActivity();  // 通道建立即為活動起點（設計 §3.3）
        FirmwareMemoryCheckpoint("chat-channel-open");
        auto& board = Board::GetInstance();
        auto codec = board.GetAudioCodec();
        PowerPolicy::GetInstance().Acquire(PowerNeed::AudioSession);
        if (session->server_sample_rate() != codec->output_sample_rate()) {
            ESP_LOGW(
                TAG,
                "Server sample rate %d does not match device output sample rate %d, resampling may cause distortion",
                session->server_sample_rate(), codec->output_sample_rate());
        }
    });
    protocol_->OnServerGoodbye([this, current_session]() {
        // 看守二（設計 §3.2 (a) 之 goodbye）：收到伺服器 goodbye 即為會話
        // 結束，原因 kGoodbye。MQTT 在收到 goodbye 後隨即關通道，隨後的
        // OnAudioChannelClosed 還會發一次 kDisconnected，橋接收端冪等
        // （先到的 kGoodbye 勝出）。只在裝置仍認為會話活著時發（收尾中的
        // 裝置端關通道不適用，見 OnAudioChannelClosed 守門）。
        if (!current_session() || !SystemState::GetInstance().IsVoiceActive()) {
            return;
        }
        NotifySessionEnded(SessionEndedReason::kGoodbye);
    });
    protocol_->OnAudioChannelClosed([this, current_session]() {
        // 橋接鏡像（§3.4）：通道關了即視為會話結束（不斷線重建，由橋接
        // 看門／權威檢查接手）；伺服器端 150 秒閒置／拜拜都走這裡。
        audio_channel_open_.store(false, std::memory_order_release);
        PowerPolicy::GetInstance().Release(PowerNeed::AudioSession);
        // 看守二（設計 §3.2 (a)）：通道關閉＝會話結束，原因 kDisconnected
        // （原因映射表見 conversation_controller.h：150 秒閒置關閉若未送
        // goodbye 也落在這裡，裝置唯一可觀測的是「通道關了」，不推測為逾時；
        // 有 goodbye 時 kGoodbye 已先發，這裡是重複投遞、橋接冪等丟棄）。
        // 守門（兩道，缺一不可）：current_session() 已失效（已離頁／待機）
        // 時覆蓋頁已不在，通知無人接收；IsVoiceActive() 已清時表示裝置端
        // 主動收尾（StopSessionOnTask／TeardownProtocol）正在關通道，收尾
        // 的 kStoppedByDevice 才是正確原因，此處不發。
        if (current_session() && SystemState::GetInstance().IsVoiceActive()) {
            NotifySessionEnded(SessionEndedReason::kDisconnected);
        }
        auto after = [this, current_session]() {
            if (!current_session()) {
                return;
            }

            ConversationPresentation::SetDisplayMessage("system", "");
            ClearThinkingIndicator(true);
            SetDeviceState(kDeviceStateIdle);
        };
        if (ChatCloudIsYunxin()) {
            QueueYunxinTextBoundary(std::move(after));
        } else {
            TaskExecutor::Schedule(std::move(after));
        }
    });
    protocol_->OnIncomingJson([this, current_session](const cJSON* root) {
        if (!current_session() || !ValidConversationEnvelope(root)) {
            return;
        }
        // 任何伺服器來訊皆為語音活動（stt／tts sentence_start／stop、llm、
        // mcp……，設計 §3.3）：記一筆，橋接的 150 秒剩餘估算以此為起點。
        NoteBridgeActivity();
        try {

            auto type = cJSON_GetObjectItem(root, "type");
            if (strcmp(type->valuestring, "tts") == 0) {
                auto state = cJSON_GetObjectItem(root, "state");
                if (strcmp(state->valuestring, "start") == 0) {
                    TaskExecutor::Schedule([this, current_session]() {
                        if (!current_session()) {
                            return;
                        }
                        if (ChatCloudActiveProvider() == ChatCloudProvider::Baiwen && ConversationPresentation::IsPttHeld()) {
                            return;
                        }
                        if (ChatCloudSpeechPlaybackEnabled() &&
                            (SystemState::GetInstance().Device() == kDeviceStateIdle ||
                             SystemState::GetInstance().Device() == kDeviceStateListening)) {
                            SetDeviceState(kDeviceStateSpeaking);
                        }
                        ClearThinkingIndicator(true);
                    });
                } else if (strcmp(state->valuestring, "stop") == 0) {
                    auto after = [this, current_session]() {
                        if (!current_session()) {
                            return;
                        }
                        if (!question_.image_id.empty()) {
                            question_.image_id.clear();
                            ConversationPresentation::FinishPhotoQuestion();
                        }
                        if (SystemState::GetInstance().Device() == kDeviceStateSpeaking) {
                            if (listening_mode_ == kListeningModeManualStop) {
                                SetDeviceState(kDeviceStateIdle);
                            } else {
                                SetDeviceState(kDeviceStateListening);
                            }
                        }
                    };
                    if (ChatCloudIsYunxin()) {
                        QueueYunxinTextBoundary(std::move(after));
                    } else {
                        TaskExecutor::Schedule(std::move(after));
                    }
                } else if (strcmp(state->valuestring, "sentence_start") == 0) {
                    auto text = cJSON_GetObjectItem(root, "text");
                    if (cJSON_IsString(text)) {
                        if (ChatCloudIsYunxin()) {
                            ReceiveYunxinText(text->valuestring);
                        } else {
                            TaskExecutor::Schedule(
                                [this, current_session, message = std::string(text->valuestring)]() {
                                    if (!current_session()) {
                                        return;
                                    }
                                    ClearThinkingIndicator(true);
                                    ConversationPresentation::SetDisplayMessage("assistant", message.c_str());
                                });
                        }
                    }
                }
            } else if (strcmp(type->valuestring, "stt") == 0) {
                auto text = cJSON_GetObjectItem(root, "text");
                if (cJSON_IsString(text)) {
                    auto after = [current_session, message = std::string(text->valuestring)]() {
                        if (!current_session()) {
                            return;
                        }
                        ConversationPresentation::SetDisplayMessage("user", message.c_str());
                    };
                    if (ChatCloudIsYunxin()) {
                        QueueYunxinTextBoundary(std::move(after));
                    } else {
                        TaskExecutor::Schedule(std::move(after));
                    }
                }
            } else if (strcmp(type->valuestring, "vision") == 0) {
                const auto* state = cJSON_GetObjectItem(root, "state");
                const auto* code = cJSON_GetObjectItem(root, "code");
                if (cJSON_IsString(state) &&
                    (strcmp(state->valuestring, "error") == 0 || strcmp(state->valuestring, "missing_images") == 0)) {
                    const bool reupload =
                        strcmp(state->valuestring, "missing_images") == 0 ||
                        (cJSON_IsString(code) && (strcmp(code->valuestring, "VISION_CONTEXT_EXPIRED") == 0 ||
                                                  strcmp(code->valuestring, "VISION_CONTEXT_UNAVAILABLE") == 0));
                    const bool disabled = cJSON_IsString(code) && strcmp(code->valuestring, "VISION_DISABLED") == 0;
                    const char* safe_code = "unknown";
                    constexpr const char* codes[] = {"INVALID_IMAGE_REFS",     "INVALID_TEXT",
                                                     "VISION_DISABLED",        "VISION_IMAGE_LIMIT",
                                                     "VISION_MODEL_FAILED",    "VISION_CONTEXT_EXPIRED",
                                                     "VISION_CONTEXT_CHANGED", "VISION_CONTEXT_UNAVAILABLE",
                                                     "VISION_FAILED"};
                    if (cJSON_IsString(code)) {
                        for (const auto* known : codes) {
                            if (strcmp(code->valuestring, known) == 0) {
                                safe_code = known;
                                break;
                            }
                        }
                    } else if (strcmp(state->valuestring, "missing_images") == 0) {
                        safe_code = "missing_images";
                    }
                    TaskExecutor::Schedule([this, current_session, reupload, disabled, safe_code]() {
                        if (!current_session() || question_.image_id.empty()) {
                            return;
                        }
                        ESP_LOGW(TAG, "image question rejected stage=vision_response code=%s; photo retained",
                                 safe_code);
                        ConversationPresentation::PhotoQuestionError(question_.image_id, reupload, disabled);
                    });
                }
            } else if (strcmp(type->valuestring, "llm") == 0) {
                auto emotion = cJSON_GetObjectItem(root, "emotion");
                if (cJSON_IsString(emotion)) {
                    TaskExecutor::Schedule(
                        [this, current_session, emotion_str = std::string(emotion->valuestring)]() {
                            if (!current_session()) {
                                return;
                            }
                            ConversationPresentation::SetDisplayEmotion(emotion_str.c_str());
                        });
                }
            } else if (strcmp(type->valuestring, "mcp") == 0) {
                auto payload = cJSON_GetObjectItem(root, "payload");
                if (cJSON_IsObject(payload)) {
                    McpServer::GetInstance().ParseMessage(payload);
                }
            } else if (strcmp(type->valuestring, "system") == 0) {
                auto command = cJSON_GetObjectItem(root, "command");
                if (cJSON_IsString(command)) {
                    if (strcmp(command->valuestring, "reboot") == 0) {
                        TaskExecutor::Schedule([this, current_session]() {
                            if (current_session()) {
                                SystemRequestReboot();
                            }
                        });
                    } else {
                        ESP_LOGW(TAG, "Unknown system command");
                    }
                }
            } else if (strcmp(type->valuestring, "alert") == 0) {
                auto status = cJSON_GetObjectItem(root, "status");
                auto message = cJSON_GetObjectItem(root, "message");
                auto emotion = cJSON_GetObjectItem(root, "emotion");
                if (cJSON_IsString(status) && cJSON_IsString(message) && cJSON_IsString(emotion)) {
                    UiShowSystemAlert(status->valuestring, message->valuestring, emotion->valuestring);
                } else {
                    ESP_LOGW(TAG, "UiShowSystemAlert command requires status, message and emotion");
                }
            #if CONFIG_RECEIVE_CUSTOM_MESSAGE
            } else if (strcmp(type->valuestring, "custom") == 0) {
                auto payload = cJSON_GetObjectItem(root, "payload");
                if (cJSON_IsObject(payload)) {
                    std::unique_ptr<char, decltype(&cJSON_free)> printed(cJSON_PrintUnformatted(payload), cJSON_free);
                    if (!printed) {
                        ESP_LOGE(TAG, "operation=receive_json stage=custom_format result=no_memory");
                        return;
                    }
                    TaskExecutor::Schedule(
                        [this, current_session, payload_str = std::string(printed.get())]() {
                            if (!current_session())
                                return;
                            ConversationPresentation::SetDisplayMessage("system", payload_str.c_str());
                        });
                } else {
                    ESP_LOGW(TAG, "Invalid custom message format: missing payload");
                }
            #endif
            } else {
                ESP_LOGW(TAG, "Unknown message type");
            }
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=receive_json result=no_memory");
        }
    });

    FirmwareMemoryCheckpoint("chat-protocol-before-start");
    bool protocol_started = protocol_->Start();
    FirmwareMemoryCheckpoint("chat-protocol-started");
    if (!protocol_started) {
        TeardownProtocol();
        return;
    }
    if (ChatCloudIsYunxin() && yunxin_text_timer_handle_ == nullptr) {
        esp_timer_create_args_t yunxin_timer_args = {
            .callback = [](void* arg) { static_cast<ConversationController*>(arg)->QueueYunxinTextUpdate(); },
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "yx_text",
            .skip_unhandled_events = true,
        };
        if (esp_timer_create(&yunxin_timer_args, &yunxin_text_timer_handle_) != ESP_OK) {
            ESP_LOGW(TAG, "NetEase text timer unavailable; render at sentence boundaries");
        }
    }
    if (ChatCloudIsYunxin() && yunxin_text_timer_handle_ != nullptr &&
        !esp_timer_is_active(yunxin_text_timer_handle_)) {
        esp_timer_start_periodic(yunxin_text_timer_handle_, 500000);
    }

    const std::string version = esp_app_get_description()->version;
    if (protocol_started && !version.empty()) {

        std::string message = std::string(LangString_VERSION) + version;
        ConversationPresentation::ShowNotification(message.c_str());
        ConversationPresentation::SetDisplayMessage("system", "");
    }
}

void ConversationController::TeardownProtocol() {
    if (yunxin_text_timer_handle_ != nullptr) {
        esp_timer_stop(yunxin_text_timer_handle_);
    }
    // 橋接鏡像（§3.4）：CloseAudioChannel 不一定觸發 OnAudioChannelClosed
    // 回呼（WebSocket 手動 reset 不走 OnDisconnected），拆協定時一律清掉。
    audio_channel_open_.store(false, std::memory_order_release);
    if (protocol_ && protocol_->IsAudioChannelOpened()) {
        protocol_->CloseAudioChannel();
    }
    protocol_.reset();
    if (ChatCloudIsYunxin()) {
        for (const auto& snapshot : yunxin_text_inbox_.Cancel()) {
            ApplyYunxinText(snapshot);
        }
    }
}

void ConversationController::SendMcpMessage(const std::string& payload) {
    // protocol_ 可能在排队期间被 TeardownProtocol() 拆掉（离开助手页）。
    // 真正发送时必须再判空，避免 LoadProhibited。
    if (TaskExecutor::IsCurrent(TaskDomain::Voice)) {
        if (protocol_) {
            protocol_->SendMcpMessage(payload);
        }
        return;
    }

    TaskExecutor::Schedule([this, payload]() {
        if (protocol_) {
            protocol_->SendMcpMessage(payload);
        }
    });
}
