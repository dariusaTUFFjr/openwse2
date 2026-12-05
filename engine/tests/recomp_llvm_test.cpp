// Host test of the LLVM translator (`wse_recomp`, `WSE_ENABLE_LLVM=ON`; CI job `recomp-host`
// against Ubuntu's LLVM 18). Synthetic code only (`recomp_test.cpp` functions and
// `x86_synth.h`): lifts, optimizes, links with the embedded LLD, loads the result and checks
// it against the reference interpreter; runs the R1 differential corpus (our C compiled for
// Win64: native vs translated); then runs the R0 spikes (a)-(c) as on the phone.

#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../src/recomp/abi_contract.h"
#include "../src/recomp/code_loader.h"
#include "../src/recomp/discover.h"
#include "../src/recomp/lift_r1.h"
#include "../src/recomp/r0_spikes.h"
#include "../src/recomp/recomp_llvm.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/r0_inputs.h"
#include "wse/recomp/pgo_profile.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/seh.h"
#include "wse/platform/vfs.h"
#include "wse/recomp/shim_crt.h"
#include "wse/recomp/shim_files.h"
#include "wse/recomp/shim_memory.h"
#include "wse/recomp/shim_modules.h"
#include "wse/recomp/shim_strings.h"
#include "wse/recomp/shim_time.h"
#include "wse/recomp/teb.h"
#include "wse/recomp/threadpool.h"
#include "wse/recomp/threads.h"
#include "wse/recomp/x86_interp.h"
#include "wse/recomp/x86_synth.h"

namespace {

int g_failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::printf("FAIL  %s\n", what);
    }
}

using namespace wse::recomp;

constexpr std::uint64_t kBase = 0x140001000ULL;

const std::vector<std::uint8_t> kSumBytes = {0x31, 0xc0, 0x85, 0xd2, 0x7e, 0x0e, 0x44,
                                             0x0f, 0xb6, 0x01, 0x44, 0x01, 0xc0, 0x48,
                                             0xff, 0xc1, 0xff, 0xca, 0x75, 0xf2, 0xc3};
const std::vector<std::uint8_t> kSmax = {0x89, 0xc8, 0x39, 0xd1, 0x7d, 0x02, 0x89, 0xd0, 0xc3};
const std::vector<std::uint8_t> kHomeArea = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x53, 0x48,
                                             0x8b, 0x44, 0x24, 0x10, 0x5b, 0xc3};

std::uint64_t call(GuestFn native, const DecodedFunction& fn, std::uint64_t rcx, std::uint64_t rdx,
                   std::uint64_t rbx, bool* same) {
    GuestStack stack;
    CpuState a;
    stack.prepare(a);
    a.rip = fn.start;
    a.gpr[static_cast<int>(Reg::rcx)] = rcx;
    a.gpr[static_cast<int>(Reg::rdx)] = rdx;
    a.gpr[static_cast<int>(Reg::rbx)] = rbx;
    CpuState b = a;
    native(&a);
    Interpreter interp;
    std::string err;
    (void)interp.run(b, GuestStack::kReturnSentinel, [&](std::uint64_t va) { return fn.at(va); },
                     1U << 24, &err);
    bool eq = a.rip == GuestStack::kReturnSentinel && b.rip == a.rip;
    for (int r = 0; r < 16; ++r) {
        eq = eq && a.gpr[r] == b.gpr[r];
    }
    eq = eq && a.zf == b.zf && a.sf == b.sf && a.of == b.of && a.cf == b.cf && a.pf == b.pf;
    *same = eq;
    return a.gpr[0];
}

void test_translate_small_functions(const std::string& dir) {
    Translator tr;
    expect(tr.init_error().empty(), "LLVM target initializes");
    const DecodedFunction sum = decode_function(kSumBytes.data(), kBase, kBase + kSumBytes.size());
    const DecodedFunction smax = decode_function(kSmax.data(), kBase + 0x100, kBase + 0x100 + kSmax.size());
    const DecodedFunction home = decode_function(kHomeArea.data(), kBase + 0x200, kBase + 0x200 + kHomeArea.size());
    std::string err;
    expect(tr.add_function(sum, "t_sum", &err) && tr.add_function(smax, "t_smax", &err) &&
               tr.add_function(home, "t_home", &err) && tr.function_count() == 3,
           "lift three synthetic functions");
    std::vector<char> obj;
    TranslateTimings t;
    expect(tr.emit_object(2, obj, &t, &err) && !obj.empty(), "emit an O2 object");
    const std::string o = dir + "/small.o";
    const std::string so = dir + "/small.so";
    std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
    std::string log;
    expect(link_shared_object({o}, so, &log), "LLD links the object into a shared object");
    void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
    expect(h != nullptr, "dlopen the translated shared object");
    if (h == nullptr) {
        std::printf("  dlopen: %s\n", dlerror());
        return;
    }
    auto* f_sum = reinterpret_cast<GuestFn>(dlsym(h, "t_sum"));
    auto* f_smax = reinterpret_cast<GuestFn>(dlsym(h, "t_smax"));
    auto* f_home = reinterpret_cast<GuestFn>(dlsym(h, "t_home"));
    expect(f_sum != nullptr && f_smax != nullptr && f_home != nullptr, "symbols resolve");
    if (f_sum != nullptr && f_smax != nullptr && f_home != nullptr) {
        const std::uint8_t data[] = {1, 2, 3, 250, 7};
        bool s1 = false;
        bool s2 = false;
        bool s3 = false;
        bool s4 = false;
        bool s5 = false;
        expect(call(f_sum, sum, reinterpret_cast<std::uintptr_t>(data), 5, 0, &s1) == 263 && s1,
               "translated sum_bytes == interpreter (registers and flags)");
        expect(call(f_sum, sum, 0, 0, 0, &s2) == 0 && s2, "translated sum_bytes n = 0");
        expect(call(f_smax, smax, static_cast<std::uint32_t>(-7), 4, 0, &s3) == 4 && s3 &&
                   call(f_smax, smax, 9, static_cast<std::uint32_t>(-2), 0, &s4) == 9 && s4,
               "translated smax == interpreter");
        expect(call(f_home, home, 0, 0, 0x1234567890ULL, &s5) == 0x1234567890ULL && s5,
               "translated home-area push/pop == interpreter");
    }
    dlclose(h);
}

// --- R1 differential corpus (`engine/tests/recomp_corpus/*_corpus.c`) ----------------------
// Our own C, compiled by clang for Win64 into a PE at 0x140000000 (CMake). The PE is mapped at
// its base; every export runs natively (ms_abi) and translated on the same inputs.

#if defined(__x86_64__)
using NativeFn = std::uint64_t(__attribute__((ms_abi)) *)(std::uint64_t, std::uint64_t,
                                                          std::uint64_t, std::uint64_t);
constexpr bool kCanRunNative = true;
#else
constexpr bool kCanRunNative = false;  // arm64 runner: `--check` against x86-recorded results
#endif

struct Export {
    std::string name;  // "#42" for an export by ordinal only
    std::uint64_t va = 0;
};

// The image's exported code (forwarders, which name another DLL's function, are left out).
std::vector<Export> read_exports(const std::uint8_t* mapped, std::size_t size, std::uint64_t base) {
    std::vector<Export> out;
    PeExports ex;
    std::string err;
    if (!read_pe_exports(mapped, size, ex, &err)) {
        std::printf("  exports: %s\n", err.c_str());
        return out;
    }
    for (const PeExport& e : ex.entries) {
        if (e.forwarder.empty()) {
            out.push_back({e.name.empty() ? "#" + std::to_string(e.ordinal) : e.name, base + e.rva});
        }
    }
    return out;
}

// One mapped PE image of the corpus.
struct Mapped {
    PeImage img;
    std::uint8_t* mapped = nullptr;
    std::size_t map_size = 0;
    std::vector<Export> exports;
    Mapped() = default;
    Mapped(const Mapped&) = delete;
    Mapped& operator=(const Mapped&) = delete;
    ~Mapped() {
        if (mapped != nullptr) {
            munmap(mapped, map_size);  // R0 (b) maps 0x140000000 again later in this process
        }
    }
};

