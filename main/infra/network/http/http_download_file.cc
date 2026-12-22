// xtensa-g++：本文件在 -Os 下曾 ICE
#pragma GCC optimize("O1")

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <mbedtls/build_info.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <psa/crypto.h>
#include <unistd.h>
#include "http_download_file.h"
#include "http_range.h"
#include "assets/lang_screen.h"
#include "assets/lang_config.h"
#include "boards/common/board/board.h"
#include "infra/network/http/api_http.h"

static void (*s_activity_begin)() = nullptr;
static void (*s_activity_end)() = nullptr;

static constexpr const char* TAG = "HttpDlFile";
static constexpr int kHttpTimeoutMs = 30000;
// 大块读写少 syscall；数据在 PSRAM（栈仍须内 DRAM，写 SD 关 cache）
static constexpr size_t kIoBytes = 32 * 1024;
static constexpr size_t kIoFallback = 2048;

static bool Sha256EqualIgnoreCase(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) {
        return false;
    }
    for (size_t i = 0; i < 64; i++) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca == 0 || cb == 0) {
            return ca == cb;
        }
        if (std::tolower(ca) != std::tolower(cb)) {
            return false;
        }
    }
    return true;
}

static void ReportProgress(HttpDownloadProgressFn on_progress, void* progress_user, uint64_t total,
                           uint64_t total_expected, int& last_percent) {
    if (on_progress == nullptr || total_expected == 0) {
        return;
    }
    int percent = static_cast<int>((total * 100ULL) / total_expected);
    if (percent > 99) {
        percent = 99;
    }
    if (percent != last_percent) {
        last_percent = percent;
        on_progress(percent, progress_user);
    }
}

void HttpDownloadConfigureActivity(void (*begin)(), void (*end)()) {
    if ((begin == nullptr) != (end == nullptr)) {
        ESP_LOGE("HttpDownload", "operation=configure result=invalid_activity_callbacks");
        return;
    }
    s_activity_begin = begin;
    s_activity_end = end;
}

