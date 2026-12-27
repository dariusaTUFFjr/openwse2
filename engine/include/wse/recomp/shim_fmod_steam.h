// The two delay-loaded DLLs of v1.1.5.6 (Phase 5 R4 -> R6, `docs/RECOMP_PLAN.md` "R6 — Audio,
// Input, Touch Controls & Desktop Mode"):
//
//   fmodex64.dll     the 54 FMOD Ex 4.44.64 exports the exe imports: FMOD_System_Create and member
//                    functions of FMOD::System, Sound, Channel and Geometry (MSVC x64 names).
//                    R6 backs these with real 2D/3D stereo mixing, WAV/OGG/MP3 decoding &
//                    streaming (`wse/asset/audio.h`), an asynchronous audio worker thread,
//                    background pause/resume, safe `System::update()` channel-end callbacks, and
//                    nearby-combat haptic pulse classification (`wse/recomp/combat_haptics.h`).
//   steam_api64.dll  the 10 SteamAPI_* / SteamInternal_* functions (behaves as Steam not running).
//
// Header-only: uses built-in RIFF/WAVE decoding by default so standalone tests incur zero extra
// link dependencies; embedders pass `wse::asset::create_audio_codec_backend()` (from `wse_audio`)
// for OGG Vorbis + MP3 decoding and an `AudioDevice*` (e.g. Android AAudio or CaptureAudioDevice)
// for real-time audio output via `FmodSteam::created_hook()`.

#pragma once

#include <limits>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#include <sys/resource.h>
#endif

#include "wse/asset/audio.h"
#include "wse/platform/audio.h"
#include "wse/recomp/combat_haptics.h"
#include "wse/recomp/cpu_state.h"
#include "wse/recomp/cpu_topology.h"
#include "wse/recomp/host_stack.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/shim_crt.h"

namespace wse::recomp::shim {

inline constexpr std::uint32_t kFmodVersion = 0x00044464U;  // FMOD Ex 4.44.64
inline constexpr std::uint32_t kFmodSpeakerModeStereo = 2U;
inline constexpr std::uint32_t kFmodInit3DRightHanded = 0x00000002U;

// FMOD Ex 4.44 FMOD_RESULT codes used by the shim.
inline constexpr std::uint32_t kFmodOk = 0U;
inline constexpr std::uint32_t kFmodErrFileNotFound = 23U;
inline constexpr std::uint32_t kFmodErrFormat = 25U;
inline constexpr std::uint32_t kFmodErrInvalidHandle = 36U;
inline constexpr std::uint32_t kFmodErrInvalidParam = 37U;

// FMOD Ex 4.44 FMOD_MODE bits.
inline constexpr std::uint32_t kFmodLoopOff = 0x00000001U;
inline constexpr std::uint32_t kFmodLoopNormal = 0x00000002U;
inline constexpr std::uint32_t kFmodLoopBidi = 0x00000004U;
inline constexpr std::uint32_t kFmod2D = 0x00000008U;
inline constexpr std::uint32_t kFmod3D = 0x00000010U;
inline constexpr std::uint32_t kFmodCreateStream = 0x00000080U;
inline constexpr std::uint32_t kFmodOpenMemory = 0x00000800U;
inline constexpr std::uint32_t kFmodOpenRaw = 0x00001000U;
inline constexpr std::uint32_t kFmodOpenMemoryPoint = 0x10000000U;
inline constexpr std::uint32_t kFmod3DHeadRelative = 0x00040000U;
inline constexpr std::uint32_t kFmod3DLinearRolloff = 0x00200000U;
inline constexpr std::uint32_t kFmod3DIgnoreGeometry = 0x40000000U;

// FMOD Ex 4.44 FMOD_TIMEUNIT bits.
inline constexpr std::uint32_t kFmodTimeUnitMs = 0x00000001U;
inline constexpr std::uint32_t kFmodTimeUnitPcm = 0x00000002U;
inline constexpr std::uint32_t kFmodTimeUnitPcmBytes = 0x00000004U;

// FMOD Ex 4.44 FMOD_CHANNELINDEX sentinels & callback type.
inline constexpr std::int32_t kFmodChannelFree = -1;
inline constexpr std::int32_t kFmodChannelReuse = -2;
inline constexpr std::uint32_t kFmodCallbackTypeEnd = 0U;

class FmodSteam {
public:
    // Bytes the created sounds hold (decoded PCM, or a stream's file bytes), for the memory report.
    // The longest wait between two mixer wakes since the report last read it (exchange).
    static std::atomic<std::int64_t>& mixer_max_gap_us() noexcept { static std::atomic<std::int64_t> n{0}; return n; }
    static std::atomic<std::int64_t>& sound_bytes_live() noexcept {
        static std::atomic<std::int64_t> n{0};
        return n;
    }
    // Time in createSound (file read and header or decode), lazy first-play file reads, and
    // first-play decodes (`decode_on_play`), for the report's audio line; the report exchanges them.
    struct LoadStats {
        std::atomic<std::uint64_t> create_ns{0}, creates{0};
        std::atomic<std::uint64_t> play_read_ns{0}, play_reads{0}, play_read_max_ns{0};
        std::atomic<std::uint64_t> play_decode_ns{0}, play_decodes{0}, play_decode_max_ns{0};
    };
    static LoadStats& load_stats() noexcept { static LoadStats st; return st; }
    static constexpr std::uint64_t kSlowReadLogNs = 5'000'000ULL;
    // What the mixer put out since the report last asked, for its sound mix line: an overloaded mix
    // or a cut-off sound distorts without any underrun.
    struct MixStats {
        float peak = 0.0F;                // loudest sample before the soft clipper (1.0 = full scale)
        std::uint64_t frames = 0;         // stereo frames mixed
        std::uint64_t squashed = 0;       // samples the soft clipper changed (above 0.8)
        std::uint64_t over = 0;           // samples above full scale
        std::uint64_t bad = 0;            // NaN or infinite samples
        std::uint32_t max_playing = 0;    // channels playing at once
        std::uint32_t max_audible = 0;    // of those, with a gain above zero
        std::uint64_t replaced = 0;       // audible sounds cut off to play another
        std::uint64_t refused = 0;        // sounds not played: every channel busy
        std::string loudest;              // the sounds in the loudest block above 0.8
        std::chrono::steady_clock::time_point loudest_at{};
    };
    static MixStats take_mix_stats() {
        const std::lock_guard<std::mutex> lock(mix_stats_mutex());
        return std::exchange(mix_stats(), MixStats{});
    }

    using ReadFileFn = std::function<bool(const std::string& path, std::vector<std::uint8_t>& out)>;
    using SlowReadFn = std::function<void(const std::string& name, std::uint64_t read_ns, std::size_t bytes)>;
    using HapticFn = std::function<void(const CombatHapticPulse& pulse)>;
    using CreatedHook = std::function<void(FmodSteam&)>;

    static CreatedHook& created_hook() {
        static CreatedHook hook;
        return hook;
    }

    explicit FmodSteam(Runtime& rt) : rt_(rt) {
        init_channel_pool_locked(max_channels_);
        if (auto& hook = created_hook()) {
            hook(*this);
        }
    }
    FmodSteam(const FmodSteam&) = delete;
    FmodSteam& operator=(const FmodSteam&) = delete;
    ~FmodSteam() { stop_worker(); }

    // Embedder hooks (safe to configure from `created_hook()` or before `install()`).
    ReadFileFn read_file;
    SlowReadFn on_slow_read;
    HapticFn on_haptic;
    // See `drop_superseded_loops_locked`.
    std::chrono::steady_clock::duration superseded_within = std::chrono::seconds(2);
    // Reopens the output after a route change (headphones, Bluetooth). Runs on the mixer thread
    // WITHOUT the mixer lock, so game-thread FMOD calls never wait for a reopen; only the few
    // calls that reach the device itself wait (`dev_m_`). Change it later with
    // `set_device_recover`, never by assignment while the worker runs.
    std::function<bool()> on_device_recover;

    void set_device_recover(std::function<bool()> fn) {
        const std::lock_guard<std::mutex> lock(m_);
        on_device_recover = std::move(fn);
    }

    void set_codec_backend(std::shared_ptr<wse::asset::AudioCodecBackend> backend) {
        const std::lock_guard<std::mutex> lock(m_);
        codec_backend_ = std::move(backend);
    }

    // Attaches an audio output device. Does not take ownership; caller keeps `device` alive until
    // `stop_worker()` or destruction. Setting `start_thread = true` launches the background mixer
    // thread (never mixes on the game thread).
    void set_audio_device(wse::platform::AudioDevice* device, bool start_thread = true) {
        stop_worker();
        {
            const std::lock_guard<std::mutex> lock(m_);
            audio_device_ = device;
            if (device != nullptr && device->is_open()) {
                output_sample_rate_ = device->spec().sample_rate;
            }
        }
        if (device != nullptr && device->is_open() && start_thread) {
            start_worker();
        }
    }

    void set_master_volume(float vol) noexcept {
        master_volume_.store(std::clamp(std::isfinite(vol) ? vol : 1.0F, 0.0F, 1.0F), std::memory_order_relaxed);
    }
    [[nodiscard]] float master_volume() const noexcept {
        return master_volume_.load(std::memory_order_relaxed);
    }

    // Whether only the phone's own speaker plays (no headphones, Bluetooth, USB or TV). Many of the
    // game's hit sounds are mostly bass below 60 Hz, which such a speaker cannot play and answers
    // with a rumble (issue 18), so the mix then leaves it out.
    static std::atomic<bool>& phone_speaker() noexcept { static std::atomic<bool> on{false}; return on; }

    void set_haptics_settings(const CombatHapticsSettings& settings) {
        const std::lock_guard<std::mutex> lock(m_);
        haptics_.set_settings(settings);
    }

    // Pauses or resumes audio output immediately when the app moves to/from background.
    void set_app_paused(bool paused) {
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (app_paused_ == paused) {
                return;
            }
            app_paused_ = paused;
            const std::lock_guard<std::mutex> dev_lock(dev_m_);
            if (audio_device_ != nullptr && audio_device_->is_open()) {
                audio_device_->set_paused(paused);
            }
        }
        worker_cv_.notify_all();
    }
    [[nodiscard]] bool app_paused() const {
        const std::lock_guard<std::mutex> lock(m_);
        return app_paused_;
    }

    void start_worker() {
        if (worker_.joinable()) {
            return;
        }
        {
            const std::lock_guard<std::mutex> lock(m_);
            stop_worker_ = false;
        }
        worker_ = HostThread([this] { worker_loop(); });
    }

