#pragma once

#include <cstddef>
#include <string>
#include <vector>

/**
 * @brief 對話人員清單的純邏輯核心（主機測試直接涵蓋本檔）。
 *
 * 序列化格式（NVS 以單一字串保存）：
 *   v2
 *   next=3
 *   default=p1
 *   ask=0
 *   guest=1
 *   p1\t0\tAbel\t<sha256hex 或空>
 *   p2\t1\t媽媽\t
 * person_id 為韌體產生的穩定 ID（p+序號，序號不重用），不含姓名。
 * PIN 不存明碼：存 SHA-256(person_id + ":" + PIN) 的小寫 hex。
 * Deserialize 相容 v1（三欄位、無 PIN）。
 */
struct PersonEntry {
    std::string id;        // 穩定 ID，如 p1；訪客與預設不入清單
    std::string name;      // 顯示名稱（UTF-8，已消毒）
    int marker = 0;        // 標記索引 0..kPersonMarkerCount-1（呈現方式由 UI 對應；舊灰階編號直接對應）
    std::string pin_hash;  // PIN 雜湊（64 hex）；空表示未設定 PIN
};

constexpr size_t kPersonPinLength = 4;
constexpr int kPersonPinMaxFailures = 3;

/** @brief PIN 輸入嘗試計數：連續失敗達上限回傳 true（UI 應退回選人層） */
struct PinAttemptTracker {
    int failures = 0;
    bool RegisterFailure() {
        return ++failures >= kPersonPinMaxFailures;
    }
    void Reset() {
        failures = 0;
    }
    int Remaining() const {
        return failures >= kPersonPinMaxFailures ? 0 : kPersonPinMaxFailures - failures;
    }
};

constexpr int kPersonMarkerCount = 8;

/** @brief 標記索引夾取到 0..kPersonMarkerCount-1（負數與舊編號皆安全對應） */
constexpr int ClampPersonMarker(int index) {
    return ((index % kPersonMarkerCount) + kPersonMarkerCount) % kPersonMarkerCount;
}
constexpr size_t kPersonMaxCount = 8;
constexpr size_t kPersonNameMaxBytes = 36;
constexpr const char* kPersonGuestId = "guest";
constexpr const char* kPersonDefaultId = "default";

class PersonStoreCore {
public:
    const std::vector<PersonEntry>& Persons() const {
        return persons_;
    }
    const std::string& DefaultId() const {
        return default_id_;
    }
    bool AskEachTime() const {
        return ask_each_time_;
    }
    bool GuestEnabled() const {
        return guest_enabled_;
    }

    const PersonEntry* Find(const std::string& id) const {
        for (const auto& person : persons_) {
            if (person.id == id) {
                return &person;
            }
        }
        return nullptr;
    }

    /** @brief 新增人員；名稱消毒後為空或已達上限回傳空字串，成功回傳新 person_id */
    std::string AddPerson(const std::string& raw_name) {
        const std::string name = SanitizeName(raw_name);
        if (name.empty() || persons_.size() >= kPersonMaxCount) {
            return "";
        }
        PersonEntry entry;
        entry.id = "p" + std::to_string(next_seq_++);
        entry.name = name;
        entry.marker = static_cast<int>(persons_.size()) % kPersonMarkerCount;
        persons_.push_back(entry);
        if (default_id_.empty()) {
            default_id_ = entry.id;
        }
        return entry.id;
    }

    bool RenamePerson(const std::string& id, const std::string& raw_name) {
        const std::string name = SanitizeName(raw_name);
        if (name.empty()) {
            return false;
        }
        for (auto& person : persons_) {
            if (person.id == id) {
                person.name = name;
                return true;
            }
        }
        return false;
    }

    /** @brief 直接設定標記索引（夾取至合法範圍）；人員不存在回傳 false */
    bool SetMarker(const std::string& id, int marker) {
        for (auto& person : persons_) {
            if (person.id == id) {
                person.marker = ClampPersonMarker(marker);
                return true;
            }
        }
        return false;
    }

    // ---------- PIN（第 3 期） ----------