bool DownloadHttpToFile(const char* url, const char* tmp_path, const char* expected_sha256, uint64_t expected_total,
                        HttpDownloadProgressFn on_progress, void* progress_user, std::string& err_out,
                        DownloadGate* gate, StorageError* storage_error, HttpDownloadIdentity identity,
                        bool resume) {
    StorageError local_error;
    if (!storage_error) {
        storage_error = &local_error;
    }
    *storage_error = {};
    struct StorageReporter {
        StorageError* error;
        ~StorageReporter() { LogStorageError("HttpDisk", *error); }
    } reporter{storage_error};
    err_out.clear();
    if (url == nullptr || url[0] == '\0' || tmp_path == nullptr || tmp_path[0] == '\0') {
        err_out = LangString_BOOK_BAD_ARG;
        return false;
    }

    struct ActivityHold {
        void (*end)();

        ActivityHold() : end(s_activity_end) {
            if (s_activity_begin) {
                s_activity_begin();
            }
        }

        ~ActivityHold() {
            if (end) {
                end();
            }
        }
    } activity_hold;

    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        err_out = LangString_BOOK_NO_NETWORK;
        return false;
    }

    const bool check_hash = expected_sha256 != nullptr && expected_sha256[0] != '\0';
    // Resume only with a known total; the caller versions tmp_path by
    // content hash so a partial can never splice onto a different file.
    uint64_t offset = 0;
    if (resume && expected_total > 0) {
        struct stat st {};
        if (stat(tmp_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
            offset = static_cast<uint64_t>(st.st_size);
            if (offset > expected_total) {
                unlink(tmp_path);
                offset = 0;
            }
        }
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        auto http = network->CreateHttp(0);
        if (http == nullptr) {
            err_out = LangString_BOOK_CONN_FAIL;
            return false;
        }
        DownloadGate::Binding binding(gate, http.get());
        Http* http_raw = http.get();
        if (!binding) {
            err_out = LangString_BOOK_CANCELLED;
            return false;
        }
        http_raw->SetTimeout(kHttpTimeoutMs);
        if (identity == HttpDownloadIdentity::Device) {
            ApiApplyCommonHeaders(http_raw);
            // 自架伺服器（Drive 代理等）以 Device-Id＋Client-Id 雙標頭驗證裝置身分；
            // Client-Id 為硬體亂數 UUID，不得記錄其內容。Anonymous（外部資源）兩者皆不送。
            http_raw->SetHeader("Client-Id", Board::GetInstance().GetUuid());
        }
        if (offset > 0) {
            http_raw->SetHeader("Range", "bytes=" + std::to_string(offset) + "-");
        }
        if (!http_raw->Open("GET", url)) {
            if (gate != nullptr) {
                gate->CloseHttp();
            }
            err_out = gate != nullptr && gate->IsCancelled() ? LangString_BOOK_CANCELLED
                                                             : LangString_BOOK_DOWNLOAD_FAIL;
            return false;
        }
        const int status = http_raw->GetStatusCode();
        const size_t content_length = http_raw->GetBodyLength();
        auto close_http = [&]() {
            if (gate != nullptr) {
                gate->CloseHttp();
            } else {
                http_raw->Close();
            }
        };

        bool append = false;
        if (status == 416 && offset > 0) {
            close_http();
            if (offset == expected_total) {
                // Partial already holds the whole file; verify below by
                // falling through with a zero-length body is complex, so
                // verify hash/size locally here.
                if (!check_hash) {
                    if (on_progress != nullptr) on_progress(100, progress_user);
                    return true;
                }
                FILE* in = fopen(tmp_path, "rb");
                if (in == nullptr) {
                    err_out = LangString_BOOK_READ_FAIL;
                    return false;
                }
                psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
                bool hash_ok = psa_hash_setup(&hash_op, PSA_ALG_SHA_256) == PSA_SUCCESS;
                // 傳輸任務堆疊僅 8KB：全檔雜湊用小緩衝，避免堆疊溢出。
                uint8_t chunk[1024];
                size_t n = 0;
                bool cancelled = false;
                while (hash_ok && (n = fread(chunk, 1, sizeof(chunk), in)) > 0) {
                    hash_ok = psa_hash_update(&hash_op, chunk, n) == PSA_SUCCESS;
                    if (gate != nullptr && gate->IsCancelled()) {
                        cancelled = true;
                        break;
                    }
                }
                fclose(in);
                if (cancelled) {
                    psa_hash_abort(&hash_op);
                    err_out = LangString_BOOK_CANCELLED;
                    return false;  // keep partial for a later resume
                }
                unsigned char hash[32];
                size_t hash_len = 0;
                char hex[65] = {};
                if (hash_ok && psa_hash_finish(&hash_op, hash, sizeof(hash), &hash_len) == PSA_SUCCESS &&
                    hash_len == sizeof(hash)) {
                    for (int i = 0; i < 32; i++) {
                        std::snprintf(hex + i * 2, sizeof(hex) - i * 2, "%02x", hash[i]);
                    }
                    if (Sha256EqualIgnoreCase(hex, expected_sha256)) {
                        if (on_progress != nullptr) on_progress(100, progress_user);
                        return true;
                    }
                } else {
                    psa_hash_abort(&hash_op);
                }
                unlink(tmp_path);
                err_out = LangString_BOOK_CHECKSUM_FAIL;
                return false;
            }
            // Server file shrank below our partial: restart from scratch.
            unlink(tmp_path);
            offset = 0;
            continue;
        }
        if (status == 206 && offset > 0) {
            const auto range = http_range::ParseContentRange(http_raw->GetResponseHeader("Content-Range"));
            const bool range_ok = range.valid && !range.unsatisfiable && range.start == offset &&
                                  (range.total == 0 || expected_total == 0 || range.total == expected_total);
            const bool length_ok = content_length == 0 || expected_total == 0 ||
                                   offset + content_length == expected_total;
            if (!range_ok && !(range.valid == false && length_ok && content_length > 0)) {
                close_http();
                ESP_LOGW(TAG, "resume range mismatch offset=%llu; restarting",
                         static_cast<unsigned long long>(offset));
                unlink(tmp_path);
                offset = 0;
                continue;
            }
            append = true;
        } else if (status >= 200 && status < 300) {
            // 200 (Range ignored) or fresh download: truncate and rewrite.
            offset = 0;
            append = false;
        } else {
            close_http();
            err_out = LangString_BOOK_DOWNLOAD_FAIL;
            return false;  // keep partial for a later resume
        }

        psa_hash_operation_t hash_op = PSA_HASH_OPERATION_INIT;
        if (check_hash && psa_hash_setup(&hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
            close_http();
            if (!resume) unlink(tmp_path);
            err_out = LangString_BOOK_OUT_OF_MEMORY;
            return false;
        }

        std::unique_ptr<uint8_t, decltype(&heap_caps_free)> heap_buf(
            static_cast<uint8_t*>(heap_caps_malloc(kIoBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
        size_t buf_cap = kIoBytes;
        if (heap_buf == nullptr) {
            heap_buf.reset(
                static_cast<uint8_t*>(heap_caps_malloc(kIoFallback, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            buf_cap = kIoFallback;
        }
        if (heap_buf == nullptr) {
            close_http();
            if (!resume) unlink(tmp_path);
            psa_hash_abort(&hash_op);
            err_out = LangString_BOOK_OUT_OF_MEMORY;
            return false;
        }
        uint8_t* buf = heap_buf.get();

        // Feed the existing prefix into the hash so the final digest
        // covers the whole file. Read and close it before opening the
        // append handle: never hold the same tmp file open twice.
        if (append && check_hash && offset > 0) {
            FILE* in = fopen(tmp_path, "rb");
            bool prefix_ok = in != nullptr;
            bool cancelled = false;
            uint64_t remain = offset;
            while (prefix_ok && remain > 0) {
                const size_t want = remain < buf_cap ? static_cast<size_t>(remain) : buf_cap;
                const size_t got = fread(buf, 1, want, in);
                if (got == 0 || psa_hash_update(&hash_op, buf, got) != PSA_SUCCESS) {
                    prefix_ok = false;
                    break;
                }
                remain -= got;
                if (gate != nullptr && gate->IsCancelled()) {
                    cancelled = true;
                    break;
                }
            }
            if (in != nullptr) fclose(in);
            if (cancelled) {
                close_http();
                psa_hash_abort(&hash_op);
                err_out = LangString_BOOK_CANCELLED;
                return false;  // keep partial for a later resume
            }
            if (!prefix_ok) {
                close_http();
                psa_hash_abort(&hash_op);
                unlink(tmp_path);
                err_out = LangString_BOOK_READ_FAIL;
                return false;
            }
        }

        FILE* f = fopen(tmp_path, append ? "ab" : "wb");
        if (f == nullptr) {
            CaptureStorageError(storage_error, StorageStage::Open, errno);
            close_http();
            psa_hash_abort(&hash_op);
            err_out = LangString_BOOK_WRITE_FAIL;
            return false;
        }

        uint64_t total = offset;
        uint64_t total_expected = expected_total;
        if (content_length > 0) {
            total_expected = offset + content_length;
        }
        size_t buffered = 0;
        int last_percent = -1;
        bool ok = true;
        const auto write_buffer = [&]() {
            if (buffered == 0) {
                return true;
            }
            const size_t written = fwrite(buf, 1, buffered, f);
            if (written != buffered) {
                CaptureStorageError(storage_error, StorageStage::Write, errno);
                err_out = LangString_BOOK_WRITE_FAIL;
                return false;
            }
            if (check_hash && psa_hash_update(&hash_op, buf, buffered) != PSA_SUCCESS) {
                err_out = LangString_BOOK_CHECKSUM_FAIL;
                return false;
            }
            buffered = 0;
            return true;
        };
        ReportProgress(on_progress, progress_user, total, total_expected, last_percent);

        while (ok) {
            if (gate != nullptr && gate->IsCancelled()) {
                ok = false;
                err_out = LangString_BOOK_CANCELLED;
                break;
            }
            const int n = http_raw->Read(reinterpret_cast<char*>(buf + buffered), buf_cap - buffered);
            if (n < 0) {
                const uint64_t known_total = content_length > 0 ? offset + content_length : expected_total;
                if ((gate == nullptr || !gate->IsCancelled()) && known_total > 0 && total == known_total) {
                    ESP_LOGW(TAG, "read error after complete body total=%llu; treating as EOF",
                             static_cast<unsigned long long>(total));
                    ok = write_buffer();
                    break;
                }
                ok = false;
                err_out = (gate != nullptr && gate->IsCancelled()) ? LangString_BOOK_CANCELLED
                                                                   : LangString_BOOK_READ_FAIL;
                break;
            }
            if (n == 0) {
                ok = write_buffer();
                break;
            }
            const size_t got = static_cast<size_t>(n);
            total += got;
            buffered += got;
            if (buffered == buf_cap && !write_buffer()) {
                ok = false;
                break;
            }
            ReportProgress(on_progress, progress_user, total, total_expected, last_percent);
        }
        if (!ok && buffered > 0) {
            // Persist what arrived so resume continues from the true size.
            write_buffer();
        }
        close_http();
        if (ok && fflush(f) != 0) {
            CaptureStorageError(storage_error, StorageStage::Flush, errno);
            ok = false;
            err_out = LangString_BOOK_WRITE_FAIL;
        }
        if (fclose(f) != 0) {
            CaptureStorageError(storage_error, StorageStage::Close, errno);
            ok = false;
            if (err_out.empty()) {
                err_out = LangString_BOOK_WRITE_FAIL;
            }
        }

        unsigned char hash[32];
        char hex[65] = {};
        if (ok && check_hash) {
            size_t hash_len = 0;
            const auto hash_result = psa_hash_finish(&hash_op, hash, sizeof(hash), &hash_len);
            if (hash_result != PSA_SUCCESS || hash_len != sizeof(hash)) {
                ok = false;
                err_out = LangString_BOOK_CHECKSUM_FAIL;
            } else {
                for (int i = 0; i < 32; i++) {
                    std::snprintf(hex + i * 2, sizeof(hex) - i * 2, "%02x", hash[i]);
                }
            }
        } else if (check_hash) {
            psa_hash_abort(&hash_op);
        }

        if (!ok) {
            if (!resume) {
                unlink(tmp_path);
            }
            return false;
        }
        if (expected_total > 0 && total != expected_total) {
            ESP_LOGW(TAG, "push fileSize mismatch actual=%llu expected=%llu content_length=%llu",
                     static_cast<unsigned long long>(total), static_cast<unsigned long long>(expected_total),
                     static_cast<unsigned long long>(content_length));
            if (resume) {
                if (total > expected_total) {
                    unlink(tmp_path);
                }
                err_out = LangString_BOOK_READ_FAIL;
                return false;
            }
        }
        if (content_length > 0 && total != offset + content_length) {
            if (!resume) {
                unlink(tmp_path);
            }
            err_out = LangString_BOOK_READ_FAIL;
            return false;
        }
        if (total == 0) {
            unlink(tmp_path);
            err_out = LangString_BOOK_EMPTY_FILE;
            return false;
        }
        const bool hash_matches = !check_hash || Sha256EqualIgnoreCase(hex, expected_sha256);
        if (!hash_matches) {
            if (resume) {
                // Versioned tmp + authoritative sha: mismatch means the
                // bytes are wrong; drop them so the next try is clean.
                unlink(tmp_path);
                err_out = LangString_BOOK_CHECKSUM_FAIL;
                return false;
            }
            ESP_LOGW(TAG, "operation=download stage=sha256 result=mismatch action=keep_file_metadata_only");
        }
        ESP_LOGI(TAG, "downloaded %llu bytes integrity=%s resumed_from=%llu (psram io %u)",
                 static_cast<unsigned long long>(total), check_hash && hash_matches ? "sha256" : "length",
                 static_cast<unsigned long long>(offset), static_cast<unsigned>(buf_cap));
        if (on_progress != nullptr) {
            on_progress(100, progress_user);
        }
        return true;
    }
    err_out = LangString_BOOK_DOWNLOAD_FAIL;
    return false;
}