// Reads `path` and maps it at `base` (0: its preferred base), applying base relocations when it
// moves. False (after reporting) when the file is missing or the range is taken.
bool map_image(const std::string& path, std::uint64_t base, Mapped& m, std::size_t* relocations) {
    std::ifstream in(path, std::ios::binary);
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string err;
    if (file.empty() || !parse_pe(file.data(), file.size(), m.img, &err)) {
        std::printf("  corpus %s: %s\n", path.c_str(), file.empty() ? "missing" : err.c_str());
        return false;
    }
    const std::uint64_t at_base = base != 0 ? base : m.img.image_base;
    m.map_size = (m.img.size_of_image + 0xFFFU) & ~static_cast<std::size_t>(0xFFF);
    void* at = mmap(reinterpret_cast<void*>(at_base), m.map_size, PROT_READ | PROT_WRITE | PROT_EXEC,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (at != reinterpret_cast<void*>(at_base)) {
        if (at != MAP_FAILED) {
            munmap(at, m.map_size);
        }
        std::printf("  corpus %s: 0x%llx is not free\n", path.c_str(), static_cast<unsigned long long>(at_base));
        return false;
    }
    m.mapped = static_cast<std::uint8_t*>(at);
    if (!map_pe_sections(file.data(), file.size(), m.img, m.mapped) ||
        !apply_pe_relocations(m.mapped, m.img.size_of_image, at_base, relocations, &err)) {
        std::printf("  corpus %s: %s\n", path.c_str(), err.c_str());
        return false;
    }
    m.img.image_base = at_base;
    m.exports = read_exports(m.mapped, m.img.size_of_image, at_base);
    return true;
}

// One image translated into a loaded shared object.
struct Translated {
    void* handle = nullptr;
    const FnRow* rows = nullptr;
    std::size_t count = 0;
    std::set<std::uint64_t> lifted;
    TranslateTimings t;
    std::size_t obj_size = 0;
};

// Discovers, lifts, emits and links one mapped image (`tag` names its files and checks). The exe
// also gets the checks that only its corpus units satisfy (catch continuations, run-time faults).
bool translate_image(const char* tag, Mapped& m, bool is_exe, const char* work_dir, Translated& out) {
    const PeImage& img = m.img;
    std::uint8_t* mapped = m.mapped;
    std::string err;
    std::uint64_t text_b = 0;
    std::uint64_t text_e = 0;
    for (const PeSection& s : img.sections) {
        if (s.name == ".text") {
            text_b = img.image_base + s.virtual_address;
            text_e = text_b + s.virtual_size;
        }
    }
    // Entries: exports, the entry point, non-chained .pdata begins, then direct call targets to a
    // fixed point.
    std::set<std::uint64_t> entries;
    for (const Export& e : m.exports) {
        entries.insert(e.va);
    }
    if (img.entry_rva != 0) {
        entries.insert(img.image_base + img.entry_rva);
    }
    for (const PeFunctionRange& r : img.functions) {
        if (((mapped[r.unwind] >> 3) & 0x4) == 0) {
            entries.insert(img.image_base + r.begin);
        }
    }
    ImageView view(mapped, img.image_base, img.size_of_image, text_b, text_e);
    // R4: code reached only through a run-time table of 16-bit offsets (`o_dispatch`'s handlers).
    const OffsetTables ot = find_offset_table_entries(view, img, entries);
    entries.insert(ot.entries.begin(), ot.entries.end());
    if (is_exe) {
        expect(ot.tables.size() == 1 && ot.tables[0].count == 3 && ot.entries.size() == 3,
               "corpus: the interpreter's offset table names its three handlers");
    }
    // R3: catch continuations, reached only through a catch funclet (`t_cxx_catch`).
    const EhContinuations eh = find_eh_continuations(view, img, entries);
    if (is_exe) {
        std::uint64_t cxx = 0;
        for (const Export& e : m.exports) {
            cxx = e.name == "t_cxx_catch" ? e.va : cxx;
        }
        const auto it = eh.by_function.find(cxx);
        // Three FuncInfo: t_cxx_catch, t_cxx_rethrow (continuations) and seh_rethrow_inner, whose
        // catch only rethrows.
        expect(eh.func_infos == 3 && eh.catch_handlers == 3 && eh.handlers_without == 1 &&
                   eh.by_function.size() == 2 && it != eh.by_function.end() && it->second.size() == 1,
               "corpus: the catch funclets name t_cxx_catch's and t_cxx_rethrow's continuations");
        expect(pdata_owner(view, img, cxx + 1) == cxx && pdata_owner(view, img, img.image_base) == 0,
               "corpus: pdata_owner maps an address to its function");
    }
    // R4: code reached only through an address taken with `lea` (`o_lea_callback`'s leaf, and
    // `o_vm_cont`'s label inside the interpreter, which has an offset table).
    std::set<std::uint64_t> interpreters;
    for (const OffsetTables::Table& t : ot.tables) interpreters.insert(t.function);
    const std::set<std::uint64_t> taken = find_code_address_entries(view, img, entries, &interpreters);
    entries.insert(taken.begin(), taken.end());
    if (is_exe) {
        std::uint64_t cb = 0;
        for (const Export& e : m.exports) {
            cb = e.name == "o_lea_callback" ? e.va : cb;
        }
        bool leaf = false;
        for (const std::uint64_t t : taken) {
            leaf = leaf || (t < cb && cb - t <= 16 && pdata_owner(view, img, t) == 0);
        }
        expect(leaf, "corpus: o_lea_callback's leaf (no .pdata) is an entry from its lea");
    }
    Discoverer disc(view);
    disc.set_function_ranges(&img.functions);  // R4: jump tables bounded by their function (`o_unbounded_switch`)
    std::map<std::uint64_t, DFunction> fns;
    std::vector<std::uint64_t> work(entries.begin(), entries.end());
    while (!work.empty()) {
        const std::uint64_t e = work.back();
        work.pop_back();
        if (fns.count(e) != 0) {
            continue;
        }
        const auto cont = eh.by_function.find(e);
        DFunction f = disc.discover(e, entries, cont == eh.by_function.end() ? nullptr : &cont->second);
        for (const std::uint64_t t : f.call_targets) {
            if (view.in_text(t) && entries.insert(t).second) {
                work.push_back(t);
            }
        }
        fns.emplace(e, std::move(f));
    }
    std::size_t complete = 0;
    for (const auto& [va, f] : fns) {
        if (f.error.empty() && f.unresolved_indirect_jumps.empty()) {
            ++complete;
        } else {
            std::printf("  discover %s 0x%llx: %s\n", tag, static_cast<unsigned long long>(va), f.error.c_str());
        }
    }
    expect(complete == fns.size(), "corpus: every function body decodes completely");

    // R3: imports (the corpus calls KERNEL32), and the functions that can catch.
    std::vector<PeImport> imports;
    expect(read_pe_imports(mapped, img.size_of_image, img.image_base, imports, &err), "corpus: the import table reads");
    ImageInfo info;
    info.base = img.image_base;
    for (const PeImport& imp : imports) {
        info.iat_begin = info.iat_begin == 0 ? imp.slot_va : std::min(info.iat_begin, imp.slot_va);
        info.iat_end = std::max(info.iat_end, imp.slot_va + 8);
    }
    for (const PeFunctionRange& r : img.functions) {
        if (((mapped[r.unwind] >> 3) & 0x3) != 0) {  // UNW_FLAG_EHANDLER | UNW_FLAG_UHANDLER
            info.resumable.insert(img.image_base + r.begin);
        }
    }
    for (const auto& [va, f] : fns) {
        (void)va;
        add_interior_resumable(info, img.functions, mapped, img.size_of_image, f);
    }
    R1Translator tr(info);
    expect(tr.init_error().empty(), "corpus: the R1 translator initializes");
    tr.declare(std::vector<std::uint64_t>(entries.begin(), entries.end()));
    for (const auto& [va, f] : fns) {
        std::string why;
        if (tr.lift(f, &why)) {
            out.lifted.insert(va);
        } else {
            std::printf("  lift %s 0x%llx: %s\n", tag, static_cast<unsigned long long>(va), why.c_str());
        }
    }
    const LiftReport rep = tr.report();
    std::printf("  %s coverage: %zu/%zu functions lifted\n", tag, rep.lifted, rep.attempted);
    for (const auto& [what, n] : rep.unsupported) {
        std::printf("    unsupported %-32s %zu\n", what.c_str(), n);
    }
    expect(rep.lifted == fns.size(), "corpus: every corpus function lifts");
    if (is_exe) {
        std::printf("  lifted as run-time faults: %zu traps, %zu AVX instructions\n", rep.traps,
                    rep.gated.count("AVX") != 0 ? rep.gated.at("AVX") : 0);
        expect(rep.traps >= 1 && rep.gated.count("AVX") != 0,
               "corpus: int3 and AVX on cold paths lift as run-time faults (cold_paths)");
    }

    if (const char* name = std::getenv("WSE_R1_DUMP_EXPORT")) {
        for (const Export& e : m.exports) {
            if (e.name == name) {
                setenv("WSE_R1_DUMP_FN", r1_symbol(e.va).c_str(), 1);
            }
        }
    }
    std::vector<char> obj;
    expect(tr.emit_object(2, obj, &out.t, &err) && !obj.empty(), "corpus: emit the O2 object");
    if (obj.empty()) {
        std::printf("  emit %s: %s\n", tag, err.c_str());
        return false;
    }
    out.obj_size = obj.size();
    const std::string o = std::string(work_dir) + "/" + tag + ".o";
    const std::string so = std::string(work_dir) + "/" + tag + ".so";
    std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
    std::string log;
    expect(link_shared_object({o}, so, &log), "corpus: LLD links the translated module");
    out.handle = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
    expect(out.handle != nullptr, "corpus: dlopen the translated module");
    if (out.handle == nullptr) {
        std::printf("  link %s: %s dlopen: %s\n", tag, log.c_str(), dlerror());
        return false;
    }
    out.rows = static_cast<const FnRow*>(dlsym(out.handle, "wse_fn_table"));
    const auto* count = static_cast<const std::uint64_t*>(dlsym(out.handle, "wse_fn_table_count"));
    expect(out.rows != nullptr && count != nullptr && *count == out.lifted.size(),
           "corpus: the module exports its dispatch table (defined functions only)");
    if (out.rows == nullptr || count == nullptr) {
        return false;
    }
    out.count = static_cast<std::size_t>(*count);
    return true;
}

struct Rng {
    std::uint64_t s = 0x9E3779B97F4A7C15ULL;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
};

std::uint64_t pick(Rng& r) {
    static const std::uint64_t kEdges[] = {0,
                                           1,
                                           2,
                                           7,
                                           0xFF,
                                           0x100,
                                           0x7FFF,
                                           0x8000,
                                           0xFFFF,
                                           0x7FFFFFFF,
                                           0x80000000ULL,
                                           0xFFFFFFFFULL,
                                           0x100000000ULL,
                                           0x7FFFFFFFFFFFFFFFULL,
                                           0x8000000000000000ULL,
                                           ~0ULL,
                                           ~0ULL - 1};
    const std::uint64_t k = r.next();
    switch (k % 4) {
    case 0: return kEdges[(k >> 8) % (sizeof(kEdges) / sizeof(kEdges[0]))];
    case 1: return (k >> 8) & 0xFFF;  // small: loop counts, shift counts, indices
    default: return r.next();
    }
}

// `--record <file>` writes each export's native result hash (x86 CI); `--check <pe> <file>` runs
// only the translated side and compares with such a file (the arm64 CI runner, which cannot run
// the x86 code natively).
const char* g_record_path = nullptr;
bool g_check_mode = false;
// Per export, per run: {rax, memory hash} recorded natively on x86.
std::map<std::string, std::vector<std::pair<std::uint64_t, std::uint64_t>>> g_expected;

void mix(std::uint64_t& h, std::uint64_t v) {
    h ^= v;
    h *= 0x100000001B3ULL;
    h ^= h >> 29;
}

void mix_bytes(std::uint64_t& h, const std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i + 8 <= n; i += 8) {
        std::uint64_t v = 0;
        std::memcpy(&v, p + i, 8);
        mix(h, v);
    }
}

// The corpus DLL maps here, not at its preferred 0x180000000, so its base relocations apply (and
// the x86 recording and the arm64 check see the same addresses).
constexpr std::uint64_t kCorpusDllBase = 0x190000000ULL;

