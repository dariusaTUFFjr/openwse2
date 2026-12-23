// The R4 startup runner (`docs/RECOMP_PLAN.md` "R4 design", "Phone run"): translates the user's
// `mb_warband_wse2_x64.exe` and `lua5164.dll` in cached batches, maps and links them, binds every
// shim, and runs the TLS callbacks, each DLL's DllMain and the exe's entry point on the recording
// D3D9 device. Shared by `tools/r4_run.cpp` (Linux x86-64, WSL) and the phone's Advanced >
// "R4 startup run" (`platform/android/r4_jni.cpp`, its own `:recomp` process).
//
// One run per process: the images are mapped at their fixed preferred bases, guest threads cannot
// be stopped, and the run ends the process (see `run_startup`). Retail code runs only on the
// user's machine; nothing here is run in CI.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace wse::platform {
class Vfs;
}

namespace wse::recomp {

struct StartupOptions {
    std::vector<std::uint8_t> exe;  // mb_warband_wse2_x64.exe
    std::vector<std::uint8_t> lua;  // lua5164.dll
    std::vector<std::uint8_t> pdb;  // mb_warband_wse2_x64.pdb (must match the exe)
    wse::platform::Vfs* install = nullptr;  // the install (read-only), the game's working directory
    wse::platform::Vfs* user = nullptr;     // the writable layer (registry, profile, Documents)
    std::string so_dir;                     // translated batches; created if missing
    // Every batch's cache key holds `translator_fingerprint()` (recomp_llvm.h): the lifter's
    // sources, LLVM and the target, the same on the PC and the phone for one commit. Its third
    // line (`backend_fingerprint()` and the batch's IR hash) keeps a batch whose IR a translator
    // change left alone (`docs/RECOMP_PLAN.md`).
    // Translate both images into `so_dir` and return 0 without running anything (the PC preparing
    // a phone's batches: `tools/r4_run --for-phone`, after `set_code_target`).
    bool translate_only = false;
    std::string module = "Native";  // seeded as last_module_warband, and passed as --module
    // Use the install's font for this game language instead of the module's (FilesConfig::base_fonts).
    bool base_fonts = false;
    std::string language = "en";
    unsigned jobs = 2;               // translation worker threads
    int opt = 2;                     // LLVM optimization level for hot batches
    // LLVM optimization level for cold batches: everything outside the hot-symbol list, or outside
    // a PGO profile's hot set. -O2 since 2026-11-29: at -O1, a phone run with a short startup
    // profile had 80 of 88 exe batches (battle AI and combat included) at -O1, and with any
    // profile every non-hot function dropped from -O2 to -O1. The PC prepares the batches, so the
    // longer translation does not fall on the phone; the opt level is in each batch's cache key,
    // so the PC and the phone must use the same value (both take this default).
    int cold_opt = 2;
    int pgo_hot_opt = 3;             // LLVM optimization level for PGO-promoted top-5% hot batches
    std::size_t batch_kib = 64;      // KiB of .text per translated batch
    bool retranslate = false;        // ignore every cached batch
    bool reuse = false;              // keep cached batches whatever their key (never their functions)
    bool quiet = false;              // no per-import / per-method first-call lines
    bool strict_tso = false;         // force strict TSO memory ordering (disables R9 relaxation)
    // Host versions of the most-run mod-script operations (`script_fast_path.h`): 0 off, 1 on,
    // 2 shadow (both run, the game keeps the translated result, any difference is logged).
    int script_fast = 1;
    // The host statement-block executor (`script_block.h`): 0 off, 1 on, -1 as `script_fast` (on unless it is off).
    int script_block = -1;
    std::string profile_in;          // optional PGO guest-VA profile path (drives hot-5% -O3 / cold-95% -O1)
    std::string profile_out;         // optional PGO sampling output path (1 kHz SIGPROF)
    std::string crash_report_path;   // optional file path for PDB-symbolized fault/signal reports
    std::uint64_t frame_limit = 0;   // end the run after this many frames (0: until the exe exits)
    unsigned heartbeat_s = 20;       // a status line this often while the exe runs
    // Every line of the report (text may hold several lines). Default: stdout.
    std::function<void(const std::string& text)> log;
    // Translation progress: batches done of the batches to translate, per image ("exe", "lua5164").
    std::function<void(const std::string& image, std::size_t done, std::size_t total)> progress;
    // A game text box gained (true) or lost (false) the keyboard focus (`rglTextBoxWidget`
    // obtainFocus / loseFocus): the embedder can open or close an on-screen keyboard. Called on the
    // game thread after the game's own function returns.
    std::function<void(bool focused)> on_text_focus;
};

// Exit codes of the process (`run_startup` ends it with `_Exit` once the exe has started).
inline constexpr int kStartupFrameLimit = 0;  // `frame_limit` frames presented: the run passed
inline constexpr int kStartupSetupError = 1;  // returned, not exited: nothing was started
inline constexpr int kStartupFault = 2;       // a runtime fault (missing import, untranslated code, ...)
inline constexpr int kStartupHostSignal = 3;  // SIGSEGV / SIGBUS / SIGILL / SIGFPE in translated code or a shim
inline constexpr int kStartupExitProcess = 4; // the exe called ExitProcess (its code is in the report)
inline constexpr int kStartupReturned = 5;    // the entry point returned

// Runs the startup. Returns `kStartupSetupError` (after logging why) when nothing could be
// started; otherwise it never returns and ends the process with one of the codes above, the last
// report line saying which.
// `options.exe`, `.lua` and `.pdb` are emptied once the images are translated and loaded
// (the run never returns, so they would otherwise stay for its whole length).
int run_startup(StartupOptions& options);
// Saves the PGO profile and every changed file the game still has open (the run ends in
// std::_Exit, which closes none).
void flush_pgo_profile_now();

}  // namespace wse::recomp
