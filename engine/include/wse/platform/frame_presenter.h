// Platform seam: hands finished frames from the render thread to a presenter thread.
//
// Port infrastructure, not a reconstruction: mirrors no retail v1.1.5.6 layout and carries no
// PE/PDB citations. Standard library only.
//
// Used by the Vulkan device's CPU-copy presentation (custom drivers such as PanVK, which have no
// swapchain): copying a finished frame into the Android window (`ANativeWindow_lock`, a 10 MB
// copy, `unlockAndPost`) took the game thread ~22 ms per frame on the user's phone (2026-11-29,
// 26.8 FPS with 14.8 ms of game work and 11.3 ms of GPU work). With this, the presenter thread
// does that copy while the game thread goes on with the next frame.
//
// Buffers are indexes into the caller's own storage. Each is in one state:
//   free        the render thread may record a readback into it (`acquire`);
//   gpu         a submitted frame is being written into it (`submitted`);
//   ready       its frame has finished on the GPU and waits to be shown (`completed`);
//   presenting  the presenter thread is reading it (`take` .. `done`).
// Only the newest finished frame is worth showing ("mailbox"): an older ready frame is dropped
// when a newer one finishes, and `acquire` takes back a ready frame nobody has started to show
// when no buffer is free. With 2 frames in flight, 3 buffers never run out: at most one is
// written by the GPU while the next frame records, one is shown, and one waits.

#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace wse::platform {

class FrameMailbox {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);
    enum class State : std::uint8_t { free, gpu, ready, presenting };
    struct Job {
        std::size_t index = npos;
        std::uint64_t frame = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        void* target = nullptr;   // where to show it (the window), fixed when it was submitted
        std::uint64_t epoch = 0;  // the caller's geometry generation when it was submitted
    };
    struct Counters {
        std::uint64_t submitted = 0;
        std::uint64_t shown = 0;    // `done(.., true)`
        std::uint64_t failed = 0;   // `done(.., false)`
        std::uint64_t dropped = 0;  // finished but replaced by a newer frame, or forgotten
    };

    explicit FrameMailbox(std::size_t buffers) : slots_(buffers) {}

    [[nodiscard]] std::size_t size() const noexcept { return slots_.size(); }

    // --- render thread --------------------------------------------------------------------------
    // A buffer to read the next frame into: a free one, else the finished frame that waits to be
    // shown (dropped), else `npos` (every buffer is written by the GPU or being shown).
    [[nodiscard]] std::size_t acquire() {
        const std::lock_guard<std::mutex> lock(m_);
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].state == State::free) return i;
        }
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            if (slots_[i].state == State::ready) {
                slots_[i].state = State::free;
                ++counters_.dropped;
                return i;
            }
        }
        return npos;
    }
    // The frame read into `i` was submitted; it becomes showable once `completed(frame)`.
    void submitted(std::size_t i, std::uint64_t frame, std::uint32_t width, std::uint32_t height, void* target,
                   std::uint64_t epoch) {
        const std::lock_guard<std::mutex> lock(m_);
        if (i >= slots_.size()) return;
        Slot& s = slots_[i];
        s.state = State::gpu;
        s.job = Job{i, frame, width, height, target, epoch};
        ++counters_.submitted;
    }
    // Every frame up to `frame` has finished on the GPU: the newest becomes the one to show.
    void completed(std::uint64_t frame) {
        bool wake = false;
        {
            const std::lock_guard<std::mutex> lock(m_);
            std::size_t newest = npos;
            for (std::size_t i = 0; i < slots_.size(); ++i) {
                const Slot& s = slots_[i];
                if ((s.state == State::gpu && s.job.frame <= frame) || s.state == State::ready) {
                    if (newest == npos || s.job.frame > slots_[newest].job.frame) newest = i;
                }
            }
            if (newest == npos) return;
            for (std::size_t i = 0; i < slots_.size(); ++i) {
                Slot& s = slots_[i];
                if (i == newest) continue;
                if ((s.state == State::gpu && s.job.frame <= frame) || s.state == State::ready) {
                    s.state = State::free;
                    ++counters_.dropped;
                }
            }
            if (slots_[newest].state != State::ready) {
                slots_[newest].state = State::ready;
                wake = true;
            }
        }
        if (wake) cv_ready_.notify_one();
    }
    // Waits until no buffer is being shown, then forgets the frame waiting to be shown; with
    // `forget_in_flight`, also the frames the GPU is writing (only after the GPU is idle). Call
    // before buffers are destroyed or the window changes, from the thread that submits.
    void quiesce(bool forget_in_flight) {
        std::unique_lock<std::mutex> lock(m_);
        cv_idle_.wait(lock, [this] { return !any_locked(State::presenting); });
        for (Slot& s : slots_) {
            if (s.state == State::ready || (forget_in_flight && s.state == State::gpu)) {
                s.state = State::free;
                ++counters_.dropped;
            }
        }
    }
    [[nodiscard]] State state(std::size_t i) const {
        const std::lock_guard<std::mutex> lock(m_);
        return i < slots_.size() ? slots_[i].state : State::free;
    }
    [[nodiscard]] Counters counters() const {
        const std::lock_guard<std::mutex> lock(m_);
        return counters_;
    }

    // --- presenter thread -----------------------------------------------------------------------
    // Waits for a frame to show; false once `stop()` was called.
    [[nodiscard]] bool take(Job& out) {
        std::unique_lock<std::mutex> lock(m_);
        cv_ready_.wait(lock, [this] { return stopping_ || any_locked(State::ready); });
        if (stopping_) return false;
        for (Slot& s : slots_) {
            if (s.state == State::ready) {
                s.state = State::presenting;
                out = s.job;
                return true;
            }
        }
        return false;  // unreachable: a ready slot exists under the lock
    }
    // `take` without waiting, for a caller that shows frames on the render thread itself.
    [[nodiscard]] bool try_take(Job& out) {
        const std::lock_guard<std::mutex> lock(m_);
        if (stopping_) return false;
        for (Slot& s : slots_) {
            if (s.state == State::ready) {
                s.state = State::presenting;
                out = s.job;
                return true;
            }
        }
        return false;
    }
    void done(std::size_t i, bool shown) {
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (i < slots_.size() && slots_[i].state == State::presenting) slots_[i].state = State::free;
            ++(shown ? counters_.shown : counters_.failed);
        }
        cv_idle_.notify_all();
    }
    void stop() {
        {
            const std::lock_guard<std::mutex> lock(m_);
            stopping_ = true;
        }
        cv_ready_.notify_all();
    }