void test_corpus(const char* path) {
    if (!kCanRunNative && !g_check_mode) {
        std::printf("  corpus skipped: not an x86-64 host and no --check results\n");
        return;
    }
    Mapped exe;
    expect(map_image(path, 0, exe, nullptr), "corpus: the Win64 PE maps at its base");
    if (exe.mapped == nullptr) {
        return;
    }
    expect(exe.exports.size() >= 30, "corpus: exports are found");
    // R4: the DLL the exe imports, from beside it (`dll_corpus.c`).
    std::string dll_path = path;
    const std::size_t slash = dll_path.find_last_of('/');
    dll_path = (slash == std::string::npos ? std::string() : dll_path.substr(0, slash + 1)) + "corpus_dll.dll";
    Mapped dll;
    std::size_t relocations = 0;
    expect(map_image(dll_path, kCorpusDllBase, dll, &relocations) && relocations >= 3,
           "corpus: corpus_dll.dll maps at another base and its relocations apply");
    std::printf("  corpus_dll: %zu base relocations applied\n", relocations);
    if (dll.mapped == nullptr) {
        return;
    }
    char tmpl[] = "/tmp/wse_r1_corpus_XXXXXX";
    const char* dir = mkdtemp(tmpl);
    if (dir == nullptr) {
        return;
    }
    Translated tx;
    Translated td;
    if (!translate_image("corpus", exe, true, dir, tx) || !translate_image("corpus_dll", dll, false, dir, td)) {
        return;
    }
    const PeImage& img = exe.img;
    std::uint8_t* mapped = exe.mapped;
    const std::vector<Export>& exports = exe.exports;
    std::set<std::uint64_t> lifted = tx.lifted;
    lifted.insert(td.lifted.begin(), td.lifted.end());
    std::string err;

    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    rt.add_table(tx.rows, tx.count);
    rt.add_table(td.rows, td.count);
    // R4: the module registry names both images' imports and links the exe's corpus_dll imports
    // to the DLL's code.
    shim::Modules modules(rt);
    expect(modules.add_image("C:\\WSE2\\corpus.exe", img, mapped, true, &err) != nullptr &&
               modules.add_image("C:\\WSE2\\corpus_dll.dll", dll.img, dll.mapped, false, &err) != nullptr,
           "corpus: both images register as modules");
    std::vector<std::string> unresolved;
    const std::size_t cross = modules.link(&unresolved);
    expect(cross >= 5 && unresolved.empty(), "corpus: the exe's corpus_dll imports bind to the DLL's exports");
    for (const std::string& u : unresolved) {
        std::printf("  unresolved import %s\n", u.c_str());
    }
    rt.fill_iat();  // imports called through a register (clang hoists `__imp_*` loads out of loops)
    seh::Exceptions exceptions(rt, img, mapped);
    exceptions.add_image(dll.img, dll.mapped);
    const std::size_t shims = exceptions.install();
    expect(shims >= 7, "corpus: the SEH shims bind to the corpus imports (both modules)");
    // R3 thread environment: the main thread's TEB and static TLS; the TLS callbacks run once
    // with DLL_PROCESS_ATTACH, as the loader runs them (`t_tls_callback` checks).
    teb::Process process(rt, img, mapped);
    expect(process.init(&err) && process.tls_directory().present && process.install() >= 11,
           "corpus: the TLS directory reads and the TEB shims bind");
    teb::GuestThread& main_thread = process.create_thread(0, 0);
    // R3 threads and sync: translated entry points on host threads (`t_thread_*`).
    kernel::Kernel kern(rt);
    threads::Threads thr(rt, process, kern);
    const std::size_t kernel_shims = kern.install();
    const std::size_t thread_shims = thr.install();
    expect(kernel_shims >= 9 && thread_shims >= 5, "corpus: the kernel and thread shims bind");
    threadpool::Pool pool(rt, process, kern);  // `t_pool_*`, `t_register_wait`
    expect(pool.install() >= 9, "corpus: the thread-pool shims bind");
    // R4: time, CRT support and system information (`crt_corpus.c`).
    shim::Time time_shims(rt);
    shim::Crt crt_shims(rt, shim::ProcessConfig{});
    const std::size_t time_bound = time_shims.install();
    const std::size_t crt_bound = crt_shims.install();
    expect(time_bound >= 6 && crt_bound >= 8, "corpus: the time and CRT shims bind");
    // R4: strings, locale and memory (`str_corpus.c`).
    shim::Memory memory_shims(rt);
    shim::Strings string_shims(rt, memory_shims);
    const std::size_t memory_bound = memory_shims.install();
    const std::size_t string_bound = string_shims.install();
    expect(memory_bound >= 10 && string_bound >= 8, "corpus: the memory and string shims bind");
    // R4: files (`file_corpus.c`): an empty install and an in-memory writable layer.
    wse::platform::MemoryVfs install_vfs;
    wse::platform::MemoryVfs user_vfs;
    shim::FilesConfig files_cfg;
    files_cfg.install = &install_vfs;
    files_cfg.user = &user_vfs;
    shim::Files file_shims(rt, kern, files_cfg);
    expect(file_shims.install() >= 20, "corpus: the file shims bind");
    // R4: modules and resources (`mod_corpus.c`).
    expect(modules.install() >= 15, "corpus: the module shims bind");
    {
        GuestStack stack;
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        teb::Process::attach(s, main_thread);
        expect(process.run_tls_callbacks(s, teb::kDllProcessAttach) && process.tls_directory().callbacks.size() == 1,
               "corpus: the TLS callback runs at process attach");
        // The loader's order: DLLs attach before the exe runs; a static load passes lpReserved != NULL.
        std::string failed;
        expect(modules.attach_dlls(s, &failed) && faults.empty(), "corpus: corpus_dll's DllMain runs at process attach");
        std::uint64_t info_va = 0;
        for (const Export& e : dll.exports) {
            info_va = e.name == "dt_attach_info" ? e.va : info_va;
        }
        bool ok = false;
        const std::uint64_t info = rt.call_guest(s, info_va, {}, &ok);
        expect(ok && info == 0x1111, "corpus: DllMain saw its handle, DLL_PROCESS_ATTACH, once, static load");
        if (info != 0x1111) {
            std::printf("  dt_attach_info 0x%llx (%s)\n", static_cast<unsigned long long>(info), failed.c_str());
        }
    }
    std::printf("  translated %zu functions (corpus: lift %.1f ms, opt %.1f ms, codegen %.1f ms, %zu B; "
                "corpus_dll: %zu B)\n",
                rt.function_count(), tx.t.lift_ms, tx.t.optimize_ms, tx.t.codegen_ms, tx.obj_size, td.obj_size);

    constexpr int kRuns = 200;
    constexpr int kCalleeSaved[] = {3, 5, 6, 7, 12, 13, 14, 15};
    alignas(16) static std::uint8_t buf_native[4096];
    alignas(16) static std::uint8_t buf_trans[4096];
    Rng rng;
    std::size_t checked = 0;
    std::size_t runnable = 0;
    std::FILE* record = g_record_path != nullptr ? std::fopen(g_record_path, "w") : nullptr;
    // The exe's exports, then the DLL's `d_*` (pure code at the relocated base; its `dt_*` run only
    // inside the exe's `t_mod_*` tests).
    std::vector<Export> runs = exports;
    for (const Export& e : dll.exports) {
        if (e.name.rfind("d_", 0) == 0) {
            runs.push_back(e);
        }
    }
    for (const Export& e : runs) {
        // `seh_*` / `teb_*` / `mod_*` are the R3/R4 corpora's handlers, callbacks and helpers: they
        // only run inside `t_*` tests.
        if (e.name.rfind("seh_", 0) == 0 || e.name.rfind("teb_", 0) == 0 || e.name.rfind("mod_", 0) == 0) {
            continue;
        }
        ++runnable;
        if (lifted.count(e.va) == 0) {
            continue;
        }
        const bool is_mem = e.name.rfind("m_", 0) == 0;
        // `t_*` call KERNEL32 (no native run on Linux): self-checking, 0x600D means correct.
        const bool self_check = e.name.rfind("t_", 0) == 0;
        int bad = 0;
        const auto expected = g_expected.find(e.name);
        int check_bad = 0;
        // Every run happens even after a mismatch, so the input sequence never depends on results.
        for (int run = 0; run < kRuns; ++run) {
            std::uint64_t arg[4] = {pick(rng), pick(rng), pick(rng), pick(rng)};
            for (std::uint8_t& b : buf_native) {
                b = static_cast<std::uint8_t>(rng.next());
            }
            std::memcpy(buf_trans, buf_native, sizeof(buf_trans));
            if (is_mem) {
                arg[0] = reinterpret_cast<std::uintptr_t>(buf_native);
            }
            std::uint64_t want = self_check ? 0x600D : 0;
            if (!g_check_mode && !self_check) {
#if defined(__x86_64__)
                want = reinterpret_cast<NativeFn>(e.va)(arg[0], arg[1], arg[2], arg[3]);
#endif
                if (record != nullptr) {
                    std::uint64_t mh = 0xCBF29CE484222325ULL;
                    mix_bytes(mh, buf_native, sizeof(buf_native));
                    std::fprintf(record, "%s %d %016llx %016llx\n", e.name.c_str(), run,
                                 static_cast<unsigned long long>(want), static_cast<unsigned long long>(mh));
                }
            }

            GuestStack stack;
            CpuState s;
            stack.prepare(s);
            teb::Process::attach(s, main_thread);
            for (int r = 0; r < 16; ++r) {
                if (r != 4) {
                    s.gpr[r] = rng.next();
                }
                for (int k = 0; k < 16; ++k) {
                    s.xmm[r][k] = static_cast<std::uint8_t>(rng.next());
                }
            }
            s.gpr[1] = is_mem ? reinterpret_cast<std::uintptr_t>(buf_trans) : arg[0];
            s.gpr[2] = arg[1];
            s.gpr[8] = arg[2];
            s.gpr[9] = arg[3];
            const CpuState before = s;
            faults.clear();
            const bool ran = rt.run(s, e.va);
            if (g_check_mode && !self_check) {
                std::uint64_t mh = 0xCBF29CE484222325ULL;
                mix_bytes(mh, buf_trans, sizeof(buf_trans));
                const bool have = expected != g_expected.end() && static_cast<std::size_t>(run) < expected->second.size();
                if (!have || expected->second[static_cast<std::size_t>(run)].first != s.gpr[0] ||
                    expected->second[static_cast<std::size_t>(run)].second != mh) {
                    if (++check_bad <= 3) {
                        std::printf("  MISMATCH %s run %d (0x%llx, 0x%llx, 0x%llx, 0x%llx): x86 rax 0x%llx memory %s, "
                                    "translated rax 0x%llx\n",
                                    e.name.c_str(), run, static_cast<unsigned long long>(arg[0]),
                                    static_cast<unsigned long long>(arg[1]), static_cast<unsigned long long>(arg[2]),
                                    static_cast<unsigned long long>(arg[3]),
                                    static_cast<unsigned long long>(have ? expected->second[static_cast<std::size_t>(run)].first : 0),
                                    !have ? "missing" : (expected->second[static_cast<std::size_t>(run)].second == mh ? "same" : "differs"),
                                    static_cast<unsigned long long>(s.gpr[0]));
                    }
                }
            }
            const bool same_mem = g_check_mode || std::memcmp(buf_native, buf_trans, sizeof(buf_trans)) == 0;
            bool ok = ran && faults.empty() && ((g_check_mode && !self_check) || s.gpr[0] == want) &&
                      s.rip == GuestStack::kReturnSentinel && s.gpr[4] == before.gpr[4] + 8 && same_mem;
            for (const int r : kCalleeSaved) {
                ok = ok && s.gpr[r] == before.gpr[r];
            }
            for (int x = 6; x < 16; ++x) {  // xmm6..xmm15 are callee-saved in Win64
                ok = ok && std::memcmp(s.xmm[x], before.xmm[x], 16) == 0;
            }
            ok = ok && !s.df;  // the Win64 ABI returns with DF clear
            if (!ok && ++bad <= 3) {
                std::printf("  MISMATCH %s(0x%llx, 0x%llx, 0x%llx, 0x%llx): native 0x%llx translated 0x%llx "
                            "rip 0x%llx faults %zu memory %s\n",
                            e.name.c_str(), static_cast<unsigned long long>(arg[0]),
                            static_cast<unsigned long long>(arg[1]), static_cast<unsigned long long>(arg[2]),
                            static_cast<unsigned long long>(arg[3]), static_cast<unsigned long long>(want),
                            static_cast<unsigned long long>(s.gpr[0]), static_cast<unsigned long long>(s.rip),
                            faults.size(), same_mem ? "same" : "differs");
                for (const Fault& f : faults) {
                    std::printf("    fault: %s at 0x%llx %s\n", fault_name(f.kind),
                                static_cast<unsigned long long>(f.va), f.what.c_str());
                }
            }
        }
        bad += check_bad;
        if (bad == 0) {
            ++checked;
        }
    }
    if (record != nullptr) {
        std::fclose(record);
    }
    std::printf("  differential: %zu/%zu exports match %s on %d inputs each\n", checked, runnable,
                g_check_mode ? "the recorded x86 results" : "native", kRuns);
    expect(checked == runnable, "corpus: every export matches native (rax, memory, callee-saved, rsp)");
    dlclose(td.handle);
    dlclose(tx.handle);
}

