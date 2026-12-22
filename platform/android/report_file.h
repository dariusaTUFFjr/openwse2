// The run report (`report.txt`), kept small: a long play session writes about 3.5 MB an hour. Past
// `kMaxBytes` the middle is dropped; the start (phone, settings, start-up) and the newest lines stay.

#pragma once

#include <cstddef>
#include <cstdio>
#include <mutex>
#include <string>

#include <unistd.h>

namespace wse::platform {

class ReportFile {
public:
    static constexpr long kMaxBytes = 4L * 1024L * 1024L;
    static constexpr long kKeepHead = 512L * 1024L;
    static constexpr long kKeepTail = 1536L * 1024L;

    // Starts a new report with what was written before it (the launcher's lines about the phone).
    void open(const std::string& path) {
        const std::lock_guard<std::mutex> lock(m_);
        if (file_ != nullptr) std::fclose(file_);
        path_ = path;
        // Append mode: the launcher adds its own lines, also while the game process still writes.
        (void)::unlink(path.c_str());
        file_ = std::fopen(path.c_str(), "a");
        if (file_ == nullptr) return;
        std::fputs(pending_.c_str(), file_);
        std::fflush(file_);
        pending_.clear();
    }

    void write(const std::string& text) {
        const std::lock_guard<std::mutex> lock(m_);
        if (file_ != nullptr) {
            std::fputs(text.c_str(), file_);
            std::fflush(file_);
        } else if (pending_.size() + text.size() <= 65536U) {
            pending_ += text;
        }
    }

    // Drops the middle of a report past `max_bytes`. The copying is done without the lock, so a game
    // thread that writes a line never waits for it; one thread at a time may call this. Whatever
    // fails, the old report stays.
    void trim(long max_bytes = kMaxBytes, long keep_head = kKeepHead, long keep_tail = kKeepTail) {
        std::string path;
        long size = 0;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (file_ == nullptr) return;
            size = end_of(file_);
            path = path_;
        }
        if (size <= max_bytes || size <= keep_head + keep_tail) return;
        std::FILE* in = std::fopen(path.c_str(), "r");
        if (in == nullptr) return;
        const std::string temp = path + ".tmp";
        (void)::unlink(temp.c_str());
        std::FILE* cut = std::fopen(temp.c_str(), "a");
        bool ok = cut != nullptr;
        if (ok) {
            const std::string head = read(in, 0, keep_head);
            const std::string tail = read(in, size - keep_tail, keep_tail);
            const std::size_t head_end = head.rfind('\n');
            const std::size_t tail_start = tail.find('\n');
            ok = head_end != std::string::npos && tail_start != std::string::npos;
            if (ok) {
                put(cut, head.substr(0, head_end + 1U));
                put(cut, "... older lines removed to keep this report small ...\n");
                put(cut, tail.substr(tail_start + 1U));
                ok = std::fflush(cut) == 0 && std::ferror(cut) == 0;
            }
        }
        if (ok) {
            const std::lock_guard<std::mutex> lock(m_);
            // The lines written meanwhile.
            put(cut, read(in, size, end_of(file_) - size));
            ok = path_ == path && std::fflush(cut) == 0 && std::ferror(cut) == 0 &&
                 std::rename(temp.c_str(), path.c_str()) == 0;
            if (ok) {
                std::fclose(file_);
                file_ = cut;
            }
        }
        std::fclose(in);
        if (!ok) {
            if (cut != nullptr) std::fclose(cut);
            (void)::unlink(temp.c_str());
        }
    }

private:
    static long end_of(std::FILE* f) { return std::fseek(f, 0, SEEK_END) == 0 ? std::ftell(f) : 0; }
    static std::string read(std::FILE* f, long at, long count) {
        std::string text(count > 0 ? static_cast<std::size_t>(count) : 0U, '\0');
        if (std::fseek(f, at, SEEK_SET) != 0) return {};
        text.resize(std::fread(text.data(), 1U, text.size(), f));
        return text;
    }
    static void put(std::FILE* f, const std::string& text) { (void)std::fwrite(text.data(), 1U, text.size(), f); }

    std::mutex m_;
    std::FILE* file_ = nullptr;
    std::string path_;
    std::string pending_;
};

}  // namespace wse::platform