    /** @brief PIN 格式：恰好 4 位 ASCII 數字 */
    static bool PinFormatValid(const std::string& pin) {
        if (pin.size() != kPersonPinLength) {
            return false;
        }
        for (const char c : pin) {
            if (c < '0' || c > '9') {
                return false;
            }
        }
        return true;
    }

    /** @brief PIN 雜湊：SHA-256(person_id + ":" + PIN) 小寫 hex（person_id 為鹽） */
    static std::string PinHashFor(const std::string& person_id, const std::string& pin) {
        return Sha256Hex(person_id + ":" + pin);
    }

    bool HasPin(const std::string& id) const {
        const auto* person = Find(id);
        return person != nullptr && !person->pin_hash.empty();
    }

    /** @brief 設定/變更 PIN；格式不合法或人員不存在回傳 false */
    bool SetPin(const std::string& id, const std::string& pin) {
        if (!PinFormatValid(pin)) {
            return false;
        }
        for (auto& person : persons_) {
            if (person.id == id) {
                person.pin_hash = PinHashFor(id, pin);
                return true;
            }
        }
        return false;
    }

    bool ClearPin(const std::string& id) {
        for (auto& person : persons_) {
            if (person.id == id) {
                person.pin_hash.clear();
                return true;
            }
        }
        return false;
    }

    /** @brief 驗證 PIN；未設定 PIN 或人員不存在回傳 false（呼叫端先以 HasPin 判斷是否需要驗證） */
    bool VerifyPin(const std::string& id, const std::string& pin) const {
        const auto* person = Find(id);
        if (person == nullptr || person->pin_hash.empty() || !PinFormatValid(pin)) {
            return false;
        }
        const std::string candidate = PinHashFor(id, pin);
        // 常數時間比對，避免逐字元提前返回。
        unsigned int diff = 0;
        for (size_t i = 0; i < candidate.size() && i < person->pin_hash.size(); ++i) {
            diff |= static_cast<unsigned char>(candidate[i]) ^ static_cast<unsigned char>(person->pin_hash[i]);
        }
        return diff == 0 && candidate.size() == person->pin_hash.size();
    }

    /** @brief 固定預設是否為「預設對話」身分（default_id_ == kPersonDefaultId） */
    bool DefaultIsConversation() const {
        return default_id_ == kPersonDefaultId;
    }

    /** @brief 固定預設進對話時是否需要 PIN 驗證（每次詢問模式在選人時驗證；預設對話無 PIN） */
    bool EntryRequiresPin() const {
        if (ask_each_time_ || default_id_.empty() || DefaultIsConversation()) {
            return false;
        }
        return HasPin(default_id_);
    }

    /** @brief 刪除人員；刪到預設時預設改為清單第一位（無人則清空） */
    bool RemovePerson(const std::string& id) {
        for (size_t i = 0; i < persons_.size(); ++i) {
            if (persons_[i].id == id) {
                persons_.erase(persons_.begin() + static_cast<long>(i));
                if (default_id_ == id) {
                    default_id_ = persons_.empty() ? "" : persons_.front().id;
                }
                return true;
            }
        }
        return false;
    }

    /** @brief 設定固定預設：人員 ID 或 kPersonDefaultId（固定預設對話） */
    bool SetDefault(const std::string& id) {
        if (id != kPersonDefaultId && Find(id) == nullptr) {
            return false;
        }
        default_id_ = id;
        return true;
    }

    void SetAskEachTime(bool ask) {
        ask_each_time_ = ask;
    }
    void SetGuestEnabled(bool enabled) {
        guest_enabled_ = enabled;
    }

    /** @brief 進對話是否需要先選人（每次詢問且清單非空） */
    bool NeedsEntryPicker() const {
        return ask_each_time_ && !persons_.empty();
    }

