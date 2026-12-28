// Phase 5 R4 startup run and R5a live Vulkan run on the phone (`docs/RECOMP_PLAN.md` "R4 design",
// "R5 — Graphics"): JNI entries on `R4Native` called inside the isolated `:recomp` process
// (`R4StartupService` for headless R4, `RecompGameActivity` for live R5a Vulkan presentation).
//
// Compiled into libwse_r0.so (with the translator and `wse_vulkan`) only when WSE_ENABLE_LLVM is ON.

#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <dirent.h>
#include <dlfcn.h>
#include <malloc.h>
#include <jni.h>
#include <sys/auxv.h>
#include <sys/resource.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../../engine/src/recomp/code_loader.h"
#include "../../engine/src/recomp/r4_startup.h"
#include "../../engine/src/recomp/recomp_llvm.h"
#include "aaudio_device.h"
#include "d3d9_vulkan.h"
#include "smaps_summary.h"
#include "driver_loader.h"
#include "perf_hint.h"
#include "report_file.h"
#include "saf_jni_util.h"
#include "wse/recomp/cpu_topology.h"
#include "wse/recomp/game_native_opt.h"
#include "wse/recomp/wait_stats.h"
#include "wse/asset/audio_codecs.h"
#include "wse/platform/caching_vfs.h"
#include "wse/platform/mod_controls_detector.h"
#include "wse/platform/performance.h"
#include "wse/platform/ui_game_shell.h"
#include "wse/platform/rhi.h"
#include "wse/platform/saf_vfs.h"
#include "wse/platform/vfs.h"
#include "wse/recomp/host_stack.h"
#include "wse/recomp/input_hub.h"
#include "wse/recomp/pdb_reader.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/screen.h"
#include "wse/recomp/script_fast_path.h"
#include "wse/recomp/shim_d3d9.h"
#include "wse/recomp/shim_fmod_steam.h"
#include "wse/recomp/shim_files.h"
#include "wse/recomp/shim_memory.h"
#include "wse/recomp/shim_system.h"
#include "wse/recomp/shim_user32.h"

namespace {

// AArch64 Linux AT_HWCAP bits (asm/hwcap.h): LSE atomics and RCpc (LDAPR).
constexpr unsigned long kHwcapAtomics = 1UL << 8;
constexpr unsigned long kHwcapLrcpc = 1UL << 15;
// Frame at which Native reaches Warband's main menu (measured in R5a step 3).
constexpr std::uint64_t kMenuStartFrame = 1250U;

using wse::platform::android_jni::clear_if_exception;
using wse::platform::android_jni::jstring_to_utf8;
using wse::platform::android_jni::parse_child_record;
using wse::platform::android_jni::utf8_to_jstring;

constexpr const char* kTag = "WSE2-R4";

// This thread's JNI environment, attaching the thread when needed. A thread attached here detaches
// as it ends: Android stops the app when a thread exits still attached.
JNIEnv* thread_env(JavaVM* vm) {
    void* raw = nullptr;
    if (vm->GetEnv(&raw, JNI_VERSION_1_6) == JNI_OK && raw != nullptr) return static_cast<JNIEnv*>(raw);
    JNIEnv* env = nullptr;
    if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
    struct Detach {
        JavaVM* vm = nullptr;
        ~Detach() {
            if (vm != nullptr) vm->DetachCurrentThread();
        }
    };
    static thread_local Detach detach;
    detach.vm = vm;
    return env;
}

// The install folder through `WseSafBridge`'s instance methods, from any thread: each call gets
// the calling thread's JNIEnv, attaching it to the JVM the first time (guest threads are host
// threads; the run ends the process, so none is detached). Read-only: the run never writes the
// install (writes go to the writable layer). Callers serialize (`LockedVfs`).
class ThreadJniSafBackend final : public wse::platform::SafTreeBackend {
public:
    ThreadJniSafBackend(JavaVM* vm, JNIEnv* env, jobject bridge) : vm_(vm) {
        bridge_ = env->NewGlobalRef(bridge);
        jclass cls = env->GetObjectClass(bridge);
        mid_root_ = env->GetMethodID(cls, "rootDocumentId", "()Ljava/lang/String;");
        mid_list_ = env->GetMethodID(cls, "listChildren", "(Ljava/lang/String;)[Ljava/lang/String;");
        mid_read_ = env->GetMethodID(cls, "readDocument", "(Ljava/lang/String;)[B");
        if (clear_if_exception(env)) mid_root_ = mid_list_ = mid_read_ = nullptr;
        mid_open_fd_ = env->GetMethodID(cls, "openDocumentFd", "(Ljava/lang/String;)I");
        if (clear_if_exception(env)) mid_open_fd_ = nullptr;  // older bridge: read through Java
        env->DeleteLocalRef(cls);
    }
    ThreadJniSafBackend(const ThreadJniSafBackend&) = delete;
    ThreadJniSafBackend& operator=(const ThreadJniSafBackend&) = delete;
    ~ThreadJniSafBackend() override {
        if (vm_ != nullptr && bridge_ != nullptr) {
            JNIEnv* env = this_env();
            if (env != nullptr) {
                env->DeleteGlobalRef(bridge_);
            }
            bridge_ = nullptr;
        }
    }
    [[nodiscard]] bool valid() const noexcept {
        return bridge_ != nullptr && mid_root_ != nullptr && mid_list_ != nullptr && mid_read_ != nullptr;
    }

    [[nodiscard]] std::string root_document_id() const override {
        JNIEnv* env = this_env();
        if (env == nullptr || !valid()) return {};
        auto jroot = static_cast<jstring>(env->CallObjectMethod(bridge_, mid_root_));
        if (clear_if_exception(env) || jroot == nullptr) return {};
        std::string out = jstring_to_utf8(env, jroot);
        env->DeleteLocalRef(jroot);
        return out;
    }

    [[nodiscard]] bool list_children(std::string_view parent, std::vector<wse::platform::SafChildEntry>& out) override {
        out.clear();
        JNIEnv* env = this_env();
        if (env == nullptr || !valid()) return false;
        jstring jparent = utf8_to_jstring(env, parent);
        if (jparent == nullptr) return false;
        auto jarr = static_cast<jobjectArray>(env->CallObjectMethod(bridge_, mid_list_, jparent));
        env->DeleteLocalRef(jparent);
        if (clear_if_exception(env) || jarr == nullptr) return false;
        const jsize n = env->GetArrayLength(jarr);
        out.reserve(static_cast<std::size_t>(n));
        for (jsize i = 0; i < n; ++i) {
            auto jelem = static_cast<jstring>(env->GetObjectArrayElement(jarr, i));
            if (clear_if_exception(env)) {
                env->DeleteLocalRef(jarr);
                out.clear();
                return false;
            }
            if (jelem == nullptr) continue;
            const std::string line = jstring_to_utf8(env, jelem);
            env->DeleteLocalRef(jelem);
            wse::platform::SafChildEntry e{};
            if (parse_child_record(line, e)) out.push_back(std::move(e));
        }
        env->DeleteLocalRef(jarr);
        return true;
    }

    [[nodiscard]] bool read_document(std::string_view id, std::vector<std::uint8_t>& out) override {
        out.clear();
        JNIEnv* env = this_env();
        if (env == nullptr || !valid()) return false;
        jstring jid = utf8_to_jstring(env, id);
        if (jid == nullptr) return false;
        // Java only opens the document; the bytes go straight from the descriptor into `out`
        // (one copy, nothing left for the garbage collector).
        if (mid_open_fd_ != nullptr) {
            const jint fd = env->CallIntMethod(bridge_, mid_open_fd_, jid);
            if (!clear_if_exception(env) && fd >= 0) {
                env->DeleteLocalRef(jid);
                const bool ok = read_fd(fd, out);
                ::close(fd);
                if (!ok) out.clear();
                return ok;
            }
        }
        auto jbytes = static_cast<jbyteArray>(env->CallObjectMethod(bridge_, mid_read_, jid));
        env->DeleteLocalRef(jid);
        if (clear_if_exception(env) || jbytes == nullptr) return false;
        const jsize len = env->GetArrayLength(jbytes);
        out.resize(static_cast<std::size_t>(len));
        if (len > 0) env->GetByteArrayRegion(jbytes, 0, len, reinterpret_cast<jbyte*>(out.data()));
        env->DeleteLocalRef(jbytes);
        if (clear_if_exception(env)) {
            out.clear();
            return false;
        }
        return true;
    }

    // The install is read-only for the run.
    [[nodiscard]] bool write_document(std::string_view, std::string_view, std::string_view, std::span<const std::uint8_t>,
                                      std::string& out_id) override {
        out_id.clear();
        return false;
    }
    [[nodiscard]] bool create_directory(std::string_view, std::string_view, std::string& out_id) override {
        out_id.clear();
        return false;
    }
    [[nodiscard]] bool delete_document(std::string_view) override { return false; }

private:
    [[nodiscard]] JNIEnv* this_env() const {
        return thread_env(vm_);
    }

    JavaVM* vm_ = nullptr;
    jobject bridge_ = nullptr;
    jmethodID mid_root_ = nullptr;
    jmethodID mid_list_ = nullptr;
    jmethodID mid_read_ = nullptr;
    jmethodID mid_open_fd_ = nullptr;

    // Reads a whole descriptor; the size from `fstat` is a hint (a provider may hand out a pipe).
    static bool read_fd(int fd, std::vector<std::uint8_t>& out) {
        struct stat st {};
        std::size_t cap = 1U << 16;
        if (::fstat(fd, &st) == 0 && st.st_size > 0) cap = static_cast<std::size_t>(st.st_size) + 1U;
        out.resize(cap);
        std::size_t got = 0;
        for (;;) {
            if (got == out.size()) out.resize(out.size() * 2U);
            const ssize_t n = ::read(fd, out.data() + got, out.size() - got);
            if (n == 0) break;
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            got += static_cast<std::size_t>(n);
        }
        out.resize(got);
        return true;
    }
};

// Install reads (count, bytes, wall time including the wait for the lock), for the load-time
// breakdown in the report's `fps:` lines.
std::atomic<std::uint64_t> g_file_ns{0}, g_file_count{0}, g_file_bytes{0};
bool g_strict_tso = false;
std::string g_profile_in;
std::string g_profile_out;
std::string g_crash_report_path;

void report(const std::string& text);

// Serializes every call of a Vfs that is not thread-safe (`SafVfs`): guest threads read files
// concurrently (resource loading threads).
class LockedVfs final : public wse::platform::Vfs {
public:
    explicit LockedVfs(wse::platform::Vfs& inner) : inner_(inner) {}
    bool read_file(std::string_view p, std::vector<std::uint8_t>& out) override {
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = locked([&] { return inner_.read_file(p, out); });
        g_file_ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        ++g_file_count;
        g_file_bytes += out.size();
        return ok;
    }
    bool write_file(std::string_view p, std::span<const std::uint8_t> d) override { return locked([&] { return inner_.write_file(p, d); }); }
    bool append_file(std::string_view p, std::span<const std::uint8_t> d) override { return locked([&] { return inner_.append_file(p, d); }); }
    bool remove_file(std::string_view p) override { return locked([&] { return inner_.remove_file(p); }); }
    bool list_dir(std::string_view p, std::vector<wse::platform::VfsEntry>& out) override {
        return locked([&] { return inner_.list_dir(p, out); });
    }
    bool is_file(std::string_view p) override { return locked([&] { return inner_.is_file(p); }); }
    bool find_entry(std::string_view p, wse::platform::VfsEntry& out) override {
        return locked([&] { return inner_.find_entry(p, out); });
    }
    bool is_dir(std::string_view p) override { return locked([&] { return inner_.is_dir(p); }); }
    bool make_dir(std::string_view p) override { return locked([&] { return inner_.make_dir(p); }); }
    bool remove_dir(std::string_view p) override { return locked([&] { return inner_.remove_dir(p); }); }
    bool rename_file(std::string_view f, std::string_view t) override { return locked([&] { return inner_.rename_file(f, t); }); }
    bool file_size(std::string_view p, std::uint64_t& size) override { return locked([&] { return inner_.file_size(p, size); }); }
    bool file_stamp(std::string_view p, std::uint64_t& size, std::int64_t& mtime_ms) override {
        return locked([&] { return inner_.file_stamp(p, size, mtime_ms); });
    }
    bool read_text(std::string_view p, std::string& out) override { return locked([&] { return inner_.read_text(p, out); }); }

    // Runs `f` holding the lock every call above takes (to swap the inner index safely).
    template <typename F>
    auto with_lock(F&& f) {
        const std::lock_guard<std::mutex> lock(m_);
        return f();
    }

private:
    template <typename F>
    bool locked(F&& f) {
        const std::lock_guard<std::mutex> lock(m_);
        return f();
    }
    wse::platform::Vfs& inner_;
    std::mutex m_;
};

std::string read_small_file(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Writes through a temporary file and a rename, so a crash never leaves half a file.
void write_small_file(const std::filesystem::path& p, const std::string& bytes) {
    std::error_code ec;
    if (bytes.empty()) {
        std::filesystem::remove(p, ec);
        return;
    }
    const std::filesystem::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return;
    }
    std::filesystem::rename(tmp, p, ec);
}

// The saved folder index started this launch: walks the folder again on a background thread and,
// when anything differs, takes the new index (unless the game changed the index meanwhile, when
// the saved one is dropped so the next launch walks the folder) and saves it for the next launch.
void check_saf_index_later(std::shared_ptr<wse::platform::SafTreeBackend> backend,
                           wse::platform::SafVfs& live, LockedVfs& lock, std::filesystem::path index_file) {
    std::thread([backend = std::move(backend), &live, &lock, index_file = std::move(index_file)] {
        (void)setpriority(PRIO_PROCESS, 0, 10);  // behind the game's own loading
        const auto t0 = std::chrono::steady_clock::now();
        const std::uint64_t gen0 = lock.with_lock([&] { return live.index_generation(); });
        wse::platform::SafVfs fresh(backend, false);
        const bool walked = fresh.rebuild_index();
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!walked) {
            report("install: the background folder check failed; the next launch walks the folder\n");
            write_small_file(index_file, {});
        } else {
            std::string saved;
            const char* what = lock.with_lock([&] {
                if (live.same_index(fresh)) return "unchanged";
                if (live.index_generation() != gen0) return "changed while the game wrote to it";
                live.swap_index(fresh);
                saved = live.save_index();
                return "changed, now up to date";
            });
            if (std::string_view(what) == "changed while the game wrote to it") {
                write_small_file(index_file, {});
            } else if (!saved.empty()) {
                write_small_file(index_file, saved);
            }
            char buf[64];
            std::snprintf(buf, sizeof(buf), " (%.1f s)\n", secs);
            report(std::string("install: background folder check: ") + what + buf);
        }
    }).detach();
}

// Optional HUD status bridge into `RecompGameActivity` (`R4Native.HudListener`).
class HudNotifier {
public:
    HudNotifier(JavaVM* vm, JNIEnv* env, jobject listener) : vm_(vm) {
        if (vm_ == nullptr || env == nullptr || listener == nullptr) return;
        listener_ = env->NewGlobalRef(listener);
        jclass cls = env->GetObjectClass(listener);
        mid_update_ = env->GetMethodID(cls, "onHudUpdate", "(Ljava/lang/String;)V");
        if (clear_if_exception(env)) mid_update_ = nullptr;
        mid_haptic_ = env->GetMethodID(cls, "onHapticPulse", "(II)V");
        if (clear_if_exception(env)) mid_haptic_ = nullptr;
        mid_ui_action_ = env->GetMethodID(cls, "onUiAction", "(Ljava/lang/String;)V");
        if (clear_if_exception(env)) mid_ui_action_ = nullptr;
        env->DeleteLocalRef(cls);
    }

    HudNotifier(const HudNotifier&) = delete;
    HudNotifier& operator=(const HudNotifier&) = delete;
    ~HudNotifier() {
        if (vm_ != nullptr && listener_ != nullptr) {
            JNIEnv* env = attach_env();
            if (env != nullptr) {
                env->DeleteGlobalRef(listener_);
            }
            listener_ = nullptr;
        }
    }

    void update(std::string_view text) const {
        if (vm_ == nullptr || listener_ == nullptr || mid_update_ == nullptr) return;
        JNIEnv* env = attach_env();
        if (env == nullptr) return;
        jstring js = utf8_to_jstring(env, text);
        if (js != nullptr) {
            env->CallVoidMethod(listener_, mid_update_, js);
            env->DeleteLocalRef(js);
            (void)clear_if_exception(env);
        }
    }

    void haptic_pulse(std::uint32_t duration_ms, std::uint8_t amplitude) const {
        if (vm_ == nullptr || listener_ == nullptr || mid_haptic_ == nullptr) return;
        JNIEnv* env = attach_env();
        if (env == nullptr) return;
        env->CallVoidMethod(listener_, mid_haptic_, static_cast<jint>(duration_ms), static_cast<jint>(amplitude));
        (void)clear_if_exception(env);
    }

    void ui_action(std::string_view action) const {
        if (vm_ == nullptr || listener_ == nullptr || mid_ui_action_ == nullptr) return;
        JNIEnv* env = attach_env();
        if (env == nullptr) return;
        jstring js = utf8_to_jstring(env, action);
        if (js != nullptr) {
            env->CallVoidMethod(listener_, mid_ui_action_, js);
            env->DeleteLocalRef(js);
            (void)clear_if_exception(env);
        }
    }

private:
    [[nodiscard]] JNIEnv* attach_env() const {
        return thread_env(vm_);
    }

    JavaVM* vm_ = nullptr;
    jobject listener_ = nullptr;
    jmethodID mid_update_ = nullptr;
    jmethodID mid_haptic_ = nullptr;
    jmethodID mid_ui_action_ = nullptr;
};

wse::platform::ReportFile g_report;
// For the report's time line: the screen the player is on and the soldiers in the scene.
std::atomic<int> g_log_scene{-1};
std::atomic<std::int32_t> g_log_agents{0};
std::string g_progress_path;
std::atomic<std::uint64_t> g_va_game_screen{0U};
std::atomic<std::uint64_t> g_va_cheat_mode{0U};
std::atomic<std::uint64_t> g_va_mission{0U};
// `mbTacticalWindow`'s use state (type, number, in range), found in the game's code at startup.
std::atomic<std::uint32_t> g_use_state_off{0x3f0U};
// sizeof(mbAgent) in the running build (it differs between WSE2 builds); 0 = unknown, agents not read.
std::atomic<std::uint64_t> g_agent_size{0U};
std::atomic<bool> g_crouch_mod_supported{false};