    void stop_worker() {
        {
            const std::lock_guard<std::mutex> lock(m_);
            stop_worker_ = true;
        }
        worker_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    // Mixes `frame_count` interleaved stereo float frames synchronously (used by the background
    // worker and deterministic host tests).
    void mix_frames(std::size_t frame_count, std::vector<float>& out_interleaved_stereo) {
        out_interleaved_stereo.assign(frame_count * 2U, 0.0F);
        if (frame_count == 0U) {
            return;
        }
        const std::lock_guard<std::mutex> lock(m_);
        if (app_paused_) {
            return;
        }
        mix_locked(frame_count, out_interleaved_stereo.data());
    }

    // Pumps audio into the attached `AudioDevice` up to `target_queued_frames` (one synchronous
    // step for tests or non-threaded hosts).
    std::size_t pump_once(std::size_t target_queued_frames = 2048U, std::size_t max_block_frames = 512U) {
        std::unique_lock<std::mutex> lock(m_);
        std::size_t n = pump_locked(target_queued_frames, max_block_frames);
        if (recover_wanted_ && recover_device(lock)) {
            n += pump_locked(target_queued_frames, max_block_frames);
        }
        return n;
    }

    // Times the output was reopened (route changes); for tests and the report.
    [[nodiscard]] std::size_t device_recoveries() const noexcept { return device_recoveries_.load(std::memory_order_relaxed); }

    [[nodiscard]] std::size_t sounds_created() const noexcept { return sounds_created_.load(std::memory_order_relaxed); }
    [[nodiscard]] std::size_t active_channel_count() const {
        const std::lock_guard<std::mutex> lock(m_);
        std::size_t n = 0U;
        for (const auto& c : channels_) {
            if (c.playing) ++n;
        }
        return n;
    }

    std::size_t install() {
        std::size_t n = 0;
        auto fmod = [&](const char* name, Runtime::ImportShim shim) {
            n += rt_.set_import("fmodex64.dll", name, std::move(shim));
        };
        auto ok = [](CpuState& s) { win64_return(s, kFmodOk); };

        // FMOD_System_Create(FMOD::System**)
        fmod("FMOD_System_Create", [this](CpuState& s) {
            const std::uint64_t out = win64_arg(s, 0);
            if (out == 0) {
                win64_return(s, kFmodErrInvalidParam);
                return;
            }
            crt_detail::put<std::uint64_t>(out, next_handle());
            win64_return(s, kFmodOk);
        });

        // System::init(this, maxchannels, flags, extradriverdata)
        fmod("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", [this](CpuState& s) {
            const auto max_ch = static_cast<std::int32_t>(win64_arg(s, 1));
            const auto init_flags = static_cast<std::uint32_t>(win64_arg(s, 2));
            {
                const std::lock_guard<std::mutex> lock(m_);
                max_channels_ = std::clamp(max_ch > 0 ? max_ch : 64, 1, 256);
                right_handed_3d_ = (init_flags & kFmodInit3DRightHanded) != 0U;
                init_channel_pool_locked(max_channels_);
            }
            win64_return(s, kFmodOk);
        });

        // System::close / release
        fmod("?close@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", [this](CpuState& s) {
            {
                const std::lock_guard<std::mutex> lock(m_);
                init_channel_pool_locked(max_channels_);
                sounds_.clear();
                pending_end_callbacks_.clear();
            }
            win64_return(s, kFmodOk);
        });
        fmod("?release@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", [this](CpuState& s) {
            {
                const std::lock_guard<std::mutex> lock(m_);
                init_channel_pool_locked(max_channels_);
                sounds_.clear();
                pending_end_callbacks_.clear();
            }
            win64_return(s, kFmodOk);
        });

        // System::setSoftwareFormat(this, samplerate, format, numoutputchannels, maxinputchannels, resamplemethod)
        fmod("?setSoftwareFormat@System@FMOD@@QEAA?AW4FMOD_RESULT@@HW4FMOD_SOUND_FORMAT@@HHW4FMOD_DSP_RESAMPLER@@@Z",
             [this](CpuState& s) {
                 const auto sr = static_cast<std::int32_t>(win64_arg(s, 1));
                 if (sr >= 8000 && sr <= static_cast<std::int32_t>(wse::asset::kMaxAudioSampleRate)) {
                     const std::lock_guard<std::mutex> lock(m_);
                     const std::lock_guard<std::mutex> dev_lock(dev_m_);
                     if (audio_device_ == nullptr || !audio_device_->is_open()) {
                         output_sample_rate_ = static_cast<std::uint32_t>(sr);
                     }
                 }
                 win64_return(s, kFmodOk);
             });

        // System::set3DSettings(this, dopplerscale, distancefactor, rolloffscale)
        fmod("?set3DSettings@System@FMOD@@QEAA?AW4FMOD_RESULT@@MMM@Z", [this](CpuState& s) {
            const float dist_factor = win64_arg_f32(s, 2);
            const float rolloff = win64_arg_f32(s, 3);
            const std::lock_guard<std::mutex> lock(m_);
            if (std::isfinite(dist_factor) && dist_factor > 1e-4F) {
                distance_factor_ = dist_factor;
            }
            if (std::isfinite(rolloff) && rolloff >= 0.0F) {
                rolloff_scale_ = rolloff;
            }
            win64_return(s, kFmodOk);
        });

        // System::set3DListenerAttributes(this, listener, pos, vel, forward, up)
        fmod("?set3DListenerAttributes@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEBUFMOD_VECTOR@@000@Z",
             [this](CpuState& s) {
                 const auto listener_id = static_cast<std::int32_t>(win64_arg(s, 1));
                 if (listener_id != 0) {
                     win64_return(s, kFmodOk);
                     return;
                 }
                 const std::uint64_t p_pos = win64_arg(s, 2);
                 const std::uint64_t p_vel = win64_arg(s, 3);
                 const std::uint64_t p_fwd = win64_arg(s, 4);
                 const std::uint64_t p_up = win64_arg(s, 5);
                 const std::lock_guard<std::mutex> lock(m_);
                 if (p_pos != 0) read_vec3(p_pos, listener_.position);
                 if (p_vel != 0) read_vec3(p_vel, listener_.velocity);
                 if (p_fwd != 0) {
                     read_vec3(p_fwd, listener_.forward);
                     if (listener_.forward.length() > 1e-6F) listener_.forward.normalize();
                 }
                 if (p_up != 0) {
                     read_vec3(p_up, listener_.up);
                     if (listener_.up.length() > 1e-6F) listener_.up.normalize();
                 }
                 // FMOD Ex defaults to left-handed (right = up x forward), or right-handed
                 // (right = forward x up) when initialized with FMOD_INIT_3D_RIGHTHANDED (0x2).
                 wse::core::WseVec4 r = right_handed_3d_
                     ? listener_.forward.cross(listener_.up)
                     : listener_.up.cross(listener_.forward);
                 if (r.length() > 1e-6F) {
                     r.normalize();
                     listener_.right = r;
                 }
                 win64_return(s, kFmodOk);
             });

        // System::update(this) — delivers finished-channel callbacks safely on the game thread.
        fmod("?update@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", [this](CpuState& s) {
            deliver_end_callbacks(s);
            win64_return(s, kFmodOk);
        });

        // System::createSound / createStream(this, name_or_data, mode, exinfo, Sound**)
        fmod("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
             [this](CpuState& s) { handle_create_sound(s, false); });
        fmod("?createStream@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
             [this](CpuState& s) { handle_create_sound(s, true); });

        // System::createGeometry(this, maxpolygons, maxvertices, Geometry**)
        fmod("?createGeometry@System@FMOD@@QEAA?AW4FMOD_RESULT@@HHPEAPEAVGeometry@2@@Z", [this](CpuState& s) {
            const std::uint64_t out = win64_arg(s, 3);
            if (out != 0) crt_detail::put<std::uint64_t>(out, next_handle());
            win64_return(s, kFmodOk);
        });

        // System::playSound(this, channelid, Sound*, paused, Channel**)
        fmod("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
             [this](CpuState& s) { handle_play_sound(s); });

        // System::getChannel(this, channelid, Channel**)
        fmod("?getChannel@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEAPEAVChannel@2@@Z", [this](CpuState& s) {
            const auto ch_idx = static_cast<std::int32_t>(win64_arg(s, 1));
            const std::uint64_t out = win64_arg(s, 2);
            if (out == 0) {
                win64_return(s, kFmodErrInvalidParam);
                return;
            }
            const std::lock_guard<std::mutex> lock(m_);
            if (ch_idx < 0 || static_cast<std::size_t>(ch_idx) >= channels_.size()) {
                crt_detail::put<std::uint64_t>(out, 0U);
                win64_return(s, kFmodErrInvalidParam);
                return;
            }
            Channel& c = channels_[static_cast<std::size_t>(ch_idx)];
            if (!c.handle_valid || c.handle == 0U) {
                c.handle = make_channel_handle(static_cast<std::size_t>(ch_idx), ++generation_);
                c.handle_valid = true;
            }
            crt_detail::put<std::uint64_t>(out, c.handle);
            win64_return(s, kFmodOk);
        });

        fmod("?getVersion@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAI@Z", [](CpuState& s) {
            if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), kFmodVersion);
            win64_return(s, kFmodOk);
        });
        fmod("?getNumDrivers@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z", [](CpuState& s) {
            if (win64_arg(s, 1) != 0) crt_detail::put<std::int32_t>(win64_arg(s, 1), 1);
            win64_return(s, kFmodOk);
        });
        // System::getDriverInfo(this, id, char* name, namelen, FMOD_GUID*)
        fmod("?getDriverInfo@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEADHPEAUFMOD_GUID@@@Z", [this](CpuState& s) {
            const char* label = "WSE2 Audio Mixer";
            {
                const std::lock_guard<std::mutex> lock(m_);
                const std::lock_guard<std::mutex> dev_lock(dev_m_);
                if (audio_device_ != nullptr && audio_device_->is_open()) {
                    label = audio_device_->backend_name();
                }
            }
            const std::uint64_t name = win64_arg(s, 2);
            const auto len = static_cast<std::int32_t>(win64_arg(s, 3));
            if (name != 0 && len > 0) {
                const std::size_t slen = std::strlen(label);
                const std::size_t k = std::min<std::size_t>(static_cast<std::size_t>(len) - 1U, slen);
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(name)), label, k);
                crt_detail::put<char>(name + k, 0);
            }
            if (win64_arg(s, 4) != 0) {
                std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(win64_arg(s, 4))), 0, 16);
            }
            win64_return(s, kFmodOk);
        });
        // System::getDriverCaps(this, id, unsigned* caps, int* controlpaneloutputrate, FMOD_SPEAKERMODE*)
        fmod("?getDriverCaps@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEAIPEAHPEAW4FMOD_SPEAKERMODE@@@Z", [this](CpuState& s) {
            std::uint32_t sr = 48000U;
            {
                const std::lock_guard<std::mutex> lock(m_);
                sr = output_sample_rate_;
            }
            if (win64_arg(s, 2) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 2), 0U);
            if (win64_arg(s, 3) != 0) crt_detail::put<std::int32_t>(win64_arg(s, 3), static_cast<std::int32_t>(sr));
            if (win64_arg(s, 4) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 4), kFmodSpeakerModeStereo);
            win64_return(s, kFmodOk);
        });
        fmod("?getChannelsPlaying@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z", [this](CpuState& s) {
            if (win64_arg(s, 1) != 0) {
                const std::lock_guard<std::mutex> lock(m_);
                std::int32_t count = 0;
                for (const auto& c : channels_) {
                    if (c.playing) ++count;
                }
                crt_detail::put<std::int32_t>(win64_arg(s, 1), count);
            }
            win64_return(s, kFmodOk);
        });

        // Sound methods
        fmod("?getOpenState@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAW4FMOD_OPENSTATE@@PEAIPEA_N2@Z", [](CpuState& s) {
            if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), 0U);  // FMOD_OPENSTATE_READY
            if (win64_arg(s, 2) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 2), 100U);
            if (win64_arg(s, 3) != 0) crt_detail::put<std::uint8_t>(win64_arg(s, 3), 0U);
            if (win64_arg(s, 4) != 0) crt_detail::put<std::uint8_t>(win64_arg(s, 4), 0U);
            win64_return(s, kFmodOk);
        });
        fmod("?getLength@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z", [this](CpuState& s) {
            const std::uint64_t h = win64_arg(s, 0);
            const std::uint64_t out = win64_arg(s, 1);
            const auto unit = static_cast<std::uint32_t>(win64_arg(s, 2));
            if (out != 0) {
                const std::lock_guard<std::mutex> lock(m_);
                const auto it = sounds_.find(h);
                if (it != sounds_.end()) {
                    crt_detail::put<std::uint32_t>(out, sound_length_in_unit(*it->second, unit));
                } else {
                    crt_detail::put<std::uint32_t>(out, 1000U);
                }
            }
            win64_return(s, kFmodOk);
        });
        fmod("?getDefaults@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAM00PEAH@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            const auto it = sounds_.find(win64_arg(s, 0));
            const float freq = (it != sounds_.end()) ? it->second->default_frequency : 44100.0F;
            const float vol = (it != sounds_.end()) ? it->second->default_volume : 1.0F;
            const float pan = (it != sounds_.end()) ? it->second->default_pan : 0.0F;
            const std::int32_t prio = (it != sounds_.end()) ? it->second->default_priority : 128;
            if (win64_arg(s, 1) != 0) crt_detail::put<float>(win64_arg(s, 1), freq);
            if (win64_arg(s, 2) != 0) crt_detail::put<float>(win64_arg(s, 2), vol);
            if (win64_arg(s, 3) != 0) crt_detail::put<float>(win64_arg(s, 3), pan);
            if (win64_arg(s, 4) != 0) crt_detail::put<std::int32_t>(win64_arg(s, 4), prio);
            win64_return(s, kFmodOk);
        });
        fmod("?setDefaults@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@MMMH@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            const auto it = sounds_.find(win64_arg(s, 0));
            if (it != sounds_.end()) {
                const float freq = win64_arg_f32(s, 1);
                const float vol = win64_arg_f32(s, 2);
                const float pan = win64_arg_f32(s, 3);
                const auto prio = static_cast<std::int32_t>(win64_arg(s, 4));
                if (std::isfinite(freq) && freq > 0.0F) it->second->default_frequency = freq;
                if (std::isfinite(vol)) it->second->default_volume = std::clamp(vol, 0.0F, 1.0F);
                if (std::isfinite(pan)) it->second->default_pan = std::clamp(pan, -1.0F, 1.0F);
                it->second->default_priority = std::clamp(prio, 0, 256);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?set3DMinMaxDistance@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@MM@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            const auto it = sounds_.find(win64_arg(s, 0));
            if (it != sounds_.end()) {
                const float mn = win64_arg_f32(s, 1);
                const float mx = win64_arg_f32(s, 2);
                if (std::isfinite(mn) && mn > 1e-3F) it->second->min_dist = mn;
                if (std::isfinite(mx) && mx >= it->second->min_dist) it->second->max_dist = mx;
            }
            win64_return(s, kFmodOk);
        });
        fmod("?release@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", [this](CpuState& s) {
            const std::uint64_t h = win64_arg(s, 0);
            const std::lock_guard<std::mutex> lock(m_);
            for (auto& c : channels_) {
                if (c.sound_handle == h) {
                    cut_channel_locked(c, false);
                }
            }
            sounds_.erase(h);
            win64_return(s, kFmodOk);
        });

        // Channel methods (all validate generation-checked pool handles; stale handles return FMOD_ERR_INVALID_HANDLE).
        fmod("?isPlaying@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEA_N@Z", [this](CpuState& s) {
            const std::uint64_t out = win64_arg(s, 1);
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                if (out != 0) crt_detail::put<std::uint8_t>(out, 0U);
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (out != 0) {
                crt_detail::put<std::uint8_t>(out, c->playing ? 1U : 0U);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            cut_channel_locked(*c, true);
            win64_return(s, kFmodOk);
        });
        fmod("?setPaused@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z", [this](CpuState& s) {
            const bool paused = (win64_arg(s, 1) & 0xFFU) != 0U;
            CombatHapticPulse pulse{};
            HapticFn haptic_cb;
            {
                const std::lock_guard<std::mutex> lock(m_);
                Channel* c = resolve_channel_locked(win64_arg(s, 0));
                if (c == nullptr) {
                    win64_return(s, kFmodErrInvalidHandle);
                    return;
                }
                const bool was_paused = c->paused;
                c->paused = paused;
                if (was_paused && !paused && c->playing) drop_superseded_loops_locked(*c);
                if (was_paused && !paused && c->playing && !c->haptic_fired) {
                    pulse = maybe_trigger_haptic_locked(*c);
                    haptic_cb = on_haptic;
                }
            }
            if (pulse.kind != CombatHapticKind::none && haptic_cb) {
                haptic_cb(pulse);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?setPosition@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@II@Z", [this](CpuState& s) {
            const auto pos = static_cast<std::uint32_t>(win64_arg(s, 1));
            const auto unit = static_cast<std::uint32_t>(win64_arg(s, 2));
            std::unique_lock<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (c->sound != nullptr) {
                const double target_frame = unit_to_frame(*c->sound, pos, unit);
                if (c->sound->is_stream) {
                    seek_stream_channel(lock, win64_arg(s, 0), static_cast<std::size_t>(std::max(0.0, target_frame)));
                } else {
                    const std::size_t total = c->sound->total_frames;
                    c->cursor_frame =
                        total > 0U ? std::clamp(target_frame, 0.0, static_cast<double>(total - 1U)) : 0.0;
                }
            }
            win64_return(s, kFmodOk);
        });
        fmod("?getPosition@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z", [this](CpuState& s) {
            const std::uint64_t out = win64_arg(s, 1);
            const auto unit = static_cast<std::uint32_t>(win64_arg(s, 2));
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                if (out != 0) crt_detail::put<std::uint32_t>(out, 0U);
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (out != 0) {
                const std::uint32_t val =
                    (c->sound != nullptr) ? frame_to_unit(*c->sound, c->cursor_frame, unit) : 0U;
                crt_detail::put<std::uint32_t>(out, val);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?setFrequency@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@M@Z", [this](CpuState& s) {
            const float freq = win64_arg_f32(s, 1);
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (std::isfinite(freq) && freq > 1.0F) {
                c->frequency = std::clamp(freq, 100.0F, 384000.0F);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?set3DAttributes@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@0@Z", [this](CpuState& s) {
            const std::uint64_t p_pos = win64_arg(s, 1);
            const std::uint64_t p_vel = win64_arg(s, 2);
            CombatHapticPulse pulse{};
            HapticFn haptic_cb;
            {
                const std::lock_guard<std::mutex> lock(m_);
                Channel* c = resolve_channel_locked(win64_arg(s, 0));
                if (c == nullptr) {
                    win64_return(s, kFmodErrInvalidHandle);
                    return;
                }
                if (p_pos != 0) {
                    read_vec3(p_pos, c->position);
                    c->has_3d_pos = true;
                }
                if (p_vel != 0) read_vec3(p_vel, c->velocity);
                if (c->playing && !c->paused && !c->haptic_fired && c->has_3d_pos) {
                    pulse = maybe_trigger_haptic_locked(*c);
                    haptic_cb = on_haptic;
                }
            }
            if (pulse.kind != CombatHapticKind::none && haptic_cb) {
                haptic_cb(pulse);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?get3DAttributes@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAUFMOD_VECTOR@@0@Z", [this](CpuState& s) {
            const std::uint64_t p_pos = win64_arg(s, 1);
            const std::uint64_t p_vel = win64_arg(s, 2);
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (p_pos != 0) write_vec3(p_pos, c->position);
            if (p_vel != 0) write_vec3(p_vel, c->velocity);
            win64_return(s, kFmodOk);
        });
        fmod("?setUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAX@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            c->user = win64_arg(s, 1);
            win64_return(s, kFmodOk);
        });
        fmod("?getUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAPEAX@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (const PendingCallback* cb = delivering(); c == nullptr && cb != nullptr && cb->channel == win64_arg(s, 0)) {
                if (win64_arg(s, 1) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 1), cb->user);
                win64_return(s, kFmodOk);
                return;
            }
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (win64_arg(s, 1) != 0) crt_detail::put<std::uint64_t>(win64_arg(s, 1), c->user);
            win64_return(s, kFmodOk);
        });
        fmod("?getCurrentSound@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAPEAVSound@2@@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (win64_arg(s, 1) != 0) {
                crt_detail::put<std::uint64_t>(win64_arg(s, 1), c->sound_handle);
            }
            win64_return(s, kFmodOk);
        });
        fmod("?getIndex@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (win64_arg(s, 1) != 0) crt_detail::put<std::int32_t>(win64_arg(s, 1), c->index);
            win64_return(s, kFmodOk);
        });
        fmod("?setMode@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@I@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            c->mode = static_cast<std::uint32_t>(win64_arg(s, 1));
            win64_return(s, kFmodOk);
        });
        fmod("?getMode@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAI@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (win64_arg(s, 1) != 0) crt_detail::put<std::uint32_t>(win64_arg(s, 1), c->mode);
            win64_return(s, kFmodOk);
        });
        fmod("?setVolume@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@M@Z", [this](CpuState& s) {
            const float vol = win64_arg_f32(s, 1);
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            c->volume = std::clamp(std::isfinite(vol) ? vol : 1.0F, 0.0F, 4.0F);
            win64_return(s, kFmodOk);
        });
        fmod("?getVolume@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAM@Z", [this](CpuState& s) {
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            if (win64_arg(s, 1) != 0) crt_detail::put<float>(win64_arg(s, 1), c->volume);
            win64_return(s, kFmodOk);
        });
        fmod("?setPriority@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@H@Z", [this](CpuState& s) {
            const auto prio = static_cast<std::int32_t>(win64_arg(s, 1));
            const std::lock_guard<std::mutex> lock(m_);
            Channel* c = resolve_channel_locked(win64_arg(s, 0));
            if (c == nullptr) {
                win64_return(s, kFmodErrInvalidHandle);
                return;
            }
            c->priority = std::clamp(prio, 0, 256);
            win64_return(s, kFmodOk);
        });
        fmod("?setCallback@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@P6A?AW43@PEAUFMOD_CHANNEL@@W4FMOD_CHANNEL_CALLBACKTYPE@@PEAX2@Z@Z",
             [this](CpuState& s) {
                 const std::lock_guard<std::mutex> lock(m_);
                 Channel* c = resolve_channel_locked(win64_arg(s, 0));
                 if (c == nullptr) {
                     win64_return(s, kFmodErrInvalidHandle);
                     return;
                 }
                 c->callback_va = win64_arg(s, 1);
                 win64_return(s, kFmodOk);
             });

        // Optional output/geometry/channel-budget configuration calls accepted as clean no-ops.
        for (const char* name : {
                 "?addPolygon@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@MM_NHPEBUFMOD_VECTOR@@PEAH@Z",
                 "?setOutput@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_OUTPUTTYPE@@@Z",
                 "?setDSPBufferSize@System@FMOD@@QEAA?AW4FMOD_RESULT@@IH@Z",
                 "?setSpeakerMode@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_SPEAKERMODE@@@Z",
                 "?setGeometrySettings@System@FMOD@@QEAA?AW4FMOD_RESULT@@M@Z",
                 "?setPosition@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@@Z",
                 "?setRotation@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@0@Z",
                 "?setScale@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@@Z",
                 "?setActive@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z",
                 "?release@Geometry@FMOD@@QEAA?AW4FMOD_RESULT@@XZ",
                 "?setHardwareChannels@System@FMOD@@QEAA?AW4FMOD_RESULT@@H@Z",
                 "?setSoftwareChannels@System@FMOD@@QEAA?AW4FMOD_RESULT@@H@Z"}) {
            fmod(name, ok);
        }

        // Steam, as on a PC where Steam is not running.
        auto steam = [&](const char* name, Runtime::ImportShim shim) {
            n += rt_.set_import("steam_api64.dll", name, std::move(shim));
        };
        steam("SteamAPI_Init", [](CpuState& s) { win64_return(s, 0); });
        steam("SteamAPI_GetHSteamUser", [](CpuState& s) { win64_return(s, 0); });
        steam("SteamInternal_FindOrCreateUserInterface", [](CpuState& s) { win64_return(s, 0); });
        steam("SteamInternal_ContextInit", [](CpuState& s) {
            const std::uint64_t d = win64_arg(s, 0);
            win64_return(s, d != 0 ? d + 16 : 0);
        });
        for (const char* name : {"SteamAPI_RegisterCallResult", "SteamAPI_UnregisterCallResult", "SteamAPI_RunCallbacks",
                                 "SteamAPI_Shutdown", "SteamAPI_RegisterCallback", "SteamAPI_UnregisterCallback"}) {
            steam(name, ok);
        }
        return n;
    }