    /**
     * @brief 解析要送給伺服器的 person_id。
     * current 為本次工作階段選擇（人員 ID／guest／空）；無效選擇依序回退
     * 預設人員、"default"。訪客停用時 guest 回退預設。
     */
    std::string ResolveProtocolPersonId(const std::string& current) const {
        if (current == kPersonGuestId) {
            return guest_enabled_ ? std::string(kPersonGuestId) : FallbackId();
        }
        if (current == kPersonDefaultId) {
            return kPersonDefaultId;  // 明確選擇預設對話為有效身分
        }
        if (!current.empty() && Find(current) != nullptr) {
            return current;
        }
        return FallbackId();
    }

    std::string Serialize() const {
        std::string out = "v2\n";
        out += "next=" + std::to_string(next_seq_) + "\n";
        out += "default=" + default_id_ + "\n";
        out += ask_each_time_ ? "ask=1\n" : "ask=0\n";
        out += guest_enabled_ ? "guest=1\n" : "guest=0\n";
        for (const auto& person : persons_) {
            out += person.id + "\t" + std::to_string(person.marker) + "\t" + person.name + "\t" + person.pin_hash +
                   "\n";
        }
        return out;
    }

    /** @brief 解析序列化字串；格式不符回傳 false 並保持現值不變 */
    bool Deserialize(const std::string& text) {
        PersonStoreCore parsed;
        size_t pos = 0;
        bool saw_header = false;
        while (pos < text.size()) {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) {
                end = text.size();
            }
            const std::string line = text.substr(pos, end - pos);
            pos = end + 1;
            if (line.empty()) {
                continue;
            }
            if (!saw_header) {
                if (line != "v1" && line != "v2") {
                    return false;
                }
                saw_header = true;
                continue;
            }
            if (line.rfind("next=", 0) == 0) {
                try {
                    parsed.next_seq_ = std::stoi(line.substr(5));
                } catch (...) {
                    return false;
                }
                if (parsed.next_seq_ < 1) {
                    parsed.next_seq_ = 1;
                }
            } else if (line.rfind("default=", 0) == 0) {
                parsed.default_id_ = line.substr(8);
            } else if (line.rfind("ask=", 0) == 0) {
                parsed.ask_each_time_ = line == "ask=1";
            } else if (line.rfind("guest=", 0) == 0) {
                parsed.guest_enabled_ = line == "guest=1";
            } else {
                const size_t t1 = line.find('\t');
                const size_t t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
                if (t1 == std::string::npos || t2 == std::string::npos) {
                    return false;
                }
                // v2 第四欄位為 PIN 雜湊（可空）；v1 無第四欄位。
                const size_t t3 = line.find('\t', t2 + 1);
                PersonEntry entry;
                entry.id = line.substr(0, t1);
                try {
                    entry.marker = std::stoi(line.substr(t1 + 1, t2 - t1 - 1));
                } catch (...) {
                    return false;
                }
                entry.name = SanitizeName(
                    t3 == std::string::npos ? line.substr(t2 + 1) : line.substr(t2 + 1, t3 - t2 - 1));
                if (t3 != std::string::npos) {
                    entry.pin_hash = SanitizePinHash(line.substr(t3 + 1));
                }
                if (entry.id.empty() || entry.name.empty() || parsed.persons_.size() >= kPersonMaxCount) {
                    return false;
                }
                entry.marker = ClampPersonMarker(entry.marker);
                parsed.persons_.push_back(entry);
            }
        }
        if (!saw_header) {
            return false;
        }
        // 預設指向不存在的人員時回退第一位，避免懸空預設（"default" 為固定預設對話，保留）。
        // 舊資料 default 為空且有人員時同樣補第一位（現行回退語意）。
        if (parsed.default_id_ != kPersonDefaultId &&
            (parsed.default_id_.empty() || parsed.Find(parsed.default_id_) == nullptr)) {
            parsed.default_id_ = parsed.persons_.empty() ? "" : parsed.persons_.front().id;
        }
        // next_seq 必須大於所有既有 pN，避免 ID 重用。
        for (const auto& person : parsed.persons_) {
            if (person.id.size() > 1 && person.id[0] == 'p') {
                try {
                    const int seq = std::stoi(person.id.substr(1));
                    if (seq >= parsed.next_seq_) {
                        parsed.next_seq_ = seq + 1;
                    }
                } catch (...) {
                }
            }
        }
        *this = parsed;
        return true;
    }

    /** @brief 名稱消毒：去頭尾空白、移除控制字元、UTF-8 安全截斷 */
    static std::string SanitizeName(const std::string& raw) {
        std::string out;
        for (char c : raw) {
            if (c == '\t' || c == '\n' || c == '\r') {
                continue;
            }
            out += c;
        }
        const size_t first = out.find_first_not_of(' ');
        if (first == std::string::npos) {
            return "";
        }
        const size_t last = out.find_last_not_of(' ');
        out = out.substr(first, last - first + 1);
        if (out.size() > kPersonNameMaxBytes) {
            size_t cut = kPersonNameMaxBytes;
            while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
                --cut;
            }
            out.resize(cut);
        }
        return out;
    }