void test_discover_alias_jump_table_over_256() {
    // Regression check for MSVC switches where index_reg == target (e.g. `mbStatement::execute`
    // at 0x1401c6563..0x1401c6583): `movsxd rax, esi; lea rsi, [image_base]; mov eax, [rsi+rax*4+tbl];
    // add rax, rsi; jmp rax`. Must resolve all 301 cases instead of falling back to the 256-entry cap.
    constexpr std::uint64_t kImgBase = 0x100000ULL;
    constexpr std::size_t kImgSize = 0x4000U;
    std::vector<std::uint8_t> img(kImgSize, 0xCCU);
    const std::uint8_t code[] = {
        0x81, 0xFE, 0x2C, 0x01, 0x00, 0x00,        // 0x1000: cmp esi, 300
        0x0F, 0x87, 0x1A, 0x00, 0x00, 0x00,        // 0x1006: ja 0x1026
        0x48, 0x63, 0xC6,                          // 0x100c: movsxd rax, esi
        0x48, 0x8D, 0x35, 0xEA, 0xEF, 0xFF, 0xFF,  // 0x100f: lea rsi, [rip - 0x1016] -> image_base
        0x8B, 0x84, 0x86, 0x00, 0x20, 0x00, 0x00,  // 0x1016: mov eax, [rsi + rax*4 + 0x2000]
        0x48, 0x03, 0xC6,                          // 0x101d: add rax, rsi
        0xFF, 0xE0,                                // 0x1020: jmp rax
        0x90, 0x90, 0x90, 0x90,                    // 0x1022: nop padding
        0xC3,                                      // 0x1026: ret (default)
    };
    std::memcpy(img.data() + 0x1000U, code, sizeof(code));
    constexpr std::uint32_t kCases = 301U;
    for (std::uint32_t k = 0U; k < kCases; ++k) {
        const std::uint32_t target_rva = 0x1100U + k;
        img[target_rva] = 0xC3U;  // ret
        std::memcpy(img.data() + 0x2000U + k * 4U, &target_rva, sizeof(target_rva));
    }
    const ImageView view(img.data(), kImgBase, kImgSize, kImgBase + 0x1000U, kImgBase + 0x3000U);
    const std::vector<PeFunctionRange> ranges{{0x1000U, 0x1400U, 0U}};
    Discoverer disc(view);
    disc.set_function_ranges(&ranges);
    const std::set<std::uint64_t> entries{kImgBase + 0x1000U};
    const DFunction fn = disc.discover(kImgBase + 0x1000U, entries);
    expect(fn.error.empty() && fn.unresolved_indirect_jumps.empty() && fn.jump_tables.size() == 1U &&
               !fn.jump_tables[0].by_function_range && fn.jump_tables[0].targets.size() == kCases,
           "R7 discover: jump table with index==target follows alias past cmp/ja (>256 targets)");
}

void test_discover_leaf_byte_jump_table() {
    // Regression check for outlined leaf switches with no `.pdata` entry or local `cmp`/`ja`,
    // matching 0x1400288e0: `lea r9, [base]; movsxd rax, r8d; movzx eax, byte [r9+rax+btbl];
    // mov r8d, dword [r9+rax*4+tbl]; add r8, r9; jmp r8`.
    constexpr std::uint64_t kImgBase = 0x100000ULL;
    constexpr std::size_t kImgSize = 0x4000U;
    std::vector<std::uint8_t> img(kImgSize, 0xCCU);
    const std::uint8_t code[] = {
        0x4C, 0x8D, 0x0D, 0xF9, 0xEF, 0xFF, 0xFF,        // 0x1000: lea r9, [rip - 0x1007] -> image_base
        0x49, 0x63, 0xC0,                                // 0x1007: movsxd rax, r8d
        0x41, 0x0F, 0xB6, 0x84, 0x01, 0x3C, 0x10, 0x00, 0x00,  // 0x100a: movzx eax, byte ptr [r9+rax+0x103c]
        0x45, 0x8B, 0x84, 0x81, 0x30, 0x10, 0x00, 0x00,  // 0x1013: mov r8d, dword ptr [r9+rax*4+0x1030]
        0x4D, 0x03, 0xC1,                                // 0x101b: add r8, r9
        0x41, 0xFF, 0xE0,                                // 0x101e: jmp r8
    };
    std::memcpy(img.data() + 0x1000U, code, sizeof(code));
    const std::uint32_t targets[3] = {0x1024U, 0x1028U, 0x102CU};
    for (std::uint32_t k = 0U; k < 3U; ++k) {
        img[targets[k]] = 0xC3U;  // ret
        std::memcpy(img.data() + 0x1030U + k * 4U, &targets[k], sizeof(targets[k]));
    }
    const std::uint8_t btbl[4] = {0U, 1U, 2U, 1U};
    std::memcpy(img.data() + 0x103CU, btbl, sizeof(btbl));
    const ImageView view(img.data(), kImgBase, kImgSize, kImgBase + 0x1000U, kImgBase + 0x3000U);
    Discoverer disc(view);
    const std::set<std::uint64_t> entries{kImgBase + 0x1000U};
    const DFunction fn = disc.discover(kImgBase + 0x1000U, entries);
    expect(fn.error.empty() && fn.unresolved_indirect_jumps.empty() && fn.jump_tables.size() == 1U &&
               fn.jump_tables[0].by_function_range && fn.jump_tables[0].targets.size() == 3U,
           "R7 discover: leaf byte-table jump table with no .pdata bounds entries to [entry, table)");
}

void test_cross_batch_direct_calls(const char* dir) {
    // R8: direct cross-batch `call` and tail `jmp` lower through writable `wse_ext_calls[]`.
    // Before patching, calls fall back cleanly to `Runtime::hook_dispatch`; after
    // `Runtime::patch_external_calls`, both `dlopen` and `LoadedCode::load_own` jump straight to
    // the callee without touching `Runtime::hook_dispatch`.
    constexpr std::uint64_t kImgBase = 0x100000ULL;
    constexpr std::uint64_t kCalleeVa = kImgBase + 0x1000U;
    constexpr std::uint64_t kCallerVa = kImgBase + 0x1100U;
    constexpr std::uint64_t kTailVa = kImgBase + 0x1200U;
    std::vector<std::uint8_t> img(0x2000U, 0xCCU);
    // Callee @ 0x101000: mov rax, rcx; add rax, 7; ret
    const std::uint8_t callee_bytes[] = {0x48, 0x89, 0xC8, 0x48, 0x83, 0xC0, 0x07, 0xC3};
    std::memcpy(img.data() + 0x1000U, callee_bytes, sizeof(callee_bytes));
    // Caller @ 0x101100: call 0x101000; add rax, 3; ret (rel32 = 0x101000 - 0x101105 = -0x105)
    const std::uint8_t caller_bytes[] = {0xE8, 0xFB, 0xFE, 0xFF, 0xFF, 0x48, 0x83, 0xC0, 0x03, 0xC3};
    std::memcpy(img.data() + 0x1100U, caller_bytes, sizeof(caller_bytes));
    // Tail @ 0x101200: add rcx, 10; jmp 0x101000 (rel32 = 0x101000 - 0x101209 = -0x209)
    const std::uint8_t tail_bytes[] = {0x48, 0x83, 0xC1, 0x0A, 0xE9, 0xF7, 0xFD, 0xFF, 0xFF};
    std::memcpy(img.data() + 0x1200U, tail_bytes, sizeof(tail_bytes));

    const ImageView view(img.data(), kImgBase, img.size(), kImgBase + 0x1000U, kImgBase + 0x1400U);
    const std::set<std::uint64_t> entries{kCalleeVa, kCallerVa, kTailVa};
    Discoverer disc(view);
    ImageInfo info;
    info.base = kImgBase;

    auto emit_batch = [&](const std::vector<std::uint64_t>& vas, const std::string& tag) -> std::string {
        R1Translator tr(info);
        tr.declare(vas);
        std::string why;
        for (const std::uint64_t va : vas) {
            expect(tr.lift(disc.discover(va, entries), &why), ("R8 cross-batch lift " + tag).c_str());
        }
        std::vector<char> obj;
        std::string err;
        expect(tr.emit_object(2, obj, nullptr, &err) && !obj.empty(), ("R8 cross-batch emit " + tag).c_str());
        const std::string o = std::string(dir) + "/" + tag + ".o";
        const std::string so = std::string(dir) + "/" + tag + ".so";
        std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
        std::string log;
        expect(link_shared_object({o}, so, &log), ("R8 cross-batch link " + tag).c_str());
        return so;
    };

    const std::string so_b = emit_batch({kCalleeVa}, "r8_batch_b");
    const std::string so_a = emit_batch({kCallerVa, kTailVa}, "r8_batch_a");

    auto run_with_loader = [&](bool own_loader) {
        auto load = [&](const std::string& path, LoadedCode& out) {
            std::string err;
            if (own_loader) {
                std::ifstream in(path, std::ios::binary);
                std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                return out.load_own(bytes, &err);
            }
            void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (h == nullptr) return false;
            out.adopt_handle(h);
            return true;
        };
        LoadedCode code_a;
        LoadedCode code_b;
        expect(load(so_a, code_a) && load(so_b, code_b),
               own_loader ? "R8 cross-batch: load_own loads both batches" : "R8 cross-batch: dlopen loads both batches");
        Runtime rt;
        rt.add_table(static_cast<const FnRow*>(code_a.sym("wse_fn_table")),
                     static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code_a.sym("wse_fn_table_count"))));
        rt.add_table(static_cast<const FnRow*>(code_b.sym("wse_fn_table")),
                     static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code_b.sym("wse_fn_table_count"))));

        // Unpatched fallback works through `Runtime::hook_dispatch`.
        {
            GuestStack stack;
            CpuState s;
            stack.prepare(s);
            s.gpr[1] = 32;
            expect(rt.run(s, kCallerVa) && s.gpr[0] == 42, "R8 cross-batch: unpatched direct call works");
            stack.prepare(s);
            s.gpr[1] = 32;
            expect(rt.run(s, kTailVa) && s.gpr[0] == 49, "R8 cross-batch: unpatched direct tail-call works");
        }

        // Patch `wse_ext_calls[]` and prove direct calls bypass `hooks->dispatch` completely.
        const auto* cnt = static_cast<const std::uint64_t*>(code_a.sym("wse_ext_call_count"));
        auto* slots = static_cast<GuestFn*>(code_a.sym("wse_ext_calls"));
        const auto* vas = static_cast<const std::uint64_t*>(code_a.sym("wse_ext_call_vas"));
        expect(cnt != nullptr && *cnt == 1U && slots != nullptr && vas != nullptr && vas[0] == kCalleeVa,
               "R8 cross-batch: batch A exports 1 external call slot for callee");
        expect(rt.patch_external_calls(slots, vas, static_cast<std::size_t>(*cnt)) == 1U,
               "R8 cross-batch: patch_external_calls resolves callee");

        static int dispatch_hits = 0;
        dispatch_hits = 0;
        RuntimeHooks trap_hooks = *rt.hooks();
        trap_hooks.dispatch = [](CpuState*, std::uint64_t) { ++dispatch_hits; };
        {
            GuestStack stack;
            CpuState s;
            stack.prepare(s);
            s.hooks = &trap_hooks;
            s.gpr[1] = 100;
            rt.find(kCallerVa)(&s);
            expect(s.gpr[0] == 110 && dispatch_hits == 0,
                   own_loader ? "R8 cross-batch (load_own): patched call skips dispatch"
                              : "R8 cross-batch (dlopen): patched call skips dispatch");
            stack.prepare(s);
            s.hooks = &trap_hooks;
            s.gpr[1] = 100;
            rt.find(kTailVa)(&s);
            expect(s.gpr[0] == 117 && dispatch_hits == 0,
                   own_loader ? "R8 cross-batch (load_own): patched tail-call skips dispatch"
                              : "R8 cross-batch (dlopen): patched tail-call skips dispatch");
        }
    };

    run_with_loader(false);
    run_with_loader(true);
}