// Battle and world map PGO recording (2026-11-29, map added 2026-12-12). `run_startup` arms a 1 kHz
// `ITIMER_PROF` for the whole run when a profile is recorded; the frame callback turns it off
// while neither a battle or scene (`mbTacticalWindow`) nor the world map is on screen, so loading
// screens and menus do not compete with battle and map code for the profile's -O3 batches. Done here, not in r4_startup.cpp, so the translator
// fingerprint stays. Game thread only.
std::atomic<bool> g_pgo_battle_only{false};  // a profile is being recorded this run (battle + map)
bool g_pgo_armed = false;                     // the timer runs (run_startup started it)

void set_pgo_sampling(bool on) noexcept {
    if (!g_pgo_battle_only.load(std::memory_order_relaxed) || on == g_pgo_armed) return;
    // Arm only while run_startup's SIGPROF handler is installed: the default action of SIGPROF
    // ends the process.
    struct sigaction cur {};
    if (sigaction(SIGPROF, nullptr, &cur) != 0) return;
    const bool handled = (cur.sa_flags & SA_SIGINFO) != 0
                             ? cur.sa_sigaction != nullptr
                             : (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN);
    if (on && !handled) return;
    struct itimerval itv {};
    if (on) {
        itv.it_interval.tv_usec = 1000;  // as `start_pgo_timer` (r4_startup.cpp)
        itv.it_value.tv_usec = 1000;
    }
    if (setitimer(ITIMER_PROF, &itv, nullptr) == 0) g_pgo_armed = on;
}

inline bool looks_like_guest_ptr(std::uint64_t ptr) noexcept {
    // Android 11+ ARM64 Scudo heap allocations carry an 8-bit TBI tag in bits [63:56] (e.g. 0xb4...).
    // Strip the TBI tag before validating canonical user-space address range and 8-byte alignment.
    const std::uint64_t untagged = ptr & 0x00FFFFFFFFFFFFFFULL;
    return untagged >= 0x10000ULL && (untagged & 7ULL) == 0ULL && untagged < 0x0000800000000000ULL;
}

// Copies guest heap bytes without faulting: mission/agent memory can be freed (and Scudo can unmap the
// ~600 KB agent chunks) at mission end while Present still polls it. process_vm_readv on our own pid
// returns EFAULT for unmapped pages instead of raising SIGSEGV (libunwindstack reads local memory the
// same way). Pointers are untagged first so the kernel never sees a TBI tag.
bool read_guest(std::uint64_t addr, void* dst, std::size_t n) noexcept {
    const std::uint64_t untagged = addr & 0x00FFFFFFFFFFFFFFULL;
    if (untagged < 0x10000ULL) return false;
    iovec local{dst, n};
    iovec remote{reinterpret_cast<void*>(static_cast<std::uintptr_t>(untagged)), n};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}

// Polls Warband's live `g_gameScreen->m_openWindows`, `rglConfig::General::bCheatMode`,
// `mbTacticalWindow` use-object state (verified from `mbTacticalWindow::updateUse`), and
// `g_mission` player/horse agent state (verified from `mbMission::getAgent`) to drive automatic
// per-scene touch layouts, contextual interact/mount/dismount visibility, and cheat-menu state.
void poll_guest_scene_and_cheats() noexcept {
    auto& hub = wse::recomp::shim::RecompInputHub::shared();
    const std::uint64_t cheat_va = g_va_cheat_mode.load(std::memory_order_acquire);
    if (cheat_va >= 0x10000000ULL) {
        const auto* p_cheat = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(cheat_va));
        const bool live_cheat = (*p_cheat != 0U);
        if (hub.cheats_enabled() != live_cheat) {
            hub.set_cheats_enabled(live_cheat);
        }
    }

    const std::uint64_t gs_va = g_va_game_screen.load(std::memory_order_acquire);
    if (gs_va < 0x10000000ULL) {
        set_pgo_sampling(false);
        return;
    }
    const auto* gs_bytes = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(gs_va));
    // `g_gameScreen->m_openWindows` and the window slots: input_hub.h, with the evidence.
    const std::int32_t top = wse::recomp::shim::top_open_window(gs_bytes, wse::recomp::game_build::current().open_windows);
    if (top < 0) {
        set_pgo_sampling(false);
        return;
    }
    const auto scene = wse::recomp::shim::scene_for_open_window(top);
    set_pgo_sampling(scene == wse::recomp::shim::TouchScene::battle ||
                     scene == wse::recomp::shim::TouchScene::campaign_map);
    hub.set_inferred_scene(scene);
    g_log_scene.store(static_cast<int>(scene), std::memory_order_relaxed);

    std::int32_t item_held = 0;
    if (scene == wse::recomp::shim::TouchScene::trade) {
        std::uint64_t inventory = 0U;
        std::memcpy(&inventory, gs_bytes + wse::recomp::shim::kGameScreenInventoryWindow, sizeof(inventory));
        if (!looks_like_guest_ptr(inventory) ||
            !read_guest(inventory + wse::recomp::shim::kInventoryItemHeld, &item_held, sizeof(item_held))) {
            item_held = 0;
        }
    }
    hub.set_item_held(item_held != 0);

    if (scene == wse::recomp::shim::TouchScene::battle) {
        using Ctx = wse::recomp::shim::BattleContextFlags;
        Ctx ctx{};
        // Only mark Interact/Mount/Dismount/Multiplayer as known once their underlying guest
        // pointers validate, so a transient null/unmapped pointer never permanently hides Use.
        ctx.known_mask = Ctx::kCrouchAllowed;
        ctx.value_mask = Ctx::kOnFoot | Ctx::kArmed | Ctx::kHasWeapons | Ctx::kHasShield | Ctx::kHasTroops | Ctx::kPartyMovable;
        if (g_crouch_mod_supported.load(std::memory_order_relaxed)) {
            ctx.value_mask |= Ctx::kCrouchAllowed;
        }

        // `g_gameScreen.m_windows[10]` (+0x50) -> `mbTacticalWindow*`:
        // m_useObjectType (1 = ui_mount horse), m_useObjectNo, m_useObjectInRange at g_use_state_off.
        std::uint64_t tac_ptr = 0U;
        std::memcpy(&tac_ptr, gs_bytes + 0x50U, sizeof(tac_ptr));
        std::int32_t use_state[3]{-1, -1, 0};
        if (looks_like_guest_ptr(tac_ptr) && read_guest(tac_ptr + g_use_state_off.load(std::memory_order_relaxed), use_state, sizeof(use_state))) {
            const std::int32_t use_type = use_state[0];
            const std::int32_t use_no = use_state[1];
            const std::int32_t use_in_range = use_state[2];
            ctx.known_mask |= Ctx::kInteract | Ctx::kMount;
            if (use_in_range == 1 && use_no >= 0 && use_type >= 0 && use_type <= 16) {
                if (use_type == 1) {
                    ctx.value_mask |= Ctx::kMount;
                } else {
                    ctx.value_mask |= Ctx::kInteract;
                }
            }
        }

        // `g_mission` (`mbMission*`): +0x0c m_agents.m_size, +0x28 m_agents.m_chunks (begin/end, 16/chunk, stride g_agent_size),
        // +0xc0 m_playerAgentNo, +0xa001 m_isMultiplayer.
        const std::uint64_t mission_va = g_va_mission.load(std::memory_order_acquire);
        if (mission_va >= 0x10000000ULL) {
            std::uint64_t mptr = 0U;
            std::memcpy(&mptr, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(mission_va)), sizeof(mptr));
            // Header bytes 0x00..0xc3 hold m_agents (+0x0c size, +0x28/+0x30 chunk begin/end) and
            // m_playerAgentNo (+0xc0); copied in one fault-safe read.
            std::uint8_t hdr[0xc4]{};
            std::uint8_t is_mp = 0U;
            if (looks_like_guest_ptr(mptr) && read_guest(mptr, hdr, sizeof(hdr)) &&
                read_guest(mptr + 0xa001U, &is_mp, sizeof(is_mp))) {
                ctx.known_mask |= Ctx::kMultiplayer;
                if (is_mp != 0U) ctx.value_mask |= Ctx::kMultiplayer;

                std::int32_t agent_size = 0;
                std::uint64_t chunks_ptr = 0U;
                std::uint64_t chunks_end = 0U;
                std::int32_t player_no = -1;
                std::memcpy(&agent_size, hdr + 0x0cU, sizeof(agent_size));
                g_log_agents.store(agent_size, std::memory_order_relaxed);
                std::memcpy(&chunks_ptr, hdr + 0x28U, sizeof(chunks_ptr));
                std::memcpy(&chunks_end, hdr + 0x30U, sizeof(chunks_end));
                std::memcpy(&player_no, hdr + 0xc0U, sizeof(player_no));

                const std::uint64_t chunks_ptr_u = chunks_ptr & 0x00FFFFFFFFFFFFFFULL;
                const std::uint64_t chunks_end_u = chunks_end & 0x00FFFFFFFFFFFFFFULL;
                // Guest address of agent `no` (16 per chunk, stride g_agent_size), or 0. Only the chunk-table
                // entry is read here; callers read agent fields through read_guest.
                const std::uint64_t agent_size_bytes = g_agent_size.load(std::memory_order_relaxed);
                auto agent_addr = [&](std::int32_t no) noexcept -> std::uint64_t {
                    if (agent_size_bytes == 0U || no < 0 || no >= agent_size || agent_size > 16384 || !looks_like_guest_ptr(chunks_ptr) ||
                        chunks_end_u <= chunks_ptr_u) {
                        return 0U;
                    }
                    const std::size_t cidx = static_cast<std::size_t>(no >> 4);
                    if ((cidx + 1U) * 8U > static_cast<std::size_t>(chunks_end_u - chunks_ptr_u)) {
                        return 0U;
                    }
                    std::uint64_t chunk = 0U;
                    if (!read_guest(chunks_ptr + cidx * 8U, &chunk, sizeof(chunk)) || !looks_like_guest_ptr(chunk)) {
                        return 0U;
                    }
                    return chunk + static_cast<std::uint64_t>(no & 0xf) * agent_size_bytes;
                };

                // Player fields +0x110 (horse no) .. +0xa9b (alt usages end) in one read.
                constexpr std::size_t kPlayerLo = 0x110U;
                constexpr std::size_t kPlayerHi = 0xa9cU;
                std::uint8_t pl[kPlayerHi - kPlayerLo]{};
                const std::uint64_t player = agent_addr(player_no);
                if (player != 0U && read_guest(player + kPlayerLo, pl, sizeof(pl))) {
                    std::int32_t horse_no = -1;
                    std::memcpy(&horse_no, pl + (0x110U - kPlayerLo), sizeof(horse_no));
                    ctx.known_mask |= Ctx::kOnFoot | Ctx::kRiding | Ctx::kDismount;
                    if (horse_no >= 0) {
                        ctx.value_mask &= ~Ctx::kOnFoot;
                        ctx.value_mask |= Ctx::kRiding;
                        bool can_dismount = true;
                        float spd[2]{};
                        const std::uint64_t horse = agent_addr(horse_no);
                        if (horse != 0U && read_guest(horse + 0x2ecU, spd, sizeof(spd)) && std::isfinite(spd[0]) &&
                            std::isfinite(spd[1])) {
                            can_dismount = (spd[0] * spd[0] + spd[1] * spd[1]) < 4.5F;
                        }
                        if (can_dismount) {
                            ctx.value_mask |= Ctx::kDismount;
                        }
                    } else {
                        ctx.value_mask |= Ctx::kOnFoot;
                        ctx.value_mask &= ~Ctx::kRiding;
                    }

                    std::int32_t wielded[2]{-1, -1};
                    std::int32_t alt_usages[4]{};
                    std::memcpy(wielded, pl + (0xa78U - kPlayerLo), sizeof(wielded));
                    std::memcpy(alt_usages, pl + (0xa8cU - kPlayerLo), sizeof(alt_usages));
                    ctx.known_mask |= Ctx::kArmed | Ctx::kHasAltMode;
                    if (wielded[0] >= 0 || wielded[1] >= 0) ctx.value_mask |= Ctx::kArmed;
                    else ctx.value_mask &= ~Ctx::kArmed;
                    bool has_alt = false;
                    for (int i = 0; i < 4; ++i) {
                        if (alt_usages[i] > 0) has_alt = true;
                    }
                    if (has_alt) ctx.value_mask |= Ctx::kHasAltMode;
                    else ctx.value_mask &= ~Ctx::kHasAltMode;
                }
            }
        }
        hub.set_battle_context(ctx);
    }
}

void report(const std::string& text) {
    g_report.write(text);
    __android_log_write(ANDROID_LOG_INFO, kTag, text.c_str());
}

std::string format_fixed1(double v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    return std::string(buf);
}

std::string format_fixed2(double v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return std::string(buf);
}

char core_speed_tag(int cpu) {
    if (cpu < 0) return '?';
    const auto& topo = wse::recomp::cpu::topology();
    const auto u = static_cast<unsigned>(cpu);
    for (unsigned c : topo.fast) {
        if (c == u) return 'F';
    }
    for (unsigned c : topo.slow) {
        if (c == u) return 'S';
    }
    return '?';
}

// Per-thread CPU time tracker from `/proc/self/task/<tid>/stat` for stutter spike attribution.
// The baseline is refreshed on the 2 s log tick and immediately on frames > 60 ms (each scan opens
// every thread's stat file on the Present thread, so it must stay rare).
struct ThreadCpuSample {
    std::unordered_map<int, std::uint64_t> jiffies;
    std::string busiest_name;
    double busiest_ms = 0.0;
};

void sample_proc_threads(ThreadCpuSample& state, bool find_busiest) {
    DIR* dir = opendir("/proc/self/task");
    if (dir == nullptr) {
        if (find_busiest) {
            state.busiest_name = "unknown";
            state.busiest_ms = 0.0;
        }
        return;
    }
    static const double ms_per_jiffy = [] {
        const long hz = sysconf(_SC_CLK_TCK);
        return hz > 0 ? 1000.0 / static_cast<double>(hz) : 10.0;
    }();
    std::unordered_map<int, std::uint64_t> next;
    std::uint64_t best_delta = 0U;
    std::string best_name = "none";
    while (dirent* ent = readdir(dir)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        const int tid = std::atoi(ent->d_name);
        if (tid <= 0) continue;
        char path[64];
        std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
        FILE* f = std::fopen(path, "r");
        if (f == nullptr) continue;
        char buf[512];
        const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        if (n == 0U) continue;
        buf[n] = '\0';
        const char* lp = std::strchr(buf, '(');
        const char* rp = std::strrchr(buf, ')');
        if (lp == nullptr || rp == nullptr || rp <= lp) continue;
        unsigned long long utime = 0ULL, stime = 0ULL;
        // Fields after ')': 3=state, 4..13=ppid..cmajflt (11 tokens), 14=utime, 15=stime.
        if (std::sscanf(rp + 1, " %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu", &utime, &stime) != 2) {
            continue;
        }
        const std::uint64_t tot = static_cast<std::uint64_t>(utime + stime);
        next[tid] = tot;
        if (find_busiest) {
            const auto it = state.jiffies.find(tid);
            const std::uint64_t prev = (it != state.jiffies.end()) ? it->second : 0ULL;
            const std::uint64_t delta = tot >= prev ? (tot - prev) : 0ULL;
            if (delta > best_delta || (delta == best_delta && best_name == "none")) {
                best_delta = delta;
                best_name.assign(lp + 1, static_cast<std::size_t>(rp - (lp + 1)));
                for (char& ch : best_name) {
                    if (ch == ' ' || ch == '\t' || ch == '\n') ch = '_';
                }
                if (best_name.empty()) best_name = "tid" + std::to_string(tid);
            }
        }
    }
    closedir(dir);
    state.jiffies.swap(next);
    if (find_busiest) {
        state.busiest_name = std::move(best_name);
        state.busiest_ms = static_cast<double>(best_delta) * ms_per_jiffy;
    }
}

struct SelfThreadProcStats {
    bool faults_ok = false;
    bool ctxt_ok = false;
    std::uint64_t minflt = 0U;
    std::uint64_t majflt = 0U;
    std::uint64_t vcs = 0U;
    std::uint64_t nvcs = 0U;
};

SelfThreadProcStats read_self_thread_proc_stats() {
    SelfThreadProcStats out{};
#ifdef RUSAGE_THREAD
    // Single lock-free syscall reading the exact same per-thread fault and context-switch counters
    // exposed in `/proc/self/task/<tid>/{stat,status}`, without acquiring `mm->mmap_lock` or
    // allocating on every presented frame.
    rusage ru{};
    if (getrusage(RUSAGE_THREAD, &ru) == 0) {
        out.faults_ok = true;
        out.ctxt_ok = true;
        out.minflt = ru.ru_minflt > 0 ? static_cast<std::uint64_t>(ru.ru_minflt) : 0U;
        out.majflt = ru.ru_majflt > 0 ? static_cast<std::uint64_t>(ru.ru_majflt) : 0U;
        out.vcs = ru.ru_nvcsw > 0 ? static_cast<std::uint64_t>(ru.ru_nvcsw) : 0U;
        out.nvcs = ru.ru_nivcsw > 0 ? static_cast<std::uint64_t>(ru.ru_nivcsw) : 0U;
        return out;
    }
#endif
    const int tid = static_cast<int>(gettid());
    auto read_proc_file = [](const char* path, std::string& dst) -> bool {
        FILE* f = std::fopen(path, "r");
        if (f == nullptr) return false;
        dst.clear();
        char chunk[4096];
        while (dst.size() < 16384U) {
            const std::size_t n = std::fread(chunk, 1, sizeof(chunk), f);
            if (n == 0U) break;
            dst.append(chunk, n);
        }
        std::fclose(f);
        return !dst.empty();
    };
    char path[64]{};
    std::string text;
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
    if (read_proc_file(path, text)) {
        out.faults_ok = wse::recomp::wait_stats::parse_proc_stat_faults(text, out.minflt, out.majflt);
    }
    std::snprintf(path, sizeof(path), "/proc/self/task/%d/status", tid);
    if (read_proc_file(path, text)) {
        out.ctxt_ok = wse::recomp::wait_stats::parse_proc_status_ctxt_switches(text, out.vcs, out.nvcs);
    }
    return out;
}

