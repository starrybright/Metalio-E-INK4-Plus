#pragma once

#include <cstddef>
#include <string>
#include <vector>

/**
 * @brief 對話人員清單的純邏輯核心（主機測試直接涵蓋本檔）。
 *
 * 序列化格式（NVS 以單一字串保存）：
 *   v1
 *   next=3
 *   default=p1
 *   ask=0
 *   guest=1
 *   p1\t0\tAbel
 *   p2\t1\t媽媽
 * person_id 為韌體產生的穩定 ID（p+序號，序號不重用），不含姓名。
 */
struct PersonEntry {
    std::string id;    // 穩定 ID，如 p1；訪客與預設不入清單
    std::string name;  // 顯示名稱（UTF-8，已消毒）
    int color = 0;     // 標記色索引 0..kPersonColorCount-1（灰階色階由 UI 對應）
};

constexpr int kPersonColorCount = 6;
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
        entry.color = static_cast<int>(persons_.size()) % kPersonColorCount;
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

    bool CycleColor(const std::string& id) {
        for (auto& person : persons_) {
            if (person.id == id) {
                person.color = (person.color + 1) % kPersonColorCount;
                return true;
            }
        }
        return false;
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

    bool SetDefault(const std::string& id) {
        if (Find(id) == nullptr) {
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
        if (!current.empty() && Find(current) != nullptr) {
            return current;
        }
        return FallbackId();
    }

    std::string Serialize() const {
        std::string out = "v1\n";
        out += "next=" + std::to_string(next_seq_) + "\n";
        out += "default=" + default_id_ + "\n";
        out += ask_each_time_ ? "ask=1\n" : "ask=0\n";
        out += guest_enabled_ ? "guest=1\n" : "guest=0\n";
        for (const auto& person : persons_) {
            out += person.id + "\t" + std::to_string(person.color) + "\t" + person.name + "\n";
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
                if (line != "v1") {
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
                PersonEntry entry;
                entry.id = line.substr(0, t1);
                try {
                    entry.color = std::stoi(line.substr(t1 + 1, t2 - t1 - 1));
                } catch (...) {
                    return false;
                }
                entry.name = SanitizeName(line.substr(t2 + 1));
                if (entry.id.empty() || entry.name.empty() || parsed.persons_.size() >= kPersonMaxCount) {
                    return false;
                }
                entry.color = ((entry.color % kPersonColorCount) + kPersonColorCount) % kPersonColorCount;
                parsed.persons_.push_back(entry);
            }
        }
        if (!saw_header) {
            return false;
        }
        // 預設指向不存在的人員時回退第一位，避免懸空預設。
        if (!parsed.default_id_.empty() && parsed.Find(parsed.default_id_) == nullptr) {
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
    std::string FallbackId() const {
        if (!default_id_.empty() && Find(default_id_) != nullptr) {
            return default_id_;
        }
        return kPersonDefaultId;
    }

    std::vector<PersonEntry> persons_;
    std::string default_id_;
    bool ask_each_time_ = false;
    bool guest_enabled_ = true;
    int next_seq_ = 1;
};