void test_r9_features(const char* dir) {
    // 1. Wave 1: .rdata RIP-relative load + rbp/lea stack tracking + selective TSO relaxation.
    {
        constexpr std::uint64_t kImgBase = 0x200000ULL;
        constexpr std::uint64_t kFnVa = kImgBase + 0x1000U;
        std::vector<std::uint8_t> img(0x3000U, 0xCCU);
        // Function @ 0x201000:
        //   push rbp; mov rbp, rsp; sub rsp, 16
        //   lea rdx, [rbp - 8]; mov dword [rdx], 42
        //   mov eax, dword [rip + 0x0FE0]  ; -> 0x202000 (.rdata)
        //   add eax, dword [rdx]
        //   add rsp, 16; pop rbp; ret
        const std::uint8_t fn_bytes[] = {
            0x55, 0x48, 0x89, 0xE5, 0x48, 0x83, 0xEC, 0x10,
            0x48, 0x8D, 0x55, 0xF8, 0xC7, 0x02, 0x2A, 0x00, 0x00, 0x00,
            0x8B, 0x05, 0xEA, 0x0F, 0x00, 0x00,
            0x03, 0x02,
            0x48, 0x83, 0xC4, 0x10, 0x5D, 0xC3,
        };
        std::memcpy(img.data() + 0x1000U, fn_bytes, sizeof(fn_bytes));
        const std::uint32_t ro_val = 100U;
        std::memcpy(img.data() + 0x2000U, &ro_val, 4);

        const ImageView view(img.data(), kImgBase, img.size(), kImgBase + 0x1000U, kImgBase + 0x1400U);
        const std::set<std::uint64_t> entries{kFnVa};
        Discoverer disc(view);
        ImageInfo info;
        info.base = kImgBase;
        info.readonly_ranges.push_back({kImgBase + 0x2000U, kImgBase + 0x3000U});
        // Strict TSO: `rsp` operands and .rdata loads stay plain; rbp/lea-derived pointers are only
        // treated as stack when relaxation is on. This checks the function translates and links
        // (its .rdata VA is not mapped here, so it is not run).
        info.relaxed_tso = false;
        R1Translator tr(info);
        tr.declare({kFnVa});
        std::string why;
        const DFunction fn = disc.discover(kFnVa, entries);
        expect(!is_fast_abi_eligible(fn, info), "R9 Wave 1: RBP-frame function stays on CpuState* ABI");
        expect(tr.lift(fn, &why), "R9 Wave 1: stack+rdata function lifts");
        std::vector<char> obj;
        std::string err;
        expect(tr.emit_object(2, obj, nullptr, &err) && !obj.empty(), "R9 Wave 1: emit_object succeeds");
        const std::string o = std::string(dir) + "/r9_w1.o";
        const std::string so = std::string(dir) + "/r9_w1.so";
        std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
        std::string log;
        expect(link_shared_object({o}, so, &log), "R9 Wave 1: link succeeds");
        LoadedCode code;
        void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
        expect(h != nullptr, "R9 Wave 1: dlopen succeeds");
        if (h != nullptr) {
            code.adopt_handle(h);
            Runtime rt;
            rt.add_table(static_cast<const FnRow*>(code.sym("wse_fn_table")),
                         static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code.sym("wse_fn_table_count"))));
            GuestStack stack;
            CpuState s;
            stack.prepare(s);
            const std::uint64_t ro_addr = reinterpret_cast<std::uintptr_t>(img.data() + 0x2000U);
            (void)ro_addr;
            // It uses rbp, so it stays on the CpuState* ABI and is found in the ordinary table.
            expect(rt.find(kFnVa) != nullptr, "R9 Wave 1: function registered");
        }
    }

    // 2. Wave 2: Fast-ABI cross-batch patching (`wse_ext_fast_calls[]`) & cross-batch inline leaf cloning.
    {
        constexpr std::uint64_t kImgBase = 0x300000ULL;
        constexpr std::uint64_t kLeafVa = kImgBase + 0x1000U;
        constexpr std::uint64_t kFastCallerVa = kImgBase + 0x1100U;
        constexpr std::uint64_t kInlineCallerVa = kImgBase + 0x1200U;
        std::vector<std::uint8_t> img(0x2000U, 0xCCU);
        // Leaf @ 0x301000: lea eax, [rcx + rdx + 5]; ret
        const std::uint8_t leaf_bytes[] = {0x8D, 0x44, 0x11, 0x05, 0xC3};
        std::memcpy(img.data() + 0x1000U, leaf_bytes, sizeof(leaf_bytes));
        // Fast caller @ 0x301100: call 0x301000; add eax, 10; ret (rel32 = -0x105)
        const std::uint8_t fcaller_bytes[] = {0xE8, 0xFB, 0xFE, 0xFF, 0xFF, 0x83, 0xC0, 0x0A, 0xC3};
        std::memcpy(img.data() + 0x1100U, fcaller_bytes, sizeof(fcaller_bytes));
        // Inline caller @ 0x301200: call 0x301000; add eax, 20; ret (rel32 = -0x205)
        const std::uint8_t icaller_bytes[] = {0xE8, 0xFB, 0xFD, 0xFF, 0xFF, 0x83, 0xC0, 0x14, 0xC3};
        std::memcpy(img.data() + 0x1200U, icaller_bytes, sizeof(icaller_bytes));

        const ImageView view(img.data(), kImgBase, img.size(), kImgBase + 0x1000U, kImgBase + 0x1400U);
        const std::set<std::uint64_t> entries{kLeafVa, kFastCallerVa, kInlineCallerVa};
        Discoverer disc(view);
        ImageInfo info;
        info.base = kImgBase;
        const DFunction df_leaf = disc.discover(kLeafVa, entries);
        expect(is_fast_abi_eligible(df_leaf, info), "R9 Wave 2: leaf is fast-ABI eligible");
        info.fast_abi_vas.insert(kLeafVa);

        auto build_so = [&](const std::vector<std::uint64_t>& vas, bool clone_leaf, const std::string& tag) {
            R1Translator tr(info);
            tr.declare(vas);
            if (clone_leaf) tr.add_inline_leaf(df_leaf);
            std::string why;
            for (const std::uint64_t va : vas) {
                expect(tr.lift(disc.discover(va, entries), &why), ("R9 Wave 2 lift " + tag).c_str());
            }
            std::vector<char> obj;
            std::string err;
            expect(tr.emit_object(2, obj, nullptr, &err) && !obj.empty(), ("R9 Wave 2 emit " + tag).c_str());
            const std::string o = std::string(dir) + "/" + tag + ".o";
            const std::string so = std::string(dir) + "/" + tag + ".so";
            std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
            std::string log;
            expect(link_shared_object({o}, so, &log), ("R9 Wave 2 link " + tag).c_str());
            return so;
        };

        const std::string so_leaf = build_so({kLeafVa}, false, "r9_leaf");
        const std::string so_fast = build_so({kFastCallerVa}, false, "r9_fast");
        const std::string so_inl = build_so({kInlineCallerVa}, true, "r9_inl");

        LoadedCode c_leaf, c_fast, c_inl;
        void* h_leaf = dlopen(so_leaf.c_str(), RTLD_NOW | RTLD_LOCAL);
        void* h_fast = dlopen(so_fast.c_str(), RTLD_NOW | RTLD_LOCAL);
        void* h_inl = dlopen(so_inl.c_str(), RTLD_NOW | RTLD_LOCAL);
        expect(h_leaf != nullptr && h_fast != nullptr && h_inl != nullptr, "R9 Wave 2: dlopen all");
        if (h_leaf == nullptr || h_fast == nullptr || h_inl == nullptr) return;
        c_leaf.adopt_handle(h_leaf);
        c_fast.adopt_handle(h_fast);
        c_inl.adopt_handle(h_inl);

        Runtime rt;
        for (LoadedCode* c : {&c_leaf, &c_fast, &c_inl}) {
            rt.add_table(static_cast<const FnRow*>(c->sym("wse_fn_table")),
                         static_cast<std::size_t>(*static_cast<const std::uint64_t*>(c->sym("wse_fn_table_count"))));
            rt.add_fast_table(static_cast<const FastFnRow*>(c->sym("wse_fast_table")),
                              static_cast<std::size_t>(*static_cast<const std::uint64_t*>(c->sym("wse_fast_table_count"))));
        }
        const auto* fcnt = static_cast<const std::uint64_t*>(c_fast.sym("wse_ext_fast_call_count"));
        auto* fslots = static_cast<void**>(c_fast.sym("wse_ext_fast_calls"));
        const auto* fvas = static_cast<const std::uint64_t*>(c_fast.sym("wse_ext_fast_call_vas"));
        expect(fcnt != nullptr && *fcnt == 1U && rt.patch_external_fast_calls(fslots, fvas, *fcnt) == 1U,
               "R9 Wave 2: patch_external_fast_calls resolves cross-batch fast callee");

        GuestStack stack;
        CpuState s;
        stack.prepare(s);
        s.gpr[1] = 10;
        s.gpr[2] = 20;
        expect(rt.run(s, kFastCallerVa) && s.gpr[0] == 45, "R9 Wave 2: cross-batch fast-ABI call returns 45");
        stack.prepare(s);
        s.gpr[1] = 10;
        s.gpr[2] = 20;
        expect(rt.run(s, kInlineCallerVa) && s.gpr[0] == 55, "R9 Wave 2: cross-batch cloned inline leaf returns 55");

        // Regression test: void fast-ABI leaf that does NOT modify RAX must preserve caller's RAX.
        constexpr std::uint64_t kVoidLeafVa = kImgBase + 0x1300U;
        constexpr std::uint64_t kVoidCallerVa = kImgBase + 0x1400U;
        std::vector<std::uint8_t> img2(0x2000U, 0xCCU);
        // 0x301300: mov [rcx], edx; ret
        const std::uint8_t vleaf_bytes[] = {0x89, 0x11, 0xC3};
        std::memcpy(img2.data() + 0x1300U, vleaf_bytes, sizeof(vleaf_bytes));
        // 0x301400: call 0x301300; mov [r8], rax; ret  (rel32 = -0x105)
        const std::uint8_t vcaller_bytes[] = {0xE8, 0xFB, 0xFE, 0xFF, 0xFF, 0x49, 0x89, 0x00, 0xC3};
        std::memcpy(img2.data() + 0x1400U, vcaller_bytes, sizeof(vcaller_bytes));

        const ImageView view2(img2.data(), kImgBase, img2.size(), kImgBase + 0x1300U, kImgBase + 0x1500U);
        const std::set<std::uint64_t> entries2{kVoidLeafVa, kVoidCallerVa};
        Discoverer disc2(view2);
        ImageInfo info2;
        info2.base = kImgBase;
        const DFunction df_vleaf = disc2.discover(kVoidLeafVa, entries2);
        expect(is_fast_abi_eligible(df_vleaf, info2), "R9 Wave 2: void leaf is fast-ABI eligible");
        info2.fast_abi_vas.insert(kVoidLeafVa);
        R1Translator tr2(info2);
        tr2.declare({kVoidLeafVa, kVoidCallerVa});
        std::string why2;
        expect(tr2.lift(df_vleaf, &why2) && tr2.lift(disc2.discover(kVoidCallerVa, entries2), &why2),
               "R9 Wave 2: lift void leaf + caller");
        std::vector<char> obj2;
        std::string err2;
        expect(tr2.emit_object(2, obj2, nullptr, &err2) && !obj2.empty(), "R9 Wave 2: emit void leaf obj");
        const std::string o2 = std::string(dir) + "/r9_void_rax.o";
        const std::string so2 = std::string(dir) + "/r9_void_rax.so";
        std::ofstream(o2, std::ios::binary).write(obj2.data(), static_cast<std::streamsize>(obj2.size()));
        std::string log2;
        expect(link_shared_object({o2}, so2, &log2), "R9 Wave 2: link void leaf so");
        LoadedCode c_v;
        void* h_v = dlopen(so2.c_str(), RTLD_NOW | RTLD_LOCAL);
        expect(h_v != nullptr, "R9 Wave 2: dlopen void leaf");
        if (h_v != nullptr) {
            c_v.adopt_handle(h_v);
            Runtime rt2;
            rt2.add_table(static_cast<const FnRow*>(c_v.sym("wse_fn_table")),
                          static_cast<std::size_t>(*static_cast<const std::uint64_t*>(c_v.sym("wse_fn_table_count"))));
            rt2.add_fast_table(
                static_cast<const FastFnRow*>(c_v.sym("wse_fast_table")),
                static_cast<std::size_t>(*static_cast<const std::uint64_t*>(c_v.sym("wse_fast_table_count"))));
            std::uint32_t out_edx = 0;
            std::uint64_t out_rax = 0;
            constexpr std::uint64_t kRaxSentinel = 0x123456789ABCDEF0ULL;
            stack.prepare(s);
            s.gpr[0] = kRaxSentinel;
            s.gpr[1] = reinterpret_cast<std::uintptr_t>(&out_edx);
            s.gpr[2] = 0xCAFEBABEU;
            s.gpr[8] = reinterpret_cast<std::uintptr_t>(&out_rax);
            expect(rt2.run(s, kVoidCallerVa) && out_edx == 0xCAFEBABEU && out_rax == kRaxSentinel &&
                       s.gpr[0] == kRaxSentinel,
                   "R9 Wave 2: void fast-ABI callee preserves RAX via wse_fast_<va>");

            out_edx = 0;
            stack.prepare(s);
            s.gpr[0] = kRaxSentinel;
            s.gpr[1] = reinterpret_cast<std::uintptr_t>(&out_edx);
            s.gpr[2] = 0xDEADBEEFU;
            expect(rt2.run(s, kVoidLeafVa) && out_edx == 0xDEADBEEFU && s.gpr[0] == kRaxSentinel,
                   "R9 Wave 2: void fast-ABI callee preserves RAX via wse_fn_<va> thunk");
        }

        // Regression test: a fast-ABI leaf whose 128/64 `div` takes the runtime path
        // (`RuntimeHooks::div128` flushes and reloads) must not write the registers the fast ABI
        // does not pass. Through the `wse_fn_<va>` thunk the caller reloads the whole CpuState, so
        // a flushed placeholder would zero the caller's rbx / rsi / xmm5.
        constexpr std::uint64_t kDivBase = 0x400000ULL;
        constexpr std::uint64_t kDivLeafVa = kDivBase + 0x1000U;
        std::vector<std::uint8_t> img3(0x2000U, 0xCCU);
        // 0x401000: mov rax, rcx; mov rdx, r8; div r9; ret
        const std::uint8_t div_bytes[] = {0x48, 0x89, 0xC8, 0x4C, 0x89, 0xC2, 0x49, 0xF7, 0xF1, 0xC3};
        std::memcpy(img3.data() + 0x1000U, div_bytes, sizeof(div_bytes));
        const ImageView view3(img3.data(), kDivBase, img3.size(), kDivBase + 0x1000U, kDivBase + 0x1100U);
        const std::set<std::uint64_t> entries3{kDivLeafVa};
        Discoverer disc3(view3);
        ImageInfo info3;
        info3.base = kDivBase;
        const DFunction df_div = disc3.discover(kDivLeafVa, entries3);
        expect(is_fast_abi_eligible(df_div, info3), "R9 fast ABI: 128/64 div leaf is eligible");
        info3.fast_abi_vas.insert(kDivLeafVa);
        R1Translator tr3(info3);
        tr3.declare({kDivLeafVa});
        std::string why3;
        expect(tr3.lift(df_div, &why3), "R9 fast ABI: lift div leaf");
        std::vector<char> obj3;
        std::string err3;
        expect(tr3.emit_object(2, obj3, nullptr, &err3) && !obj3.empty(), "R9 fast ABI: emit div leaf");
        const std::string o3 = std::string(dir) + "/r9_div_leaf.o";
        const std::string so3 = std::string(dir) + "/r9_div_leaf.so";
        std::ofstream(o3, std::ios::binary).write(obj3.data(), static_cast<std::streamsize>(obj3.size()));
        std::string log3;
        expect(link_shared_object({o3}, so3, &log3), "R9 fast ABI: link div leaf");
        LoadedCode c_d;
        void* h_d = dlopen(so3.c_str(), RTLD_NOW | RTLD_LOCAL);
        expect(h_d != nullptr, "R9 fast ABI: dlopen div leaf");
        if (h_d != nullptr) {
            c_d.adopt_handle(h_d);
            Runtime rt3;
            rt3.add_table(static_cast<const FnRow*>(c_d.sym("wse_fn_table")),
                          static_cast<std::size_t>(*static_cast<const std::uint64_t*>(c_d.sym("wse_fn_table_count"))));
            constexpr std::uint64_t kRbx = 0x0BADF00D0BADF00DULL;
            constexpr std::uint64_t kRsi = 0x5151515151515151ULL;
            stack.prepare(s);
            s.gpr[1] = 0;  // low half of the dividend
            s.gpr[8] = 1;  // high half: rdx:rax = 2^64, so the runtime divides
            s.gpr[9] = 4;  // divisor
            s.gpr[3] = kRbx;
            s.gpr[6] = kRsi;
            std::memset(s.xmm[5], 0x5A, sizeof(s.xmm[5]));
            std::uint8_t want_xmm5[16];
            std::memset(want_xmm5, 0x5A, sizeof(want_xmm5));
            const bool ran = rt3.run(s, kDivLeafVa);
            expect(ran && s.gpr[0] == (1ULL << 62) && s.gpr[2] == 0,
                   "R9 fast ABI: 128/64 div through wse_fn_<va> gives 2^64 / 4");
            expect(s.gpr[3] == kRbx && s.gpr[6] == kRsi && std::memcmp(s.xmm[5], want_xmm5, 16) == 0,
                   "R9 fast ABI: div128 inside a fast leaf keeps the caller's rbx, rsi and xmm5");
        }
    }

    // 3. Wave 3: PGO profile save / load / select_pgo_hot_vas.
    {
        PgoProfile prof;
        for (std::uint64_t i = 0; i < 100; ++i) {
            prof.hits[0x140001000ULL + i * 16] = (i < 5) ? 1000 : 1;
            prof.total_samples += (i < 5) ? 1000 : 1;
        }
        const std::string ppath = std::string(dir) + "/test_pgo.txt";
        expect(save_pgo_profile(ppath, prof), "R9 Wave 3: save_pgo_profile succeeds");
        PgoProfile loaded;
        expect(load_pgo_profile(ppath, loaded) && loaded.total_samples == prof.total_samples &&
                   loaded.hits.size() == 100U,
               "R9 Wave 3: load_pgo_profile round-trips");
        const auto hot = select_pgo_hot_vas(loaded, 1000, 0.85, 0.05);
        expect(hot.size() <= 50U && hot.count(0x140001000ULL) == 1U,
               "R9 Wave 3: select_pgo_hot_vas picks top-5% hot VAs");
    }
}