struct ThermalProbe {
    void* lib = nullptr;
    void* mgr = nullptr;
    using AcquireFn = void* (*)();
    using GetStatusFn = std::int32_t (*)(void*);
    using ReleaseFn = void (*)(void*);
    AcquireFn acquire = nullptr;
    GetStatusFn get_status = nullptr;
    ReleaseFn release = nullptr;
    bool initialized = false;

    wse::platform::ThermalStatus poll() noexcept {
        if (!initialized) {
            initialized = true;
            lib = dlopen("libandroid.so", RTLD_LAZY | RTLD_LOCAL);
            if (lib != nullptr) {
                acquire = reinterpret_cast<AcquireFn>(dlsym(lib, "AThermal_acquireManager"));
                get_status = reinterpret_cast<GetStatusFn>(dlsym(lib, "AThermal_getCurrentThermalStatus"));
                release = reinterpret_cast<ReleaseFn>(dlsym(lib, "AThermal_releaseManager"));
                if (acquire != nullptr && get_status != nullptr) {
                    mgr = acquire();
                }
            }
        }
        if (mgr == nullptr || get_status == nullptr) return wse::platform::ThermalStatus::None;
        return wse::platform::sanitize_thermal_status(get_status(mgr));
    }
};

std::string_view driver_label(wse::platform::DriverMode mode) noexcept {
    switch (mode) {
    case wse::platform::DriverMode::panvk: return "PanVK";
    case wse::platform::DriverMode::turnip: return "Turnip";
    case wse::platform::DriverMode::system:
    default: return "System Vulkan";
    }
}

// Live Vulkan R5a state shared across the render thread and UI `SurfaceHolder.Callback`.
std::mutex g_vk_m;
// The live D3D9 shim (its COM call count goes into the report's per-frame work).
std::atomic<wse::recomp::shim::D3d9*> g_d3d9_shim{nullptr};
std::shared_ptr<wse::platform::VulkanD3d9Backend> g_vk_backend;

// The report's `mem:` line (`docs/PERF_AND_MEMORY_PLAN.md` M1): the process's memory from
// /proc/self/status (kB values) and what the Vulkan device and the D3D9 shim hold. Written every
// 5 s from its own thread, so loading (few frames) is covered and the last line before an
// out-of-memory kill is in the report (each report line is flushed). `anon` is what Android's
// low-memory killer weighs; `file` (the translated code, mapped from files) can be dropped.
std::map<std::string, std::uint64_t> read_proc_status_kib() {
    std::map<std::string, std::uint64_t> out;
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = line.substr(0, colon);
        if (key != "VmRSS" && key != "RssAnon" && key != "RssFile" && key != "RssShmem" && key != "VmHWM" &&
            key != "VmSwap") {
            continue;
        }
        out[key] = std::strtoull(line.c_str() + colon + 1, nullptr, 10);
    }
    return out;
}

// The threads that used the most CPU since the previous line, in % of one core, with the core
// each last ran on: "threads: total=310% g1404d1d78 98%@6 wse-r5a-vulkan 61%@7 ...". Guest
// threads are named "g" + their start address (`threads.h`).
void log_threads_line() {
    struct Seen {
        std::uint64_t ticks = 0;
    };
    static std::map<int, Seen> last;
    static auto last_t = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - last_t).count();
    last_t = now;
    const long hz = sysconf(_SC_CLK_TCK);
    struct Row {
        std::string name;
        double pct = 0.0;
        int cpu = -1;
    };
    std::vector<Row> rows;
    std::map<int, Seen> seen;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        const int tid = std::atoi(e.path().filename().string().c_str());
        std::ifstream in(e.path() / "stat");
        std::string stat;
        if (tid <= 0 || !std::getline(in, stat)) continue;
        const std::size_t open = stat.find('(');
        const std::size_t close = stat.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open) continue;
        std::vector<std::string> f;
        std::size_t p = close + 2;
        while (p < stat.size()) {
            const std::size_t q = stat.find(' ', p);
            f.push_back(stat.substr(p, q == std::string::npos ? std::string::npos : q - p));
            if (q == std::string::npos) break;
            p = q + 1;
        }
        if (f.size() < 37) continue;  // f[0] is field 3 (state): utime 14, stime 15, processor 39
        const std::uint64_t ticks = std::strtoull(f[11].c_str(), nullptr, 10) + std::strtoull(f[12].c_str(), nullptr, 10);
        seen[tid].ticks = ticks;
        const auto it = last.find(tid);
        const std::uint64_t before = it == last.end() ? 0 : it->second.ticks;
        if (ticks <= before || secs <= 0.0 || hz <= 0) continue;
        rows.push_back({stat.substr(open + 1, close - open - 1),
                        100.0 * static_cast<double>(ticks - before) / static_cast<double>(hz) / secs,
                        std::atoi(f[36].c_str())});
    }
    const bool first = last.empty();
    last = std::move(seen);
    if (first || rows.empty()) return;
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.pct > b.pct; });
    double total = 0.0;
    for (const Row& r : rows) total += r.pct;
    std::string line = "threads: total=" + std::to_string(static_cast<int>(total + 0.5)) + "%";
    for (std::size_t i = 0; i < rows.size() && i < 12; ++i) {
        if (rows[i].pct < 1.0) break;
        line += " " + rows[i].name + " " + std::to_string(static_cast<int>(rows[i].pct + 0.5)) + "%@" +
                std::to_string(rows[i].cpu);
    }
    report(line + "\n");
}

// The D3D9/D3DX methods that took the most time since the previous line, per second of wall
// time: "d3d top: IDirect3DDevice9::DrawIndexedPrimitive 210ms/s 21000/s ...". Divide by the fps
// for per-frame figures.
void log_d3d_top_line() {
    const auto* shim = g_d3d9_shim.load(std::memory_order_acquire);
    if (shim == nullptr) return;
    static std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> last;
    static auto last_t = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - last_t).count();
    last_t = now;
    struct Row {
        std::string name;
        double ms_per_s = 0.0, calls_per_s = 0.0;
    };
    std::vector<Row> rows;
    const bool first = last.empty();
    for (const auto& t : shim->method_totals()) {
        auto& prev = last[t.name];
        if (!first && secs > 0.0 && t.ns > prev.first) {
            rows.push_back({t.name, static_cast<double>(t.ns - prev.first) / 1e6 / secs,
                            static_cast<double>(t.calls - prev.second) / secs});
        }
        prev = {t.ns, t.calls};
    }
    {
        static auto prev = decltype(shim->unlock_totals()){};
        const auto u = shim->unlock_totals();
        if (!first && secs > 0.0) {
            report("vb unlock: " + std::to_string(static_cast<int>(static_cast<double>(u.bytes - prev.bytes) / 1048576.0 / secs + 0.5)) +
                   " MB/s, whole-buffer " + std::to_string(static_cast<int>(static_cast<double>(u.whole - prev.whole) / secs + 0.5)) +
                   "/s, discard " + std::to_string(static_cast<int>(static_cast<double>(u.discard - prev.discard) / secs + 0.5)) +
                   "/s, nooverwrite " + std::to_string(static_cast<int>(static_cast<double>(u.nooverwrite - prev.nooverwrite) / secs + 0.5)) +
                   "/s, direct " + std::to_string(static_cast<int>(static_cast<double>(u.direct - prev.direct) / secs + 0.5)) +
                   "/s\n");
        }
        prev = u;
    }
    {
        static std::uint64_t prev_kept = 0U;
        const std::uint64_t kept = wse::recomp::g_fx_kept_device_textures.load(std::memory_order_relaxed);
        if (!first && secs > 0.0 && kept != prev_kept) {
            report("effect textures: " + std::to_string(static_cast<int>(static_cast<double>(kept - prev_kept) / secs + 0.5)) +
                   "/s kept as the game set them on the device (" + std::to_string(kept) + " so far)\n");
        }
        prev_kept = kept;
    }
    {
        std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
        {
            const std::lock_guard<std::mutex> lock(g_vk_m);
            bk = g_vk_backend;
        }
        if (bk) {
            const std::string passes = bk->take_gpu_pass_summary();
            if (!passes.empty()) report(passes + "\n");
            const std::string order = bk->take_gpu_frame_passes();
            if (!order.empty()) report(order + "\n");
            const std::string census = bk->take_draw_census();
            if (!census.empty()) report(census);
        }
    }
    if (rows.empty()) return;
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.ms_per_s > b.ms_per_s; });
    std::string line = "d3d top:";
    for (std::size_t i = 0; i < rows.size() && i < 12; ++i) {
        line += " " + rows[i].name + " " + std::to_string(static_cast<int>(rows[i].ms_per_s + 0.5)) + "ms/s " +
                std::to_string(static_cast<long long>(rows[i].calls_per_s + 0.5)) + "/s";
    }
    report(line + "\n");
}

// "heap:" line: what the game holds in its Windows heaps (HeapAlloc & co.) against everything
// malloc has handed out, so the rest is ours (decoded data, copies, caches).
// The Vulkan driver's host memory through our allocator: " driver=X (cmd/obj/cache/dev/inst)".
std::string driver_part() {
    const auto d = wse::platform::vulkan_driver_host_bytes();
    auto mib = [](std::int64_t b) { return std::to_string((std::max<std::int64_t>(0, b) + (1 << 19)) >> 20); };
    return " driver=" + mib(d.total) + " (" + mib(d.by_scope[0]) + "/" + mib(d.by_scope[1]) + "/" +
           mib(d.by_scope[2]) + "/" + mib(d.by_scope[3]) + "/" + mib(d.by_scope[4]) + " cmd/obj/cache/dev/inst)";
}

// Open guest files hold their whole contents (`shim::Files`): " open_files=N:X (biggest Y name)".
std::string open_files_part() {
    wse::recomp::shim::Files* files = wse::recomp::shim::Files::live().load(std::memory_order_acquire);
    if (files == nullptr) return {};
    const auto o = files->open_summary();
    auto mib = [](std::uint64_t b) { return std::to_string((b + (1U << 19)) >> 20); };
    return " open_files=" + std::to_string(o.files) + ":" + mib(o.bytes) +
           (o.biggest.empty() ? std::string{} : " (biggest " + mib(o.biggest_bytes) + " " + o.biggest + ")");
}

std::string heap_summary_line() {
    auto& st = wse::recomp::shim::Memory::stats();
    auto mib = [](std::int64_t b) { return std::to_string((std::max<std::int64_t>(0, b) + (1 << 19)) >> 20); };
    const std::int64_t proc = st.bytes[0].load(std::memory_order_relaxed);
    std::int64_t priv = 0;
    std::int64_t priv_blocks = 0;
    for (std::size_t k = 1; k < wse::recomp::shim::Memory::kHeapSlots; ++k) {
        priv += st.bytes[k].load(std::memory_order_relaxed);
        priv_blocks += st.blocks[k].load(std::memory_order_relaxed);
    }
    const struct mallinfo mi = mallinfo();
    const auto total = static_cast<std::int64_t>(mi.uordblks);
    return "heap: game process=" + mib(proc) + " (" + std::to_string(st.blocks[0].load(std::memory_order_relaxed)) +
           " blocks) private=" + mib(priv) + " (" + std::to_string(priv_blocks) + " blocks, " +
           std::to_string(st.created.load(std::memory_order_relaxed)) + " heaps made, " +
           std::to_string(st.destroyed.load(std::memory_order_relaxed)) + " destroyed holding " +
           mib(st.destroyed_bytes.load(std::memory_order_relaxed)) + ") in_1MiB+_blocks=" +
           mib(st.big_bytes.load(std::memory_order_relaxed)) + " held_by_malloc=" +
           mib(st.usable_bytes.load(std::memory_order_relaxed)) + " | malloc total=" + mib(total) +
           " not_game=" + mib(total - proc - priv - st.destroyed_bytes.load(std::memory_order_relaxed)) +
           " (sounds=" + mib(wse::recomp::shim::FmodSteam::sound_bytes_live().load(std::memory_order_relaxed)) + ")" +
           open_files_part() + driver_part() + " MiB";
}

void log_memory_line() {
    auto mib = [](std::uint64_t bytes) { return std::to_string((bytes + (1U << 19)) >> 20); };
    const auto st = read_proc_status_kib();
    auto kib = [&](const char* k) {
        const auto it = st.find(k);
        return it == st.end() ? std::string("?") : std::to_string((it->second + 512U) / 1024U);
    };
    std::string line = "mem: rss=" + kib("VmRSS") + " anon=" + kib("RssAnon") + " file=" + kib("RssFile") +
                       " shmem=" + kib("RssShmem") + " peak=" + kib("VmHWM") + " swap=" + kib("VmSwap") + " MiB";
    std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        bk = g_vk_backend;
    }
    if (bk) {
        const auto ms = bk->memory_stats();
        line += " | vk=" + mib(ms.vk_in_use) + "/" + mib(ms.vk_reserved) + " img=" + mib(ms.vk_images) +
                " host=" + mib(ms.vk_host_visible) + " vb_copy=" + mib(ms.buffer_shadow) + " staging=" + mib(ms.staging) +
                " pos_streams=" + mib(ms.pos_streams) + "/" + std::to_string(ms.pos_stream_buffers) +
                " sampler_pools=" + std::to_string(ms.sampler_pools);
    }
    std::string counts;  // whether the game frees what it loads (WSE2's on-demand textures unload)
    if (bk) counts += " | textures live=" + std::to_string(bk->memory_stats().textures_live);
    if (const auto* shim = g_d3d9_shim.load(std::memory_order_acquire)) {
        const auto mb = shim->cpu_memory_bytes();
        line += " | shim_vb=" + mib(mb.buffers) + " shim_tex=" + mib(mb.textures) + " shim_other=" + mib(mb.other);
        line += " vb_refills=" + std::to_string(shim->buffer_refills()) + "/" +
                std::to_string(shim->buffer_refill_failures()) + " (failed)";
        counts += " released=" + std::to_string(shim->freed());
    }
    report(line + " MiB" + counts + "\n");
    static unsigned smaps_tick = 0U;  // every 30 s (this runs every 5 s)
    if (smaps_tick++ % 6U == 0U) {
        const std::string sm = wse::platform::android_mem::smaps_summary_line();
        if (!sm.empty()) report(sm + " MiB\n");
        report(heap_summary_line() + "\n");
        const std::uint64_t ur = wse::platform::AAudioDevice::underruns().exchange(0U);
        const std::uint64_t ur_frames = wse::platform::AAudioDevice::underrun_frames().exchange(0U);
        const std::int64_t gap_us = wse::recomp::shim::FmodSteam::mixer_max_gap_us().exchange(0);
        auto& ls = wse::recomp::shim::FmodSteam::load_stats();
        const std::uint64_t creates = ls.creates.exchange(0U);
        const std::uint64_t create_ms = ls.create_ns.exchange(0U) / 1000000U;
        const std::uint64_t pread = ls.play_reads.exchange(0U);
        const std::uint64_t pread_ms = ls.play_read_ns.exchange(0U) / 1000000U;
        const std::uint64_t pread_max_ms = ls.play_read_max_ns.exchange(0U) / 1000000U;
        const std::uint64_t pdec = ls.play_decodes.exchange(0U);
        const std::uint64_t pdec_ms = ls.play_decode_ns.exchange(0U) / 1000000U;
        const std::uint64_t pdec_max_ms = ls.play_decode_max_ns.exchange(0U) / 1000000U;
        report("audio: underruns=" + std::to_string(ur) +
               " phone_buffer_empty=" + std::to_string(wse::platform::AAudioDevice::xruns().exchange(0U)) + " silent_ms=" + std::to_string(ur_frames / 48U) +
               " mixer_max_gap_ms=" + std::to_string(gap_us / 1000) + " sounds_created=" + std::to_string(creates) +
               " create_ms=" + std::to_string(create_ms) + " first_play_reads=" + std::to_string(pread) +
               " read_ms=" + std::to_string(pread_ms) + " read_max_ms=" + std::to_string(pread_max_ms) +
               " first_play_decodes=" + std::to_string(pdec) + " decode_ms=" + std::to_string(pdec_ms) +
               " decode_max_ms=" + std::to_string(pdec_max_ms) + " (last 30 s)\n");
        // How loud the mix was and what was playing: distortion with no underrun shows here.
        const auto mix = wse::recomp::shim::FmodSteam::take_mix_stats();
        char mix_line[320];
        const double pct = mix.frames == 0U ? 0.0 : 50.0 / static_cast<double>(mix.frames);  // two samples a frame
        std::snprintf(mix_line, sizeof(mix_line),
                      "sound mix: peak=%.2f squashed=%.2f%% over_full=%.2f%% bad_samples=%llu playing_max=%u "
                      "audible_max=%u cut_off=%llu refused=%llu output=%s (last 30 s)",
                      static_cast<double>(mix.peak), static_cast<double>(mix.squashed) * pct,
                      static_cast<double>(mix.over) * pct, static_cast<unsigned long long>(mix.bad), mix.max_playing,
                      mix.max_audible, static_cast<unsigned long long>(mix.replaced),
                      static_cast<unsigned long long>(mix.refused),
                      wse::recomp::shim::FmodSteam::phone_speaker().load() ? "phone_speaker" : "other");
        std::string mix_text = mix_line;
        if (!mix.loudest.empty()) {
            const auto ago = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - mix.loudest_at);
            mix_text += " | loudest " + std::to_string(ago.count()) + " s ago: " + mix.loudest;
        }
        report(mix_text + "\n");
    }
    log_threads_line();
    log_d3d_top_line();
}

