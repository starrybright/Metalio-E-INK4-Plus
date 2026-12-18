#pragma once

#include <string>

// 有聲書端點解析：上游常數（cloudzao_audiobook_*_url）非空時用上游服務；
// 為空（公開版）且目前服務商為小智自架時，由 sh_ota_url（未遷移沿用
// xz_ota_url）推導自架端點。兩者皆無時 url 為空，呼叫端維持原
// 「端點不可用」錯誤行為，不亂連。
//
// selfhost 為 true 表示走自架伺服器，呼叫端須補 Client-Id 標頭
// （硬體亂數 UUID）過自架閘門雙標頭驗證；上游服務不送 Client-Id。

struct AudiobookEndpoint {
    std::string url;
    bool selfhost = false;
};

/** @brief 音色清單端點（GET） */
AudiobookEndpoint AudiobookVoicesEndpoint();

/** @brief 試聽端點（POST） */
AudiobookEndpoint AudiobookPreviewEndpoint();

/** @brief 合成 WebSocket 端點 */
AudiobookEndpoint AudiobookWsEndpoint();