// `call __chkstk` lifted inline (`ImageInfo::chkstk_vas`, `emit_chkstk_inline`) against the same
// call to the translated MSVC helper (its bytes from v1.1.5.6): the same pages probed, the same
// registers after it, with the TEB's StackLimit above the new stack bottom and below it.
void test_chkstk_inline(const char* dir) {
    constexpr std::uint64_t kBase = 0x400000ULL;
    constexpr std::uint64_t kChk = 0x401000ULL, kCaller = 0x401100ULL;
    std::vector<std::uint8_t> img(0x2000U, 0xCCU);
    const std::uint8_t chk[] = {
        0x48, 0x83, 0xEC, 0x10, 0x4C, 0x89, 0x14, 0x24, 0x4C, 0x89, 0x5C, 0x24, 0x08, 0x4D, 0x33, 0xDB,
        0x4C, 0x8D, 0x54, 0x24, 0x18, 0x4C, 0x2B, 0xD0, 0x4D, 0x0F, 0x42, 0xD3, 0x65, 0x4C, 0x8B, 0x1C,
        0x25, 0x10, 0x00, 0x00, 0x00, 0x4D, 0x3B, 0xD3, 0x73, 0x16, 0x66, 0x41, 0x81, 0xE2, 0x00, 0xF0,
        0x4D, 0x8D, 0x9B, 0x00, 0xF0, 0xFF, 0xFF, 0x41, 0xC6, 0x03, 0x00, 0x4D, 0x3B, 0xD3, 0x75, 0xF0,
        0x4C, 0x8B, 0x14, 0x24, 0x4C, 0x8B, 0x5C, 0x24, 0x08, 0x48, 0x83, 0xC4, 0x10, 0xC3};
    std::copy(std::begin(chk), std::end(chk), img.begin() + static_cast<std::ptrdiff_t>(kChk - kBase));
    // mov eax,0x3000; call kChk; sub rsp,rax; test eax,eax; jne +0; add rsp,rax; ret (a flag
    // test and branch after the frame setup, as in mbStatement::execute)
    const std::uint8_t caller[] = {0xB8, 0x00, 0x30, 0x00, 0x00, 0xE8, 0xF6, 0xFE, 0xFF, 0xFF, 0x48,
                                   0x29, 0xC4, 0x85, 0xC0, 0x75, 0x00, 0x48, 0x01, 0xC4, 0xC3};
    std::copy(std::begin(caller), std::end(caller), img.begin() + static_cast<std::ptrdiff_t>(kCaller - kBase));
    const ImageView view(img.data(), kBase, img.size(), kBase + 0x1000U, kBase + 0x1200U);
    const std::set<std::uint64_t> entries{kChk, kCaller};
    Discoverer disc(view);
    struct Seen {
        bool ran = false;
        std::uint64_t rax = 0, r10 = 0, r11 = 0;
        std::vector<std::uint8_t> page_bytes;  // the first byte of each 4 KiB page below the limit
        std::uint8_t saved_r10 = 0;            // the helper's save slot for r10 (rsp - 0x18)
    };
    auto run = [&](bool inline_chkstk, bool limit_above_bottom) {
        Seen seen;
        ImageInfo info;
        info.base = kBase;
        if (inline_chkstk) info.chkstk_vas.insert(kChk);
        R1Translator tr(info);
        tr.declare({kChk, kCaller});
        std::string why;
        const bool lifted = tr.lift(disc.discover(kChk, entries), &why) && tr.lift(disc.discover(kCaller, entries), &why);
        std::vector<char> obj;
        std::string err;
        if (!lifted || !tr.emit_object(2, obj, nullptr, &err) || obj.empty()) return seen;
        const std::string tag = std::string(inline_chkstk ? "i" : "c") + (limit_above_bottom ? "a" : "b");
        const std::string o = std::string(dir) + "/chkstk_" + tag + ".o";
        const std::string so = std::string(dir) + "/chkstk_" + tag + ".so";
        std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
        std::string log;
        if (!link_shared_object({o}, so, &log)) return seen;
        void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (h == nullptr) return seen;
        LoadedCode code;
        code.adopt_handle(h);
        Runtime rt;
        rt.add_table(static_cast<const FnRow*>(code.sym("wse_fn_table")),
                     static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code.sym("wse_fn_table_count"))));
        GuestStack stack;
        CpuState s;
        stack.prepare(s);
        const std::uint64_t rsp = s.gpr[4];
        // StackLimit: one page below rsp's page (above the new bottom, rsp - 8 - 0x3000), or far
        // below it (no page to probe).
        const std::uint64_t limit = (rsp & ~std::uint64_t{0xFFF}) - (limit_above_bottom ? 0x1000U : 0x8000U);
        alignas(16) std::uint64_t teb[8] = {};
        teb[2] = limit;
        s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(teb));
        auto* const low = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(rsp - 0x6000U));
        std::memset(low, 0xAA, 0x6000U);
        s.gpr[10] = 0x1010;
        s.gpr[11] = 0x1111;
        seen.ran = rt.run(s, kCaller);
        seen.rax = s.gpr[0];
        seen.r10 = s.gpr[10];
        seen.r11 = s.gpr[11];
        seen.saved_r10 = *reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(rsp - 0x18U));
        for (std::uint64_t a = (rsp & ~std::uint64_t{0xFFF}) - 0x5000U; a < (rsp & ~std::uint64_t{0xFFF}); a += 0x1000U) {
            seen.page_bytes.push_back(*reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(a)));
            seen.page_bytes.push_back(*reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(a + 1U)));
        }
        return seen;
    };
    for (int above = 0; above < 2; ++above) {
        const Seen call = run(false, above == 1);
        const Seen inl = run(true, above == 1);
        bool probed = false;
        for (std::size_t i = 0; i < call.page_bytes.size(); i += 2) probed = probed || call.page_bytes[i] == 0;
        expect(call.ran && inl.ran && call.rax == 0x3000U && inl.rax == 0x3000U && call.r10 == 0x1010U &&
                   inl.r10 == 0x1010U && call.r11 == 0x1111U && inl.r11 == 0x1111U &&
                   call.page_bytes == inl.page_bytes && probed == (above == 1) && call.saved_r10 == 0x10U &&
                   inl.saved_r10 == 0xAAU,
               above == 1 ? "chkstk inline: probes the same pages as the translated helper, registers kept"
                          : "chkstk inline: probes nothing when StackLimit is below the new bottom, as the helper");
    }
}