private:
    struct Slot {
        State state = State::free;
        Job job{};
    };
    [[nodiscard]] bool any_locked(State st) const {
        for (const Slot& s : slots_) {
            if (s.state == st) return true;
        }
        return false;
    }

    mutable std::mutex m_;
    std::condition_variable cv_ready_;
    std::condition_variable cv_idle_;
    std::vector<Slot> slots_;
    Counters counters_{};
    bool stopping_ = false;
};

// A thread that shows each frame the mailbox hands it with `show` (which returns whether the
// frame reached the screen). `show` runs without the mailbox lock and must not take any lock
// the render thread holds while it calls `quiesce`.
class FramePresenter {
public:
    using ShowFn = std::function<bool(const FrameMailbox::Job&)>;

    FramePresenter(std::size_t buffers, ShowFn show) : box_(buffers), show_(std::move(show)) {
        thread_ = std::thread([this] { run(); });
    }
    ~FramePresenter() {
        box_.stop();
        if (thread_.joinable()) thread_.join();
    }
    FramePresenter(const FramePresenter&) = delete;
    FramePresenter& operator=(const FramePresenter&) = delete;

    [[nodiscard]] FrameMailbox& mailbox() noexcept { return box_; }

private:
    void run() {
        FrameMailbox::Job job;
        while (box_.take(job)) {
            bool shown = false;
            try {
                shown = show_ && show_(job);
            } catch (...) {
                shown = false;
            }
            box_.done(job.index, shown);
        }
    }

    FrameMailbox box_;
    ShowFn show_;
    std::thread thread_;
};

}  // namespace wse::platform
