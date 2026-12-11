#pragma once

#include "ui/apps/assistant/assistant_screen_priv.h"

/** @brief 总页超过上限时从 flow 头裁掉旧内容 */
bool Assistant_TrimFlowToMaxPages();

/** @brief 追加 flow 分片并视需要跳到新页 */
void Assistant_AppendFlowAndShow(FlowList&& chunk, bool jump_to_new);

/** @brief 从本地会话存储回放指定人員的歷史到 flow（依紀錄人員標記過濾） */
void Assistant_ReplayHistoryFromStore(const std::string& person_id);

/** @brief 清空当前会话 flow/pages 与相关 UI */
void Assistant_ClearSession();

/**
 * @brief 89.36 橋接：從 flow 尾端快照最新一則 assistant turn 的正文進 out。
 *
 * 拷貝，不引用 flow；持 session_mu 防語音任務在途追加（§6.5）。
 * 找不到 assistant turn 時 out 留空、回傳 false。
 */
bool Assistant_SnapshotLatestAnswer(std::string& out);

/**
 * @brief 89.36 橋接第 2 項：從 flow 尾端快照「產生最新一則 assistant turn
 * 的那則使用者 turn」（stt 辨識文字）的正文進 out。
 *
 * 拷貝，不引用 flow；持 session_mu 防語音任務在途追加（§6.5）。
 * 找不到 assistant turn、其前無使用者 turn、或使用者項目無正文時 out
 * 留空、回傳 false（呼叫端省略「你的問題」行，不冒充）。
 */
bool Assistant_SnapshotLatestQuestion(std::string& out);

/** @brief 89.36 橋接：flow 是否含已完成的 assistant turn（〔看全文〕鈕顯示條件） */
bool Assistant_FlowHasAssistantTurn();

/** @brief 流式分片：排队或立即展示；epoch 不符目前內容世代時丟棄 */
void Assistant_QueueOrShowChunk(FlowList&& chunk, bool jump_to_new, uint32_t epoch);

/** @brief 目前內容世代（ingest 進入時擷取） */
uint32_t Assistant_ContentEpoch();

/** @brief 遞增內容世代（切換人員還原/清除內容時呼叫） */
void Assistant_BumpContentEpoch();

/** @brief 替换当前语音回答的末尾富文本并重排尾页，不满足替换条件时返回 false。 */
bool Assistant_ReplaceYunxinSpeech(FlowList&& chunk);