// B1 (`abi_contract.h`): which functions keep the Win64 contract for nonvolatile registers, and
// what a call to one of them stores and reloads (`ImageInfo::abi_keepers`, `guest_call`).
void test_abi_contract(const char* dir) {
    constexpr std::uint64_t kAbiBase = 0x400000ULL;
    std::vector<std::uint8_t> img(0x2000U, 0xCCU);
    auto put = [&](std::uint64_t va, std::initializer_list<std::uint8_t> bytes) {
        std::copy(bytes.begin(), bytes.end(), img.begin() + static_cast<std::ptrdiff_t>(va - kAbiBase));
    };
    constexpr std::uint64_t kSaves = 0x401000, kClobbers = 0x401010, kUsesIncoming = 0x401020,
                            kStoresThroughPointer = 0x401030, kSavesInVolatile = 0x401040, kCallsClobberer = 0x401050,
                            kClobberCallee = 0x401080, kCaller = 0x401090;
    put(kSaves, {0x53, 0x48, 0x89, 0xCB, 0x89, 0xD8, 0x5B, 0xC3});        // push rbx; mov rbx,rcx; mov eax,ebx; pop rbx; ret
    put(kClobbers, {0x48, 0x89, 0xCB, 0xC3});                             // mov rbx,rcx; ret
    put(kUsesIncoming, {0x48, 0x89, 0xD8, 0x48, 0x83, 0xC0, 0x01, 0xC3}); // mov rax,rbx; add rax,1; ret
    put(kStoresThroughPointer, {0x48, 0x89, 0x19, 0x31, 0xC0, 0xC3});     // mov [rcx],rbx; xor eax,eax; ret (setjmp)
    put(kSavesInVolatile, {0x49, 0x89, 0xF3, 0x48, 0x89, 0xCE, 0x4C, 0x89, 0xDE, 0xC3});  // mov r11,rsi; mov rsi,rcx; mov rsi,r11; ret
    put(kCallsClobberer, {0xE8, 0xBB, 0xFF, 0xFF, 0xFF, 0xC3});           // call kClobbers; ret
    put(kClobberCallee, {0x48, 0xC7, 0xC3, 0x07, 0x00, 0x00, 0x00, 0xC3}); // mov rbx,7; ret
    put(kCaller, {0x48, 0x89, 0xCB, 0xE8, 0xE8, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0xD8, 0xC3});  // mov rbx,rcx; call kClobberCallee; mov rax,rbx; ret
    // Context readers (a call or a tail jump to RtlCaptureContext / setjmp): no keepers.
    constexpr std::uint64_t kCallsCapture = 0x401140, kCaptureThunk = 0x401150;
    put(kCallsCapture, {0x53, 0xE8, 0xBA, 0xFE, 0xFF, 0xFF, 0x5B, 0xC3});  // push rbx; call kSaves; pop rbx; ret
    put(kCaptureThunk, {0xFF, 0x25, 0xAA, 0x06, 0x00, 0x00});              // jmp [rip+0x6AA] (slot 0x401800)
    const ImageView view(img.data(), kAbiBase, img.size(), kAbiBase + 0x1000U, kAbiBase + 0x1200U);
    const std::set<std::uint64_t> entries{kSaves, kClobbers, kUsesIncoming, kStoresThroughPointer, kSavesInVolatile,
                                          kCallsClobberer, kClobberCallee, kCaller, kCallsCapture, kCaptureThunk};
    Discoverer disc(view);
    auto classify = [](const DInsn& d) {
        // The two context readers stand in for calls to RtlCaptureContext / setjmp.
        return d.va == kCallsCapture + 1 || d.va == kCaptureThunk ? abi::CallKind::reads_context : abi::CallKind::keeps;
    };
    std::map<std::uint64_t, abi::Facts> facts;
    for (const std::uint64_t e : entries) facts[e] = abi::check(disc.discover(e, entries), classify);
    expect(facts[kSaves].ok, "B1 abi: a function that saves and restores rbx keeps the contract");
    expect(facts[kSavesInVolatile].ok, "B1 abi: a save of rsi in a volatile register counts (memcpy's pattern)");
    expect(!facts[kClobbers].ok, "B1 abi: writing rbx without restoring it breaks the contract");
    expect(!facts[kUsesIncoming].ok, "B1 abi: computing with rbx's incoming value breaks the contract");
    expect(!facts[kStoresThroughPointer].ok, "B1 abi: storing rbx through a pointer (setjmp) breaks the contract");
    expect(facts[kCallsClobberer].ok && facts[kCallsClobberer].depends == std::vector<std::uint64_t>{kClobbers},
           "B1 abi: a caller that leaves rbx in place relies on its callee");
    const std::set<std::uint64_t> keep = abi::keepers(facts);
    expect(keep.count(kSaves) == 1U && keep.count(kCallsClobberer) == 0U && keep.count(kClobbers) == 0U,
           "B1 abi: keepers drops a function whose callee breaks the contract");
    expect(!facts[kCallsCapture].ok && !facts[kCaptureThunk].ok,
           "B1 abi: calling or tail-jumping to a context reader (RtlCaptureContext, setjmp) is no keeper");
    expect(abi::import_reads_context("RtlCaptureContext") && abi::import_reads_context("_setjmp") &&
               !abi::import_reads_context("HeapAlloc"),
           "B1 abi: the context-reading imports are named");

    // The frame register of a function that starts inside a .pdata range is that range's.
    {
        PeImage pe;
        pe.functions.push_back(PeFunctionRange{0x1000, 0x1100, 0x1F00, 0});
        std::vector<std::uint8_t> raw(0x2000U, 0U);
        raw[0x1F00 + 3] = 0x05;  // UNWIND_INFO FrameRegister = rbp
        expect(abi::frame_register(raw.data(), raw.size(), pe, 0x1000) == 5 &&
                   abi::frame_register(raw.data(), raw.size(), pe, 0x1050) == 5 &&
                   abi::frame_register(raw.data(), raw.size(), pe, 0x1100) == -1 &&
                   abi::frame_register(raw.data(), raw.size(), pe, 0x0800) == -1,
               "B1 abi: a function inside a .pdata range uses that range's frame register");
    }

    // The caller keeps rbx in its own register across the call when (and only when) the callee
    // is listed: with the clobbering callee listed, rax is the caller's rbx; unlisted, the
    // caller reloads rbx after the call and gets the callee's 7, as on hardware.
    for (int listed = 0; listed < 2; ++listed) {
        ImageInfo info;
        info.base = kAbiBase;
        if (listed == 1) info.abi_keepers.insert(kClobberCallee);
        R1Translator tr(info);
        tr.declare({kClobberCallee, kCaller});
        std::string why;
        const bool lifted = tr.lift(disc.discover(kClobberCallee, entries), &why) && tr.lift(disc.discover(kCaller, entries), &why);
        expect(lifted, "B1 abi: lift caller and callee");
        std::vector<char> obj;
        std::string err;
        expect(tr.emit_object(2, obj, nullptr, &err) && !obj.empty(), "B1 abi: emit caller and callee");
        const std::string o = std::string(dir) + "/b1_abi_" + std::to_string(listed) + ".o";
        const std::string so = std::string(dir) + "/b1_abi_" + std::to_string(listed) + ".so";
        std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
        std::string log;
        expect(link_shared_object({o}, so, &log), "B1 abi: link caller and callee");
        void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
        expect(h != nullptr, "B1 abi: dlopen caller and callee");
        if (h == nullptr) continue;
        LoadedCode code;
        code.adopt_handle(h);
        Runtime rt;
        rt.add_table(static_cast<const FnRow*>(code.sym("wse_fn_table")),
                     static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code.sym("wse_fn_table_count"))));
        GuestStack stack;
        CpuState s;
        stack.prepare(s);
        s.gpr[1] = 0x42;              // rcx: the value the caller puts in rbx
        s.gpr[3] = 0xDEADBEEFULL;     // rbx in the CpuState before the call
        const bool ran = rt.run(s, kCaller);
        expect(ran && s.gpr[0] == (listed == 1 ? 0x42ULL : 7ULL),
               listed == 1 ? "B1 abi: a call to a listed callee keeps the caller's rbx in its register"
                           : "B1 abi: a call to an unlisted callee reloads rbx after it");
    }

    // A restore that names every register (longjmp, a captured context) after a call to a keeper.
    // F sets rbx = 0x42, calls S (setjmp's stand-in, returns 0), sets rbx = 7, calls the keeper G,
    // whose import restores to S's return address with rax = 1 and rbx = 0x42 (the jump buffer).
    // With the full-context bit F must see 0x42; a plain unwind keeps F's own 7 (B1's design).
    {
        constexpr std::uint64_t kS = 0x401100, kG = 0x401110, kF = 0x401120, kR1 = 0x401128, kSlot = 0x401800;
        put(kS, {0x31, 0xC0, 0xC3});                          // xor eax,eax; ret
        put(kG, {0xFF, 0x15, 0xEA, 0x06, 0x00, 0x00, 0xC3});  // call [rip+0x6EA] (kSlot); ret
        put(kF, {0x48, 0x89, 0xCB,                            // mov rbx,rcx
                 0xE8, 0xD8, 0xFF, 0xFF, 0xFF,                // call kS (returns to kR1)
                 0x85, 0xC0,                                  // kR1: test eax,eax
                 0x75, 0x0C,                                  // jnz done
                 0x48, 0xC7, 0xC3, 0x07, 0x00, 0x00, 0x00,    // mov rbx,7
                 0xE8, 0xD8, 0xFF, 0xFF, 0xFF,                // call kG
                 0x48, 0x89, 0xD8,                            // done: mov rax,rbx
                 0xC3});                                      // ret
        const ImageView rview(img.data(), kAbiBase, img.size(), kAbiBase + 0x1000U, kAbiBase + 0x1200U);
        const std::set<std::uint64_t> rentries{kS, kG, kF};
        Discoverer rdisc(rview);
        for (int full = 0; full < 2; ++full) {
            ImageInfo info;
            info.base = kAbiBase;
            info.iat_begin = kSlot;
            info.iat_end = kSlot + 8;
            info.resumable.insert(kF);
            info.abi_keepers.insert(kS);
            info.abi_keepers.insert(kG);
            R1Translator tr(info);
            tr.declare({kS, kG, kF});
            std::string why;
            const bool lifted = tr.lift(rdisc.discover(kS, rentries), &why) && tr.lift(rdisc.discover(kG, rentries), &why) &&
                                tr.lift(rdisc.discover(kF, rentries), &why);
            expect(lifted, "B1 restore: lift F, S and G");
            std::vector<char> obj;
            std::string err;
            expect(tr.emit_object(2, obj, nullptr, &err) && !obj.empty(), "B1 restore: emit");
            const std::string o = std::string(dir) + "/b1_restore_" + std::to_string(full) + ".o";
            const std::string so = std::string(dir) + "/b1_restore_" + std::to_string(full) + ".so";
            std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
            std::string log;
            expect(link_shared_object({o}, so, &log), "B1 restore: link");
            void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
            expect(h != nullptr, "B1 restore: dlopen");
            if (h == nullptr) continue;
            LoadedCode code;
            code.adopt_handle(h);
            Runtime rt;
            rt.add_table(static_cast<const FnRow*>(code.sym("wse_fn_table")),
                         static_cast<std::size_t>(*static_cast<const std::uint64_t*>(code.sym("wse_fn_table_count"))));
            // The import G calls: F's call-site rsp is 16 above (G's return address and F's).
            rt.set_import(kSlot, [full](CpuState& st) {
                const std::uint64_t site = st.gpr[4] + 16;
                st.gpr[0] = 1;
                st.gpr[3] = 0x42;
                st.gpr[4] = site;
                st.rip = kR1;
                st.unwind_rsp = site | (full == 1 ? 2U : 0U);
            });
            GuestStack stack;
            CpuState s;
            stack.prepare(s);
            s.gpr[1] = 0x42;
            s.gpr[3] = 0xDEADBEEFULL;
            const bool ran = rt.run(s, kF);
            expect(ran && s.gpr[0] == (full == 1 ? 0x42ULL : 7ULL),
                   full == 1 ? "B1 restore: a full-context restore after a keeper call reloads the nonvolatile registers"
                             : "B1 restore: a plain unwind after a keeper call keeps the frame's own values");
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const char* corpus = nullptr;
#ifdef WSE_RECOMP_CORPUS
    corpus = WSE_RECOMP_CORPUS;
#endif
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--record" && i + 1 < argc) {
            g_record_path = argv[++i];
        } else if (a == "--check" && i + 2 < argc) {
            corpus = argv[++i];
            g_check_mode = true;
            std::ifstream in(argv[++i]);
            std::string name;
            int run = 0;
            std::string rax;
            std::string mem;
            while (in >> name >> run >> rax >> mem) {
                auto& v = g_expected[name];
                if (static_cast<std::size_t>(run) >= v.size()) {
                    v.resize(static_cast<std::size_t>(run) + 1);
                }
                v[static_cast<std::size_t>(run)] = {std::stoull(rax, nullptr, 16), std::stoull(mem, nullptr, 16)};
            }
            expect(!g_expected.empty(), "check: the recorded results file is not empty");
        }
    }
    char tmpl[] = "/tmp/wse_recomp_llvm_XXXXXX";
    const char* dir = mkdtemp(tmpl);
    if (dir == nullptr) {
        std::printf("recomp_llvm tests: FAIL (mkdtemp)\n");
        return 1;
    }
    test_translate_small_functions(dir);
    test_discover_alias_jump_table_over_256();
    test_discover_leaf_byte_jump_table();
    test_cross_batch_direct_calls(dir);
    test_r9_features(dir);
    test_abi_contract(dir);
    test_chkstk_inline(dir);
    if (corpus != nullptr) {
        test_corpus(corpus);
    } else {
        std::printf("  (no Win64 corpus: clang/lld-link were not found at configure time)\n");
    }

    R0SpikeInput in;
    in.work_dir = dir;
    in.exe_error = "host test (synthetic only)";
    in.synthetic_blocks = 500;
    const R0SpikeResult r = run_r0_spikes(in);
    std::fputs(r.report.c_str(), stdout);
    expect(r.a_loads, "R0 (a): a generated shared object loads and runs");
    expect(r.b_maps, "R0 (b): 0x140000000 maps");
    expect(r.c_measured, "R0 (c): synthetic translation measured and matches the interpreter");
    expect(!r.d_matches, "R0 (d) is skipped without an exe");

    // The batch IR hash (`r4_startup` keeps a batch whose IR is unchanged across translator
    // changes): the same function gives the same hash, a matching `keep_if` skips the optimiser and
    // leaves no object, and a one-byte change gives another hash.
    {
        constexpr std::uint64_t kImgBase = 0x500000ULL;
        constexpr std::uint64_t kVa = kImgBase + 0x1000U;
        auto translate = [&](std::uint8_t disp, const std::string* keep_if, std::vector<char>& obj, std::string& h) {
            std::vector<std::uint8_t> img(0x2000U, 0xCCU);
            const std::uint8_t bytes[] = {0x8D, 0x44, 0x11, disp, 0xC3};  // lea eax, [rcx + rdx + disp]; ret
            std::memcpy(img.data() + 0x1000U, bytes, sizeof(bytes));
            const ImageView view(img.data(), kImgBase, img.size(), kImgBase + 0x1000U, kImgBase + 0x1400U);
            const std::set<std::uint64_t> entries{kVa};
            Discoverer disc(view);
            ImageInfo info;
            info.base = kImgBase;
            R1Translator tr(info);
            tr.declare({kVa});
            std::string why;
            std::string err;
            const bool lifted = tr.lift(disc.discover(kVa, entries), &why);
            return lifted && tr.emit_object(2, obj, nullptr, &err, &h, keep_if);
        };
        std::vector<char> o1;
        std::vector<char> o2;
        std::vector<char> o3;
        std::vector<char> o4;
        std::string h1;
        std::string h2;
        std::string h3;
        std::string h4;
        const bool a = translate(5, nullptr, o1, h1);
        const bool b = translate(5, nullptr, o2, h2);
        expect(a && b && h1.size() == 32U && h1 == h2 && !o1.empty() && o1 == o2,
               "IR hash: the same function hashes and compiles the same twice");
        expect(translate(5, &h1, o3, h3) && h3 == h1 && o3.empty(),
               "IR hash: an unchanged module is kept without optimising (no object)");
        expect(translate(6, &h1, o4, h4) && h4 != h1 && !o4.empty(),
               "IR hash: a changed function hashes differently and is compiled");
        expect(backend_fingerprint().find("backend ") == 0 && backend_fingerprint().find("backend unknown") == std::string::npos,
               "IR hash: the backend fingerprint names its sources");
    }

    // Last (it changes the process's target): a PC preparing a phone's batches
    // (`tools/r4_run --for-phone`) translates for the shared phone target and links an AArch64
    // shared object, whatever this host is.
    {
        const std::string before = translator_fingerprint();
        set_code_target(portable_android_target());
        const std::string fp = translator_fingerprint();
        expect(fp != before && fp.find("aarch64-unknown-linux-android generic +v8.2a,+rcpc") != std::string::npos &&
                   fp.find("lifter ") == 0 && fp.find("lifter unknown") == std::string::npos,
               "for-phone: the fingerprint names the lifter sources and the shared phone target");
        Translator tr;
        std::string err;
        const DecodedFunction sum = decode_function(kSumBytes.data(), kBase, kBase + kSumBytes.size());
        std::vector<char> obj;
        expect(tr.init_error().empty() && tr.triple() == "aarch64-unknown-linux-android" &&
                   tr.add_function(sum, "t_sum", &err) && tr.emit_object(2, obj, nullptr, &err) && !obj.empty(),
               "for-phone: a function translates for the phone target");
        const std::string o = std::string(dir) + "/phone.o";
        const std::string so = std::string(dir) + "/phone.so";
        std::ofstream(o, std::ios::binary).write(obj.data(), static_cast<std::streamsize>(obj.size()));
        std::string log;
        const bool linked = link_shared_object({o}, so, &log);
        std::ifstream in(so, std::ios::binary);
        unsigned char hdr[20] = {};
        in.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
        expect(linked && hdr[0] == 0x7F && hdr[1] == 'E' && hdr[4] == 2 /* ELFCLASS64 */ &&
                   (hdr[18] | (hdr[19] << 8)) == 183 /* EM_AARCH64 */,
               "for-phone: LLD links it into an AArch64 shared object");
        if (!linked) std::printf("  lld: %s\n", log.c_str());
    }

    if (g_failures == 0) {
        std::printf("recomp_llvm tests: PASS\n");
        return 0;
    }
    std::printf("recomp_llvm tests: FAIL (%d)\n", g_failures);
    return 1;
}