private:
    /** @brief PIN 雜湊消毒：僅接受 64 位小寫 hex，否則視為未設定 */
    static std::string SanitizePinHash(const std::string& raw) {
        if (raw.size() != 64) {
            return "";
        }
        for (const char c : raw) {
            const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            if (!ok) {
                return "";
            }
        }
        return raw;
    }

    /** @brief SHA-256（FIPS 180-4）小寫 hex；自包含實作供主機測試共用 */
    static std::string Sha256Hex(const std::string& input) {
        static const unsigned int k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        auto rotr = [](unsigned int x, unsigned int n) { return (x >> n) | (x << (32 - n)); };
        unsigned int h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                             0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::string data = input;
        const unsigned long long bit_len = static_cast<unsigned long long>(input.size()) * 8;
        data += static_cast<char>(0x80);
        while (data.size() % 64 != 56) {
            data += static_cast<char>(0);
        }
        for (int i = 7; i >= 0; --i) {
            data += static_cast<char>((bit_len >> (i * 8)) & 0xff);
        }
        for (size_t block = 0; block < data.size(); block += 64) {
            unsigned int w[64];
            for (int i = 0; i < 16; ++i) {
                const size_t o = block + i * 4;
                w[i] = (static_cast<unsigned int>(static_cast<unsigned char>(data[o])) << 24) |
                       (static_cast<unsigned int>(static_cast<unsigned char>(data[o + 1])) << 16) |
                       (static_cast<unsigned int>(static_cast<unsigned char>(data[o + 2])) << 8) |
                       static_cast<unsigned int>(static_cast<unsigned char>(data[o + 3]));
            }
            for (int i = 16; i < 64; ++i) {
                const unsigned int s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                const unsigned int s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            unsigned int a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
            for (int i = 0; i < 64; ++i) {
                const unsigned int s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                const unsigned int ch = (e & f) ^ (~e & g);
                const unsigned int t1 = hh + s1 + ch + k[i] + w[i];
                const unsigned int s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                const unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
                const unsigned int t2 = s0 + maj;
                hh = g;
                g = f;
                f = e;
                e = d + t1;
                d = c;
                c = b;
                b = a;
                a = t1 + t2;
            }
            h[0] += a;
            h[1] += b;
            h[2] += c;
            h[3] += d;
            h[4] += e;
            h[5] += f;
            h[6] += g;
            h[7] += hh;
        }
        static const char* hex = "0123456789abcdef";
        std::string out;
        out.reserve(64);
        for (int i = 0; i < 8; ++i) {
            for (int s = 28; s >= 0; s -= 4) {
                out += hex[(h[i] >> s) & 0xf];
            }
        }
        return out;
    }

    std::string FallbackId() const {
        if (DefaultIsConversation()) {
            return kPersonDefaultId;  // 固定預設對話模式
        }
        if (!default_id_.empty() && Find(default_id_) != nullptr) {
            return default_id_;  // 固定人員模式
        }
        return kPersonDefaultId;  // 無人員或預設懸空
    }

    std::vector<PersonEntry> persons_;
    std::string default_id_;
    bool ask_each_time_ = false;
    bool guest_enabled_ = true;
    int next_seq_ = 1;
};