private:
    static constexpr std::uint64_t kChannelHandleTag = 0x7E00000000000000ULL;

    struct Sound {
        std::string name;
        std::uint32_t mode = kFmod2D | kFmodLoopOff;
        bool is_stream = false;
        std::uint32_t sample_rate = 44100U;
        std::uint16_t channels = 1U;
        std::size_t total_frames = 44100U;
        float default_frequency = 44100.0F;
        float default_volume = 1.0F;
        float default_pan = 0.0F;
        std::int32_t default_priority = 128;
        float min_dist = 2.0F;
        float max_dist = 80.0F;
        std::shared_ptr<const wse::asset::AudioPcmBuffer> pcm;
        std::shared_ptr<const std::vector<std::uint8_t>> stream_bytes;
        std::unique_ptr<wse::asset::AudioStreamDecoder> initial_stream;
        // A short sound keeps nothing (if file-backed, `lazy_file`) or its file bytes (`from_mem`)
        // until its first play decodes it; a file-backed stream also reloads its bytes on first play.
        bool decode_on_play = false;
        bool lazy_file = false;
        std::int64_t counted_bytes = 0;  // in `sound_bytes_live()` while this sound exists
        Sound() = default;
        Sound(const Sound&) = delete;
        Sound& operator=(const Sound&) = delete;
        ~Sound() { sound_bytes_live().fetch_sub(counted_bytes, std::memory_order_relaxed); }
    };

    struct Channel {
        std::uint64_t handle = 0U;
        bool handle_valid = false;
        std::uint64_t sound_handle = 0;
        std::shared_ptr<Sound> sound;
        std::uint64_t user = 0;
        std::uint64_t callback_va = 0;
        std::uint32_t mode = kFmod2D | kFmodLoopOff;
        float volume = 1.0F;
        float frequency = 44100.0F;
        std::int32_t priority = 128;
        std::int32_t index = 0;
        std::uint64_t generation = 0;
        bool playing = false;
        bool paused = false;
        bool has_3d_pos = false;
        bool haptic_fired = false;
        std::chrono::steady_clock::time_point started_at{};
        wse::core::WseVec4 position{};
        wse::core::WseVec4 velocity{};
        double cursor_frame = 0.0;
        bool has_gain = false;
        float gain_l = 0.0F;
        float gain_r = 0.0F;
        // Streaming state (used only when `sound->is_stream` is true).
        std::unique_ptr<wse::asset::AudioStreamDecoder> stream;
        std::vector<float> stream_buf;
        std::vector<float> stream_scratch;
        std::size_t stream_buf_frames = 0U;
        double stream_buf_cursor = 0.0;
        bool stream_eof = false;
    };

    struct PendingCallback {
        std::uint64_t channel = 0;
        std::uint64_t fn_va = 0;
        std::uint64_t user = 0;
    };
    // The end callback this thread is running, whose channel may already play another sound.
    static const PendingCallback*& delivering() noexcept { static thread_local const PendingCallback* cb = nullptr; return cb; }

    // Tells the game which sounds ended, on its own thread. The game's callback sets the owner's
    // channel number (the user data points to it) to -1. An owner that is not told keeps the number:
    // each frame an agent moves that channel to itself, and stops it with its next attack, whichever
    // sound plays there by then.
    void deliver_end_callbacks(CpuState& s) {
        std::vector<PendingCallback> cbs;
        {
            const std::lock_guard<std::mutex> lock(m_);
            cbs.swap(pending_end_callbacks_);
        }
        for (const PendingCallback& cb : cbs) {
            if (cb.fn_va == 0 || cb.channel == 0) continue;
            const PendingCallback* const outer = std::exchange(delivering(), &cb);
            (void)rt_.call_guest(s, cb.fn_va, {cb.channel, kFmodCallbackTypeEnd, 0, 0});
            delivering() = outer;
        }
    }

    static std::uint64_t make_channel_handle(std::size_t slot_idx, std::uint64_t gen) noexcept {
        return kChannelHandleTag | ((gen & 0x0000FFFFFFFFULL) << 16U) |
               static_cast<std::uint64_t>((slot_idx + 1U) & 0xFFFFU);
    }

    void init_channel_pool_locked(std::int32_t count) {
        const auto n = static_cast<std::size_t>(std::clamp(count, 1, 256));
        channels_.clear();
        channels_.resize(n);
        for (std::size_t i = 0; i < n; ++i) {
            channels_[i].index = static_cast<std::int32_t>(i);
        }
    }

    Channel* resolve_channel_locked(std::uint64_t handle) noexcept {
        if ((handle & 0xFF00000000000000ULL) != kChannelHandleTag) {
            return nullptr;
        }
        const std::size_t slot_1 = static_cast<std::size_t>(handle & 0xFFFFU);
        if (slot_1 == 0U || slot_1 > channels_.size()) {
            return nullptr;
        }
        Channel& c = channels_[slot_1 - 1U];
        if (!c.handle_valid || c.handle != handle) {
            return nullptr;
        }
        return &c;
    }

    static void read_vec3(std::uint64_t ptr, wse::core::WseVec4& out) noexcept {
        out.x = crt_detail::get<float>(ptr);
        out.y = crt_detail::get<float>(ptr + 4U);
        out.z = crt_detail::get<float>(ptr + 8U);
        out.w = 0.0F;
    }

    static void write_vec3(std::uint64_t ptr, const wse::core::WseVec4& v) noexcept {
        crt_detail::put<float>(ptr, v.x);
        crt_detail::put<float>(ptr + 4U, v.y);
        crt_detail::put<float>(ptr + 8U, v.z);
    }

    static std::string read_guest_cstr(std::uint64_t ptr) {
        if (ptr == 0) return {};
        const char* p = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(ptr));
        std::size_t len = 0U;
        while (len < 4096U && p[len] != '\0') ++len;
        return std::string(p, len);
    }

    static std::uint32_t sound_length_in_unit(const Sound& snd, std::uint32_t unit) noexcept {
        const std::uint32_t sr = std::max<std::uint32_t>(1U, snd.sample_rate);
        if ((unit & kFmodTimeUnitPcm) != 0U) {
            return static_cast<std::uint32_t>(snd.total_frames);
        }
        if ((unit & kFmodTimeUnitPcmBytes) != 0U) {
            return static_cast<std::uint32_t>(snd.total_frames * std::max<std::uint16_t>(1U, snd.channels) * 2U);
        }
        return static_cast<std::uint32_t>((snd.total_frames * 1000ULL) / static_cast<std::uint64_t>(sr));
    }

    static double unit_to_frame(const Sound& snd, std::uint32_t pos, std::uint32_t unit) noexcept {
        const double sr = static_cast<double>(std::max<std::uint32_t>(1U, snd.sample_rate));
        if ((unit & kFmodTimeUnitPcm) != 0U) {
            return static_cast<double>(pos);
        }
        if ((unit & kFmodTimeUnitPcmBytes) != 0U) {
            const std::size_t bpf = std::max<std::size_t>(1U, snd.channels) * 2U;
            return static_cast<double>(pos) / static_cast<double>(bpf);
        }
        return (static_cast<double>(pos) * sr) / 1000.0;
    }

    static std::uint32_t frame_to_unit(const Sound& snd, double frame, std::uint32_t unit) noexcept {
        const double clamped = std::max(0.0, frame);
        const double sr = static_cast<double>(std::max<std::uint32_t>(1U, snd.sample_rate));
        if ((unit & kFmodTimeUnitPcm) != 0U) {
            return static_cast<std::uint32_t>(clamped);
        }
        if ((unit & kFmodTimeUnitPcmBytes) != 0U) {
            const std::size_t bpf = std::max<std::size_t>(1U, snd.channels) * 2U;
            return static_cast<std::uint32_t>(clamped * static_cast<double>(bpf));
        }
        return static_cast<std::uint32_t>((clamped * 1000.0) / sr);
    }

    void handle_create_sound(CpuState& s, bool force_stream) {
        const auto create_t0 = std::chrono::steady_clock::now();
        const std::uint64_t name_or_data = win64_arg(s, 1);
        const auto mode = static_cast<std::uint32_t>(win64_arg(s, 2));
        const std::uint64_t exinfo = win64_arg(s, 3);
        const std::uint64_t out_sound = win64_arg(s, 4);
        if (out_sound == 0) {
            win64_return(s, kFmodErrInvalidParam);
            return;
        }

        const bool from_mem = (mode & (kFmodOpenMemory | kFmodOpenMemoryPoint)) != 0U;
        const bool is_stream = force_stream || ((mode & kFmodCreateStream) != 0U);
        std::vector<std::uint8_t> raw_bytes;
        std::string sound_name;

        if (from_mem) {
            std::uint32_t len = 0U;
            if (exinfo != 0) {
                len = crt_detail::get<std::uint32_t>(exinfo + 4U);  // FMOD_CREATESOUNDEXINFO::length
            }
            constexpr std::uint32_t kMaxMemSoundBytes = 128U * 1024U * 1024U;
            if (name_or_data == 0 || len == 0U || len > kMaxMemSoundBytes) {
                crt_detail::put<std::uint64_t>(out_sound, 0U);
                win64_return(s, kFmodErrInvalidParam);
                return;
            }
            raw_bytes.resize(len);
            std::memcpy(raw_bytes.data(),
                        reinterpret_cast<const void*>(static_cast<std::uintptr_t>(name_or_data)), len);
            sound_name = "<memory>";
        } else {
            sound_name = read_guest_cstr(name_or_data);
            if (read_file) {
                if (sound_name.empty() || !read_file(sound_name, raw_bytes)) {
                    // Return FMOD_ERR_FILE_NOTFOUND so Warband's 4-step module -> root
                    // sound/music fallback probes the next path instead of halting on silence.
                    crt_detail::put<std::uint64_t>(out_sound, 0U);
                    win64_return(s, kFmodErrFileNotFound);
                    return;
                }
            }
        }

        std::shared_ptr<wse::asset::AudioCodecBackend> codec;
        {
            const std::lock_guard<std::mutex> lock(m_);
            codec = codec_backend_;
        }

        auto snd = std::make_shared<Sound>();
        snd->name = sound_name;
        snd->mode = mode;
        if ((snd->mode & (kFmod2D | kFmod3D)) == 0U) {
            snd->mode |= kFmod2D;
        }
        snd->is_stream = is_stream;

        const bool allow_lazy_file = !from_mem && static_cast<bool>(read_file) && !sound_name.empty();

        if (!raw_bytes.empty()) {
            if (is_stream) {
                auto shared_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(raw_bytes));
                std::string err;
                auto probe = wse::asset::open_audio_stream(*shared_bytes, sound_name, codec.get(), &err);
                if (probe) {
                    snd->sample_rate = probe->sample_rate() > 0U ? probe->sample_rate() : 44100U;
                    snd->channels = probe->channels() > 0U ? probe->channels() : 2U;
                    snd->total_frames = probe->total_frames() > 0U ? static_cast<std::size_t>(probe->total_frames())
                                                                   : static_cast<std::size_t>(snd->sample_rate);
                    snd->default_frequency = static_cast<float>(snd->sample_rate);
                    if (allow_lazy_file) {
                        // Drop file bytes and decoder state until first play so unplayed streams
                        // hold zero anonymous RAM.
                        snd->lazy_file = true;
                    } else {
                        snd->stream_bytes = std::move(shared_bytes);
                        snd->initial_stream = std::move(probe);
                    }
                } else {
                    auto pcm = std::make_shared<wse::asset::AudioPcmBuffer>();
                    if (wse::asset::decode_audio_bytes(*shared_bytes, sound_name, codec.get(), *pcm, &err) &&
                        pcm->valid()) {
                        snd->is_stream = false;
                        snd->sample_rate = pcm->sample_rate;
                        snd->channels = pcm->channels;
                        snd->total_frames = pcm->frame_count();
                        snd->default_frequency = static_cast<float>(pcm->sample_rate);
                        snd->pcm = std::move(pcm);
                    }
                }
            } else if (!probe_sound_header(*snd, raw_bytes, sound_name, codec.get(), allow_lazy_file)) {
                auto pcm = std::make_shared<wse::asset::AudioPcmBuffer>();
                std::string err;
                if (wse::asset::decode_audio_bytes(raw_bytes, sound_name, codec.get(), *pcm, &err) && pcm->valid()) {
                    snd->sample_rate = pcm->sample_rate;
                    snd->channels = pcm->channels;
                    snd->total_frames = pcm->frame_count();
                    snd->default_frequency = static_cast<float>(pcm->sample_rate);
                    // A long compressed sound (an ambience) keeps only its file bytes (or loads
                    // from disk on first play): each channel decodes its own stream while it plays.
                    constexpr std::size_t kStreamFromBytesAt = 2U << 20U;
                    const auto kind = wse::asset::detect_audio_codec(raw_bytes, sound_name);
                    if (pcm->samples.size() * sizeof(pcm->samples[0]) >= kStreamFromBytesAt &&
                        (kind == wse::asset::AudioCodecKind::ogg || kind == wse::asset::AudioCodecKind::mp3 ||
                         kind == wse::asset::AudioCodecKind::flac)) {
                        snd->is_stream = true;
                        if (allow_lazy_file) {
                            snd->lazy_file = true;
                        } else {
                            snd->stream_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(raw_bytes));
                        }
                    } else {
                        snd->pcm = std::move(pcm);
                    }
                }
            }
        }

        snd->counted_bytes = static_cast<std::int64_t>(
            (snd->pcm ? snd->pcm->samples.size() * sizeof(snd->pcm->samples[0]) : 0U) +
            (snd->stream_bytes ? snd->stream_bytes->size() : 0U));
        sound_bytes_live().fetch_add(snd->counted_bytes, std::memory_order_relaxed);
        const std::uint64_t handle = next_handle();
        {
            const std::lock_guard<std::mutex> lock(m_);
            sounds_[handle] = std::move(snd);
        }
        sounds_created_.fetch_add(1U, std::memory_order_relaxed);
        crt_detail::put<std::uint64_t>(out_sound, handle);
        win64_return(s, kFmodOk);
        load_stats().creates.fetch_add(1U, std::memory_order_relaxed);
        load_stats().create_ns.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - create_t0).count()),
                                         std::memory_order_relaxed);
    }

    // Probes an Ogg Vorbis, MP3, or (when file-backed) WAV sound's headers without full PCM decode
    // at createSound. When `allow_lazy_file` is true, the raw file bytes are dropped too and reloaded
    // from `read_file` on first play, so the ~90% of module sounds never played hold zero RAM.
    static bool probe_sound_header(Sound& snd, std::vector<std::uint8_t>& raw_bytes, const std::string& name,
                                   wse::asset::AudioCodecBackend* codec, bool allow_lazy_file) {
        const auto kind = wse::asset::detect_audio_codec(raw_bytes, name);
        constexpr std::size_t kStreamFromBytesAt = 2U << 20U;  // bytes of 16-bit PCM
        if (kind == wse::asset::AudioCodecKind::wav) {
            if (!allow_lazy_file) return false;
            wse::asset::WavLayout lay{};
            std::string err;
            if (!wse::asset::parse_wav_layout(raw_bytes, lay, &err) || lay.frame_count() == 0U ||
                lay.sample_rate == 0U || lay.channels == 0U) {
                return false;
            }
            snd.sample_rate = lay.sample_rate;
            snd.channels = (lay.channels <= 2U) ? lay.channels : 2U;
            snd.total_frames = lay.frame_count();
            snd.default_frequency = static_cast<float>(snd.sample_rate);
            snd.is_stream = false;
            snd.decode_on_play = true;
            snd.lazy_file = true;
            return true;
        }
        if (kind != wse::asset::AudioCodecKind::ogg && kind != wse::asset::AudioCodecKind::mp3 &&
            kind != wse::asset::AudioCodecKind::flac) return false;
        std::string err;
        const auto probe = wse::asset::open_audio_stream(raw_bytes, name, codec, &err);
        if (!probe || probe->total_frames() == 0U || probe->sample_rate() == 0U || probe->channels() == 0U) {
            return false;
        }
        snd.sample_rate = probe->sample_rate();
        snd.channels = static_cast<std::uint16_t>(probe->channels());
        snd.total_frames = static_cast<std::size_t>(probe->total_frames());
        snd.default_frequency = static_cast<float>(snd.sample_rate);
        const bool long_sound = snd.total_frames * snd.channels * 2U >= kStreamFromBytesAt;
        snd.is_stream = long_sound;
        snd.decode_on_play = !long_sound;
        if (allow_lazy_file) {
            snd.lazy_file = true;
        } else {
            snd.stream_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(raw_bytes));
        }
        return true;
    }

    // The first play of a `decode_on_play` sound: decode outside `m_` (the mixer waits on it), then
    // swap the PCM in for the file bytes.
    void decode_sound_now(Sound& snd, const std::shared_ptr<const std::vector<std::uint8_t>>& bytes,
                          const std::string& name, wse::asset::AudioCodecBackend* codec) {
        const auto t0 = std::chrono::steady_clock::now();
        auto pcm = std::make_shared<wse::asset::AudioPcmBuffer>();
        std::string err;
        const bool ok = bytes && !bytes->empty() &&
                        wse::asset::decode_audio_bytes(*bytes, name, codec, *pcm, &err) && pcm->valid();
        const auto ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        LoadStats& st = load_stats();
        st.play_decodes.fetch_add(1U, std::memory_order_relaxed);
        st.play_decode_ns.fetch_add(ns, std::memory_order_relaxed);
        std::uint64_t prev = st.play_decode_max_ns.load(std::memory_order_relaxed);
        while (prev < ns && !st.play_decode_max_ns.compare_exchange_weak(prev, ns, std::memory_order_relaxed)) {
        }
        const std::lock_guard<std::mutex> lock(m_);
        if (!snd.decode_on_play) return;  // another thread's play decoded it first
        snd.decode_on_play = false;
        snd.lazy_file = false;
        if (!ok) return;  // plays silent, as a sound that failed to decode at createSound
        snd.total_frames = pcm->frame_count();
        const auto counted = static_cast<std::int64_t>(pcm->samples.size() * sizeof(pcm->samples[0]));
        sound_bytes_live().fetch_add(counted - snd.counted_bytes, std::memory_order_relaxed);
        snd.counted_bytes = counted;
        snd.pcm = std::move(pcm);
        snd.stream_bytes.reset();
    }

    void handle_play_sound(CpuState& s) {
        const auto ch_id = static_cast<std::int32_t>(win64_arg(s, 1));
        const std::uint64_t sound_handle = win64_arg(s, 2);
        const bool paused = (win64_arg(s, 3) & 0xFFU) != 0U;
        const std::uint64_t out_ch = win64_arg(s, 4);

        CombatHapticPulse pulse{};
        HapticFn haptic_cb;
        std::uint64_t ch_handle = 0;

        // A stream's decoder is opened here, without `m_`: it copies the file bytes (a long ambience
        // is up to 15 MB) and reads the headers, and the mixer waits on `m_`. A decoded sound's pages
        // are touched here too: one played rarely is often in swap (2.6 GB of it in a battle), and
        // the fault then stalls this thread, not the mixer's.
        std::unique_ptr<wse::asset::AudioStreamDecoder> pre_stream;
        {
            std::shared_ptr<const std::vector<std::uint8_t>> bytes;
            std::shared_ptr<const wse::asset::AudioPcmBuffer> pcm;
            std::shared_ptr<wse::asset::AudioCodecBackend> codec;
            std::shared_ptr<Sound> to_decode;
            std::shared_ptr<Sound> to_load_stream;
            bool need_read = false;
            std::string name;
            {
                const std::lock_guard<std::mutex> lock(m_);
                const auto sit = sounds_.find(sound_handle);
                if (sit != sounds_.end() && sit->second && sit->second->decode_on_play && !sit->second->pcm) {
                    to_decode = sit->second;
                    bytes = sit->second->stream_bytes;
                    need_read = sit->second->lazy_file && !bytes;
                    name = sit->second->name;
                    codec = codec_backend_;
                } else if (sit != sounds_.end() && sit->second && sit->second->is_stream && !sit->second->initial_stream) {
                    bytes = sit->second->stream_bytes;
                    if (sit->second->lazy_file && !bytes) {
                        to_load_stream = sit->second;
                        need_read = true;
                    }
                    name = sit->second->name;
                    codec = codec_backend_;
                } else if (sit != sounds_.end() && sit->second) {
                    pcm = sit->second->pcm;
                }
            }
            if (need_read && read_file && !name.empty()) {
                const auto t0 = std::chrono::steady_clock::now();
                std::vector<std::uint8_t> disk_bytes;
                const bool read_ok = read_file(name, disk_bytes) && !disk_bytes.empty();
                const auto ns = static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
                LoadStats& st = load_stats();
                st.play_reads.fetch_add(1U, std::memory_order_relaxed);
                st.play_read_ns.fetch_add(ns, std::memory_order_relaxed);
                std::uint64_t prev = st.play_read_max_ns.load(std::memory_order_relaxed);
                while (prev < ns && !st.play_read_max_ns.compare_exchange_weak(prev, ns, std::memory_order_relaxed)) {
                }
                const std::size_t sz = read_ok ? disk_bytes.size() : 0U;
                if (read_ok) {
                    bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(disk_bytes));
                }
                if (ns >= kSlowReadLogNs && on_slow_read) {
                    on_slow_read(name, ns, sz);
                }
            }
            if (to_decode) {
                decode_sound_now(*to_decode, bytes, name, codec.get());
                bytes.reset();
            }
            if (to_load_stream) {
                const std::lock_guard<std::mutex> lock(m_);
                if (to_load_stream->lazy_file && !to_load_stream->stream_bytes) {
                    to_load_stream->lazy_file = false;
                    if (bytes) {
                        const auto counted = static_cast<std::int64_t>(bytes->size());
                        sound_bytes_live().fetch_add(counted - to_load_stream->counted_bytes, std::memory_order_relaxed);
                        to_load_stream->counted_bytes = counted;
                        to_load_stream->stream_bytes = bytes;
                    }
                } else if (to_load_stream->stream_bytes) {
                    bytes = to_load_stream->stream_bytes;
                }
            }
            if (pcm) {
                const std::vector<std::int16_t>& v = pcm->samples;
                std::int32_t sum = 0;
                for (std::size_t i = 0; i < v.size(); i += 2048U) sum += v[i];  // one read per 4 KiB page
                if (!v.empty()) sum += v.back();
                static std::atomic<std::int32_t> sink{0};
                sink.store(sum, std::memory_order_relaxed);  // keeps the reads
            }
            if (bytes) {
                std::string err;
                pre_stream = wse::asset::open_audio_stream(*bytes, name, codec.get(), &err);
            }
        }

        {
            const std::lock_guard<std::mutex> lock(m_);
            if (channels_.empty()) {
                init_channel_pool_locked(max_channels_);
            }
            const auto sit = sounds_.find(sound_handle);
            std::shared_ptr<Sound> snd = (sit != sounds_.end()) ? sit->second : nullptr;
            const std::int32_t new_prio = snd ? snd->default_priority : 128;

            Channel* slot = nullptr;
            if (ch_id == kFmodChannelReuse && out_ch != 0) {
                const std::uint64_t existing = crt_detail::get<std::uint64_t>(out_ch);
                slot = resolve_channel_locked(existing);
            } else if (ch_id >= 0 && static_cast<std::size_t>(ch_id) < channels_.size()) {
                slot = &channels_[static_cast<std::size_t>(ch_id)];
            }

            if (slot == nullptr) {
                // Find an idle slot first.
                for (auto& c : channels_) {
                    if (!c.playing) {
                        slot = &c;
                        break;
                    }
                }
                // All slots busy: evict lowest-priority (highest numeric priority), oldest channel.
                if (slot == nullptr) {
                    slot = find_eviction_victim_locked(new_prio);
                }
                if (slot == nullptr) {
                    {
                        const std::lock_guard<std::mutex> stats_lock(mix_stats_mutex());
                        ++mix_stats().refused;
                    }
                    if (out_ch != 0) crt_detail::put<std::uint64_t>(out_ch, 0U);
                    win64_return(s, kFmodErrInvalidHandle);
                    return;
                }
            }

            if (slot->playing) {
                if (audible(*slot)) {
                    const std::lock_guard<std::mutex> stats_lock(mix_stats_mutex());
                    ++mix_stats().replaced;
                }
                cut_channel_locked(*slot, true);
            }

            const std::int32_t saved_index = slot->index;
            *slot = Channel{};
            slot->index = saved_index;
            slot->generation = ++generation_;
            slot->handle = make_channel_handle(static_cast<std::size_t>(saved_index), slot->generation);
            slot->handle_valid = true;
            slot->sound_handle = sound_handle;
            slot->started_at = std::chrono::steady_clock::now();
            slot->sound = snd;
            slot->mode = snd ? snd->mode : (kFmod2D | kFmodLoopOff);
            slot->volume = snd ? snd->default_volume : 1.0F;
            slot->frequency = snd ? snd->default_frequency : 44100.0F;
            slot->priority = new_prio;
            slot->playing = (snd != nullptr && (snd->pcm != nullptr || snd->stream_bytes != nullptr));
            slot->paused = paused;

            if (snd && snd->is_stream && snd->stream_bytes) {
                if (snd->initial_stream) {
                    slot->stream = std::move(snd->initial_stream);
                } else if (pre_stream) {
                    slot->stream = std::move(pre_stream);
                } else {
                    std::string err;
                    slot->stream =
                        wse::asset::open_audio_stream(*snd->stream_bytes, snd->name, codec_backend_.get(), &err);
                }
                if (!slot->stream) {
                    slot->playing = false;
                }
            }

            ch_handle = slot->handle;
            if (slot->playing && !slot->paused) {
                pulse = maybe_trigger_haptic_locked(*slot);
                haptic_cb = on_haptic;
            }
        }

        // Before the game learns the new sound's channel: that channel's last sound may have ended (or
        // been cut off just now) since `System::update`, and its owner must let go of the number first.
        deliver_end_callbacks(s);
        if (out_ch != 0) {
            crt_detail::put<std::uint64_t>(out_ch, ch_handle);
        }
        if (pulse.kind != CombatHapticKind::none && haptic_cb) {
            haptic_cb(pulse);
        }
        win64_return(s, kFmodOk);
    }

    CombatHapticPulse maybe_trigger_haptic_locked(Channel& c) {
        if (!c.sound || c.sound->name.empty() || !on_haptic) {
            return {};
        }
        const bool is_3d = ((c.mode & kFmod3D) != 0U) && ((c.mode & kFmod3DHeadRelative) == 0U);
        // Never fire haptics for unpositioned 3D sounds (wait until Channel::set3DAttributes provides position).
        if (is_3d && !c.has_3d_pos) {
            return {};
        }
        float dist = 0.0F;
        if (is_3d) {
            const wse::core::WseVec4 d = c.position - listener_.position;
            dist = d.length() * distance_factor_;
        }
        const auto now_ms = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        const CombatHapticPulse pulse = haptics_.evaluate(c.sound->name, is_3d, dist, c.volume, now_ms);
        if (pulse.kind != CombatHapticKind::none) {
            c.haptic_fired = true;
        }
        return pulse;
    }

    Channel* find_eviction_victim_locked(std::int32_t new_priority) noexcept {
        Channel* worst = nullptr;
        std::int32_t worst_prio = -1;
        std::uint64_t worst_gen = UINT64_MAX;
        for (auto& c : channels_) {
            if (!c.playing) return &c;
            if (c.priority > worst_prio || (c.priority == worst_prio && c.generation < worst_gen)) {
                worst_prio = c.priority;
                worst_gen = c.generation;
                worst = &c;
            }
        }
        if (worst != nullptr && new_priority <= worst_prio) {
            return worst;
        }
        return nullptr;
    }

    // Ends a sound before its end. A waveform cut at full level clicks, so its next few milliseconds
    // fade out in `tail_`, which the next mixed block adds. Only for sounds that are being heard.
    void cut_channel_locked(Channel& c, bool fire_callback) {
        if (c.playing && !c.paused && !app_paused_ && c.has_gain && c.sound && (c.gain_l > 1e-4F || c.gain_r > 1e-4F)) {
            Channel t;  // no callback, and its handle stays invalid
            t.sound = c.sound;
            t.stream = std::move(c.stream);
            t.stream_buf = std::move(c.stream_buf);
            t.stream_buf_frames = std::exchange(c.stream_buf_frames, 0U);
            t.stream_buf_cursor = c.stream_buf_cursor;
            t.cursor_frame = c.cursor_frame;
            t.playing = true;
            const double step = static_cast<double>(std::max(100.0F, c.frequency)) /
                                static_cast<double>(std::max<std::uint32_t>(8000U, output_sample_rate_));
            tail_.resize(kTailFrames * 2U, 0.0F);
            constexpr float inv_n = 1.0F / static_cast<float>(kTailFrames);
            if (t.sound->is_stream) {
                mix_stream_channel_locked(t, kTailFrames, tail_.data(), c.gain_l, c.gain_r, -c.gain_l, -c.gain_r, inv_n,
                                          step, false);
            } else if (t.sound->pcm != nullptr && t.sound->pcm->valid()) {
                mix_pcm_channel_locked(t, kTailFrames, tail_.data(), c.gain_l, c.gain_r, -c.gain_l, -c.gain_r, inv_n, step,
                                       false);
            }
        }
        stop_channel_locked(c, fire_callback);
    }

    void stop_channel_locked(Channel& c, bool fire_callback) {
        const bool was_playing = c.playing;
        const std::uint64_t cb_va = c.callback_va;
        const std::uint64_t handle = c.handle;
        c.playing = false;
        c.sound.reset();
        c.sound_handle = 0U;
        c.stream.reset();
        c.stream_buf.clear();
        c.stream_buf_frames = 0U;
        c.stream_buf_cursor = 0.0;
        if (was_playing && fire_callback && cb_va != 0) {
            pending_end_callbacks_.push_back(PendingCallback{handle, cb_va, c.user});
        }
    }

    // `mbMission::updateCamera` asks for the rain on every frame while its channel number is -1, but
    // `mbSoundManager::update` starts what was asked for only every 0.5 s: 47 copies at 119 fps
    // (issue 18). Reading the file for each put them some mixer blocks apart, and the sum rumbled.
    // The game keeps only the last one's number (`user` points to it), so that one replaces the
    // others. No end callback: it would set the number back to -1 and start the rain again.
    // Only copies started just before: `play_sound` in module scripts uses one variable for every
    // sound, and a script can keep an older copy's number (`store_last_sound_channel`).
    void drop_superseded_loops_locked(const Channel& c) {
        const auto looped_2d = [](const Channel& x) {
            return (x.mode & kFmod3D) == 0U && (x.mode & (kFmodLoopNormal | kFmodLoopBidi)) != 0U;
        };
        if (c.user == 0U || !c.sound || !c.sound->is_stream || c.sound->name == "<memory>" || !looped_2d(c)) return;
        for (auto& o : channels_) {
            if (&o == &c || !o.playing || o.user != c.user || !o.sound || o.sound->name != c.sound->name ||
                !looped_2d(o) || c.started_at - o.started_at > superseded_within) {
                continue;
            }
            const std::shared_ptr<Sound> snd = o.sound;
            cut_channel_locked(o, false);
            // The game never releases these sounds: drop the file bytes until a next play, if any.
            if (snd != c.sound && snd->stream_bytes && read_file) {
                snd->stream_bytes.reset();
                snd->lazy_file = true;
                sound_bytes_live().fetch_sub(snd->counted_bytes, std::memory_order_relaxed);
                snd->counted_bytes = 0;
            }
        }
    }

    // Moves a streamed sound to `target_frame`. A decoder only reads forward, so a new one reads up to
    // there: seconds of music, with the lock released so the mixer keeps playing (the old place).
    void seek_stream_channel(std::unique_lock<std::mutex>& lock, std::uint64_t handle, std::size_t target_frame) {
        Channel* c = resolve_channel_locked(handle);
        if (c == nullptr || !c->sound || !c->sound->stream_bytes) return;
        const std::shared_ptr<Sound> snd = c->sound;
        const auto bytes = snd->stream_bytes;
        const auto codec = codec_backend_;
        lock.unlock();
        std::string err;
        auto stream = wse::asset::open_audio_stream(*bytes, snd->name, codec.get(), &err);
        std::size_t at = 0U;
        std::vector<float> discard;
        while (stream && at < target_frame) {
            const std::size_t got = stream->read_frames(std::min<std::size_t>(target_frame - at, 2048U), discard);
            if (got == 0U) break;
            at += got;
        }
        lock.lock();
        c = resolve_channel_locked(handle);
        if (c == nullptr || c->sound != snd) return;  // stopped or replaced meanwhile
        c->stream = std::move(stream);
        c->stream_buf.clear();
        c->stream_buf_frames = 0U;
        c->stream_buf_cursor = 0.0;
        c->stream_eof = (c->stream == nullptr) || at < target_frame;
        c->cursor_frame = static_cast<double>(at);
    }

    // Mono sounds pan with constant power: 71% on each side in the middle, 100% on one side at the end
    // (FMOD's documentation of `setPan`). Stereo ones play at 100% in the middle, and never above it.
    static void pan_gains(const Channel& c, float gain, float pan, float& out_l, float& out_r) noexcept {
        const float angle = (pan + 1.0F) * 0.25F * 3.14159265358979323846F;
        out_l = std::cos(angle);
        out_r = std::sin(angle);
        const bool stereo = c.stream ? c.stream->channels() >= 2U
                                     : (c.sound != nullptr && c.sound->pcm != nullptr && c.sound->pcm->channels >= 2U);
        if (stereo) {
            out_l = std::min(1.0F, out_l * 1.41421356F);
            out_r = std::min(1.0F, out_r * 1.41421356F);
        }
        out_l *= gain;
        out_r *= gain;
    }

    void compute_channel_gains_locked(const Channel& c, float& out_l, float& out_r) const noexcept {
        const float master = master_volume_.load(std::memory_order_relaxed);
        const float base_gain = std::max(0.0F, c.volume) * master;
        if (base_gain <= 1e-5F) {
            out_l = 0.0F;
            out_r = 0.0F;
            return;
        }
        const bool is_3d = ((c.mode & kFmod3D) != 0U);
        if (!is_3d) {
            const float pan = (c.sound != nullptr) ? std::clamp(c.sound->default_pan, -1.0F, 1.0F) : 0.0F;
            pan_gains(c, base_gain, pan, out_l, out_r);
            return;
        }

        const bool head_rel = ((c.mode & kFmod3DHeadRelative) != 0U);
        const wse::core::WseVec4 rel = head_rel ? c.position : (c.position - listener_.position);
        const float dist = rel.length() * distance_factor_;
        const float min_d = (c.sound != nullptr) ? std::max(1e-3F, c.sound->min_dist) : 2.0F;
        const float max_d = (c.sound != nullptr) ? std::max(min_d, c.sound->max_dist) : 80.0F;

        float atten = 1.0F;
        if (dist > min_d) {
            if ((c.mode & kFmod3DLinearRolloff) != 0U) {
                const float span = std::max(1e-3F, max_d - min_d);
                atten = std::clamp(1.0F - (dist - min_d) / span, 0.0F, 1.0F);
            } else {
                const float clamped_d = std::min(dist, max_d);
                const float denom = min_d + rolloff_scale_ * (clamped_d - min_d);
                atten = (denom > 1e-4F) ? std::clamp(min_d / denom, 0.0F, 1.0F) : 1.0F;
                if (dist >= max_d) {
                    atten *= 0.25F;
                }
            }
        }

        float pan = 0.0F;
        if (dist > 1e-4F) {
            const wse::core::WseVec4 dir{rel.x / (rel.length()), rel.y / (rel.length()), rel.z / (rel.length()), 0.0F};
            pan = std::clamp(dir.dot(listener_.right), -1.0F, 1.0F);
        }
        pan_gains(c, base_gain * atten, pan, out_l, out_r);
    }

    void mix_locked(std::size_t frame_count, float* out) {
        const double out_sr = static_cast<double>(std::max<std::uint32_t>(8000U, output_sample_rate_));
        const float inv_n = 1.0F / static_cast<float>(frame_count);

        for (auto& c : channels_) {
            if (!c.playing || c.paused || !c.sound) {
                continue;
            }

            float target_l = 0.0F;
            float target_r = 0.0F;
            compute_channel_gains_locked(c, target_l, target_r);
            const float start_l = c.has_gain ? c.gain_l : target_l;
            const float start_r = c.has_gain ? c.gain_r : target_r;
            c.gain_l = target_l;
            c.gain_r = target_r;
            c.has_gain = true;

            const bool loop = ((c.mode & (kFmodLoopNormal | kFmodLoopBidi)) != 0U) &&
                              ((c.mode & kFmodLoopOff) == 0U);
            const double step = static_cast<double>(std::max(100.0F, c.frequency)) / out_sr;

            if (c.sound->is_stream) {
                mix_stream_channel_locked(c, frame_count, out, start_l, start_r,
                                          target_l - start_l, target_r - start_r, inv_n, step, loop);
            } else if (c.sound->pcm != nullptr && c.sound->pcm->valid()) {
                mix_pcm_channel_locked(c, frame_count, out, start_l, start_r,
                                       target_l - start_l, target_r - start_r, inv_n, step, loop);
            } else {
                stop_channel_locked(c, true);
            }
        }

        const std::size_t total_samples = frame_count * 2U;
        if (!tail_.empty()) {
            const std::size_t n = std::min(tail_.size(), total_samples);
            for (std::size_t i = 0; i < n; ++i) out[i] += tail_[i];
            tail_.erase(tail_.begin(), tail_.begin() + static_cast<std::ptrdiff_t>(n));
        }
        if (phone_speaker().load(std::memory_order_relaxed)) {
            cut_deep_bass_locked(out, frame_count, out_sr);
        } else {
            bass_cut_ = {};
        }
        note_mix_locked(out, total_samples);
        for (std::size_t i = 0; i < total_samples; ++i) {
            out[i] = wse::platform::soft_clip_sample(out[i]);
        }
    }

    // A 2nd order Butterworth high-pass at 100 Hz: it takes 98% of the hit sounds' energy below 60 Hz,
    // and 200 Hz loses 0.3 dB. Steeper ones raise the peaks of those sounds more, into the clipper.
    void cut_deep_bass_locked(float* io, std::size_t frames, double sample_rate) noexcept {
        const double w = 2.0 * 3.14159265358979323846 * 100.0 / sample_rate;
        const double cw = std::cos(w);
        const double alpha = std::sin(w) * 0.70710678118654752440;
        const double a0 = 1.0 + alpha;
        const double b0 = (1.0 + cw) / (2.0 * a0);
        const double a1 = -2.0 * cw / a0;
        const double a2 = (1.0 - alpha) / a0;
        for (std::size_t ch = 0; ch < 2U; ++ch) {
            auto [z1, z2] = bass_cut_[ch];
            for (std::size_t i = ch; i < frames * 2U; i += 2U) {
                if (!std::isfinite(io[i])) continue;  // counted below, then silenced by the clipper
                const double x = static_cast<double>(io[i]);
                const double y = b0 * x + z1;
                z1 = -2.0 * b0 * x - a1 * y + z2;
                z2 = b0 * x - a2 * y;
                io[i] = static_cast<float>(y);
            }
            // Silence decays towards zero for ever, and such tiny numbers are slow.
            bass_cut_[ch] = {std::fabs(z1) < 1e-12 ? 0.0 : z1, std::fabs(z2) < 1e-12 ? 0.0 : z2};
        }
    }

    static std::mutex& mix_stats_mutex() noexcept { static std::mutex m; return m; }
    static MixStats& mix_stats() noexcept { static MixStats st; return st; }
    static bool audible(const Channel& c) noexcept { return !c.paused && (c.gain_l > 1e-3F || c.gain_r > 1e-3F); }

    // Only reads the mixed block: the sound itself is not changed.
    void note_mix_locked(const float* out, std::size_t samples) {
        float peak = 0.0F;
        std::uint32_t squashed = 0;
        std::uint32_t over = 0;
        std::uint32_t bad = 0;
        for (std::size_t i = 0; i < samples; ++i) {
            const float a = std::fabs(out[i]);
            if (!(a <= std::numeric_limits<float>::max())) {
                ++bad;
                continue;
            }
            peak = std::max(peak, a);
            squashed += a > 0.8F ? 1U : 0U;
            over += a > 1.0F ? 1U : 0U;
        }
        std::uint32_t playing = 0;
        std::uint32_t heard = 0;
        for (const auto& c : channels_) {
            if (!c.playing || c.paused) continue;
            ++playing;
            heard += audible(c) ? 1U : 0U;
        }
        const std::lock_guard<std::mutex> lock(mix_stats_mutex());
        MixStats& st = mix_stats();
        st.frames += samples / 2U;
        st.squashed += squashed;
        st.over += over;
        st.bad += bad;
        st.max_playing = std::max(st.max_playing, playing);
        st.max_audible = std::max(st.max_audible, heard);
        if (peak > st.peak) {
            // A list costs some string work, so only for a clearly louder block than the last listed.
            if (peak > 0.8F && (st.loudest.empty() || peak > st.peak * 1.05F)) {
                st.loudest = describe_channels_locked();
                st.loudest_at = std::chrono::steady_clock::now();
            }
            st.peak = peak;
        }
    }

    // "name xcopies vol=summed gain speed=percent" of the six loudest sounds, by their gain.
    [[nodiscard]] std::string describe_channels_locked() const {
        struct Group {
            std::string name;
            int copies = 0;
            float gain = 0.0F;
            float speed = 1.0F;  // the one furthest from normal
        };
        std::vector<Group> groups;
        for (const auto& c : channels_) {
            if (!c.playing || !c.sound || !audible(c)) continue;
            const std::string& full = c.sound->name;
            const std::size_t slash = full.find_last_of("/\\");
            const std::string name = slash == std::string::npos ? full : full.substr(slash + 1U);
            auto g = std::find_if(groups.begin(), groups.end(), [&](const Group& x) { return x.name == name; });
            if (g == groups.end()) {
                groups.push_back(Group{name});
                g = groups.end() - 1;
            }
            ++g->copies;
            g->gain += std::max(c.gain_l, c.gain_r);
            const float speed = c.frequency / std::max(1.0F, c.sound->default_frequency);
            if (std::fabs(speed - 1.0F) > std::fabs(g->speed - 1.0F)) g->speed = speed;
        }
        std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return a.gain > b.gain; });
        std::string text;
        for (std::size_t i = 0; i < std::min<std::size_t>(groups.size(), 6U); ++i) {
            char tail[64];
            std::snprintf(tail, sizeof(tail), " x%d vol=%.2f speed=%d%%", groups[i].copies,
                          static_cast<double>(groups[i].gain), static_cast<int>(std::lround(groups[i].speed * 100.0F)));
            text += (i == 0U ? "" : ", ") + groups[i].name + tail;
        }
        if (groups.size() > 6U) text += ", +" + std::to_string(groups.size() - 6U) + " more";
        return text;
    }

    // Resamples one sound into `out` (linear interpolation, the gain ramping from start to target
    // over the block). In a battle most channels are soldiers too far away to hear: a channel
    // whose gain is zero for the whole block only moves its cursor. The cursor runs in 32.32
    // fixed point, and frames whose next sample is inside the sound go through a loop with no
    // end-of-sound check; the frame at the end (wrap or stop) takes the general path.
    void mix_pcm_channel_locked(Channel& c, std::size_t frame_count, float* out,
                                float start_l, float start_r, float dl, float dr, float inv_n,
                                double step, bool loop) {
        const auto& pcm = *c.sound->pcm;
        const std::size_t total = pcm.frame_count();
        if (total == 0U) {
            stop_channel_locked(c, true);
            return;
        }
        const bool stereo = (pcm.channels >= 2U);
        const std::int16_t* data = pcm.samples.data();  // 16-bit: the gains carry the 1/32768 scale
        constexpr double kOne = 4294967296.0;  // 2^32
        const std::uint64_t end_pos = static_cast<std::uint64_t>(total) << 32U;
        const std::uint64_t inc = static_cast<std::uint64_t>(step * kOne);
        std::uint64_t pos = c.cursor_frame <= 0.0 ? 0U : static_cast<std::uint64_t>(c.cursor_frame * kOne);

        if (start_l == 0.0F && start_r == 0.0F && dl == 0.0F && dr == 0.0F) {
            const std::uint64_t moved = pos + inc * static_cast<std::uint64_t>(frame_count);
            if (moved >= end_pos) {
                if (!loop) {
                    stop_channel_locked(c, true);
                    return;
                }
                pos = moved % end_pos;
            } else {
                pos = moved;
            }
            c.cursor_frame = static_cast<double>(pos) / kOne;
            return;
        }

        constexpr float kS = wse::asset::AudioPcmBuffer::kSampleScale;
        start_l *= kS;
        start_r *= kS;
        dl *= kS;
        dr *= kS;
        const float ddl = dl * inv_n;
        const float ddr = dr * inv_n;
        constexpr float kFrac = 1.0F / 4294967296.0F;
        const std::uint64_t last_pos = static_cast<std::uint64_t>(total - 1U) << 32U;  // i0 + 1 < total below
        std::size_t f = 0;
        while (f < frame_count) {
            if (pos >= end_pos) {
                if (loop) {
                    pos %= end_pos;
                } else {
                    stop_channel_locked(c, true);
                    break;
                }
            }
            // Frames whose sample and the next one are both inside the sound.
            std::size_t run = 0;
            if (pos < last_pos && inc != 0U) {
                run = static_cast<std::size_t>((last_pos - pos + inc - 1U) / inc);
                run = std::min(run, frame_count - f);
            } else if (pos < last_pos) {
                run = frame_count - f;
            }
            if (run != 0U) {
                float gl = start_l + ddl * static_cast<float>(f);
                float gr = start_r + ddr * static_cast<float>(f);
                float* o = out + f * 2U;
                if (stereo) {
                    for (std::size_t k = 0; k < run; ++k) {
                        const std::size_t i0 = static_cast<std::size_t>(pos >> 32U) * 2U;
                        const float frac = static_cast<float>(pos & 0xFFFFFFFFU) * kFrac;
                        const float a0 = data[i0], a1 = data[i0 + 1U], b0 = data[i0 + 2U], b1 = data[i0 + 3U];
                        o[0] += (a0 + (b0 - a0) * frac) * gl;
                        o[1] += (a1 + (b1 - a1) * frac) * gr;
                        o += 2;
                        gl += ddl;
                        gr += ddr;
                        pos += inc;
                    }
                } else {
                    for (std::size_t k = 0; k < run; ++k) {
                        const std::size_t i0 = static_cast<std::size_t>(pos >> 32U);
                        const float frac = static_cast<float>(pos & 0xFFFFFFFFU) * kFrac;
                        const float s = data[i0] + (data[i0 + 1U] - data[i0]) * frac;
                        o[0] += s * gl;
                        o[1] += s * gr;
                        o += 2;
                        gl += ddl;
                        gr += ddr;
                        pos += inc;
                    }
                }
                f += run;
                continue;
            }
            // The last frame of the sound: its next sample wraps to the start (or repeats).
            const auto i0 = static_cast<std::size_t>(pos >> 32U);
            const std::size_t i1 = (i0 + 1U < total) ? (i0 + 1U) : (loop ? 0U : i0);
            const float frac = static_cast<float>(pos & 0xFFFFFFFFU) * kFrac;
            float sl = 0.0F;
            float sr = 0.0F;
            if (stereo) {
                sl = data[i0 * 2U] + (data[i1 * 2U] - data[i0 * 2U]) * frac;
                sr = data[i0 * 2U + 1U] + (data[i1 * 2U + 1U] - data[i0 * 2U + 1U]) * frac;
            } else {
                sl = sr = data[i0] + (data[i1] - data[i0]) * frac;
            }
            const float tt = static_cast<float>(f) * inv_n;
            out[f * 2U] += sl * (start_l + dl * tt);
            out[f * 2U + 1U] += sr * (start_r + dr * tt);
            pos += inc;
            ++f;
        }
        if (c.playing) c.cursor_frame = static_cast<double>(pos) / kOne;
    }

    bool refill_stream_locked(Channel& c, bool loop) {
        if (!c.stream) return false;
        constexpr std::size_t kChunk = 2048U;
        const std::size_t stride = (c.stream->channels() >= 2U) ? 2U : 1U;
        const bool had_prev = (c.stream_buf_frames > 0U && c.stream_buf.size() >= c.stream_buf_frames * stride);
        float prev0 = 0.0F;
        float prev1 = 0.0F;
        if (had_prev) {
            const std::size_t last = (c.stream_buf_frames - 1U) * stride;
            prev0 = c.stream_buf[last];
            if (stride == 2U) prev1 = c.stream_buf[last + 1U];
        }

        std::size_t got = c.stream->read_frames(kChunk, c.stream_scratch);
        if (got == 0U && loop) {
            if (c.stream->seek_start()) {
                c.cursor_frame = 0.0;
                got = c.stream->read_frames(kChunk, c.stream_scratch);
            }
        }
        if (got == 0U) {
            c.stream_buf_frames = 0U;
            c.stream_buf_cursor = 0.0;
            c.stream_eof = true;
            return false;
        }
        if (had_prev) {
            c.stream_buf.resize((got + 1U) * stride);
            c.stream_buf[0] = prev0;
            if (stride == 2U) c.stream_buf[1] = prev1;
            std::memcpy(c.stream_buf.data() + stride, c.stream_scratch.data(), got * stride * sizeof(float));
            c.stream_buf_frames = got + 1U;
        } else {
            c.stream_buf.swap(c.stream_scratch);
            c.stream_buf_frames = got;
        }
        c.stream_eof = false;
        return true;
    }

    void mix_stream_channel_locked(Channel& c, std::size_t frame_count, float* out,
                                   float start_l, float start_r, float dl, float dr, float inv_n,
                                   double step, bool loop) {
        if (!c.stream) {
            stop_channel_locked(c, true);
            return;
        }
        const bool stereo = (c.stream->channels() >= 2U);
        for (std::size_t f = 0; f < frame_count; ++f) {
            while (c.stream_buf_frames == 0U ||
                   c.stream_buf_cursor >= static_cast<double>(c.stream_buf_frames - 1U)) {
                const bool had_prev = (c.stream_buf_frames > 0U);
                const double carry = had_prev ? (c.stream_buf_cursor - static_cast<double>(c.stream_buf_frames - 1U))
                                              : 0.0;
                if (!refill_stream_locked(c, loop)) {
                    stop_channel_locked(c, true);
                    return;
                }
                c.stream_buf_cursor = std::clamp(carry, 0.0, static_cast<double>(c.stream_buf_frames - 1U));
            }
            const auto i0 = static_cast<std::size_t>(c.stream_buf_cursor);
            const std::size_t i1 = (i0 + 1U < c.stream_buf_frames) ? (i0 + 1U) : i0;
            const float frac = static_cast<float>(c.stream_buf_cursor - static_cast<double>(i0));
            const float* data = c.stream_buf.data();
            float sl = 0.0F;
            float sr = 0.0F;
            if (stereo) {
                sl = data[i0 * 2U] + (data[i1 * 2U] - data[i0 * 2U]) * frac;
                sr = data[i0 * 2U + 1U] + (data[i1 * 2U + 1U] - data[i0 * 2U + 1U]) * frac;
            } else {
                sl = sr = data[i0] + (data[i1] - data[i0]) * frac;
            }
            const float t = static_cast<float>(f) * inv_n;
            out[f * 2U] += sl * (start_l + dl * t);
            out[f * 2U + 1U] += sr * (start_r + dr * t);
            c.stream_buf_cursor += step;
            c.cursor_frame += step;
        }
    }

    // Advances channel cursors when no open output device is available (or during route recovery)
    // so `Channel::isPlaying()` and end callbacks never freeze.
    void advance_silent_locked(std::size_t frame_count) {
        tail_.clear();  // nobody hears it
        if (frame_count == 0U || app_paused_) return;
        const double out_sr = static_cast<double>(std::max<std::uint32_t>(8000U, output_sample_rate_));
        for (auto& c : channels_) {
            if (!c.playing || c.paused || !c.sound) continue;
            const bool loop = ((c.mode & (kFmodLoopNormal | kFmodLoopBidi)) != 0U) &&
                              ((c.mode & kFmodLoopOff) == 0U);
            const double delta = (static_cast<double>(std::max(100.0F, c.frequency)) / out_sr) *
                                 static_cast<double>(frame_count);
            c.cursor_frame += delta;
            const std::size_t total = c.sound->total_frames;
            if (total > 0U && c.cursor_frame >= static_cast<double>(total)) {
                if (loop) {
                    c.cursor_frame = std::fmod(c.cursor_frame, static_cast<double>(total));
                } else {
                    stop_channel_locked(c, true);
                }
            }
        }
    }

    std::size_t pump_one_block_locked(std::size_t target_queued_frames, std::size_t max_block_frames,
                                      bool& more_needed) {
        more_needed = false;
        if (app_paused_ || max_block_frames == 0U) {
            return 0U;
        }
        if (audio_device_ == nullptr || !audio_device_->is_open()) {
            // Reopened by the caller with the lock released (`recover_device`).
            if (audio_device_ != nullptr && on_device_recover) recover_wanted_ = true;
            return 0U;
        }
        output_sample_rate_ = std::max<std::uint32_t>(8000U, audio_device_->spec().sample_rate);
        const std::size_t queued = audio_device_->queued_frames();
        if (queued >= target_queued_frames) {
            return 0U;
        }
        const std::size_t remaining = target_queued_frames - queued;
        const std::size_t block = std::min(remaining, max_block_frames);
        pump_buf_.assign(block * 2U, 0.0F);
        mix_locked(block, pump_buf_.data());
        if (!audio_device_->submit_frames(pump_buf_)) {
            if (on_device_recover) recover_wanted_ = true;
            return 0U;
        }
        more_needed = (remaining > block);
        return block;
    }

    std::size_t pump_locked(std::size_t target_queued_frames, std::size_t max_block_frames) {
        if (max_block_frames == 0U || target_queued_frames == 0U) return 0U;
        const std::size_t max_iters = 1U + (target_queued_frames - 1U) / max_block_frames;
        std::size_t submitted = 0U;
        for (std::size_t iter = 0; iter < max_iters; ++iter) {
            bool more = false;
            const std::size_t n = pump_one_block_locked(target_queued_frames, max_block_frames, more);
            submitted += n;
            if (n == 0U || !more) break;
        }
        return submitted;
    }

    // Mixes at most one block per `m_` acquisition so the game thread's FMOD calls never wait behind
    // a multi-block catch-up after an underrun.
    std::size_t pump_chunked(std::unique_lock<std::mutex>& lock, std::size_t target_queued_frames,
                             std::size_t max_block_frames) {
        if (max_block_frames == 0U || target_queued_frames == 0U) return 0U;
        const std::size_t max_iters = 1U + (target_queued_frames - 1U) / max_block_frames;
        std::size_t submitted = 0U;
        for (std::size_t iter = 0; iter < max_iters && !stop_worker_; ++iter) {
            bool more = false;
            const std::size_t n = pump_one_block_locked(target_queued_frames, max_block_frames, more);
            submitted += n;
            if (n == 0U || !more) break;
            if (iter + 1U < max_iters) {
                lock.unlock();
                std::this_thread::yield();
                lock.lock();
            }
        }
        return submitted;
    }

    // Reopens the output through `on_device_recover` with `lock` (on `m_`) released, so the game
    // thread's FMOD calls never wait for it; `dev_m_` keeps the few calls that reach the device
    // itself (pause, driver name) out until it is done. Returns true when the device is open again.
    bool recover_device(std::unique_lock<std::mutex>& lock) {
        recover_wanted_ = false;
        std::function<bool()> fn = on_device_recover;
        if (!fn) return false;
        lock.unlock();
        bool ok = false;
        {
            const std::lock_guard<std::mutex> dev_lock(dev_m_);
            ok = fn();
        }
        lock.lock();
        if (ok && audio_device_ != nullptr && audio_device_->is_open()) {
            output_sample_rate_ = std::max<std::uint32_t>(8000U, audio_device_->spec().sample_rate);
            device_recoveries_.fetch_add(1U, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    // The mixer wakes every 10 ms and keeps 4,096 frames (about 85 ms at 48 kHz) queued: FMOD's own
    // default on Windows (four buffers of 1,024 samples). With 43 ms, a stall of the mixer thread
    // (the game thread holding `m_`, a page fault into swap, a hot phone) played silence.
    static constexpr std::size_t kQueuedFrames = 4096U;
    // A stall longer than the queue (a 2 s freeze with the game in swap played 85 ms of silence,
    // 2026-12-09) makes the mixer keep more queued for the rest of the session, up to 170 ms.
    static constexpr std::size_t kMaxQueuedFrames = 8192U;
    std::size_t queued_target_ = kQueuedFrames;
    static constexpr std::chrono::milliseconds kWorkerTick{10};

    void worker_loop() {
#if defined(__linux__)
        (void)pthread_setname_np(pthread_self(), "wse-audio");
        cpu::unpin_thread(0);  // not its creator's cores (a thread pinned to the fast ones)
        // Android's audio priority (ANDROID_PRIORITY_AUDIO): the mixer's few ms of work run before
        // the game's threads. Refused off Android; the mixer then runs at normal priority.
        (void)setpriority(PRIO_PROCESS, 0, -16);
#endif
        std::unique_lock<std::mutex> lock(m_);
        auto last_tick = std::chrono::steady_clock::now();
        bool reopened = false;  // the last tick spent its time on opening the output
        while (!stop_worker_) {
            const auto now = std::chrono::steady_clock::now();
            const auto gap = std::chrono::duration_cast<std::chrono::microseconds>(now - last_tick).count();
            auto& max_gap = mixer_max_gap_us();
            for (std::int64_t seen = max_gap.load(std::memory_order_relaxed);
                 gap > seen && !max_gap.compare_exchange_weak(seen, gap, std::memory_order_relaxed);) {
            }
            const auto gap_frames = static_cast<std::size_t>(
                (static_cast<std::uint64_t>(std::max<std::int64_t>(0, gap)) * output_sample_rate_) / 1000000ULL);
            // A longer queue only helps against a late mixer: not after a reopen, nor when the whole app
            // stood still. It stays for the session and delays every sound.
            const bool late_mixer = !reopened && gap_frames < output_sample_rate_ / 2U;
            reopened = false;
            const bool playing = late_mixer && !app_paused_ && audio_device_ != nullptr && audio_device_->is_open();
            if (playing && gap_frames + 512U > queued_target_ && queued_target_ < kMaxQueuedFrames) {
                queued_target_ = std::min(kMaxQueuedFrames, (gap_frames + 1024U + 1023U) & ~std::size_t{1023U});
            }
            std::size_t pumped = pump_chunked(lock, queued_target_, 512U);
            // A failed reopen (no audio route yet) is retried every 500 ms, not every tick.
            if (recover_wanted_ && !stop_worker_ && !app_paused_ && now >= next_recover_at_) {
                reopened = true;
                if (recover_device(lock)) {
                    pumped += pump_chunked(lock, queued_target_, 512U);
                } else {
                    next_recover_at_ = now + std::chrono::milliseconds{500};
                }
            }
            if (pumped == 0U && !app_paused_ && (audio_device_ == nullptr || !audio_device_->is_open())) {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(now - last_tick).count();
                if (us > 0) {
                    const auto frames = static_cast<std::size_t>(
                        (static_cast<std::uint64_t>(us) * static_cast<std::uint64_t>(output_sample_rate_)) /
                        1000000ULL);
                    advance_silent_locked(std::min<std::size_t>(frames, 4096U));
                }
            }
            last_tick = now;
            worker_cv_.wait_for(lock, kWorkerTick, [this] { return stop_worker_; });
        }
    }

    std::uint64_t next_handle_locked() noexcept {
        next_handle_ += 0x10U;
        return next_handle_;
    }

    std::uint64_t next_handle() {
        const std::lock_guard<std::mutex> lock(m_);
        return next_handle_locked();
    }

    Runtime& rt_;
    mutable std::mutex m_;
    // Held around calls into `audio_device_` from outside the mixer thread, and by the mixer while it
    // reopens the device without `m_`. Lock order: `m_` before `dev_m_`.
    mutable std::mutex dev_m_;
    bool recover_wanted_ = false;
    std::chrono::steady_clock::time_point next_recover_at_{};
    std::atomic<std::size_t> device_recoveries_{0U};
    std::condition_variable worker_cv_;
    HostThread worker_;
    bool stop_worker_ = false;
    bool app_paused_ = false;
    wse::platform::AudioDevice* audio_device_ = nullptr;
    std::shared_ptr<wse::asset::AudioCodecBackend> codec_backend_;
    static constexpr std::size_t kTailFrames = 256U;  // 5 ms at 48 kHz
    std::vector<float> tail_;                         // the fade-outs of the sounds cut short since the last block
    std::uint32_t output_sample_rate_ = 48000U;
    std::int32_t max_channels_ = 64;
    float distance_factor_ = 1.0F;
    float rolloff_scale_ = 1.0F;
    bool right_handed_3d_ = false;
    std::atomic<float> master_volume_{1.0F};
    wse::platform::AudioListener listener_{};
    CombatHapticsClassifier haptics_{};
    std::map<std::uint64_t, std::shared_ptr<Sound>> sounds_;
    std::vector<Channel> channels_;
    std::vector<PendingCallback> pending_end_callbacks_;
    std::vector<float> pump_buf_;
    std::array<std::array<double, 2>, 2> bass_cut_{};  // filter memory of each side
    std::uint64_t next_handle_ = 0x7F000000U;
    std::uint64_t generation_ = 0U;
    std::atomic<std::size_t> sounds_created_{0U};
};

}  // namespace wse::recomp::shim