// The clock time and what was on screen, to match the lines around it with a player's recording.
void log_time_line() {
    static constexpr const char* kScenes[] = {"menu",  "battle or scene", "orders", "map",
                                              "party", "trade",           "dialog", "other screen"};
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    (void)localtime_r(&now, &local);
    char line[96];
    std::strftime(line, sizeof(line), "time: %H:%M:%S", &local);
    std::string text = line;
    const int scene = g_log_scene.load(std::memory_order_relaxed);
    if (scene >= 0 && scene < static_cast<int>(std::size(kScenes))) text += std::string(" screen=") + kScenes[scene];
    if (scene == static_cast<int>(wse::recomp::shim::TouchScene::battle)) {
        text += " agents=" + std::to_string(g_log_agents.load(std::memory_order_relaxed));
    }
    long available_kib = 0;
    if (std::FILE* f = std::fopen("/proc/meminfo", "r")) {
        char row[128];
        while (std::fgets(row, sizeof(row), f) != nullptr && std::sscanf(row, "MemAvailable: %ld", &available_kib) != 1) {
        }
        std::fclose(f);
    }
    report(text + " phone_memory_free=" + std::to_string(available_kib / 1024) + " MiB\n");
}

std::atomic<bool> g_memory_logger_started{false};
void start_memory_logger() {
    if (g_memory_logger_started.exchange(true)) return;  // one per process (each game run is one)
    std::thread([] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
            log_time_line();
            log_memory_line();
            g_report.trim();
        }
    }).detach();
}
ANativeWindow* g_pending_window = nullptr;
bool g_surface_told = false;  // `nativeSetSurface` ran: it knows better than the surface the start was given
std::unique_ptr<wse::platform::android_perf::PerformanceHintSession> g_adpf_session;
std::atomic<bool> g_notified_first_frame{false};

// Live R6 audio & VFS handles shared with `FmodSteam::created_hook()` and `nativeSetPaused`.
std::mutex g_audio_m;
wse::recomp::shim::FmodSteam* g_active_fmod = nullptr;
std::unique_ptr<wse::platform::AAudioDevice> g_aaudio_dev;
wse::platform::Vfs* g_audio_install_vfs = nullptr;
wse::platform::Vfs* g_audio_user_vfs = nullptr;
std::shared_ptr<HudNotifier> g_active_hud;
float g_audio_master_volume = 1.0F;
wse::recomp::shim::CombatHapticsSettings g_haptics_cfg{};

// Background pause state: the game thread blocks at the end of `on_frame_presented`
// while the activity is paused or has no surface, and wakes immediately on resume or shutdown.
std::mutex g_pause_m;
std::condition_variable g_pause_cv;
bool g_activity_paused = false;
bool g_has_surface = false;
bool g_shutting_down = false;
std::chrono::steady_clock::duration g_paused_duration{};

std::mutex g_stats_m;
std::uint64_t g_frames_presented = 0U;
double g_last_inst_fps = 0.0;
double g_last_avg_fps = 0.0;
double g_menu_avg_fps = 0.0;
bool g_menu_started = false;
std::chrono::steady_clock::time_point g_menu_start_tp{};
std::chrono::steady_clock::time_point g_last_log_tp{};
std::chrono::steady_clock::time_point g_last_hud_tp{};
std::chrono::steady_clock::time_point g_last_present_tp = std::chrono::steady_clock::time_point::min();
double g_interval_max_frame_ms = 0.0;
std::size_t g_last_pip_total = 0U;
std::atomic<bool> g_reported_driver_summary{false};
std::atomic<bool> g_saved_menu_cache{false};
// The pipeline cache is saved again once new pipelines stop appearing (a battle's), and on pause:
// Android often kills the game without the save at a clean exit.
constexpr std::uint64_t kPipelineSettleFrames = 120U;
std::size_t g_cache_seen_pips = 0U;
std::size_t g_cache_saved_pips = 0U;
std::uint64_t g_cache_seen_frame = 0U;
std::atomic<bool> g_cache_saving{false};

void save_pipeline_cache_async(const std::shared_ptr<wse::platform::VulkanD3d9Backend>& bk) {
    if (!bk || g_cache_saving.exchange(true)) return;
    std::thread([bk]() {
        bk->flush_pipeline_cache();
        g_cache_saving.store(false);
    }).detach();
}
std::atomic<bool> g_finished_report{false};
std::atomic<wse::platform::CachingVfs*> g_install_cache{nullptr};

int run_startup_common(JNIEnv* env, jobject bridge, const std::string& copy_dir, const std::filesystem::path& work,
                       const std::string& module_name, jint jobs, jlong frames,
                       const std::shared_ptr<HudNotifier>& hud) {
    namespace fs = std::filesystem;

    // The install: the SAF folder (through the launcher's bridge) or a copy in app storage.
    static std::unique_ptr<wse::platform::Vfs> install_base;
    static std::unique_ptr<LockedVfs> install;
    static std::unique_ptr<wse::platform::CachingVfs> install_cache;
    static std::shared_ptr<wse::platform::SafTreeBackend> saf_backend;
    static wse::platform::SafVfs* saf_vfs = nullptr;
    static bool saf_check_started = false;
    bool saved_saf = false;
    const bool use_install_cache = copy_dir.empty();
    if (!copy_dir.empty()) {
        report("install: the copy in app storage (" + copy_dir + ")\n");
        install_base = std::make_unique<wse::platform::HostVfs>(fs::path(copy_dir));
    } else {
        JavaVM* vm = nullptr;
        if (bridge == nullptr || env->GetJavaVM(&vm) != JNI_OK) {
            report("setup: no install folder\nRESULT setup-error\n");
            if (hud) hud->update("No Warband folder is selected. Pick it in the app first.");
            return wse::recomp::kStartupSetupError;
        }
        auto backend = std::make_shared<ThreadJniSafBackend>(vm, env, bridge);
        if (!backend->valid()) {
            report("setup: the install folder bridge is missing a method\nRESULT setup-error\n");
            if (hud) hud->update("Can't read the Warband folder. Pick it again in the app.");
            return wse::recomp::kStartupSetupError;
        }
        // The folder's index from the last launch starts the game at once; a walk of the folder
        // in the background then picks up anything changed since (`check_saf_index_later`).
        auto saf = std::make_unique<wse::platform::SafVfs>(backend, false);
        const fs::path index_file = work / "saf_index.bin";
        saved_saf = saf->load_index(read_small_file(index_file));
        if (saved_saf) {
            report("install: " + std::to_string(saf->index_file_count()) +
                   " files from the saved folder index (checked again in the background)\n");
        } else {
            if (hud) hud->update("Looking through your Warband folder…");
            report("install: the SAF folder (indexing it)\n");
            if (!saf->rebuild_index()) {
                report("setup: indexing the install folder failed (permission revoked or folder removed?)\nRESULT setup-error\n");
                if (hud) hud->update("Can't read the Warband folder. Pick it again in the app.");
                return wse::recomp::kStartupSetupError;
            }
            report("install: " + std::to_string(saf->index_file_count()) + " files indexed\n");
            write_small_file(index_file, saf->save_index());
        }
        saf_backend = backend;
        saf_vfs = saf.get();
        install_base = std::move(saf);
    }
    install = std::make_unique<LockedVfs>(*install_base);
    if (saved_saf && !saf_check_started) {
        saf_check_started = true;  // the install objects above live for the process from here on
        JavaVM* vm = nullptr;
        if (env->GetJavaVM(&vm) == JNI_OK) {
            check_saf_index_later(saf_backend, *saf_vfs, *install, work / "saf_index.bin");
        }
    }
    install_cache.reset();
    wse::platform::Vfs* game_install = install.get();
    if (use_install_cache) {
        install_cache = std::make_unique<wse::platform::CachingVfs>(*install, work / "install-cache");
        game_install = install_cache.get();
    }
    g_install_cache.store(install_cache.get(), std::memory_order_release);
    // Permanent user storage (`filesDir/wse2/user`, P14.3): kept outside `filesDir/recomp/r4/`
    // so cache clears never touch saves or config. Falls back to `work / "user"` if no parent dir.
    const fs::path files_root = work.parent_path().parent_path();
    const fs::path user_root = files_root.empty() ? (work / "user") : (files_root / "wse2" / "user");
    {
        std::error_code uec;
        fs::create_directories(user_root, uec);
    }
    // The game's threads, the sound loader and the registry all use it; `HostVfs` has no lock.
    static wse::platform::HostVfs user_base(user_root);
    static LockedVfs user(user_base);
    {
        const std::lock_guard<std::mutex> lock(g_audio_m);
        g_audio_install_vfs = game_install;
        g_audio_user_vfs = &user;
    }

    const std::string resolved_mod = module_name.empty() ? std::string("Native") : module_name;
    const auto detected_mods = wse::platform::detect_mod_controls(*game_install, "Modules/" + resolved_mod, resolved_mod, &user);
    g_crouch_mod_supported.store(detected_mods.crouch_supported, std::memory_order_release);
    if (!detected_mods.buttons.empty() || detected_mods.crouch_supported) {
        report("mod-controls: " + detected_mods.summary_text() + "\n");
    }
    wse::recomp::shim::RecompInputHub::shared().apply_detected_mod_controls(detected_mods);
    if (!detected_mods.buttons.empty() || detected_mods.crouch_supported) {
        if (hud) hud->ui_action("mod_controls_detected");
    }

    // Auto-enable the Cheats overlay menu in every scene when cheats are enabled in WSE2's
    // `rgl_config.ini` (`bCheatMode=true`) or legacy `rgl_config.txt` (`cheat_mode = 1`).
    {
        bool cheats_on = false;
        std::string rgl_cfg;
        auto check_cfg = [&](std::string_view rel_path, std::string_view key) {
            if (cheats_on) return;
            rgl_cfg.clear();
            if (user.read_text(std::string(rel_path), rgl_cfg)) {
                const std::string low = wse::platform::mod_detect_detail::to_lower_ascii(rgl_cfg);
                bool flag = false;
                if (wse::platform::mod_detect_detail::parse_ini_bool(low, key, flag) && flag) {
                    cheats_on = true;
                }
            }
        };
        check_cfg("Documents/Mount&Blade Warband WSE2/rgl_config.ini", "bcheatmode");
        check_cfg("Documents/Mount&Blade Warband WSE2/rgl_config.txt", "cheat_mode");
        check_cfg("Documents/Mount&Blade Warband/rgl_config.txt", "cheat_mode");
        wse::recomp::shim::RecompInputHub::shared().set_cheats_enabled(cheats_on);
        if (cheats_on) {
            report("cheats-menu: enabled (cheat mode active in config)\n");
        }
    }
    // WSE2 loads a texture when it is first drawn and unloads it after `iOnDemandTextureTimeout`
    // only with `bOnDemandTextures` on; off, it loads every texture at start (a heavy module's
    // GPU memory and load time). The launcher shows "on" when the key is missing, so say what the
    // game itself reads. While `[General] bFirstRun` is true (or missing), WSE2's first-run setup
    // (in WinMain, before `mbCoreGame::saveConfig`) overrides the key: off on any 64-bit system.
    {
        std::string cfg;
        std::string what;
        if (!user.read_text("Documents/Mount&Blade Warband WSE2/rgl_config.ini", cfg)) {
            what = "no rgl_config.ini (first-run setup turns it off on 64-bit)";
        } else {
            bool on = false;
            bool first_run = true;
            const std::string low = wse::platform::mod_detect_detail::to_lower_ascii(cfg);
            const bool has_key = wse::platform::mod_detect_detail::parse_ini_bool(low, "bondemandtextures", on);
            const bool has_first = wse::platform::mod_detect_detail::parse_ini_bool(low, "bfirstrun", first_run);
            what = has_key ? (on ? "on" : "off") : "not in rgl_config.ini";
            what += std::string(", bFirstRun=") + (has_first ? (first_run ? "true" : "false") : "missing");
            if (!has_first || first_run) what += " (first-run setup will turn it off on 64-bit)";
        }
        report("textures on demand: " + what + "\n");
    }

    bool base_fonts = false;
    std::string game_language = "en";
    // Sync the launcher's chosen game language (`filesDir/config/performance.json`) into the file
    // the game reads at startup and writes from its own options: `mbBasicGame::getAppDataPath`
    // (read in 1.1.5.8 and 1.1.5.9), not the game folder, where 0.1.25 and before put it.
    // Only written when the launcher's choice changed since the last start, so a language picked in
    // the game's own options is not overwritten.
    {
        constexpr std::string_view kLanguageFile = "AppData/Roaming/Mount&Blade Warband WSE2/language.txt";
        const auto read_game_language = [kLanguageFile] {
            std::string lang;
            if (!user.read_text(kLanguageFile, lang)) return std::string();
            const auto first = lang.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) return std::string();
            lang = lang.substr(first, lang.find_first_of(" \t\r\n", first) - first);
            for (char& ch : lang) {
                if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
            }
            return lang;
        };
        wse::platform::HostVfs config_vfs(files_root.empty() ? user_root : files_root);
        wse::platform::PerformanceSettings perf{};
        std::string perf_err;
        const bool loaded = wse::platform::load_performance_settings(config_vfs, perf, &perf_err);
        if (!loaded) {
            if (config_vfs.is_file(wse::platform::performance_settings_vfs_path())) {
                report("language: failed to read config/performance.json (" + perf_err + ")\n");
            }
        } else {
            base_fonts = perf.base_fonts_enabled;
            // A folder with only WSE2's own texts would show "STR NOT FOUND" everywhere: English until
            // a translation is copied in, as the launcher says.
            const std::string chosen =
                wse::platform::is_partial_warband_language(*game_install, "", perf.language) ? "en" : perf.language;
            constexpr std::string_view kSyncedPath = "config/game_language_set.txt";
            std::string last_synced;
            (void)config_vfs.read_text(kSyncedPath, last_synced);
            bool synced = true;
            if (wse::platform::perf_detail::should_write_game_language(
                    chosen, last_synced, read_game_language())) {
                (void)wse::platform::make_parent_dirs(user, kLanguageFile);
                const std::span<const std::uint8_t> lang_bytes(
                    reinterpret_cast<const std::uint8_t*>(chosen.data()),
                    chosen.size());
                if (user.write_file(kLanguageFile, lang_bytes)) {
                    report("language: synced '" + chosen + "' to the game's language.txt\n");
                } else {
                    synced = false;
                    report("language: failed to write the game's language.txt\n");
                }
            }
            if (synced && last_synced != chosen) {
                (void)wse::platform::make_parent_dirs(config_vfs, kSyncedPath);
                (void)config_vfs.write_text(kSyncedPath, chosen);
            }
        }
        // Set the Win32 ANSI code page (CP_ACP / GetACP) from the effective language.txt so
        // CP1251 (ru), CP1250 (pl/cs/...), CP1253 (el), and CP1254 (tr) decode cleanly in-game.
        {
            const std::string eff_lang = read_game_language();
            if (!eff_lang.empty()) game_language = eff_lang;
            const std::uint32_t acp = wse::recomp::shim::ansi_code_page_for_language(eff_lang);
            wse::recomp::shim::set_active_ansi_code_page(acp);
            report("language: effective='" + (eff_lang.empty() ? std::string("en") : eff_lang) +
                   "' cp_acp=" + std::to_string(acp) + "\n");
        }
    }

    wse::recomp::StartupOptions o;
    o.strict_tso = g_strict_tso;
    o.profile_in = g_profile_in;
    if (o.profile_in.empty()) {
        std::error_code pec;
        const fs::path default_pgo = user_root / "wse_pgo.txt";
        if (fs::is_regular_file(default_pgo, pec)) {
            o.profile_in = default_pgo.string();
        }
    }
    o.profile_out = g_profile_out;
    o.crash_report_path = g_crash_report_path.empty() ? (user_root / "crash_report.txt").string() : g_crash_report_path;
    // The translated-code symbol map is for profiling only (tools/symbolize_perf.py): it costs a
    // file append per batch load and keeps every batch's symbol table, so it is written only when
    // `<work>/symmap.enable` exists (adb: `run-as org.wse2.android touch files/.../r4/symmap.enable`).
    {
        std::error_code sec;
        if (fs::exists(work / "symmap.enable", sec)) {
            const std::string sym_map_path = (work / "translated_syms.map").string();
            if (wse::recomp::LoadedCode::set_sym_map_path(sym_map_path,
                                                          module_name.empty() ? std::string("Native") : module_name)) {
                report("symmap: " + sym_map_path + "\n");
            }
        } else {
            wse::recomp::LoadedCode::set_sym_map_path({});
        }
    }
    // The script fast path (`script_fast_path.h`): `<work>/script_fast.off` turns it off,
    // `<work>/script_shadow.enable` runs it in shadow mode (both checked; adb run-as touch).
    {
        std::error_code fec;
        if (fs::exists(work / "script_fast.off", fec)) {
            o.script_fast = 0;
        } else if (fs::exists(work / "script_shadow.enable", fec)) {
            o.script_fast = 2;
        }
        // `<work>/script_block.off` turns off only the host statement-block executor (`script_block.h`).
        if (fs::exists(work / "script_block.off", fec)) o.script_block = 0;
        // `<work>/heap_oob.on` (or `heap_oob.enable`) opts into out-of-band HeapAlloc headers for
        // blocks >= 1 KiB with a 16-byte tail guard (OFF by default for soak testing).
        const bool heap_oob = fs::exists(work / "heap_oob.on", fec) || fs::exists(work / "heap_oob.enable", fec);
        wse::recomp::shim::Memory::default_oob_headers().store(heap_oob, std::memory_order_relaxed);
        wse::recomp::shim::Memory::default_oob_tail_guard().store(wse::recomp::shim::Memory::kDefaultTailGuard,
                                                                  std::memory_order_relaxed);
        if (heap_oob) report("heap_oob: enabled (tail_guard=16 B)\n");
    }
    if (hud) hud->update("Reading the game…");
    if (!game_install->read_file("mb_warband_wse2_x64.exe", o.exe) ||
        !game_install->read_file("lua5164.dll", o.lua) ||
        !game_install->read_file("mb_warband_wse2_x64.pdb", o.pdb)) {
        report("setup: mb_warband_wse2_x64.exe, lua5164.dll and mb_warband_wse2_x64.pdb must be in the install's root\n"
               "RESULT setup-error\n");
        if (hud) hud->update("WSE2 isn't installed in this Warband folder.");
        return wse::recomp::kStartupSetupError;
    }

    // Resolve live PDB globals (`g_gameScreen` and `rglConfig::General::bCheatMode`) for automatic
    // per-scene touch layout switching and live cheat-menu detection (without touching r4_startup.cpp).
    {
        wse::recomp::PeImage pe{};
        std::vector<wse::recomp::PdbPublic> publics;
        std::string pdb_err;
        if (wse::recomp::parse_pe(o.exe.data(), o.exe.size(), pe, &pdb_err) &&
            wse::recomp::read_pdb_publics(o.pdb.data(), o.pdb.size(), publics, nullptr, &pdb_err)) {
            if (auto va = wse::recomp::pdb_public_va(publics, "?g_gameScreen@@3VmbGameScreen@@A",
                                                     pe.sections, pe.image_base)) {
                g_va_game_screen.store(*va, std::memory_order_release);
            }
            if (auto va = wse::recomp::pdb_public_va(publics, "?bCheatMode@General@rglConfig@@2_NA",
                                                     pe.sections, pe.image_base)) {
                g_va_cheat_mode.store(*va, std::memory_order_release);
            }
            if (auto va = wse::recomp::pdb_public_va(publics, "?g_mission@@3PEAVmbMission@@EA",
                                                     pe.sections, pe.image_base)) {
                g_agent_size.store(wse::recomp::script_fast::agent_size_for_mission_va(*va), std::memory_order_relaxed);
                g_va_mission.store(*va, std::memory_order_release);
            }
            if (auto va = wse::recomp::pdb_public_va(publics, "?updateUse@mbTacticalWindow@@QEAAXXZ",
                                                     pe.sections, pe.image_base)) {
                const auto rva = static_cast<std::uint32_t>(*va - pe.image_base);
                std::size_t n = 0x3000U;
                const std::uint8_t* code = nullptr;
                while (n >= 0x400U && (code = pe.file_ptr(o.exe.data(), o.exe.size(), rva, n)) == nullptr) n /= 2U;
                g_use_state_off.store(wse::recomp::shim::use_state_offset_from_code(code, code != nullptr ? n : 0U, 0x3f0U),
                                      std::memory_order_relaxed);
            }
        }
    }
    o.install = game_install;
    o.user = &user;
    o.so_dir = (work / "so").string();
    o.module = module_name.empty() ? std::string("Native") : module_name;
    wse::recomp::shim::base_font_language() = base_fonts ? game_language : std::string();
    if (base_fonts) report("fonts: the game's own font instead of the module's (language " + game_language + ")\n");
    o.jobs = static_cast<unsigned>(jobs < 1 ? 1 : jobs);
    o.opt = 2;
    o.quiet = false;
    o.frame_limit = frames <= 0 ? 0 : static_cast<std::uint64_t>(frames);
    o.log = report;
    o.on_text_focus = [hud](bool focused) {
        if (hud) hud->ui_action(focused ? "text_focus_on" : "text_focus_off");
    };
    o.progress = [hud](const std::string& image, std::size_t done, std::size_t total) {
        std::ofstream(g_progress_path) << image << " " << done << " " << total << "\n";
        if (hud && total > 0 && done < total) {
            hud->update("Preparing the game: " + std::to_string(done) + " of " + std::to_string(total));
        } else if (hud && total > 0 && done == total) {
            hud->update("Loading Warband…");
        }
    };
    report(wse::recomp::cpu::describe(wse::recomp::cpu::topology()) + "\n");
    report(std::to_string(o.jobs) + " translation threads, -O2, module " + o.module +
           (o.frame_limit == 0 ? std::string(", live run (no frame limit)\n")
                               : (", stop after " + std::to_string(o.frame_limit) + " frames\n")));
    // The shared phone target (the one a PC prepares batches for) whenever this CPU has LSE and
    // RCpc. `lifter_llvm.cpp` now asks the kernel itself (LLVM 18's host feature list never
    // reports "rcpc", seen on the user's Cortex-A78 phone, 2026-11-22); this stays as the same
    // check made explicitly, so the target never depends on which side runs first.
    const unsigned long hwcap = getauxval(AT_HWCAP);
    if ((hwcap & kHwcapAtomics) != 0 && (hwcap & kHwcapLrcpc) != 0) {
        wse::recomp::set_code_target(wse::recomp::portable_android_target());
    }
    if (hud) hud->update("Loading Warband (" + o.module + ")…");
    // This thread runs the game: it was started with R4Native.GAME_STACK_BYTES; record its bounds
    // and give it an alternate signal stack (wse/recomp/host_stack.h).
    wse::recomp::prepare_current_host_thread();
    return wse::recomp::run_startup(o);  // returns only when nothing could be started
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL Java_org_wse2_android_launcher_R4Native_nativeRun(JNIEnv* env, jclass, jobject bridge,
                                                                                    jstring jcopy_dir, jstring jwork_dir,
                                                                                    jstring jmodule, jint jobs, jlong frames) {
    g_strict_tso = false;
    g_profile_in.clear();
    g_profile_out.clear();
    g_crash_report_path.clear();
    namespace fs = std::filesystem;
    const fs::path work = fs::path(jstring_to_utf8(env, jwork_dir)) / "r4";
    std::error_code ec;
    fs::create_directories(work, ec);
    g_report.open((work / "report.txt").string());
    g_progress_path = (work / "progress.txt").string();
    wse::recomp::shim::D3d9::created_hook() = nullptr;
    g_d3d9_shim.store(nullptr, std::memory_order_release);
    wse::recomp::shim::User32::created_hook() = nullptr;
    wse::recomp::shim::SystemDlls::created_hook() = nullptr;
    wse::recomp::shim::FmodSteam::created_hook() = nullptr;
    return run_startup_common(env, bridge, jstring_to_utf8(env, jcopy_dir), work, jstring_to_utf8(env, jmodule),
                              jobs, frames, nullptr);
}

extern "C" JNIEXPORT jint JNICALL Java_org_wse2_android_launcher_R4Native_nativeRunVulkan(
    JNIEnv* env, jclass, jobject bridge, jstring jcopy_dir, jstring jwork_dir, jstring jmodule, jint jobs,
    jlong frames, jobject jsurface, jstring jdriver_mode, jstring jcustom_icd_path, jstring jnative_lib_dir,
    jstring jshader_cache_dir, jint max_texture_size, jfloat sharpness, jboolean fxaa, jfloat target_fps,
    jboolean custom_driver_shared_buffers, jboolean strict_tso, jstring jprofile_in, jstring jprofile_out,
    jstring jcrash_report_path, jobject jhud_listener) {
    g_strict_tso = (strict_tso == JNI_TRUE);
    g_profile_in = jstring_to_utf8(env, jprofile_in);
    g_profile_out = jstring_to_utf8(env, jprofile_out);
    g_pgo_battle_only.store(!g_profile_out.empty(), std::memory_order_relaxed);
    g_pgo_armed = !g_profile_out.empty();  // run_startup arms the timer when it records
    g_crash_report_path = jstring_to_utf8(env, jcrash_report_path);
    namespace fs = std::filesystem;
    const fs::path work = fs::path(jstring_to_utf8(env, jwork_dir)) / "r4";
    std::error_code ec;
    fs::create_directories(work, ec);
    g_report.open((work / "report.txt").string());
    start_memory_logger();
    g_progress_path = (work / "progress.txt").string();
    g_reported_driver_summary.store(false);
    g_saved_menu_cache.store(false);
    g_cache_seen_pips = 0U;
    g_cache_saved_pips = 0U;
    g_cache_seen_frame = 0U;
    g_finished_report.store(false);
    g_notified_first_frame.store(false);

    JavaVM* vm = nullptr;
    (void)env->GetJavaVM(&vm);
    auto hud = std::make_shared<HudNotifier>(vm, env, jhud_listener);

    const std::string mode_str = jstring_to_utf8(env, jdriver_mode);
    const std::string custom_icd = jstring_to_utf8(env, jcustom_icd_path);
    const std::string native_lib_dir = jstring_to_utf8(env, jnative_lib_dir);
    const std::string shader_cache_dir = jstring_to_utf8(env, jshader_cache_dir);
    wse::platform::DriverMode mode = wse::platform::DriverMode::system;
    (void)wse::platform::parse_driver_mode(mode_str, mode);
    const std::string drv_label(driver_label(mode));

    report("r5a-vulkan: mode=" + std::string(wse::platform::driver_mode_name(mode)) +
           " max_tex=" + std::to_string(std::max<jint>(0, max_texture_size)) + "\n");
    hud->update("Starting " + drv_label + "…");

    auto loader = std::make_shared<wse::platform::VulkanDriverLoader>();
    std::string vk_err;
    bool loaded = false;
    if (mode != wse::platform::DriverMode::system) {
        if (custom_icd.empty()) {
            report("vulkan: custom GPU driver '" + drv_label +
                   "' is selected, but no driver package has been imported yet.\n"
                   "Use Advanced > Import driver package first, or switch GPU Driver to System Vulkan.\n"
                   "RESULT setup-error\n");
            hud->update("Import the " + drv_label + " driver in the app first.");
            return wse::recomp::kStartupSetupError;
        }
        (void)wse::platform::apply_mesa_driver_environment(mode, shader_cache_dir);
        std::string hw_stub = native_lib_dir.empty() ? std::string("libpanvk_hw.so")
                                                     : (native_lib_dir + "/libpanvk_hw.so");
        if (::access(hw_stub.c_str(), R_OK) != 0) {
            hw_stub = "libpanvk_hw.so";
        }
        report("vulkan: loading custom ICD " + custom_icd + " (hw_stub=" + hw_stub + ")\n");
        loaded = loader->load_custom_driver(mode, custom_icd, hw_stub, &vk_err);
    } else {
        loaded = loader->load_system(&vk_err);
    }
    if (!loaded) {
        report("vulkan: driver load failed: " + vk_err + "\nRESULT vulkan-error\n");
        hud->update(drv_label + " couldn't start: " + vk_err);
        return wse::recomp::kStartupSetupError;
    }

    wse::platform::VulkanDriverProbeResult probe{};
    if (!loader->probe_and_create_device(probe)) {
        report("vulkan: probe/device failed: " + probe.error + "\nRESULT vulkan-error\n");
        hud->update("The graphics driver couldn't start: " + probe.error);
        return wse::recomp::kStartupSetupError;
    }

    report("vulkan-probe: mode=" + std::string(wse::platform::driver_mode_name(probe.mode)) +
           " device=" + probe.device_name +
           " api=" + wse::platform::format_vulkan_version(probe.api_version) +
           " driver=" + wse::platform::format_vulkan_version(probe.driver_version) +
           " direct_icd=" + (probe.used_direct_icd ? "yes" : "no") +
           " hal=" + (probe.used_hal_module ? "yes" : "no") +
           " bc=" + (probe.texture_compression_bc ? "yes" : "no") +
           " wsi=" + (probe.supports_android_surface_wsi ? "yes" : "no") +
           " swapchain=" + (probe.swapchain_extension_enabled ? "yes" : "no") +
           " ahb=" + (probe.ahb_external_memory_enabled ? "yes" : "no") +
           " foreign_q=" + (probe.queue_family_foreign_enabled ? "yes" : "no") +
           " ext_sem_fd=" + (probe.external_semaphore_fd_enabled ? "yes" : "no") +
           (probe.presentation_note.empty() ? std::string{} : (" note=" + probe.presentation_note)) + "\n");

    ANativeWindow* init_win = (jsurface != nullptr) ? ANativeWindow_fromSurface(env, jsurface) : nullptr;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        if (g_surface_told) {  // the surface changed, or went away, while the game was starting
            if (init_win != nullptr) ANativeWindow_release(init_win);
            init_win = g_pending_window;
            g_pending_window = nullptr;
            g_surface_told = false;  // from here on: told again before the backend is there (below)
        }
        // `g_activity_paused` stays as the activity last set it: the player may have left already.
        const std::lock_guard<std::mutex> pause_lock(g_pause_m);
        g_has_surface = (init_win != nullptr);
        g_shutting_down = false;
        g_paused_duration = std::chrono::steady_clock::duration::zero();
    }

    // Display shape: the game draws at the screen's own aspect (20:9 phone, 16:9 display, 16:10 /
    // 4:3 tablet) when the shims report it as the desktop; without a window it stays 1920 x 1080.
    if (init_win != nullptr) {
        const int sw = ANativeWindow_getWidth(init_win);
        const int sh = ANativeWindow_getHeight(init_win);
        wse::recomp::shim::set_screen_size(sw, sh);
    }
    {
        const auto sz = wse::recomp::shim::screen_size();
        wse::recomp::shim::RecompInputHub::shared().set_screen_size(sz.width, sz.height);
    }
    {
        const std::lock_guard<std::mutex> lock(g_audio_m);
        g_active_hud = hud;
    }
    wse::recomp::shim::RecompInputHub::shared().set_ui_action_sink([hud](std::string_view act) {
        if (hud) hud->ui_action(act);
    });
    wse::recomp::shim::Files::on_save_failed.store([] {
        report("save: could not write the savegame (storage full?)\n");
        std::shared_ptr<HudNotifier> to;
        {
            const std::lock_guard<std::mutex> lock(g_audio_m);
            to = g_active_hud;
        }
        if (to) to->ui_action("save_failed");
    }, std::memory_order_release);
    report("screen: " + std::to_string(wse::recomp::shim::screen_size().width) + "x" +
           std::to_string(wse::recomp::shim::screen_size().height) + "\n");

    wse::platform::VulkanD3d9Config cfg{};
    cfg.build_touch_overlay = [](wse::platform::GeometryFrame& out_frame, std::uint32_t w, std::uint32_t h) {
        return wse::recomp::shim::RecompInputHub::shared().build_overlay_geometry(out_frame, w, h);
    };
    cfg.query_menu_zoom = []() -> std::array<float, 3> {
        const auto mv = wse::recomp::shim::RecompInputHub::shared().menu_zoom_view();
        return {mv.zoom, mv.pan_x, mv.pan_y};
    };
    cfg.pipeline_cache_path = (work / "r5_pipeline_cache.bin").string();
    cfg.spirv_cache_dir = (work / "spirv").string();
    {
        const std::filesystem::path tex_cache_dir = work / "texcache";
        std::error_code tex_ec;
        std::filesystem::create_directories(tex_cache_dir, tex_ec);
        cfg.texture_cache_dir = tex_cache_dir.string();
    }
    cfg.max_texture_size = static_cast<std::uint32_t>(std::max<jint>(0, max_texture_size));
    cfg.perf_mode_file = (work / "perfmode").string();  // perf test modes, see VulkanD3d9Config
    cfg.on_perf_mode = [](std::uint32_t mode) { wse::recomp::game_native::opt::prefetch_on = (mode & 128U) == 0U; };
    // Diagnostics, `<work>/drawcensus.enable`: pixels, draws and triangles per kind of draw.
    {
        std::error_code cec;
        if (std::filesystem::exists(work / "drawcensus.enable", cec)) {
            cfg.draw_census = true;
            report("draw census: on\n");
        }
    }
    // Diagnostics, `<work>/shaderdump.enable`: every translated shader's GLSL into <work>/shaders.
    {
        std::error_code sec;
        if (std::filesystem::exists(work / "shaderdump.enable", sec)) {
            const std::filesystem::path dir = work / "shaders";
            std::filesystem::create_directories(dir, sec);
            cfg.shader_dump_dir = dir.string();
            report("shaders: translated GLSL written to " + cfg.shader_dump_dir + "\n");
        }
    }
    // Test switch, `<work>/etc2.off` (adb run-as touch): BC3 (DXT5) textures load uncompressed
    // (RGBA8, at most 512 pixels) instead of converted to ETC2, to tell a conversion fault from a
    // drawing one; other textures stay ETC2. Every texture as RGBA8 ran a 6 GB phone out of memory.
    {
        std::error_code eec;
        if (std::filesystem::exists(work / "etc2.off", eec)) {
            cfg.rgba8_bc3 = true;
            report("textures: etc2.off present, DXT5 textures load uncompressed (RGBA8), at most 512 pixels\n");
        }
    }
    cfg.native_window = init_win;
    cfg.custom_driver_shared_buffers = (custom_driver_shared_buffers == JNI_TRUE);
    const float resolved_target_fps = std::clamp(static_cast<float>(target_fps), 30.0F, 120.0F);
    cfg.target_fps = resolved_target_fps;
    cfg.sharpness = std::max(0.0F, static_cast<float>(sharpness));
    cfg.fxaa = (fxaa == JNI_TRUE);
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        const auto target_ns = static_cast<std::int64_t>(1'000'000'000.0 / static_cast<double>(resolved_target_fps));
        g_adpf_session = wse::platform::android_perf::PerformanceHintSession::create(target_ns);
        if (!g_adpf_session) {
            (void)wse::platform::android_perf::raise_current_thread_priority();
        }
    }
    auto adpf_render_registered = std::make_shared<std::atomic<bool>>(false);
    cfg.on_frame_presented = [hud, drv_label, adpf_render_registered](std::uint64_t frame, double inst_fps, double avg_fps,
                                              std::string_view present_path) {
        if (hud && !g_notified_first_frame.exchange(true)) {
            hud->ui_action("first_frame");
        }
        wse::recomp::game_native::opt::apply_frame_limit();
        std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
        wse::platform::VulkanD3d9Backend::FrameTimings cur_ft{};
        {
            const std::lock_guard<std::mutex> lock(g_vk_m);
            bk = g_vk_backend;
            if (!adpf_render_registered->exchange(true)) {
                if (g_adpf_session) {
                    (void)g_adpf_session->add_current_thread();
                } else {
                    (void)wse::platform::android_perf::raise_current_thread_priority();
                }
            }
            if (bk) {
                cur_ft = bk->last_frame_timings();
                if (g_adpf_session && cur_ft.cpu_ms > 0.0) {
                    // ADPF wants the work duration, not the frame interval: a frame that waits for
                    // vsync or the frame cap would always look exactly on target.
                    g_adpf_session->report_actual(static_cast<std::int64_t>(cur_ft.cpu_ms * 1e6));
                }
            }
        }
        if (bk && !g_reported_driver_summary.exchange(true)) {
            report(bk->report().format_summary() + "\n");
        }
        if (bk && frame >= kMenuStartFrame && !g_saved_menu_cache.exchange(true)) {
            bk->flush_pipeline_cache();
            g_cache_saved_pips = bk->cached_pipeline_count();
#if defined(__ANDROID__) && defined(M_PURGE)
            // Reclaim Scudo allocator slack accumulated during startup/BRF/texture load.
            (void)mallopt(M_PURGE, 0);
#endif
        }
        if (bk && frame >= kMenuStartFrame) {
            const std::size_t pips = bk->cached_pipeline_count();
            if (pips != g_cache_seen_pips) {
                g_cache_seen_pips = pips;
                g_cache_seen_frame = frame;
            } else if (pips > g_cache_saved_pips && frame - g_cache_seen_frame >= kPipelineSettleFrames) {
                g_cache_saved_pips = pips;
                save_pipeline_cache_async(bk);
            }
        }

        const auto now = std::chrono::steady_clock::now();
        {
            static ThermalProbe thermal_probe{};
            static auto last_thermal_tp = std::chrono::steady_clock::time_point::min();
            if (bk && (last_thermal_tp == std::chrono::steady_clock::time_point::min() ||
                       std::chrono::duration<double>(now - last_thermal_tp).count() >= 2.0)) {
                last_thermal_tp = now;
                bk->set_thermal_status(thermal_probe.poll());
            }
        }
        double menu_avg = 0.0;
        double max_frame_ms = 0.0;
        double frame_wall_ms = 0.0;
        std::size_t pip_total = 0U;
        std::size_t pip_new = 0U;
        bool should_log = false;
        bool should_hud = false;
        const std::size_t cur_pip_total = bk ? bk->cached_pipeline_count() : 0U;
        {
            const std::lock_guard<std::mutex> lock(g_stats_m);
            if (frame <= 1U) {
                g_last_present_tp = now;
                g_interval_max_frame_ms = 0.0;
                g_last_pip_total = 0U;
            } else {
                if (g_last_present_tp != std::chrono::steady_clock::time_point::min()) {
                    const double dt_ms = std::chrono::duration<double, std::milli>(now - g_last_present_tp).count();
                    frame_wall_ms = dt_ms;
                    if (dt_ms > g_interval_max_frame_ms) g_interval_max_frame_ms = dt_ms;
                }
                g_last_present_tp = now;
            }
            g_frames_presented = frame;
            g_last_inst_fps = inst_fps;
            g_last_avg_fps = avg_fps;
            if (frame >= kMenuStartFrame) {
                if (!g_menu_started) {
                    g_menu_started = true;
                    g_menu_start_tp = now;
                } else {
                    const double ms = std::chrono::duration<double>(now - g_menu_start_tp).count();
                    if (ms >= 0.25) {
                        g_menu_avg_fps = static_cast<double>(frame - kMenuStartFrame) / ms;
                    }
                }
            }
            menu_avg = g_menu_avg_fps;
            const bool milestone = (frame == 1U || frame == 60U || frame == 250U || frame == 500U ||
                                    frame == 1000U || frame == kMenuStartFrame);
            if (milestone || std::chrono::duration<double>(now - g_last_log_tp).count() >= 2.0) {
                g_last_log_tp = now;
                max_frame_ms = g_interval_max_frame_ms;
                g_interval_max_frame_ms = 0.0;
                pip_total = cur_pip_total;
                if (pip_total < g_last_pip_total) g_last_pip_total = 0U;
                pip_new = pip_total - g_last_pip_total;
                g_last_pip_total = pip_total;
                should_log = true;
            }
            if (frame == 1U || std::chrono::duration<double>(now - g_last_hud_tp).count() >= 0.5) {
                g_last_hud_tp = now;
                should_hud = true;
            }
        }

        // Stutter spike attribution: for frames over 60 ms, split rt_cpu/d3d/vk/present and
        // identify the busiest thread in `/proc/self/task`. Rate-limited to <= 1 line per 0.5 s.
        static ThreadCpuSample proc_threads{};
        static bool prev_frame_valid = false;
        static std::uint64_t prev_frame_shim_ns = 0U, prev_frame_draw_ns = 0U;
        static std::uint64_t prev_frame_draws = 0U, prev_frame_mip_gens = 0U;
        static std::size_t prev_frame_pip_total = 0U;
        static double prev_frame_present_ms = 0.0;
        // Present's time that `shim_ns` has counted so far (each frame's Present is inside the
        // shim's total from the next frame on), so the `fps:` line's d3d_ms can leave it out.
        static double present_in_shim_ms = 0.0;
        static SelfThreadProcStats prev_frame_proc{};
        static wse::recomp::wait_stats::Snapshot prev_frame_waits{};
        static wse::recomp::wait_stats::WaitDetail interval_max_wait{};
        static auto last_spike_tp = std::chrono::steady_clock::time_point::min();
        const auto cur_ds = bk ? bk->draw_stats() : wse::platform::VulkanD3d9Backend::DrawStats{};
        const auto* cur_shim = g_d3d9_shim.load(std::memory_order_acquire);
        const std::uint64_t cur_shim_ns = cur_shim != nullptr ? cur_shim->shim_ns() : 0U;
        const SelfThreadProcStats cur_proc = read_self_thread_proc_stats();
        const wse::recomp::wait_stats::Snapshot cur_waits = wse::recomp::wait_stats::current_thread_snapshot();
        std::optional<wse::recomp::wait_stats::FrameWaits> cur_frame_waits;
        if (wse::recomp::wait_stats::has_frame_waits()) {
            cur_frame_waits = wse::recomp::wait_stats::take_frame_waits();
            for (std::size_t wi = 0; wi < cur_frame_waits->count; ++wi) {
                if (cur_frame_waits->items[wi].wait_ns > interval_max_wait.wait_ns) {
                    interval_max_wait = cur_frame_waits->items[wi];
                }
            }
        }
        if (frame <= 1U) {
            prev_frame_valid = false;
            interval_max_wait = {};
            sample_proc_threads(proc_threads, false);
        } else {
            if (prev_frame_valid && frame > 5U && frame_wall_ms > 60.0) {
                if (last_spike_tp == std::chrono::steady_clock::time_point::min() ||
                    std::chrono::duration<double>(now - last_spike_tp).count() >= 0.5) {
                    last_spike_tp = now;
                    sample_proc_threads(proc_threads, true);
                    // `on_frame_presented` runs inside `IDirect3DDevice9::Present`, before that
                    // call's `TimeInto` finishes, so `cur_shim_ns - prev_frame_shim_ns` includes
                    // the previous frame's `Present` and excludes this frame's `Present`. Subtract
                    // `prev_frame_present_ms` so `d3d_ms` is this frame's non-Present D3D9 work.
                    const double raw_d3d_ms =
                        cur_shim_ns >= prev_frame_shim_ns ? static_cast<double>(cur_shim_ns - prev_frame_shim_ns) / 1e6 : 0.0;
                    const double d_d3d_ms = std::max(0.0, raw_d3d_ms - prev_frame_present_ms);
                    const double d_vk_ms =
                        cur_ds.draw_ns >= prev_frame_draw_ns ? static_cast<double>(cur_ds.draw_ns - prev_frame_draw_ns) / 1e6 : 0.0;
                    const std::uint64_t d_draws = cur_ds.draws >= prev_frame_draws ? (cur_ds.draws - prev_frame_draws) : 0U;
                    const std::size_t d_pip = cur_pip_total >= prev_frame_pip_total ? (cur_pip_total - prev_frame_pip_total) : 0U;
                    const std::uint64_t d_mip =
                        cur_ds.mip_gens >= prev_frame_mip_gens ? (cur_ds.mip_gens - prev_frame_mip_gens) : 0U;
                    double spike_win_wait_ms = 0.0;
                    const std::string spike_waits = wse::recomp::wait_stats::format_top_waits(
                        prev_frame_waits, cur_waits, 1.0, spike_win_wait_ms);
                    const auto& self_meta = wse::recomp::wait_stats::current_thread_meta();
                    const int self_cpu = wse::recomp::wait_stats::current_cpu_core();
                    int self_nice = 0;
                    const bool self_nice_ok = wse::recomp::wait_stats::current_thread_nice(self_nice);
                    std::uint64_t self_aff = 0U;
                    const bool self_aff_ok = wse::recomp::wait_stats::current_thread_affinity_mask(self_aff);
                    char self_cpu_buf[24]{};
                    if (self_cpu < 0) {
                        std::snprintf(self_cpu_buf, sizeof(self_cpu_buf), "?");
                    } else {
                        std::snprintf(self_cpu_buf, sizeof(self_cpu_buf), "%d(%c)", self_cpu, core_speed_tag(self_cpu));
                    }
                    char self_aff_buf[24]{};
                    if (self_aff_ok) {
                        std::snprintf(self_aff_buf, sizeof(self_aff_buf), "0x%llx",
                                      static_cast<unsigned long long>(self_aff));
                    } else {
                        std::snprintf(self_aff_buf, sizeof(self_aff_buf), "?");
                    }
                    char self_buf[128]{};
                    std::snprintf(self_buf, sizeof(self_buf), "%s(tid=%ld,cpu=%s,nice=%s,aff=%s)",
                                  self_meta.name[0] != '\0' ? self_meta.name : "main", self_meta.host_tid, self_cpu_buf,
                                  self_nice_ok ? std::to_string(self_nice).c_str() : "?", self_aff_buf);
                    std::string sline = "spike: frame=" + std::to_string(frame) +
                                        " wall_ms=" + format_fixed1(frame_wall_ms) +
                                        " cpu_ms=" + format_fixed1(cur_ft.cpu_ms);
                    if (cur_ft.thread_cpu_ms >= 0.0) {
                        sline += " rt_cpu_ms=" + format_fixed1(cur_ft.thread_cpu_ms);
                    }
                    sline += " d3d_ms=" + format_fixed1(d_d3d_ms) +
                             " vk_ms=" + format_fixed1(d_vk_ms) +
                             " present_ms=" + format_fixed1(cur_ft.last_present_ms) +
                             " fence_ms=" + format_fixed1(cur_ft.last_fence_wait_ms);
                    if (cur_ft.gpu_ms >= 0.0) {
                        sline += " gpu_ms=" + format_fixed1(cur_ft.gpu_ms);
                    }
                    sline += " draws=" + std::to_string(d_draws) +
                             " pip_new=" + std::to_string(d_pip) +
                             " mipgen=" + std::to_string(d_mip);
                    if (cur_proc.faults_ok && prev_frame_proc.faults_ok) {
                        const std::uint64_t d_maj = cur_proc.majflt >= prev_frame_proc.majflt ? (cur_proc.majflt - prev_frame_proc.majflt) : 0U;
                        const std::uint64_t d_min = cur_proc.minflt >= prev_frame_proc.minflt ? (cur_proc.minflt - prev_frame_proc.minflt) : 0U;
                        sline += " majflt=" + std::to_string(d_maj) + " minflt=" + std::to_string(d_min);
                    }
                    if (cur_proc.ctxt_ok && prev_frame_proc.ctxt_ok) {
                        const std::uint64_t d_vcs = cur_proc.vcs >= prev_frame_proc.vcs ? (cur_proc.vcs - prev_frame_proc.vcs) : 0U;
                        const std::uint64_t d_nvcs = cur_proc.nvcs >= prev_frame_proc.nvcs ? (cur_proc.nvcs - prev_frame_proc.nvcs) : 0U;
                        sline += " vcs=" + std::to_string(d_vcs) + " nvcs=" + std::to_string(d_nvcs);
                    }
                    sline += " win_wait_ms=" + format_fixed1(spike_win_wait_ms) +
                             " waits=" + spike_waits +
                             " self=" + std::string(self_buf) +
                             " busiest=" + proc_threads.busiest_name + "(" + format_fixed1(proc_threads.busiest_ms) + "ms)\n";
                    if (cur_frame_waits && cur_frame_waits->count > 0U) {
                        auto sorted = cur_frame_waits->items;
                        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(cur_frame_waits->count),
                                  [](const wse::recomp::wait_stats::WaitDetail& a,
                                     const wse::recomp::wait_stats::WaitDetail& b) { return a.wait_ns > b.wait_ns; });
                        const std::size_t nshow = std::min<std::size_t>(cur_frame_waits->count, 5U);
                        for (std::size_t wi = 0; wi < nshow; ++wi) {
                            sline += "spike_wait: frame=" + std::to_string(frame) + " #" + std::to_string(wi + 1U) +
                                     "/" + std::to_string(cur_frame_waits->total_recorded) + " " +
                                     wse::recomp::wait_stats::format_wait_detail(sorted[wi], &core_speed_tag) + "\n";
                        }
                    }
                    report(sline);
                }
            } else if (should_log) {
                sample_proc_threads(proc_threads, false);
            }
            prev_frame_valid = true;
        }
        prev_frame_shim_ns = cur_shim_ns;
        prev_frame_draw_ns = cur_ds.draw_ns;
        prev_frame_draws = cur_ds.draws;
        prev_frame_mip_gens = cur_ds.mip_gens;
        prev_frame_pip_total = cur_pip_total;
        present_in_shim_ms += prev_frame_present_ms;
        prev_frame_present_ms = cur_ft.last_present_ms;
        prev_frame_proc = cur_proc;
        prev_frame_waits = cur_waits;

        if (should_log) {
            std::string line = "fps: frame=" + std::to_string(frame) +
                               " inst=" + format_fixed1(inst_fps) +
                               " avg=" + format_fixed1(avg_fps);
            if (menu_avg > 0.0) {
                line += " menu_avg=" + format_fixed1(menu_avg);
            }
            if (bk) {
                const auto& ft = cur_ft;
                line += " shaders=" + std::to_string(bk->compiled_shader_count()) + "/" +
                        std::to_string(bk->failed_shader_count()) +
                        " pipelines=" + std::to_string(pip_total) +
                        " pip_new=" + std::to_string(pip_new) +
                        " max_frame_ms=" + format_fixed1(max_frame_ms) +
                        " cpu_ms=" + format_fixed1(ft.cpu_ms);
                // Work per frame since the previous line: draws, game render passes (each loads and
                // stores its targets on a tile-based GPU), and D3D9 COM calls through the shim.
                // Where the frame's CPU time goes, per frame since the previous line:
                //   rt_cpu_ms   CPU the presenting thread used (cpu_ms minus this: it waited)
                //   d3d_ms      inside the D3D9/D3DX shims (our layer, the draw calls included),
                //               without Present's wait for the GPU (that is present_ms)
                //   vk_ms       of which inside the Vulkan backend's draw calls
                //   proc_cpu_ms CPU all threads of the process used (the game's other threads)
                // The game's own code on the presenting thread is about rt_cpu_ms - d3d_ms.
                {
                    static std::uint64_t last_frame = 0, last_draws = 0, last_passes = 0, last_com = 0;
                    static std::uint64_t last_tris = 0, last_sk_draws = 0, last_sk_tris = 0;
                    static std::uint64_t last_ubo_vs = 0, last_pip_binds = 0, last_vb_binds = 0;
                    static std::uint64_t last_ubo_vs_bytes = 0;
                    static std::uint64_t last_shim_ns = 0, last_draw_ns = 0, last_mip_gens = 0;
                    static double last_proc_ms = -1.0, last_mip_gpu_ms = 0.0, last_present_in_shim_ms = 0.0;
                    static SelfThreadProcStats last_self_proc{};
                    static wse::recomp::wait_stats::Snapshot last_self_waits{};
                    const auto& ds = cur_ds;
                    const std::uint64_t com = cur_shim != nullptr ? cur_shim->com_calls() : 0U;
                    const std::uint64_t shim_ns = cur_shim_ns;
                    timespec pts{};
                    const double proc_ms = clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &pts) == 0
                                               ? static_cast<double>(pts.tv_sec) * 1000.0 + static_cast<double>(pts.tv_nsec) / 1e6
                                               : -1.0;
                    if (last_frame != 0U && frame > last_frame) {
                        const std::uint64_t nf = frame - last_frame;
                        double win_wait_ms_pf = 0.0;
                        const std::string top_waits = wse::recomp::wait_stats::format_top_waits(
                            last_self_waits, cur_waits, static_cast<double>(nf), win_wait_ms_pf);
                        line += " draws_pf=" + std::to_string((ds.draws - last_draws) / nf) +
                                " passes_pf=" + std::to_string((ds.render_passes - last_passes) / nf) +
                                " com_pf=" + std::to_string((com - last_com) / nf) +
                                " tris_pf=" + std::to_string((ds.triangles - last_tris) / nf) +
                                " sk_draws_pf=" + std::to_string((ds.skinned_draws - last_sk_draws) / nf) +
                                " sk_tris_pf=" + std::to_string((ds.skinned_triangles - last_sk_tris) / nf) +
                                " ubo_vs_pf=" + std::to_string((ds.ubo_uploads_vs - last_ubo_vs) / nf) +
                                " ubo_vs_kb_pf=" + std::to_string((ds.ubo_bytes_vs - last_ubo_vs_bytes) / nf / 1024U) +
                                " pip_pf=" + std::to_string((ds.pipeline_binds - last_pip_binds) / nf) +
                                " vb_pf=" + std::to_string((ds.vb_binds - last_vb_binds) / nf) +
                                " mipgen_pf=" + format_fixed2(static_cast<double>(ds.mip_gens - last_mip_gens) / static_cast<double>(nf)) +
                                " mipgen_gpu_ms=" + format_fixed2((ds.mip_gen_gpu_ms - last_mip_gpu_ms) / static_cast<double>(nf));
                        if (ft.thread_cpu_ms >= 0.0) line += " rt_cpu_ms=" + format_fixed1(ft.thread_cpu_ms);
                        const std::uint64_t d_shim_ns = shim_ns >= last_shim_ns ? (shim_ns - last_shim_ns) : 0U;
                        const double d3d_total_ms = static_cast<double>(d_shim_ns) / 1e6 -
                                                    (present_in_shim_ms - last_present_in_shim_ms);
                        line += " d3d_ms=" + format_fixed1(std::max(0.0, d3d_total_ms) / static_cast<double>(nf)) +
                                " vk_ms=" + format_fixed1(static_cast<double>(ds.draw_ns - last_draw_ns) / 1e6 / static_cast<double>(nf));
                        if (proc_ms >= 0.0 && last_proc_ms >= 0.0) {
                            line += " proc_cpu_ms=" + format_fixed1((proc_ms - last_proc_ms) / static_cast<double>(nf));
                        }
                        if (cur_proc.faults_ok && last_self_proc.faults_ok) {
                            const std::uint64_t d_maj = cur_proc.majflt >= last_self_proc.majflt ? (cur_proc.majflt - last_self_proc.majflt) : 0U;
                            const std::uint64_t d_min = cur_proc.minflt >= last_self_proc.minflt ? (cur_proc.minflt - last_self_proc.minflt) : 0U;
                            line += " majflt=" + std::to_string(d_maj) + " minflt=" + std::to_string(d_min);
                        }
                        if (cur_proc.ctxt_ok && last_self_proc.ctxt_ok) {
                            const std::uint64_t d_vcs = cur_proc.vcs >= last_self_proc.vcs ? (cur_proc.vcs - last_self_proc.vcs) : 0U;
                            const std::uint64_t d_nvcs = cur_proc.nvcs >= last_self_proc.nvcs ? (cur_proc.nvcs - last_self_proc.nvcs) : 0U;
                            line += " vcs=" + std::to_string(d_vcs) + " nvcs=" + std::to_string(d_nvcs);
                        }
                        line += " win_wait_ms=" + format_fixed1(win_wait_ms_pf) +
                                " waits=" + top_waits;
                    }
                    last_frame = frame;
                    last_draws = ds.draws;
                    last_passes = ds.render_passes;
                    last_com = com;
                    last_tris = ds.triangles;
                    last_sk_draws = ds.skinned_draws;
                    last_sk_tris = ds.skinned_triangles;
                    last_ubo_vs = ds.ubo_uploads_vs;
                    last_ubo_vs_bytes = ds.ubo_bytes_vs;
                    last_pip_binds = ds.pipeline_binds;
                    last_vb_binds = ds.vb_binds;
                    last_shim_ns = shim_ns;
                    last_present_in_shim_ms = present_in_shim_ms;
                    last_draw_ns = ds.draw_ns;
                    last_mip_gens = ds.mip_gens;
                    last_mip_gpu_ms = ds.mip_gen_gpu_ms;
                    last_proc_ms = proc_ms;
                    last_self_proc = cur_proc;
                    last_self_waits = cur_waits;
                }
                if (ft.gpu_ms >= 0.0) {
                    line += " gpu_ms=" + format_fixed1(ft.gpu_ms);
                }
                // GPU time from fence completion (custom drivers' timestamps can read far too low),
                // and the size the window gets.
                if (ft.gpu_busy_ms >= 0.0) {
                    line += " gpu_busy_ms=" + format_fixed1(ft.gpu_busy_ms);
                }
                if (ft.output_width != 0U) {
                    line += " out=" + std::to_string(ft.output_width) + "x" + std::to_string(ft.output_height);
                }
                // Where present() itself spends the frame (averaged over ~0.5 s).
                line += " present_ms=" + format_fixed1(ft.present_ms) + " fence_ms=" + format_fixed1(ft.fence_wait_ms);
                if (ft.shown_fps >= 0.0) {  // CPU copy into the window
                    line += " shown=" + format_fixed1(ft.shown_fps) + " win_lock_ms=" + format_fixed1(ft.window_lock_ms) +
                            " win_copy_ms=" + format_fixed1(ft.window_copy_ms) +
                            " win_post_ms=" + format_fixed1(ft.window_post_ms) +
                            " present_thread=" + (ft.present_thread ? "1" : "0");
                }
                line += " thermal=" + std::string(wse::platform::thermal_status_name(ft.thermal));
            }
            line += " path=" + std::string(present_path) + "\n";
            // Where the time goes: install reads, texture preparation, the game thread's own CPU
            // time (this callback runs on it) and the whole app's CPU time, against wall time.
            {
                static const auto run_start = now;
                timespec ts{};
                const double game_cpu = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0
                                            ? static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9
                                            : 0.0;
                rusage ru{};
                double app_cpu = 0.0;
                if (getrusage(RUSAGE_SELF, &ru) == 0) {
                    app_cpu = static_cast<double>(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) +
                              static_cast<double>(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
                }
                std::chrono::steady_clock::duration paused_dur{};
                {
                    const std::lock_guard<std::mutex> lock(g_pause_m);
                    paused_dur = g_paused_duration;
                }
                const double wall_s =
                    std::max(0.0, std::chrono::duration<double>((now - run_start) - paused_dur).count());
                std::string load = "load: wall=" + format_fixed1(wall_s) +
                                   "s files=" + format_fixed1(static_cast<double>(g_file_ns.load()) / 1e9) + "s/" +
                                   std::to_string(g_file_count.load()) + "/" +
                                   std::to_string(g_file_bytes.load() >> 20) + "MiB";
                if (const auto* cache = g_install_cache.load(std::memory_order_acquire)) {
                    load += " copy_hits=" + std::to_string(cache->hits()) +
                            " copied=" + std::to_string(cache->copies()) + "/" +
                            std::to_string(cache->copied_bytes() >> 20) + "MiB";
                }
                if (bk) {
                    const auto tt = bk->texture_timings();
                    load += " textures=" + format_fixed1(tt.seconds) + "s/" + std::to_string(tt.textures) + "/" +
                            std::to_string(tt.bytes >> 20) + "MiB" +
                            " etc2=" + std::to_string(tt.etc2_textures) + "/" +
                            std::to_string(tt.etc2_cached) + "/" +
                            format_fixed1(tt.etc2_transcode_ms / 1000.0) + "s";
                }
                load += " game_cpu=" + format_fixed1(game_cpu) + "s app_cpu=" + format_fixed1(app_cpu) + "s\n";
                line += load;
            }
            if (interval_max_wait.wait_ns >= 1'000'000ULL) {
                line += "fps_wait: frame=" + std::to_string(frame) + " " +
                        wse::recomp::wait_stats::format_wait_detail(interval_max_wait, &core_speed_tag) + "\n";
            }
            interval_max_wait = {};
            report(line);
        }
        poll_guest_scene_and_cheats();
        if (should_hud && hud) {
            std::string pill = format_fixed1(inst_fps) + " FPS";
            if (bk) {
                const auto ft = bk->last_frame_timings();
                if (ft.cpu_ms > 0.0) {
                    pill += " · " + format_fixed1(ft.cpu_ms) + "ms";
                }
                // The GPU's real cost per frame: fence time when the game waited for the GPU.
                const double gpu_shown = std::max(ft.gpu_ms, ft.gpu_busy_ms);
                if (gpu_shown >= 0.0) {
                    pill += "/G:" + format_fixed1(gpu_shown) + "ms";
                }
                pill += "/P:" + format_fixed1(ft.present_ms) + "ms";  // inside present()
                // With the present thread, frames the window could not take in time are skipped:
                // say how many reach the screen when that differs from the game's frame rate.
                if (ft.shown_fps >= 0.0 && ft.shown_fps < inst_fps - 1.0) {
                    pill += " · shown " + format_fixed1(ft.shown_fps);
                }
                if (ft.thermal != wse::platform::ThermalStatus::None) {
                    pill += " · " + std::string(wse::platform::thermal_status_name(ft.thermal));
                }
            }
            hud->update(pill);
        }
        bool did_pause = false;
        {
            std::unique_lock<std::mutex> lock(g_pause_m);
            if ((g_activity_paused || !g_has_surface) && !g_shutting_down) {
                const auto pause_t0 = std::chrono::steady_clock::now();
                g_pause_cv.wait(lock, [] {
                    return (!g_activity_paused && g_has_surface) || g_shutting_down;
                });
                g_paused_duration += std::chrono::steady_clock::now() - pause_t0;
                did_pause = true;
            }
        }
        if (did_pause) {
            {
                const std::lock_guard<std::mutex> lock(g_stats_m);
                g_last_present_tp = std::chrono::steady_clock::time_point::min();
            }
            prev_frame_valid = false;
            sample_proc_threads(proc_threads, false);
        }
    };

    auto vk_backend = std::make_shared<wse::platform::VulkanD3d9Backend>(loader, std::move(cfg));
    if (init_win != nullptr) {
        ANativeWindow_release(init_win);
        init_win = nullptr;
    }
    ANativeWindow* late_win = nullptr;
    bool surface_lost = false;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        g_vk_backend = vk_backend;
        late_win = g_pending_window;
        surface_lost = g_surface_told && late_win == nullptr;
        g_pending_window = nullptr;
        if (late_win != nullptr) {
            const std::lock_guard<std::mutex> pause_lock(g_pause_m);
            g_has_surface = true;
        }
    }
    if (late_win != nullptr) {
        const int lw = ANativeWindow_getWidth(late_win);
        const int lh = ANativeWindow_getHeight(late_win);
        if (lw > 0 && lh > 0) {
            wse::recomp::shim::set_screen_size(lw, lh);
            const auto sz = wse::recomp::shim::screen_size();
            wse::recomp::shim::RecompInputHub::shared().set_screen_size(sz.width, sz.height);
            // The touch surface stays the view's size (nativeSetSurfaceSize): with a capped
            // render size the window's buffer is smaller than the view the touches come from.
        }
        g_pause_cv.notify_all();
        vk_backend->set_native_window(late_win);
        ANativeWindow_release(late_win);
    } else if (surface_lost) {
        vk_backend->set_native_window(nullptr);  // it went away while the backend was made with it
    }

    // Wire XInput controller rumble into Android haptics when available.
    if (hud) {
        wse::recomp::shim::RecompInputHub::shared().set_rumble_sink(
            [hud](std::uint16_t left_motor, std::uint16_t right_motor) {
                const std::uint32_t peak = std::max<std::uint32_t>(left_motor, right_motor);
                if (peak < 2048U) return;
                const auto amp = static_cast<std::uint8_t>(std::clamp<std::uint32_t>(peak >> 8U, 1U, 255U));
                hud->haptic_pulse(30U, amp);
            });
    }

    // Hook into the R4/R5/R6 shims without modifying `r4_startup.cpp` (preserves translator_fingerprint).
    // `<work>/fxlog.enable` (adb run-as touch): the shim's "fx pass:" lines (`on_fx_note`).
    bool fx_log = false;
    {
        std::error_code fxe;
        fx_log = std::filesystem::exists(work / "fxlog.enable", fxe);
    }
    wse::recomp::shim::D3d9::created_hook() = [fx_dir = work / "fxcache", fx_log, hud](wse::recomp::shim::D3d9& d3d) {
        d3d.on_effect_unreadable = [hud](const std::string& path) {
            const std::size_t cut = path.find_last_of("/\\");
            const std::string name = cut == std::string::npos ? path : path.substr(cut + 1U);
            report("shaders: " + path + " could not be read, is empty or is damaged; without it the picture stays black\n");
            // The game's own shaders; a missing earlyz.fxo only turns one pass off.
            if (hud && wse::recomp::shim::files_detail::upper_utf8(name.substr(0U, 3U)) == "MB_") {
                hud->ui_action("shader_unreadable:" + name);
            }
        };
        const std::lock_guard<std::mutex> lock(g_vk_m);
        g_d3d9_shim.store(&d3d, std::memory_order_release);
        if (fx_log) d3d.on_fx_note = [](const std::string& line) { report(line); };
        if (g_vk_backend) d3d.backend = g_vk_backend.get();
        wse::platform::Vfs* const install = g_audio_install_vfs;  // the game's files; set before the game starts
        if (install != nullptr && !wse::recomp::shim::base_font_language().empty()) {
            d3d.replace_texture_file = [install](std::string p) {
                static constexpr std::string_view kRoot = "C:\\WSE2\\";
                if (wse::recomp::shim::files_detail::upper_utf8(p.substr(0U, kRoot.size())) == kRoot) p.erase(0U, kRoot.size());
                std::replace(p.begin(), p.end(), '\\', '/');
                return wse::recomp::shim::files_detail::base_font_rel(*install,
                                                                      wse::recomp::shim::base_font_language(), p);
            };
        }
        d3d.input_hub = &wse::recomp::shim::RecompInputHub::shared();
        // The game's post effects (HDR, depth of field, FXAA, SMAA), compiled on the PC
        // (tools/compile_post_effects.ps1, post_effect.h); the zip import puts them here.
        d3d.read_compiled_effect = [fx_dir](const std::string& name, std::vector<std::uint8_t>& bytes) {
            std::ifstream f(fx_dir / name, std::ios::binary);
            if (!f) return false;
            bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
            return !bytes.empty();
        };
    };
    wse::recomp::shim::User32::created_hook() = [](wse::recomp::shim::User32& u) {
        u.input_hub = &wse::recomp::shim::RecompInputHub::shared();
        wse::recomp::shim::RecompInputHub::shared().set_window_msg_sink(
            [&u](std::uint32_t msg, std::uint64_t wp, std::uint64_t lp) { (void)u.post_to_main(msg, wp, lp); });
    };
    wse::recomp::shim::SystemDlls::created_hook() = [](wse::recomp::shim::SystemDlls& sys) {
        sys.input_hub = &wse::recomp::shim::RecompInputHub::shared();
    };
    const bool audio_std = fs::exists(work / "audio_std.on", ec);
    wse::recomp::shim::FmodSteam::created_hook() = [audio_std](wse::recomp::shim::FmodSteam& fmod) {
        const std::lock_guard<std::mutex> lock(g_audio_m);
        g_active_fmod = &fmod;
        fmod.set_codec_backend(wse::asset::create_audio_codec_backend());
        fmod.set_master_volume(g_audio_master_volume);
        fmod.set_haptics_settings(g_haptics_cfg);
        wse::platform::Vfs* ivfs = g_audio_install_vfs;
        wse::platform::Vfs* uvfs = g_audio_user_vfs;
        fmod.read_file = [ivfs, uvfs](const std::string& path, std::vector<std::uint8_t>& out) -> bool {
            std::string p = path;
            std::string low = p;
            for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            static constexpr std::string_view kRoot = "c:\\wse2\\";
            if (low.rfind(kRoot, 0U) == 0U) p = p.substr(kRoot.size());
            for (char& c : p) {
                if (c == '\\') c = '/';
            }
            while (!p.empty() && p.front() == '/') p.erase(p.begin());
            return (ivfs != nullptr && ivfs->read_file(p, out)) || (uvfs != nullptr && uvfs->read_file(p, out));
        };
        fmod.on_slow_read = [](const std::string& name, std::uint64_t read_ns, std::size_t bytes) {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "audio_slow_read: %.2f ms (%zu KiB) %s\n",
                          static_cast<double>(read_ns) / 1e6, (bytes + 1023U) / 1024U, name.c_str());
            report(buf);
        };
        std::shared_ptr<HudNotifier> hud_cb = g_active_hud;
        fmod.on_haptic = [hud_cb](const wse::recomp::shim::CombatHapticPulse& pulse) {
            if (hud_cb && pulse.duration_ms > 0U && pulse.amplitude > 0U) {
                hud_cb->haptic_pulse(pulse.duration_ms, pulse.amplitude);
            }
        };
        g_aaudio_dev = std::make_unique<wse::platform::AAudioDevice>(!audio_std);
        fmod.on_device_recover = []() -> bool {
            return g_aaudio_dev && g_aaudio_dev->recover_if_needed();
        };
        bool initially_paused = false;
        {
            const std::lock_guard<std::mutex> plock(g_pause_m);
            initially_paused = g_activity_paused;
        }
        if (g_aaudio_dev->open(wse::platform::AudioDeviceSpec{48000U, 2U})) {
            fmod.set_audio_device(g_aaudio_dev.get(), true);
            report("audio: Android AAudio opened at " + std::to_string(g_aaudio_dev->spec().sample_rate) +
                   " Hz stereo (" + (audio_std ? "standard" : "low_latency") + ")\n");
        } else {
            // Start silent clock worker so FMOD channels & end callbacks still advance cleanly.
            fmod.start_worker();
            report("audio: AAudio open failed (continuing silent)\n");
        }
        if (initially_paused) {
            fmod.set_app_paused(true);
        }
    };

    return run_startup_common(env, bridge, jstring_to_utf8(env, jcopy_dir), work, jstring_to_utf8(env, jmodule),
                              jobs, frames, hud);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetSurface(JNIEnv* env, jclass,
                                                                                           jobject jsurface) {
    ANativeWindow* win = (jsurface != nullptr) ? ANativeWindow_fromSurface(env, jsurface) : nullptr;
    std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        g_surface_told = true;
        {
            const std::lock_guard<std::mutex> pause_lock(g_pause_m);
            g_has_surface = (win != nullptr);
        }
        g_pause_cv.notify_all();
        if (g_pending_window != nullptr) {
            ANativeWindow_release(g_pending_window);
            g_pending_window = nullptr;
        }
        bk = g_vk_backend;
        if (!bk) {
            g_pending_window = win;
            return;
        }
    }
    bk->set_native_window(win);
    if (win != nullptr) {
        ANativeWindow_release(win);
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetPaused(JNIEnv*, jclass,
                                                                                          jboolean paused) {
    const bool is_paused = (paused == JNI_TRUE);
    if (is_paused) {
        wse::recomp::shim::RecompInputHub::shared().release_all();
        std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
        {
            const std::lock_guard<std::mutex> lock(g_vk_m);
            bk = g_vk_backend;
        }
        save_pipeline_cache_async(bk);
    }
    {
        const std::lock_guard<std::mutex> lock(g_pause_m);
        g_activity_paused = is_paused;
    }
    {
        const std::lock_guard<std::mutex> lock(g_audio_m);
        if (g_active_fmod != nullptr) {
            g_active_fmod->set_app_paused(is_paused);
        }
    }
    g_pause_cv.notify_all();
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeReleaseInput(JNIEnv*, jclass) {
    wse::recomp::shim::RecompInputHub::shared().release_all();
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeFinishReport(JNIEnv*, jclass) {
    wse::recomp::flush_pgo_profile_now();
    {
        const std::lock_guard<std::mutex> lock(g_pause_m);
        g_shutting_down = true;
    }
    g_pause_cv.notify_all();
    if (g_finished_report.exchange(true)) return;
    {
        const std::lock_guard<std::mutex> lock(g_audio_m);
        if (g_active_fmod != nullptr) {
            // The mixer thread stops first: it may be running `on_device_recover` right now.
            g_active_fmod->stop_worker();
            g_active_fmod->set_device_recover(nullptr);
            g_active_fmod->set_audio_device(nullptr, false);
            g_active_fmod = nullptr;
        }
        if (g_aaudio_dev) {
            g_aaudio_dev->close();
            g_aaudio_dev.reset();
        }
    }

    std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        bk = g_vk_backend;
    }
    if (bk) {
        bk->flush_pipeline_cache();
        bk->set_native_window(nullptr);
        if (!g_reported_driver_summary.exchange(true) && bk->report().ok) {
            report(bk->report().format_summary() + "\n");
        }
    }

    std::uint64_t frames = 0U;
    double inst_fps = 0.0;
    double avg_fps = 0.0;
    double menu_fps = 0.0;
    {
        const std::lock_guard<std::mutex> lock(g_stats_m);
        frames = g_frames_presented;
        inst_fps = g_last_inst_fps;
        avg_fps = g_last_avg_fps;
        menu_fps = g_menu_avg_fps;
    }

    if (frames > 0U) {
        std::string summary = "r5a-summary: frames=" + std::to_string(frames) +
                              " inst_fps=" + format_fixed1(inst_fps) +
                              " avg_fps=" + format_fixed1(avg_fps);
        if (menu_fps > 0.0) summary += " menu_avg_fps=" + format_fixed1(menu_fps);
        if (bk) {
            summary += " path=" + bk->active_presentation_path() +
                       " shaders=" + std::to_string(bk->compiled_shader_count()) + "/" +
                       std::to_string(bk->failed_shader_count()) +
                       " pipelines=" + std::to_string(bk->cached_pipeline_count());
        }
        report(summary + "\nRESULT pass-r5a " + std::to_string(frames) + " frames\n");
    } else {
        report("RESULT stopped-r5a 0 frames\n");
    }
}

extern "C" JNIEXPORT jint JNICALL Java_org_wse2_android_launcher_R4Native_defaultTaskThreads(JNIEnv*, jclass) {
    return static_cast<jint>(wse::recomp::cpu::topology().game_processors) - 1;
}

extern "C" JNIEXPORT jlong JNICALL Java_org_wse2_android_launcher_R4Native_installCacheBytes(
    JNIEnv* env, jclass, jstring jwork_dir) {
    const std::string raw = jstring_to_utf8(env, jwork_dir);
    if (raw.empty()) return 0;
    const std::filesystem::path cache_root = std::filesystem::path(raw) / "r4" / "install-cache";
    return static_cast<jlong>(wse::platform::CachingVfs::disk_usage(cache_root));
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_wse2_android_launcher_R4Native_clearInstallCache(
    JNIEnv* env, jclass, jstring jwork_dir) {
    const std::string raw = jstring_to_utf8(env, jwork_dir);
    if (raw.empty()) return JNI_FALSE;
    const std::filesystem::path cache_root = std::filesystem::path(raw) / "r4" / "install-cache";
    return wse::platform::CachingVfs::clear(cache_root) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jlong JNICALL Java_org_wse2_android_launcher_R4Native_textureCacheBytes(
    JNIEnv* env, jclass, jstring jwork_dir) {
    const std::string raw = jstring_to_utf8(env, jwork_dir);
    if (raw.empty()) return 0;
    const std::filesystem::path cache_root = std::filesystem::path(raw) / "r4" / "texcache";
    return static_cast<jlong>(wse::platform::CachingVfs::disk_usage(cache_root));
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_wse2_android_launcher_R4Native_clearTextureCache(
    JNIEnv* env, jclass, jstring jwork_dir) {
    const std::string raw = jstring_to_utf8(env, jwork_dir);
    if (raw.empty()) return JNI_FALSE;
    const std::filesystem::path cache_root = std::filesystem::path(raw) / "r4" / "texcache";
    return wse::platform::CachingVfs::clear(cache_root) ? JNI_TRUE : JNI_FALSE;
}

// ---- Phase 5 R6: Touch, Keyboard, Mouse, Gamepad, Gyro & Audio JNI entries ----

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeTouchEvent(
    JNIEnv*, jclass, jint pointer_id, jint action, jfloat x, jfloat y) {
    wse::recomp::shim::RecompInputHub::shared().on_touch_event(
        static_cast<int>(pointer_id), static_cast<int>(action), static_cast<float>(x), static_cast<float>(y));
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeKeyEvent(
    JNIEnv*, jclass, jint dik_code, jint vk_code, jboolean down) {
    wse::recomp::shim::RecompInputHub::shared().inject_key(
        static_cast<std::uint8_t>(dik_code & 0xFF), down == JNI_TRUE, static_cast<std::uint32_t>(vk_code), true);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeVirtualKeyEvent(
    JNIEnv*, jclass, jint dik_code, jint vk_code, jboolean down) {
    wse::recomp::shim::RecompInputHub::shared().inject_key(
        static_cast<std::uint8_t>(dik_code & 0xFF), down == JNI_TRUE, static_cast<std::uint32_t>(vk_code), false);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeTextInput(
    JNIEnv* env, jclass, jstring jutf8) {
    const std::string utf8 = jstring_to_utf8(env, jutf8);
    if (!utf8.empty()) {
        wse::recomp::shim::RecompInputHub::shared().inject_text_utf8(utf8);
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeCharInput(
    JNIEnv*, jclass, jint codepoint, jint dik_code) {
    if (codepoint > 0 && codepoint <= 0xFFFF) {
        wse::recomp::shim::RecompInputHub::shared().inject_char(
            static_cast<std::uint32_t>(codepoint), static_cast<std::uint8_t>(dik_code & 0xFF));
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeMouseMove(
    JNIEnv*, jclass, jint x, jint y, jboolean relative) {
    if (relative == JNI_TRUE) {
        wse::recomp::shim::RecompInputHub::shared().inject_mouse_delta(static_cast<int>(x), static_cast<int>(y));
    } else {
        wse::recomp::shim::RecompInputHub::shared().inject_mouse_move_abs(static_cast<int>(x), static_cast<int>(y));
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeMouseButton(
    JNIEnv*, jclass, jint button, jboolean down) {
    wse::recomp::shim::RecompInputHub::shared().inject_mouse_button(static_cast<int>(button), down == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeMouseWheel(
    JNIEnv*, jclass, jint delta) {
    wse::recomp::shim::RecompInputHub::shared().inject_mouse_wheel(static_cast<int>(delta));
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeGamepadState(
    JNIEnv*, jclass, jint user_index, jboolean connected, jint buttons, jint left_trigger, jint right_trigger,
    jint thumb_lx, jint thumb_ly, jint thumb_rx, jint thumb_ry) {
    wse::recomp::shim::XInputPadState st{};
    st.connected = (connected == JNI_TRUE);
    st.buttons = static_cast<std::uint16_t>(buttons & 0xFFFF);
    st.left_trigger = static_cast<std::uint8_t>(std::clamp<int>(left_trigger, 0, 255));
    st.right_trigger = static_cast<std::uint8_t>(std::clamp<int>(right_trigger, 0, 255));
    st.thumb_lx = static_cast<std::int16_t>(std::clamp<int>(thumb_lx, -32768, 32767));
    st.thumb_ly = static_cast<std::int16_t>(std::clamp<int>(thumb_ly, -32768, 32767));
    st.thumb_rx = static_cast<std::int16_t>(std::clamp<int>(thumb_rx, -32768, 32767));
    st.thumb_ry = static_cast<std::int16_t>(std::clamp<int>(thumb_ry, -32768, 32767));
    wse::recomp::shim::RecompInputHub::shared().update_gamepad(static_cast<std::uint32_t>(std::max<jint>(0, user_index)), st);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeGyroSample(
    JNIEnv*, jclass, jfloat rx, jfloat ry, jfloat dt_sec, jboolean rotated_270) {
    wse::recomp::shim::RecompInputHub::shared().on_gyro_sample(
        static_cast<float>(rx), static_cast<float>(ry), static_cast<float>(dt_sec), rotated_270 == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetSurfaceSize(
    JNIEnv*, jclass, jint width, jint height) {
    if (width > 0 && height > 0) {
        wse::recomp::shim::RecompInputHub::shared().set_surface_size(static_cast<int>(width), static_cast<int>(height));
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetSafeArea(
    JNIEnv*, jclass, jfloat left, jfloat top, jfloat right, jfloat bottom) {
    wse::platform::SafeAreaInsets in{};
    in.left = std::clamp(static_cast<float>(left), 0.0F, 0.25F);
    in.top = std::clamp(static_cast<float>(top), 0.0F, 0.25F);
    in.right = std::clamp(static_cast<float>(right), 0.0F, 0.25F);
    in.bottom = std::clamp(static_cast<float>(bottom), 0.0F, 0.25F);
    wse::recomp::shim::RecompInputHub::shared().set_safe_area(in);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetTouchConfig(
    JNIEnv*, jclass, jfloat opacity, jfloat button_scale, jfloat look_sens, jboolean aim_hold,
    jboolean gyro_enabled, jboolean show_touch) {
    wse::recomp::shim::RecompInputHub::shared().update_config([&](auto& cfg) {
        cfg.opacity = static_cast<float>(opacity);
        cfg.button_scale = static_cast<float>(button_scale);
        cfg.look_sensitivity = static_cast<float>(look_sens);
        cfg.aim_hold = (aim_hold == JNI_TRUE);
        cfg.gyro_enabled = (gyro_enabled == JNI_TRUE);
        cfg.show_touch_controls = (show_touch == JNI_TRUE);
    });
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetTouchConfigEx(
    JNIEnv*, jclass, jfloat opacity, jfloat button_scale, jfloat look_sens, jboolean aim_hold,
    jboolean gyro_enabled, jboolean show_touch, jboolean show_button_labels,
    jboolean reduce_map_buttons_to_gestures, jint trade_ctrl_mode, jboolean gamepad_enabled,
    jfloat gamepad_deadzone, jfloat gamepad_sensitivity) {
    wse::recomp::shim::RecompInputHub::shared().update_config([&](auto& cfg) {
        cfg.opacity = static_cast<float>(opacity);
        cfg.button_scale = static_cast<float>(button_scale);
        cfg.look_sensitivity = static_cast<float>(look_sens);
        cfg.aim_hold = (aim_hold == JNI_TRUE);
        cfg.gyro_enabled = (gyro_enabled == JNI_TRUE);
        cfg.show_touch_controls = (show_touch == JNI_TRUE);
        cfg.show_button_labels = (show_button_labels == JNI_TRUE);
        cfg.reduce_map_buttons_to_gestures = (reduce_map_buttons_to_gestures == JNI_TRUE);
        cfg.trade_ctrl_mode = static_cast<std::uint8_t>(std::clamp<int>(static_cast<int>(trade_ctrl_mode), 0, 2));
        cfg.gamepad_enabled = (gamepad_enabled == JNI_TRUE);
        cfg.gamepad_deadzone = static_cast<float>(gamepad_deadzone);
        cfg.gamepad_sensitivity = static_cast<float>(gamepad_sensitivity);
    });
}

extern "C" JNIEXPORT jstring JNICALL Java_org_wse2_android_launcher_R4Native_nativeGetCustomIconButtons(
    JNIEnv* env, jclass, jint viewport_w, jint viewport_h) {
    if (viewport_w <= 0 || viewport_h <= 0) {
        return utf8_to_jstring(env, "");
    }
    const auto items = wse::recomp::shim::RecompInputHub::shared().visible_custom_icon_buttons(
        static_cast<std::uint32_t>(viewport_w), static_cast<std::uint32_t>(viewport_h));
    if (items.empty()) {
        return utf8_to_jstring(env, "");
    }
    std::string out;
    char buf[128]{};
    for (const auto& it : items) {
        out += it.id;
        std::snprintf(buf, sizeof(buf), "\t%.1f\t%.1f\t%.1f\t%.3f\t%.1f\t%.1f\t%06x\t",
                      static_cast<double>(it.cx), static_cast<double>(it.cy),
                      static_cast<double>(it.radius), static_cast<double>(it.alpha),
                      static_cast<double>(it.label_y), static_cast<double>(it.label_h),
                      static_cast<unsigned>(it.label_rgb & 0xFFFFFFU));
        out += buf;
        for (const char ch : it.label) {
            if (ch != '\t' && ch != '\n' && ch != '\r') out.push_back(ch);
        }
        out.push_back('\n');
    }
    return utf8_to_jstring(env, out);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetAudioConfig(
    JNIEnv*, jclass, jfloat master_volume, jboolean haptics_enabled, jboolean when_hit,
    jboolean when_dealing, jint haptic_strength) {
    const std::lock_guard<std::mutex> lock(g_audio_m);
    g_audio_master_volume = std::clamp(static_cast<float>(master_volume), 0.0F, 1.0F);
    g_haptics_cfg.enabled = (haptics_enabled == JNI_TRUE);
    g_haptics_cfg.when_hit = (when_hit == JNI_TRUE);
    g_haptics_cfg.when_dealing = (when_dealing == JNI_TRUE);
    g_haptics_cfg.strength_percent = std::clamp<int>(static_cast<int>(haptic_strength), 0, 100);
    if (g_active_fmod != nullptr) {
        g_active_fmod->set_master_volume(g_audio_master_volume);
        g_active_fmod->set_haptics_settings(g_haptics_cfg);
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetPhoneSpeaker(JNIEnv*, jclass, jboolean on) {
    wse::recomp::shim::FmodSteam::phone_speaker().store(on == JNI_TRUE, std::memory_order_relaxed);
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_wse2_android_launcher_R4Native_nativeIsCursorVisible(JNIEnv*, jclass) {
    return wse::recomp::shim::RecompInputHub::shared().cursor_visible() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_wse2_android_launcher_R4Native_nativeLastTouchOnControl(JNIEnv*, jclass) {
    return wse::recomp::shim::RecompInputHub::shared().last_touch_on_control() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jint JNICALL Java_org_wse2_android_launcher_R4Native_nativeCurrentScene(JNIEnv*, jclass) {
    return static_cast<jint>(wse::recomp::shim::RecompInputHub::shared().current_scene());
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetGraphicsConfig(
    JNIEnv*, jclass, jfloat sharpness, jboolean fxaa, jfloat target_fps) {
    std::shared_ptr<wse::platform::VulkanD3d9Backend> bk;
    {
        const std::lock_guard<std::mutex> lock(g_vk_m);
        bk = g_vk_backend;
        if (g_adpf_session && target_fps > 0.0F) {
            const auto ns = static_cast<std::int64_t>(1e9 / static_cast<double>(std::clamp(static_cast<float>(target_fps), 15.0F, 240.0F)));
            g_adpf_session->update_target(ns);
        }
    }
    if (bk) {
        bk->set_graphics_options(static_cast<float>(sharpness), fxaa == JNI_TRUE, static_cast<float>(target_fps));
    }
}

// The game's own frame-rate limit (its iMaxFrameRate), changed at the next frame.
extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetFrameRateLimit(
    JNIEnv*, jclass, jint fps) {
    wse::recomp::game_native::opt::request_frame_limit(static_cast<int>(fps));
}

// 0 = no limit, -1 = not known (no frame yet, or a WSE2 build without the names).
extern "C" JNIEXPORT jint JNICALL Java_org_wse2_android_launcher_R4Native_nativeGetFrameRateLimit(JNIEnv*, jclass) {
    return static_cast<jint>(wse::recomp::game_native::opt::frame_limit());
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetLayoutEditMode(
    JNIEnv*, jclass, jboolean enabled) {
    wse::recomp::shim::RecompInputHub::shared().set_edit_mode(enabled == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetForceCursorMode(
    JNIEnv*, jclass, jboolean enabled) {
    wse::recomp::shim::RecompInputHub::shared().set_force_cursor_mode(enabled == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeResetTouchLayout(JNIEnv*, jclass) {
    wse::recomp::shim::RecompInputHub::shared().reset_layout_to_defaults();
}

extern "C" JNIEXPORT jstring JNICALL Java_org_wse2_android_launcher_R4Native_nativeExportTouchLayoutJson(
    JNIEnv* env, jclass) {
    return utf8_to_jstring(env, wse::recomp::shim::RecompInputHub::shared().export_layout_json());
}

extern "C" JNIEXPORT jboolean JNICALL Java_org_wse2_android_launcher_R4Native_nativeImportTouchLayoutJson(
    JNIEnv* env, jclass, jstring jjson) {
    const std::string json = jstring_to_utf8(env, jjson);
    return wse::recomp::shim::RecompInputHub::shared().import_layout_json(json) ? JNI_TRUE : JNI_FALSE;
}

// The built-in button names in the app's language (`RecompInputHub::set_built_in_names`).
extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetBuiltInButtonNames(
    JNIEnv* env, jclass, jstring jspec) {
    wse::recomp::shim::RecompInputHub::shared().set_built_in_names(jstring_to_utf8(env, jspec));
}

// Controller editor bindings for the running module: "attack=RT;jump=A;...;swap_sticks=0".
extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeSetGamepadBindings(
    JNIEnv* env, jclass, jstring jspec) {
    const std::string spec = jstring_to_utf8(env, jspec);
    wse::recomp::shim::RecompInputHub::shared().set_gamepad_bindings(wse::recomp::shim::parse_pad_bindings(spec));
}

extern "C" JNIEXPORT jstring JNICALL Java_org_wse2_android_launcher_R4Native_nativeGetDetectedModControlsJson(
    JNIEnv* env, jclass) {
    return utf8_to_jstring(env, wse::recomp::shim::RecompInputHub::shared().detected_mod_controls_json());
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeAppendReportLine(
    JNIEnv* env, jclass, jstring jline) {
    const std::string line = jstring_to_utf8(env, jline);
    if (!line.empty()) {
        report(line.back() == '\n' ? line : (line + "\n"));
    }
}

extern "C" JNIEXPORT void JNICALL Java_org_wse2_android_launcher_R4Native_nativeTrimMemory(JNIEnv*, jclass) {
#if defined(__ANDROID__) && defined(M_PURGE)
    (void)mallopt(M_PURGE, 0);
#endif
}
