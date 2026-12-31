// Host self-tests for the Phase 5 recompiler core (R0, `docs/RECOMP_PLAN.md`): the x86-64
// decoder subset, the reference interpreter's flag rules, function decoding, the PE reader
// and the R0 (d) test vectors. Synthetic code only: every byte sequence below is written for
// this test (no retail code; that runs only in the local `tools/r0_pc_reference.cpp`).
//
// Build/run: powershell -NoProfile -ExecutionPolicy Bypass -File engine/build_host.ps1

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "wse/asset/texture_cache.h"
#include "wse/platform/mod_controls_detector.h"
#include "wse/platform/touch_icons.h"
#include "wse/recomp/combat_haptics.h"
#include "wse/recomp/crt_native.h"
#include "wse/recomp/d3d9_capture.h"
#include "wse/recomp/d3d9_shader.h"
#include "wse/recomp/fx_effect.h"
#include "wse/recomp/game_native_perlin.h"
#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>  // game_native perlin: runs the exe's x86 bytes
#endif
#include "wse/recomp/game_native_quad.h"
#include "wse/recomp/host_stack.h"
#include "wse/recomp/input_hub.h"
#include "wse/recomp/pdb_reader.h"
#include "wse/recomp/pe_image.h"
#include "wse/recomp/r0_inputs.h"
#include "wse/recomp/r2_rig.h"
#include "wse/recomp/runtime.h"
#include "wse/recomp/script_telemetry.h"
#include "wse/recomp/script_fast_path.h"
#include "wse/recomp/scripted_input.h"
#include "wse/recomp/session_replay.h"
#include "wse/recomp/shim_advapi.h"
#include "wse/recomp/shim_crt.h"
#include "wse/recomp/shim_d3d9.h"
#include "wse/recomp/shim_d3dx.h"
#include "wse/recomp/shim_files.h"
#include "wse/recomp/shim_fmod_steam.h"
#include "wse/recomp/shim_memory.h"
#include "wse/recomp/shim_modules.h"
#include "wse/recomp/shim_net.h"
#include "wse/recomp/shim_strings.h"
#include "wse/recomp/shim_system.h"
#include "wse/recomp/shim_time.h"
#include "wse/recomp/batch_budget.h"
#include "wse/recomp/pgo_profile.h"
#include "wse/recomp/wait_stats.h"
#include "wse/recomp/shim_user32.h"
#include "wse/recomp/teb.h"
#include "wse/recomp/threadpool.h"
#include "wse/recomp/threads.h"
#include "wse/recomp/unwind.h"
#include "wse/recomp/x86_decode.h"
#include "wse/recomp/x86_interp.h"
#include "wse/recomp/x86_synth.h"

#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>  // game_native quad: maps the exe to run its original bytes
#endif

int wse_run_game_native_tests();  // game_native_test.cpp
int wse_run_game_native_opt_tests();  // game_native_opt_test.cpp
int wse_run_script_fast_tests();   // script_fast_test.cpp
int wse_run_script_block_tests();  // script_block_test.cpp
int wse_run_script_exe_tests();    // script_exe_test.cpp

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

// int sum_bytes(const uint8_t* p /*rcx*/, int n /*edx*/)
const std::vector<std::uint8_t> kSumBytes = {
    0x31, 0xc0,              // 00 xor eax, eax
    0x85, 0xd2,              // 02 test edx, edx
    0x7e, 0x0e,              // 04 jle 0x14
    0x44, 0x0f, 0xb6, 0x01,  // 06 movzx r8d, byte [rcx]
    0x44, 0x01, 0xc0,        // 0a add eax, r8d
    0x48, 0xff, 0xc1,        // 0d inc rcx
    0xff, 0xca,              // 10 dec edx
    0x75, 0xf2,              // 12 jne 0x06
    0xc3,                    // 14 ret
};

// int smax(int a /*ecx*/, int b /*edx*/)
const std::vector<std::uint8_t> kSmax = {
    0x89, 0xc8,  // 00 mov eax, ecx
    0x39, 0xd1,  // 02 cmp ecx, edx
    0x7d, 0x02,  // 04 jge 0x08
    0x89, 0xd0,  // 06 mov eax, edx
    0xc3,        // 08 ret
};

// Saves rbx in the home area, pushes/pops it, and returns [rsp+0x10] (the saved copy).
const std::vector<std::uint8_t> kHomeArea = {
    0x48, 0x89, 0x5c, 0x24, 0x08,  // 00 mov [rsp+8], rbx
    0x53,                          // 05 push rbx
    0x48, 0x8b, 0x44, 0x24, 0x10,  // 06 mov rax, [rsp+0x10]
    0x5b,                          // 0b pop rbx
    0xc3,                          // 0c ret
};

std::uint64_t run_fn(const std::vector<std::uint8_t>& code, std::uint64_t rcx, std::uint64_t rdx,
                     std::uint64_t rbx = 0, bool* ok = nullptr) {
    const DecodedFunction fn = decode_function(code.data(), kBase, kBase + code.size());
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    s.rip = kBase;
    s.gpr[static_cast<int>(Reg::rcx)] = rcx;
    s.gpr[static_cast<int>(Reg::rdx)] = rdx;
    s.gpr[static_cast<int>(Reg::rbx)] = rbx;
    Interpreter interp;
    std::string err;
    const bool ran = fn.error.empty() &&
                     interp.run(s, GuestStack::kReturnSentinel,
                                [&](std::uint64_t va) { return fn.at(va); }, 100000, &err);
    if (ok != nullptr) {
        *ok = ran;
    }
    return s.gpr[0];
}

void test_decoder_operands() {
    Insn i{};
    const std::uint8_t mov_home[] = {0x48, 0x89, 0x5c, 0x24, 0x08};
    expect(decode_insn(mov_home, sizeof(mov_home), kBase, i) && i.op == Op::Mov &&
               i.length == 5 && i.dst.kind == Operand::Kind::Mem && i.dst.base == Reg::rsp &&
               i.dst.index == Reg::none && i.dst.disp == 8 && i.dst.size == 8 &&
               i.src.kind == Operand::Kind::Reg && i.src.reg == Reg::rbx,
           "decode mov [rsp+8], rbx (SIB, disp8)");
    const std::uint8_t movsxd[] = {0x49, 0x63, 0xd8};  // movsxd rbx, r8d
    expect(decode_insn(movsxd, sizeof(movsxd), kBase, i) && i.op == Op::Movsx &&
               i.dst.reg == Reg::rbx && i.dst.size == 8 && i.src.reg == Reg::r8 && i.src.size == 4,
           "decode movsxd rbx, r8d");
    const std::uint8_t cmp8[] = {0x41, 0x38, 0x0c, 0x02};  // cmp [r10+rax], cl
    expect(decode_insn(cmp8, sizeof(cmp8), kBase, i) && i.op == Op::Cmp && i.dst.size == 1 &&
               i.dst.base == Reg::r10 && i.dst.index == Reg::rax && i.dst.scale == 1 &&
               i.src.reg == Reg::rcx,
           "decode cmp byte [r10+rax], cl");
    const std::uint8_t or_imm[] = {0x83, 0xc8, 0xff};  // or eax, -1
    expect(decode_insn(or_imm, sizeof(or_imm), kBase, i) && i.op == Op::Or &&
               i.src.kind == Operand::Kind::Imm && i.src.imm == -1 && i.dst.size == 4,
           "decode or eax, imm8 sign-extended");
    const std::uint8_t jl[] = {0x7c, 0xeb};
    expect(decode_insn(jl, sizeof(jl), kBase + 0x13, i) && i.op == Op::Jcc &&
               i.cond == Cond::L && i.target == kBase + 0x13 + 2 - 0x15,
           "decode jl rel8 backwards");
    const std::uint8_t jne32[] = {0x0f, 0x85, 0x10, 0x00, 0x00, 0x00};
    expect(decode_insn(jne32, sizeof(jne32), kBase, i) && i.op == Op::Jcc &&
               i.cond == Cond::NE && i.target == kBase + 6 + 0x10 && i.length == 6,
           "decode jne rel32");
    const std::uint8_t nop[] = {0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00};
    expect(decode_insn(nop, sizeof(nop), kBase, i) && i.op == Op::Nop && i.length == 8,
           "decode 8-byte nop");
    const std::uint8_t rip_lea[] = {0x48, 0x8d, 0x05, 0x10, 0x00, 0x00, 0x00};
    expect(decode_insn(rip_lea, sizeof(rip_lea), kBase, i) && i.op == Op::Lea &&
               i.src.base == Reg::rip &&
               Interpreter::address(CpuState{}, i, i.src) == kBase + 7 + 0x10,
           "decode lea rax, [rip+disp32] and resolve it");
    const std::uint8_t movabs[] = {0x48, 0xb8, 1, 2, 3, 4, 5, 6, 7, 8};
    expect(decode_insn(movabs, sizeof(movabs), kBase, i) && i.op == Op::Mov &&
               static_cast<std::uint64_t>(i.src.imm) == 0x0807060504030201ULL && i.length == 10,
           "decode movabs rax, imm64");

    std::string err;
    const std::uint8_t call[] = {0xe8, 0, 0, 0, 0};
    expect(!decode_insn(call, sizeof(call), kBase, i, &err) &&
               err.find("unsupported opcode") != std::string::npos &&
               err.find("e8") != std::string::npos,
           "decode rejects call with the opcode bytes in the message");
    const std::uint8_t lock[] = {0xf0, 0x0f, 0xb1, 0x0a};
    expect(!decode_insn(lock, sizeof(lock), kBase, i, &err), "decode rejects lock prefix");
    const std::uint8_t ah[] = {0x88, 0xe0};  // mov al, ah
    expect(!decode_insn(ah, sizeof(ah), kBase, i, &err), "decode rejects AH byte register");
    const std::uint8_t truncated[] = {0x48, 0x8b};
    expect(!decode_insn(truncated, sizeof(truncated), kBase, i, &err),
           "decode rejects a truncated instruction");
}

void test_interpreter_flags() {
    CpuState s;
    Insn i{};
    // add eax, ecx with signed overflow: 0x7fffffff + 1.
    const std::uint8_t add[] = {0x01, 0xc8};
    (void)decode_insn(add, sizeof(add), kBase, i);
    s.gpr[0] = 0xFFFFFFFF7FFFFFFFULL;
    s.gpr[1] = 1;
    Interpreter::execute(s, i);
    expect(s.gpr[0] == 0x80000000ULL && s.of && s.sf && !s.cf && !s.zf,
           "add: 32-bit result zero-extends, OF/SF set, CF clear");
    // sub eax, ecx with borrow: 0 - 1.
    const std::uint8_t sub[] = {0x29, 0xc8};
    (void)decode_insn(sub, sizeof(sub), kBase, i);
    s.gpr[0] = 0;
    s.gpr[1] = 1;
    Interpreter::execute(s, i);
    expect(s.gpr[0] == 0xFFFFFFFFULL && s.cf && s.sf && !s.of && !s.zf && s.pf,
           "sub: borrow sets CF, result 0xffffffff, PF of 0xff");
    // inc keeps CF and flags OF at INT_MAX.
    s.cf = true;
    const std::uint8_t inc[] = {0xff, 0xc0};
    (void)decode_insn(inc, sizeof(inc), kBase, i);
    s.gpr[0] = 0x7FFFFFFF;
    Interpreter::execute(s, i);
    expect(s.cf && s.of && s.gpr[0] == 0x80000000ULL, "inc: CF unchanged, OF at INT_MAX");
    // 8-bit write merges into the low byte only.
    const std::uint8_t mov8[] = {0x88, 0xc8};  // mov al, cl
    (void)decode_insn(mov8, sizeof(mov8), kBase, i);
    s.gpr[0] = 0x1122334455667788ULL;
    s.gpr[1] = 0xAB;
    Interpreter::execute(s, i);
    expect(s.gpr[0] == 0x11223344556677ABULL, "mov al, cl merges the low byte");
    // Signed conditions after cmp.
    const std::uint8_t cmp[] = {0x39, 0xd1};  // cmp ecx, edx
    (void)decode_insn(cmp, sizeof(cmp), kBase, i);
    s.gpr[1] = static_cast<std::uint32_t>(-5);
    s.gpr[2] = 3;
    Interpreter::execute(s, i);
    expect(eval_cond(s, Cond::L) && !eval_cond(s, Cond::GE) && eval_cond(s, Cond::LE) &&
               !eval_cond(s, Cond::B) && eval_cond(s, Cond::A),
           "cmp -5, 3: signed less, unsigned above");
}

void test_function_decode_and_run() {
    const DecodedFunction fn = decode_function(kSumBytes.data(), kBase, kBase + kSumBytes.size());
    expect(fn.error.empty() && fn.insns.size() == 9 && fn.block_starts.size() == 3 &&
               fn.block_starts[0] == kBase && fn.block_starts[1] == kBase + 6 &&
               fn.block_starts[2] == kBase + 0x14,
           "decode_function finds the three blocks of a counted loop");
    const std::uint8_t data[] = {1, 2, 3, 250, 7};
    bool ok = false;
    const std::uint64_t sum =
        run_fn(kSumBytes, reinterpret_cast<std::uintptr_t>(data), sizeof(data), 0, &ok);
    expect(ok && sum == 263, "interpreter runs sum_bytes over host memory");
    expect(run_fn(kSumBytes, 0, 0, 0, &ok) == 0 && ok, "sum_bytes with n = 0 skips the loop");

    expect(run_fn(kSmax, static_cast<std::uint32_t>(-7), 4) == 4 &&
               run_fn(kSmax, 9, static_cast<std::uint32_t>(-2)) == 9,
           "smax picks the signed maximum");
    expect(run_fn(kHomeArea, 0, 0, 0x1234567890ULL, &ok) == 0x1234567890ULL && ok,
           "home area store, push/pop and ret through the guest stack");

    // The R0 (c) synthetic function agrees with a plain C++ model of its blocks.
    const std::size_t blocks = 64;
    const std::vector<std::uint8_t> synth = make_synthetic_function(blocks);
    const DecodedFunction sfn = decode_function(synth.data(), kBase, kBase + synth.size());
    std::vector<std::uint8_t> buf(256);
    for (std::size_t k = 0; k < buf.size(); ++k) {
        buf[k] = static_cast<std::uint8_t>(k * 37U + 11U);
    }
    std::uint64_t rax = 0;
    std::uint64_t rdx = 0x1234;
    for (std::size_t b = 0; b < blocks; ++b) {
        std::uint64_t v = 0;
        std::memcpy(&v, buf.data() + ((b * 8U) & 0x78U), 8);
        rax += v;
        rdx ^= rax;
        rdx += 1;
        if (!(static_cast<std::int64_t>(rax) < static_cast<std::int64_t>(rdx))) {
            rax += 1;
        }
        rax -= rdx;
    }
    expect(sfn.error.empty() && sfn.insns.size() == 1 + blocks * 7 + 1 &&
               run_fn(synth, reinterpret_cast<std::uintptr_t>(buf.data()), 0x1234, 0, &ok) == rax && ok,
           "synthetic R0 (c) function decodes and matches its C++ model");

    std::vector<std::uint8_t> tail = {0xe9, 0x00, 0x10, 0x00, 0x00};  // jmp outside
    const DecodedFunction bad = decode_function(tail.data(), kBase, kBase + tail.size());
    expect(!bad.error.empty(), "decode_function reports a tail call out of range");
}

void put16(std::vector<std::uint8_t>& f, std::size_t off, std::uint16_t v) {
    std::memcpy(f.data() + off, &v, 2);
}
void put32(std::vector<std::uint8_t>& f, std::size_t off, std::uint32_t v) {
    std::memcpy(f.data() + off, &v, 4);
}
void put64(std::vector<std::uint8_t>& f, std::size_t off, std::uint64_t v) {
    std::memcpy(f.data() + off, &v, 8);
}

std::vector<std::uint8_t> make_base_synthetic_pe() {
    std::vector<std::uint8_t> f(0x600, 0);
    put16(f, 0, 0x5A4D);
    put32(f, 0x3C, 0x40);
    put32(f, 0x40, 0x00004550);
    put16(f, 0x44, 0x8664);
    put16(f, 0x46, 2);
    put16(f, 0x54, 0xF0);
    const std::size_t opt = 0x58;
    put16(f, opt, 0x20B);
    put32(f, opt + 16, 0x1000);
    put64(f, opt + 24, 0x140000000ULL);
    put32(f, opt + 32, 0x1000);
    put32(f, opt + 36, 0x200);
    put32(f, opt + 56, 0x3000);
    put32(f, opt + 60, 0x200);
    put32(f, opt + 108, 16);
    put32(f, opt + 112 + 3 * 8, 0x2000);
    put32(f, opt + 112 + 3 * 8 + 4, 12);
    const std::size_t sec = opt + 0xF0;
    std::memcpy(f.data() + sec, ".text", 5);
    put32(f, sec + 8, static_cast<std::uint32_t>(kSmax.size()));
    put32(f, sec + 12, 0x1000);
    put32(f, sec + 16, 0x200);
    put32(f, sec + 20, 0x200);
    put32(f, sec + 36, 0x60000020);
    std::memcpy(f.data() + sec + 40, ".pdata", 6);
    put32(f, sec + 40 + 8, 12);
    put32(f, sec + 40 + 12, 0x2000);
    put32(f, sec + 40 + 16, 0x200);
    put32(f, sec + 40 + 20, 0x400);
    std::memcpy(f.data() + 0x200, kSmax.data(), kSmax.size());
    put32(f, 0x400, 0x1000);
    put32(f, 0x404, static_cast<std::uint32_t>(0x1000 + kSmax.size()));
    put32(f, 0x408, 0);
    return f;
}

void test_pe_reader() {
    const std::vector<std::uint8_t> f = make_base_synthetic_pe();

    PeImage img;
    std::string err;
    const bool parsed = parse_pe(f.data(), f.size(), img, &err);
    expect(parsed && img.image_base == 0x140000000ULL && img.size_of_image == 0x3000 &&
               img.sections.size() == 2 && img.sections[0].name == ".text" &&
               img.functions.size() == 1 && img.functions[0].begin == 0x1000,
           "parse_pe reads base, sections and .pdata of a synthetic PE32+");
    std::vector<std::uint8_t> mapped(img.size_of_image);
    expect(parsed && map_pe_sections(f.data(), f.size(), img, mapped.data()) &&
               std::memcmp(mapped.data() + 0x1000, kSmax.data(), kSmax.size()) == 0 &&
               mapped[0x1000 + kSmax.size()] == 0,
           "map_pe_sections copies .text to its RVA and zero-fills the tail");
    if (parsed) {
        const PeFunctionRange& r = img.functions[0];
        const DecodedFunction fn = decode_function(mapped.data() + r.begin,
                                                   img.image_base + r.begin, img.image_base + r.end);
        expect(fn.error.empty() && fn.insns.size() == 5, "decode the .pdata function");
    }

    std::vector<std::uint8_t> trunc(f.begin(), f.begin() + 0x100);
    expect(!parse_pe(trunc.data(), trunc.size(), img, &err), "parse_pe rejects a truncated file");
    std::vector<std::uint8_t> i386 = f;
    put16(i386, 0x44, 0x14c);
    expect(!parse_pe(i386.data(), i386.size(), img, &err) &&
               err.find("x86-64") != std::string::npos,
           "parse_pe rejects a non-x86-64 image");
}

void test_r0_vectors() {
    const std::vector<R0IndexOfCase> a = make_r0_index_of_cases();
    const std::vector<R0IndexOfCase> b = make_r0_index_of_cases();
    bool same = a.size() == kR0CaseCount && b.size() == kR0CaseCount;
    for (std::size_t i = 0; same && i < a.size(); ++i) {
        same = a[i].haystack == b[i].haystack && a[i].needle == b[i].needle &&
               a[i].start == b[i].start;
    }
    bool in_range = true;
    for (const R0IndexOfCase& c : a) {
        in_range = in_range && c.start >= 0 &&
                   static_cast<std::size_t>(c.start) <= c.haystack.size();
    }
    expect(same && in_range, "R0 indexOf cases are deterministic and keep start in [0, len]");
    expect(r0_index_of_model(a[0]) == 0 && r0_index_of_model(a[1]) == 1 &&
               r0_index_of_model(a[2]) == -1 && r0_index_of_model(a[3]) == -1 &&
               r0_index_of_model(a[4]) == 4 && r0_index_of_model(a[6]) == -1 &&
               r0_index_of_model(a[7]) == 2,
           "R0 indexOf model edge cases");
    RglStringFake s("hello");
    std::int32_t len = 0;
    char* buf = nullptr;
    std::memcpy(&len, s.bytes + kRglStringLengthOffset, 4);
    std::memcpy(&buf, s.bytes + kRglStringBufferOffset, sizeof(buf));
    expect(len == 5 && buf != nullptr && std::strcmp(buf, "hello") == 0,
           "RglStringFake lays out m_buffer and m_strLength");
    expect(fnv1a_results({}) == 0xcbf29ce484222325ULL && fnv1a_results({0}) != fnv1a_results({1}),
           "fnv1a_results");
}

bool is_reg_eq(const Operand& o, std::uint8_t size, Reg reg) noexcept {
    return o.kind == Operand::Kind::Reg && o.size == size && o.reg == reg;
}

bool is_mem_eq(const Operand& o, std::uint8_t size, Reg base, Reg index, std::uint8_t scale,
               std::int32_t disp) noexcept {
    return o.kind == Operand::Kind::Mem && o.size == size && o.base == base &&
           o.index == index && o.scale == scale && o.disp == disp;
}

bool is_imm_eq(const Operand& o, std::uint8_t size, std::int64_t imm) noexcept {
    return o.kind == Operand::Kind::Imm && o.size == size && o.imm == imm;
}

bool decode_vec(const std::vector<std::uint8_t>& bytes, Insn& out, std::uint64_t va = kBase,
                std::string* err = nullptr) {
    return decode_insn(bytes.data(), bytes.size(), va, out, err);
}

void test_decode_alu_forms() {
    struct AluSpec {
        std::uint8_t base;
        Op op;
    };
    static constexpr std::array<AluSpec, 6> kAlus = {{
        {0x00, Op::Add},
        {0x08, Op::Or},
        {0x20, Op::And},
        {0x28, Op::Sub},
        {0x30, Op::Xor},
        {0x38, Op::Cmp},
    }};

    Insn insn{};
    for (const AluSpec& s : kAlus) {
        const std::uint8_t b0 = s.base;
        const std::uint8_t b1 = static_cast<std::uint8_t>(s.base + 1U);
        const std::uint8_t b2 = static_cast<std::uint8_t>(s.base + 2U);
        const std::uint8_t b3 = static_cast<std::uint8_t>(s.base + 3U);
        const std::uint8_t b4 = static_cast<std::uint8_t>(s.base + 4U);
        const std::uint8_t b5 = static_cast<std::uint8_t>(s.base + 5U);

        // Form 0: r/m8, r8 (ModRM 0xCA: reg=rcx, rm=rdx; 0x0B: reg=rcx, rm=[rbx]).
        expect(decode_vec({b0, 0xCA}, insn) && insn.op == s.op && insn.length == 2 &&
                   is_reg_eq(insn.dst, 1, Reg::rdx) && is_reg_eq(insn.src, 1, Reg::rcx),
               "ALU form 0 (r/m8, r8) without REX");
        expect(decode_vec({0x48, b0, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::rdx) && is_reg_eq(insn.src, 1, Reg::rcx),
               "ALU form 0 keeps 8-bit size with REX.W");
        expect(decode_vec({0x45, b0, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::r10) && is_reg_eq(insn.src, 1, Reg::r9),
               "ALU form 0 with REX.R/REX.B reaches r8..r15");
        expect(decode_vec({0x45, b0, 0x0B}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_mem_eq(insn.dst, 1, Reg::r11, Reg::none, 1, 0) &&
                   is_reg_eq(insn.src, 1, Reg::r9),
               "ALU form 0 memory destination with REX.R/REX.B");

        // Form 1: r/m, r.
        expect(decode_vec({b1, 0xCA}, insn) && insn.op == s.op && insn.length == 2 &&
                   is_reg_eq(insn.dst, 4, Reg::rdx) && is_reg_eq(insn.src, 4, Reg::rcx),
               "ALU form 1 (r/m32, r32) without REX.W");
        expect(decode_vec({0x48, b1, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 8, Reg::rdx) && is_reg_eq(insn.src, 8, Reg::rcx),
               "ALU form 1 (r/m64, r64) with REX.W");
        expect(decode_vec({0x45, b1, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 4, Reg::r10) && is_reg_eq(insn.src, 4, Reg::r9),
               "ALU form 1 32-bit with REX.R/REX.B");
        expect(decode_vec({0x4D, b1, 0x0B}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_mem_eq(insn.dst, 8, Reg::r11, Reg::none, 1, 0) &&
                   is_reg_eq(insn.src, 8, Reg::r9),
               "ALU form 1 64-bit memory destination with REX.W/R/B");

        // Form 2: r8, r/m8.
        expect(decode_vec({b2, 0xCA}, insn) && insn.op == s.op && insn.length == 2 &&
                   is_reg_eq(insn.dst, 1, Reg::rcx) && is_reg_eq(insn.src, 1, Reg::rdx),
               "ALU form 2 (r8, r/m8) without REX");
        expect(decode_vec({0x48, b2, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::rcx) && is_reg_eq(insn.src, 1, Reg::rdx),
               "ALU form 2 keeps 8-bit size with REX.W");
        expect(decode_vec({0x45, b2, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::r9) && is_reg_eq(insn.src, 1, Reg::r10),
               "ALU form 2 with REX.R/REX.B reaches r8..r15");
        expect(decode_vec({0x45, b2, 0x0B}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::r9) &&
                   is_mem_eq(insn.src, 1, Reg::r11, Reg::none, 1, 0),
               "ALU form 2 memory source with REX.R/REX.B");

        // Form 3: r, r/m.
        expect(decode_vec({b3, 0xCA}, insn) && insn.op == s.op && insn.length == 2 &&
                   is_reg_eq(insn.dst, 4, Reg::rcx) && is_reg_eq(insn.src, 4, Reg::rdx),
               "ALU form 3 (r32, r/m32) without REX.W");
        expect(decode_vec({0x48, b3, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 8, Reg::rcx) && is_reg_eq(insn.src, 8, Reg::rdx),
               "ALU form 3 (r64, r/m64) with REX.W");
        expect(decode_vec({0x45, b3, 0xCA}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 4, Reg::r9) && is_reg_eq(insn.src, 4, Reg::r10),
               "ALU form 3 32-bit with REX.R/REX.B");
        expect(decode_vec({0x4D, b3, 0x0B}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 8, Reg::r9) &&
                   is_mem_eq(insn.src, 8, Reg::r11, Reg::none, 1, 0),
               "ALU form 3 64-bit memory source with REX.W/R/B");

        // Form 4: AL, imm8.
        expect(decode_vec({b4, 0x80}, insn) && insn.op == s.op && insn.length == 2 &&
                   is_reg_eq(insn.dst, 1, Reg::rax) && is_imm_eq(insn.src, 1, -128),
               "ALU form 4 (AL, imm8)");
        expect(decode_vec({0x48, b4, 0x7F}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::rax) && is_imm_eq(insn.src, 1, 127),
               "ALU form 4 keeps AL/imm8 with REX.W");
        expect(decode_vec({0x41, b4, 0xFE}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::rax) && is_imm_eq(insn.src, 1, -2),
               "ALU form 4 ignores REX.B on fixed AL");

        // Form 5: eAX/rAX, imm32.
        const std::int32_t imm32_neg = static_cast<std::int32_t>(0x82345678U);
        expect(decode_vec({b5, 0x78, 0x56, 0x34, 0x82}, insn) && insn.op == s.op &&
                   insn.length == 5 && is_reg_eq(insn.dst, 4, Reg::rax) &&
                   is_imm_eq(insn.src, 4, imm32_neg),
               "ALU form 5 (EAX, imm32) without REX.W");
        expect(decode_vec({0x48, b5, 0x78, 0x56, 0x34, 0x82}, insn) && insn.op == s.op &&
                   insn.length == 6 && is_reg_eq(insn.dst, 8, Reg::rax) &&
                   is_imm_eq(insn.src, 8, static_cast<std::int64_t>(imm32_neg)),
               "ALU form 5 (RAX, sign-extended imm32) with REX.W");
        expect(decode_vec({0x41, b5, 0x01, 0x00, 0x00, 0x00}, insn) && insn.op == s.op &&
                   insn.length == 6 && is_reg_eq(insn.dst, 4, Reg::rax) &&
                   is_imm_eq(insn.src, 4, 1),
               "ALU form 5 ignores REX.B on fixed EAX");
    }

    // adc (10..15) and sbb (18..1D), plus invalid gaps 16/17/1E/1F, must be rejected.
    static constexpr std::uint8_t kAdcSbb[] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D,
    };
    for (const std::uint8_t op : kAdcSbb) {
        std::string err;
        expect(!decode_vec({op, 0xC0, 0, 0, 0, 0}, insn, kBase, &err) &&
                   err.find("adc/sbb") != std::string::npos,
               "adc/sbb rejected without REX");
        err.clear();
        expect(!decode_vec({0x48, op, 0xC0, 0, 0, 0, 0}, insn, kBase, &err) &&
                   err.find("adc/sbb") != std::string::npos,
               "adc/sbb rejected with REX.W");
    }
    static constexpr std::uint8_t kBadGaps[] = {0x16, 0x17, 0x1E, 0x1F};
    for (const std::uint8_t op : kBadGaps) {
        expect(!decode_vec({op, 0xC0, 0, 0, 0, 0}, insn), "unsupported 16/17/1E/1F rejected");
    }
}

void test_decode_group1() {
    struct Grp1Spec {
        std::uint8_t ext;
        Op op;
    };
    static constexpr std::array<Grp1Spec, 6> kGrp1 = {{
        {0, Op::Add},
        {1, Op::Or},
        {4, Op::And},
        {5, Op::Sub},
        {6, Op::Xor},
        {7, Op::Cmp},
    }};

    Insn insn{};
    const std::int32_t imm32_neg = static_cast<std::int32_t>(0x84332211U);
    for (const Grp1Spec& s : kGrp1) {
        const std::uint8_t modrm_reg = static_cast<std::uint8_t>(0xC3U | (s.ext << 3U));
        const std::uint8_t modrm_mem = static_cast<std::uint8_t>(0x01U | (s.ext << 3U));

        // 80 /n: 8-bit imm8.
        expect(decode_vec({0x80, modrm_reg, 0xFE}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 1, Reg::rbx) && is_imm_eq(insn.src, 1, -2),
               "Group 1 80 /n reg, imm8");
        expect(decode_vec({0x49, 0x80, modrm_reg, 0x7F}, insn) && insn.op == s.op &&
                   insn.length == 4 && is_reg_eq(insn.dst, 1, Reg::r11) &&
                   is_imm_eq(insn.src, 1, 127),
               "Group 1 80 /n REX.W|B r11b, imm8");
        expect(decode_vec({0x80, modrm_mem, 0x80}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_mem_eq(insn.dst, 1, Reg::rcx, Reg::none, 1, 0) &&
                   is_imm_eq(insn.src, 1, -128),
               "Group 1 80 /n mem8, imm8");

        // 81 /n: 32/64-bit imm32.
        expect(decode_vec({0x81, modrm_reg, 0x11, 0x22, 0x33, 0x84}, insn) && insn.op == s.op &&
                   insn.length == 6 && is_reg_eq(insn.dst, 4, Reg::rbx) &&
                   is_imm_eq(insn.src, 4, imm32_neg),
               "Group 1 81 /n r32, imm32");
        expect(decode_vec({0x48, 0x81, modrm_reg, 0x11, 0x22, 0x33, 0x84}, insn) &&
                   insn.op == s.op && insn.length == 7 && is_reg_eq(insn.dst, 8, Reg::rbx) &&
                   is_imm_eq(insn.src, 8, static_cast<std::int64_t>(imm32_neg)),
               "Group 1 81 /n r64, sign-extended imm32");
        expect(decode_vec({0x4D, 0x81, modrm_mem, 0x04, 0x03, 0x02, 0x01}, insn) &&
                   insn.op == s.op && insn.length == 7 &&
                   is_mem_eq(insn.dst, 8, Reg::r9, Reg::none, 1, 0) &&
                   is_imm_eq(insn.src, 8, 0x01020304),
               "Group 1 81 /n ignores REX.R for /ext and decodes [r9]");

        // 83 /n: 32/64-bit sign-extended imm8.
        expect(decode_vec({0x83, modrm_reg, 0x80}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 4, Reg::rbx) && is_imm_eq(insn.src, 4, -128),
               "Group 1 83 /n r32, negative imm8 sign-extended");
        expect(decode_vec({0x83, modrm_reg, 0x7F}, insn) && insn.op == s.op && insn.length == 3 &&
                   is_reg_eq(insn.dst, 4, Reg::rbx) && is_imm_eq(insn.src, 4, 127),
               "Group 1 83 /n r32, positive imm8");
        expect(decode_vec({0x48, 0x83, modrm_reg, 0xFC}, insn) && insn.op == s.op &&
                   insn.length == 4 && is_reg_eq(insn.dst, 8, Reg::rbx) &&
                   is_imm_eq(insn.src, 8, -4),
               "Group 1 83 /n r64, negative imm8 sign-extended");
        expect(decode_vec({0x49, 0x83, modrm_mem, 0xF8}, insn) && insn.op == s.op &&
                   insn.length == 4 && is_mem_eq(insn.dst, 8, Reg::r9, Reg::none, 1, 0) &&
                   is_imm_eq(insn.src, 8, -8),
               "Group 1 83 /n qword [r9], -8");
    }

    // /2 (adc) and /3 (sbb) rejected across 80, 81, 83; opcode 82 invalid in 64-bit mode.
    static constexpr std::uint8_t kGrp1Ops[] = {0x80, 0x81, 0x83};
    static constexpr std::uint8_t kBadExts[] = {2, 3};
    for (const std::uint8_t op : kGrp1Ops) {
        for (const std::uint8_t ext : kBadExts) {
            const std::uint8_t modrm = static_cast<std::uint8_t>(0xC0U | (ext << 3U));
            expect(!decode_vec({op, modrm, 0, 0, 0, 0}, insn),
                   "Group 1 /2 and /3 rejected without REX");
            expect(!decode_vec({0x48, op, modrm, 0, 0, 0, 0}, insn),
                   "Group 1 /2 and /3 rejected with REX.W");
        }
    }
    expect(!decode_vec({0x82, 0xC0, 0}, insn), "opcode 0x82 rejected in 64-bit mode");
}

void test_decode_modrm_sib() {
    Insn insn{};

    // [rsp] and [r12] require a SIB byte (rm=4).
    expect(decode_vec({0x48, 0x8B, 0x04, 0x24}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::rsp, Reg::none, 1, 0),
           "ModRM/SIB [rsp]");
    expect(decode_vec({0x49, 0x8B, 0x04, 0x24}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::r12, Reg::none, 1, 0),
           "ModRM/SIB [r12] with REX.B");
    expect(!decode_vec({0x48, 0x8B, 0x04}, insn), "ModRM rm=4 without SIB byte is rejected");

    // mod=00 rm=101 is RIP-relative, even when REX.B=1; mod=01/10 rm=101 selects rbp/r13.
    expect(decode_vec({0x48, 0x8B, 0x05, 0x78, 0x56, 0x34, 0x12}, insn) && insn.length == 7 &&
               is_mem_eq(insn.src, 8, Reg::rip, Reg::none, 1, 0x12345678) &&
               Interpreter::address(CpuState{}, insn, insn.src) == kBase + 7 + 0x12345678ULL,
           "mod=00 rm=101 is RIP-relative (+disp32)");
    expect(decode_vec({0x48, 0x8B, 0x05, 0xF0, 0xFF, 0xFF, 0xFF}, insn) && insn.length == 7 &&
               is_mem_eq(insn.src, 8, Reg::rip, Reg::none, 1, -16) &&
               Interpreter::address(CpuState{}, insn, insn.src) == kBase + 7 - 16,
           "mod=00 rm=101 negative disp32");
    expect(decode_vec({0x49, 0x8B, 0x05, 0x20, 0x00, 0x00, 0x00}, insn) && insn.length == 7 &&
               is_mem_eq(insn.src, 8, Reg::rip, Reg::none, 1, 0x20),
           "mod=00 rm=101 ignores REX.B (still RIP-relative, not r13)");
    expect(decode_vec({0x48, 0x8B, 0x45, 0xF8}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::rbp, Reg::none, 1, -8),
           "mod=01 rm=101 selects rbp + disp8");
    expect(decode_vec({0x49, 0x8B, 0x45, 0xF8}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::r13, Reg::none, 1, -8),
           "mod=01 rm=101 with REX.B selects r13 + disp8");
    expect(decode_vec({0x49, 0x8B, 0x85, 0x00, 0x02, 0x00, 0x00}, insn) && insn.length == 7 &&
               is_mem_eq(insn.src, 8, Reg::r13, Reg::none, 1, 0x200),
           "mod=10 rm=101 with REX.B selects r13 + disp32");

    // SIB base=101 with mod=00 means disp32 and no base (also with REX.B=1).
    expect(decode_vec({0x48, 0x8B, 0x04, 0x25, 0x78, 0x56, 0x34, 0x12}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::none, Reg::none, 1, 0x12345678) &&
               Interpreter::address(CpuState{}, insn, insn.src) == 0x12345678ULL,
           "SIB base=101 mod=00 means disp32 with no base");
    expect(decode_vec({0x49, 0x8B, 0x04, 0x25, 0x78, 0x56, 0x34, 0x12}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::none, Reg::none, 1, 0x12345678),
           "SIB base=101 mod=00 with REX.B still means disp32 with no base");
    expect(decode_vec({0x49, 0x8B, 0x04, 0x8D, 0xF0, 0xFF, 0xFF, 0xFF}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::none, Reg::rcx, 4, -16),
           "SIB base=101 mod=00 REX.B with scaled index [rcx*4 - 16]");
    expect(decode_vec({0x4B, 0x8B, 0x04, 0xA5, 0x00, 0x10, 0x00, 0x00}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::none, Reg::r12, 4, 0x1000),
           "SIB base=101 mod=00 REX.X|B [r12*4 + 0x1000]");
    expect(decode_vec({0x49, 0x8B, 0x44, 0x25, 0x00}, insn) && insn.length == 5 &&
               is_mem_eq(insn.src, 8, Reg::r13, Reg::none, 1, 0),
           "SIB base=101 mod=01 REX.B selects [r13 + 0]");
    expect(decode_vec({0x49, 0x8B, 0x84, 0x25, 0x00, 0x01, 0x00, 0x00}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::r13, Reg::none, 1, 0x100),
           "SIB base=101 mod=10 REX.B selects [r13 + 0x100]");

    // SIB index=100 means no index, but with REX.X it is r12.
    expect(decode_vec({0x48, 0x8B, 0x04, 0x23}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::none, 1, 0),
           "SIB index=100 without REX.X means no index");
    expect(decode_vec({0x4A, 0x8B, 0x04, 0x23}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::r12, 1, 0),
           "SIB index=100 with REX.X selects r12");
    expect(decode_vec({0x4B, 0x8B, 0x04, 0xE3}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::r11, Reg::r12, 8, 0),
           "SIB index=100 REX.X|B selects [r11 + r12*8]");

    // Scales 1/2/4/8.
    CpuState addr_state{};
    addr_state.gpr[static_cast<int>(Reg::rbx)] = 0x10000ULL;
    addr_state.gpr[static_cast<int>(Reg::rcx)] = 5ULL;
    for (std::uint8_t ss = 0; ss < 4; ++ss) {
        const std::uint8_t sib = static_cast<std::uint8_t>((ss << 6U) | (1U << 3U) | 3U);
        const std::uint8_t expected_scale = static_cast<std::uint8_t>(1U << ss);
        expect(decode_vec({0x48, 0x8B, 0x04, sib}, insn) && insn.length == 4 &&
                   is_mem_eq(insn.src, 8, Reg::rbx, Reg::rcx, expected_scale, 0) &&
                   Interpreter::address(addr_state, insn, insn.src) ==
                       0x10000ULL + 5ULL * expected_scale,
               "SIB scale 1/2/4/8");
    }

    // disp8 negative and disp32 (positive and negative).
    expect(decode_vec({0x48, 0x8B, 0x43, 0x80}, insn) && insn.length == 4 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::none, 1, -128) &&
               Interpreter::address(addr_state, insn, insn.src) == 0x10000ULL - 128ULL,
           "disp8 minimum (-128)");
    expect(decode_vec({0x48, 0x8B, 0x44, 0x8B, 0xF4}, insn) && insn.length == 5 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::rcx, 4, -12) &&
               Interpreter::address(addr_state, insn, insn.src) == 0x10000ULL + 20ULL - 12ULL,
           "SIB + negative disp8 (-12)");
    expect(decode_vec({0x48, 0x8B, 0x83, 0x78, 0x56, 0x34, 0x12}, insn) && insn.length == 7 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::none, 1, 0x12345678),
           "disp32 positive");
    expect(decode_vec({0x48, 0x8B, 0x84, 0x8B, 0x00, 0xF0, 0xFF, 0xFF}, insn) && insn.length == 8 &&
               is_mem_eq(insn.src, 8, Reg::rbx, Reg::rcx, 4, -4096) &&
               Interpreter::address(addr_state, insn, insn.src) == 0x10000ULL + 20ULL - 4096ULL,
           "SIB + negative disp32 (-4096)");
}

void test_decode_moves() {
    Insn insn{};

    // 88/89/8A/8B across 1, 4, 8 byte sizes.
    expect(decode_vec({0x88, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 2 &&
               is_reg_eq(insn.dst, 1, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "mov 88 r/m8, r8");
    expect(decode_vec({0x48, 0x88, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "mov 88 keeps 8-bit size with REX.W");
    expect(decode_vec({0x40, 0x88, 0xE7}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rdi) && is_reg_eq(insn.src, 1, Reg::rsp),
           "mov 88 dil, spl with plain REX 0x40");
    expect(decode_vec({0x45, 0x88, 0x0B}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_mem_eq(insn.dst, 1, Reg::r11, Reg::none, 1, 0) &&
               is_reg_eq(insn.src, 1, Reg::r9),
           "mov 88 byte [r11], r9b");

    expect(decode_vec({0x89, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 2 &&
               is_reg_eq(insn.dst, 4, Reg::rax) && is_reg_eq(insn.src, 4, Reg::rcx),
           "mov 89 eax, ecx");
    expect(decode_vec({0x48, 0x89, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 8, Reg::rcx),
           "mov 89 rax, rcx");
    expect(decode_vec({0x45, 0x89, 0x0B}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_mem_eq(insn.dst, 4, Reg::r11, Reg::none, 1, 0) &&
               is_reg_eq(insn.src, 4, Reg::r9),
           "mov 89 dword [r11], r9d");

    expect(decode_vec({0x8A, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 2 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && is_reg_eq(insn.src, 1, Reg::rax),
           "mov 8A cl, al");
    expect(decode_vec({0x48, 0x8A, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && is_reg_eq(insn.src, 1, Reg::rax),
           "mov 8A keeps 8-bit size with REX.W");
    expect(decode_vec({0x45, 0x8A, 0x0B}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::r9) &&
               is_mem_eq(insn.src, 1, Reg::r11, Reg::none, 1, 0),
           "mov 8A r9b, byte [r11]");

    expect(decode_vec({0x8B, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 2 &&
               is_reg_eq(insn.dst, 4, Reg::rcx) && is_reg_eq(insn.src, 4, Reg::rax),
           "mov 8B ecx, eax");
    expect(decode_vec({0x48, 0x8B, 0xC8}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rcx) && is_reg_eq(insn.src, 8, Reg::rax),
           "mov 8B rcx, rax");
    expect(decode_vec({0x45, 0x8B, 0x0B}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::r9) &&
               is_mem_eq(insn.src, 4, Reg::r11, Reg::none, 1, 0),
           "mov 8B r9d, dword [r11]");
    expect(decode_vec({0x4D, 0x8B, 0x0B}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::r9) &&
               is_mem_eq(insn.src, 8, Reg::r11, Reg::none, 1, 0),
           "mov 8B r9, qword [r11]");

    // C6 /0 and C7 /0 (imm32 sign-extended with REX.W).
    expect(decode_vec({0xC6, 0xC1, 0xFE}, insn) && insn.op == Op::Mov && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && is_imm_eq(insn.src, 1, -2),
           "mov C6 /0 cl, imm8");
    expect(decode_vec({0x40, 0xC6, 0xC4, 0x07}, insn) && insn.op == Op::Mov && insn.length == 4 &&
               is_reg_eq(insn.dst, 1, Reg::rsp) && is_imm_eq(insn.src, 1, 7),
           "mov C6 /0 spl, imm8");
    expect(decode_vec({0x48, 0xC6, 0xC0, 0x80}, insn) && insn.op == Op::Mov && insn.length == 4 &&
               is_reg_eq(insn.dst, 1, Reg::rax) && is_imm_eq(insn.src, 1, -128),
           "mov C6 /0 keeps 8-bit size with REX.W");

    const std::int32_t min32 = static_cast<std::int32_t>(0x80000000U);
    expect(decode_vec({0xC7, 0xC1, 0x00, 0x00, 0x00, 0x80}, insn) && insn.op == Op::Mov &&
               insn.length == 6 && is_reg_eq(insn.dst, 4, Reg::rcx) &&
               is_imm_eq(insn.src, 4, min32),
           "mov C7 /0 ecx, 0x80000000");
    CpuState st{};
    st.gpr[static_cast<int>(Reg::rcx)] = 0x1122334455667788ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[static_cast<int>(Reg::rcx)] == 0x0000000080000000ULL,
           "C7 /0 32-bit move zeroes upper half");

    expect(decode_vec({0x48, 0xC7, 0xC1, 0x00, 0x00, 0x00, 0x80}, insn) && insn.op == Op::Mov &&
               insn.length == 7 && is_reg_eq(insn.dst, 8, Reg::rcx) &&
               is_imm_eq(insn.src, 8, static_cast<std::int64_t>(min32)),
           "mov C7 /0 REX.W rcx, sign-extended imm32");
    st.gpr[static_cast<int>(Reg::rcx)] = 0;
    Interpreter::execute(st, insn);
    expect(st.gpr[static_cast<int>(Reg::rcx)] == 0xFFFFFFFF80000000ULL,
           "REX.W C7 /0 sign-extends imm32 to 64 bits");

    expect(decode_vec({0x49, 0xC7, 0x47, 0x08, 0xFF, 0xFF, 0xFF, 0xFF}, insn) &&
               insn.op == Op::Mov && insn.length == 8 &&
               is_mem_eq(insn.dst, 8, Reg::r15, Reg::none, 1, 8) && is_imm_eq(insn.src, 8, -1),
           "mov C7 /0 REX.W|B qword [r15+8], -1");
    expect(decode_vec({0x44, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00}, insn) && insn.op == Op::Mov &&
               insn.length == 7 && is_reg_eq(insn.dst, 4, Reg::rax) && is_imm_eq(insn.src, 4, 1),
           "mov C7 /0 ignores REX.R for /0");
    for (std::uint8_t ext = 1; ext < 8; ++ext) {
        const std::uint8_t modrm = static_cast<std::uint8_t>(0xC0U | (ext << 3U));
        expect(!decode_vec({0xC6, modrm, 0}, insn), "C6 with /reg != 0 rejected");
        expect(!decode_vec({0xC7, modrm, 0, 0, 0, 0}, insn), "C7 with /reg != 0 rejected");
    }

    // B8+r imm32 (zero-extended) and REX.W B8+r imm64; REX.B B8 = r8.
    const std::uint64_t imm64 = 0xFEDCBA9876543210ULL;
    for (std::uint8_t r = 0; r < 8; ++r) {
        const std::uint8_t op = static_cast<std::uint8_t>(0xB8U + r);
        const Reg lo = static_cast<Reg>(r);
        const Reg hi = static_cast<Reg>(r + 8U);
        expect(decode_vec({op, 0x01, 0x00, 0x00, 0x80}, insn) && insn.op == Op::Mov &&
                   insn.length == 5 && is_reg_eq(insn.dst, 4, lo) &&
                   is_imm_eq(insn.src, 4, 0x0000000080000001LL),
               "B8+r imm32 zero-extended (not sign-extended)");
        expect(decode_vec({0x41, op, 0xFF, 0xFF, 0xFF, 0xFF}, insn) && insn.op == Op::Mov &&
                   insn.length == 6 && is_reg_eq(insn.dst, 4, hi) &&
                   is_imm_eq(insn.src, 4, 0x00000000FFFFFFFFLL),
               "REX.B B8+r selects r8d..r15d with zero-extended imm32");
        expect(decode_vec({0x48, op, 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE}, insn) &&
                   insn.op == Op::Mov && insn.length == 10 && is_reg_eq(insn.dst, 8, lo) &&
                   is_imm_eq(insn.src, 8, static_cast<std::int64_t>(imm64)),
               "REX.W B8+r imm64");
        expect(decode_vec({0x49, op, 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE}, insn) &&
                   insn.op == Op::Mov && insn.length == 10 && is_reg_eq(insn.dst, 8, hi) &&
                   is_imm_eq(insn.src, 8, static_cast<std::int64_t>(imm64)),
               "REX.W|B B8+r r8..r15 imm64");
    }
    expect(decode_vec({0x41, 0xB8, 0x05, 0x00, 0x00, 0x00}, insn) &&
               is_reg_eq(insn.dst, 4, Reg::r8),
           "REX.B B8 explicitly targets r8");
}

void test_decode_extensions() {
    Insn insn{};
    std::string err;

    // 63 movsxd: rejected without REX.W.
    expect(!decode_vec({0x63, 0xC1}, insn, kBase, &err) &&
               err.find("REX.W") != std::string::npos,
           "movsxd 63 rejected without REX.W");
    expect(!decode_vec({0x41, 0x63, 0xC1}, insn), "movsxd 63 with only REX.B rejected");
    expect(!decode_vec({0x44, 0x63, 0x01}, insn), "movsxd 63 with only REX.R rejected");

    expect(decode_vec({0x48, 0x63, 0xC1}, insn) && insn.op == Op::Movsx && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 4, Reg::rcx),
           "movsxd rax, ecx");
    expect(decode_vec({0x4D, 0x63, 0xC1}, insn) && insn.op == Op::Movsx && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::r8) && is_reg_eq(insn.src, 4, Reg::r9),
           "movsxd r8, r9d");
    expect(decode_vec({0x48, 0x63, 0x41, 0x04}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::rax) &&
               is_mem_eq(insn.src, 4, Reg::rcx, Reg::none, 1, 4),
           "movsxd rax, dword [rcx+4]");

    // 0F B6 / 0F B7 movzx to 32- and 64-bit destinations.
    expect(decode_vec({0x0F, 0xB6, 0xC1}, insn) && insn.op == Op::Movzx && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "movzx eax, cl");
    expect(decode_vec({0x48, 0x0F, 0xB6, 0xC1}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "movzx rax, cl");
    expect(decode_vec({0x45, 0x0F, 0xB6, 0x01}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 4, Reg::r8) &&
               is_mem_eq(insn.src, 1, Reg::r9, Reg::none, 1, 0),
           "movzx r8d, byte [r9]");
    expect(decode_vec({0x4D, 0x0F, 0xB6, 0x01}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::r8) &&
               is_mem_eq(insn.src, 1, Reg::r9, Reg::none, 1, 0),
           "movzx r8, byte [r9]");

    expect(decode_vec({0x0F, 0xB7, 0xC4}, insn) && insn.op == Op::Movzx && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::rax) && is_reg_eq(insn.src, 2, Reg::rsp),
           "movzx eax, sp (16-bit reg 4 valid without REX)");
    expect(decode_vec({0x48, 0x0F, 0xB7, 0xC1}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 2, Reg::rcx),
           "movzx rax, cx");
    expect(decode_vec({0x45, 0x0F, 0xB7, 0x01}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 4, Reg::r8) &&
               is_mem_eq(insn.src, 2, Reg::r9, Reg::none, 1, 0),
           "movzx r8d, word [r9]");
    expect(decode_vec({0x4D, 0x0F, 0xB7, 0x01}, insn) && insn.op == Op::Movzx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::r8) &&
               is_mem_eq(insn.src, 2, Reg::r9, Reg::none, 1, 0),
           "movzx r8, word [r9]");

    // 0F BE / 0F BF movsx to 32- and 64-bit destinations.
    expect(decode_vec({0x0F, 0xBE, 0xC1}, insn) && insn.op == Op::Movsx && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "movsx eax, cl");
    expect(decode_vec({0x48, 0x0F, 0xBE, 0xC1}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 1, Reg::rcx),
           "movsx rax, cl");
    expect(decode_vec({0x45, 0x0F, 0xBE, 0x01}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 4, Reg::r8) &&
               is_mem_eq(insn.src, 1, Reg::r9, Reg::none, 1, 0),
           "movsx r8d, byte [r9]");
    expect(decode_vec({0x4D, 0x0F, 0xBE, 0x01}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::r8) &&
               is_mem_eq(insn.src, 1, Reg::r9, Reg::none, 1, 0),
           "movsx r8, byte [r9]");

    expect(decode_vec({0x0F, 0xBF, 0xC4}, insn) && insn.op == Op::Movsx && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::rax) && is_reg_eq(insn.src, 2, Reg::rsp),
           "movsx eax, sp");
    expect(decode_vec({0x48, 0x0F, 0xBF, 0xC1}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::rax) && is_reg_eq(insn.src, 2, Reg::rcx),
           "movsx rax, cx");
    expect(decode_vec({0x45, 0x0F, 0xBF, 0x01}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 4, Reg::r8) &&
               is_mem_eq(insn.src, 2, Reg::r9, Reg::none, 1, 0),
           "movsx r8d, word [r9]");
    expect(decode_vec({0x4D, 0x0F, 0xBF, 0x01}, insn) && insn.op == Op::Movsx && insn.length == 4 &&
               is_reg_eq(insn.dst, 8, Reg::r8) &&
               is_mem_eq(insn.src, 2, Reg::r9, Reg::none, 1, 0),
           "movsx r8, word [r9]");

    // Execute extension semantics in the interpreter.
    CpuState st{};
    st.gpr[1] = 0x11223344800080FFULL;

    (void)decode_vec({0x48, 0x63, 0xC1}, insn);
    st.gpr[0] = 0;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0xFFFFFFFF800080FFULL, "exec movsxd sign-extends bit 31");

    (void)decode_vec({0x0F, 0xB6, 0xC1}, insn);
    st.gpr[0] = ~0ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000000000FFULL, "exec movzx eax, cl");

    (void)decode_vec({0x48, 0x0F, 0xB7, 0xC1}, insn);
    st.gpr[0] = ~0ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000000080FFULL, "exec movzx rax, cx");

    (void)decode_vec({0x0F, 0xBE, 0xC1}, insn);
    st.gpr[0] = ~0ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000FFFFFFFFULL, "exec movsx eax, cl truncates to 32 bits");

    (void)decode_vec({0x48, 0x0F, 0xBE, 0xC1}, insn);
    st.gpr[0] = 0;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0xFFFFFFFFFFFFFFFFULL, "exec movsx rax, cl extends to 64 bits");

    (void)decode_vec({0x0F, 0xBF, 0xC1}, insn);
    st.gpr[0] = ~0ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000FFFF80FFULL, "exec movsx eax, cx truncates to 32 bits");

    (void)decode_vec({0x48, 0x0F, 0xBF, 0xC1}, insn);
    st.gpr[0] = 0;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0xFFFFFFFFFFFF80FFULL, "exec movsx rax, cx extends to 64 bits");
}

void test_decode_lea() {
    Insn insn{};

    // 64-bit base + index*scale + disp32: lea r9, [r10 + r11*8 + 0x12345678].
    expect(decode_vec({0x4F, 0x8D, 0x8C, 0xDA, 0x78, 0x56, 0x34, 0x12}, insn) &&
               insn.op == Op::Lea && insn.length == 8 && is_reg_eq(insn.dst, 8, Reg::r9) &&
               is_mem_eq(insn.src, 8, Reg::r10, Reg::r11, 8, 0x12345678),
           "lea r9, [r10 + r11*8 + 0x12345678]");
    CpuState st{};
    st.gpr[static_cast<int>(Reg::r10)] = 0x1000ULL;
    st.gpr[static_cast<int>(Reg::r11)] = 2ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[static_cast<int>(Reg::r9)] == 0x12346688ULL,
           "lea 64-bit computes base + index*scale + disp");

    // 32-bit lea eax, [rbx + rcx*4 - 16] truncates and zero-extends upper half.
    expect(decode_vec({0x8D, 0x44, 0x8B, 0xF0}, insn) && insn.op == Op::Lea &&
               insn.length == 4 && is_reg_eq(insn.dst, 4, Reg::rax) &&
               is_mem_eq(insn.src, 4, Reg::rbx, Reg::rcx, 4, -16),
           "lea eax, [rbx + rcx*4 - 16]");
    st.gpr[static_cast<int>(Reg::rax)] = 0xDEADBEEF11111111ULL;
    st.gpr[static_cast<int>(Reg::rbx)] = 0x0000000200000020ULL;
    st.gpr[static_cast<int>(Reg::rcx)] = 4ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[static_cast<int>(Reg::rax)] == 0x0000000000000020ULL,
           "lea 32-bit truncates effective address and zeroes upper 32 bits");

    // RIP-relative lea.
    expect(decode_vec({0x48, 0x8D, 0x05, 0xF0, 0xFF, 0xFF, 0xFF}, insn) && insn.op == Op::Lea &&
               insn.length == 7 && is_reg_eq(insn.dst, 8, Reg::rax) &&
               is_mem_eq(insn.src, 8, Reg::rip, Reg::none, 1, -16) &&
               Interpreter::address(CpuState{}, insn, insn.src) == kBase + 7 - 16,
           "lea rax, [rip - 16]");
    expect(decode_vec({0x4D, 0x8D, 0x05, 0x20, 0x00, 0x00, 0x00}, insn) && insn.op == Op::Lea &&
               insn.length == 7 && is_reg_eq(insn.dst, 8, Reg::r8) &&
               is_mem_eq(insn.src, 8, Reg::rip, Reg::none, 1, 0x20) &&
               Interpreter::address(CpuState{}, insn, insn.src) == kBase + 7 + 0x20,
           "lea r8, [rip + 0x20]");

    // Register operand (mod=3) rejected.
    expect(!decode_vec({0x8D, 0xC0}, insn), "lea with register operand 8D C0 rejected");
    expect(!decode_vec({0x48, 0x8D, 0xC8}, insn), "lea with register operand 48 8D C8 rejected");
    expect(!decode_vec({0x4F, 0x8D, 0xFF}, insn), "lea with register operand 4F 8D FF rejected");
}

void test_decode_stack_ret_nop() {
    Insn insn{};

    // push/pop 50..5F with and without REX.B.
    for (std::uint8_t r = 0; r < 8; ++r) {
        const std::uint8_t push_op = static_cast<std::uint8_t>(0x50U + r);
        const std::uint8_t pop_op = static_cast<std::uint8_t>(0x58U + r);
        const Reg lo = static_cast<Reg>(r);
        const Reg hi = static_cast<Reg>(r + 8U);

        expect(decode_vec({push_op}, insn) && insn.op == Op::Push && insn.length == 1 &&
                   is_reg_eq(insn.dst, 8, lo),
               "push 50+r");
        expect(decode_vec({0x41, push_op}, insn) && insn.op == Op::Push && insn.length == 2 &&
                   is_reg_eq(insn.dst, 8, hi),
               "REX.B push 50+r");
        expect(decode_vec({0x48, push_op}, insn) && insn.op == Op::Push && insn.length == 2 &&
                   is_reg_eq(insn.dst, 8, lo),
               "REX.W push 50+r");

        expect(decode_vec({pop_op}, insn) && insn.op == Op::Pop && insn.length == 1 &&
                   is_reg_eq(insn.dst, 8, lo),
               "pop 58+r");
        expect(decode_vec({0x41, pop_op}, insn) && insn.op == Op::Pop && insn.length == 2 &&
                   is_reg_eq(insn.dst, 8, hi),
               "REX.B pop 58+r");
        expect(decode_vec({0x49, pop_op}, insn) && insn.op == Op::Pop && insn.length == 2 &&
                   is_reg_eq(insn.dst, 8, hi),
               "REX.W|B pop 58+r");
    }

    // ret C3.
    expect(decode_vec({0xC3}, insn) && insn.op == Op::Ret && insn.length == 1 && insn.ends_block(),
           "ret C3");

    // nop 90 and 0F 1F /0.
    expect(decode_vec({0x90}, insn) && insn.op == Op::Nop && insn.length == 1, "nop 90");
    expect(decode_vec({0x40, 0x90}, insn) && insn.op == Op::Nop && insn.length == 2, "REX 90 nop");
    expect(decode_vec({0x48, 0x90}, insn) && insn.op == Op::Nop && insn.length == 2,
           "REX.W 90 nop");
    expect(decode_vec({0x44, 0x90}, insn) && insn.op == Op::Nop && insn.length == 2,
           "REX.R 90 nop");
    expect(decode_vec({0x0F, 0x1F, 0x00}, insn) && insn.op == Op::Nop && insn.length == 3,
           "3-byte 0F 1F /0 nop");
    expect(decode_vec({0x0F, 0x1F, 0x40, 0x00}, insn) && insn.op == Op::Nop && insn.length == 4,
           "4-byte 0F 1F /0 nop");
    expect(decode_vec({0x0F, 0x1F, 0x44, 0x00, 0x00}, insn) && insn.op == Op::Nop &&
               insn.length == 5,
           "5-byte 0F 1F /0 nop");
    expect(decode_vec({0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00}, insn) && insn.op == Op::Nop &&
               insn.length == 7,
           "7-byte 0F 1F /0 nop");
    expect(decode_vec({0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00}, insn) &&
               insn.op == Op::Nop && insn.length == 8,
           "8-byte 0F 1F /0 nop");
    expect(decode_vec({0x0F, 0x1F, 0xC0}, insn) && insn.op == Op::Nop && insn.length == 3,
           "register-form 0F 1F C0 nop");

    // REX.B 90 (xchg r8, rax / r8d, eax) must be rejected.
    static constexpr std::uint8_t kRexB[] = {0x41, 0x43, 0x45, 0x49, 0x4F};
    for (const std::uint8_t rex : kRexB) {
        expect(!decode_vec({rex, 0x90}, insn), "REX.B 90 (xchg r8, rax) rejected");
    }
}

void test_decode_branches() {
    Insn insn{};

    // All 16 70+cc rel8 and 0F 80+cc rel32, forward and backward targets.
    for (std::uint8_t cc = 0; cc < 16; ++cc) {
        const Cond cond = static_cast<Cond>(cc);
        const std::uint8_t jcc8 = static_cast<std::uint8_t>(0x70U + cc);
        const std::uint8_t jcc32 = static_cast<std::uint8_t>(0x80U + cc);

        expect(decode_vec({jcc8, 0x2A}, insn) && insn.op == Op::Jcc && insn.cond == cond &&
                   insn.length == 2 && insn.ends_block() && insn.target == kBase + 2 + 0x2A,
               "70+cc rel8 forward");
        expect(decode_vec({jcc8, 0x80}, insn) && insn.op == Op::Jcc && insn.cond == cond &&
                   insn.length == 2 && insn.target == kBase + 2 - 128,
               "70+cc rel8 backward (-128)");
        expect(decode_vec({jcc8, 0xFE}, insn) && insn.op == Op::Jcc && insn.cond == cond &&
                   insn.length == 2 && insn.target == kBase,
               "70+cc rel8 self-loop (-2)");

        expect(decode_vec({0x0F, jcc32, 0x78, 0x56, 0x34, 0x12}, insn) && insn.op == Op::Jcc &&
                   insn.cond == cond && insn.length == 6 && insn.ends_block() &&
                   insn.target == kBase + 6 + 0x12345678ULL,
               "0F 80+cc rel32 forward");
        expect(decode_vec({0x0F, jcc32, 0xCC, 0xED, 0xFF, 0xFF}, insn) && insn.op == Op::Jcc &&
                   insn.cond == cond && insn.length == 6 && insn.target == kBase + 6 - 0x1234ULL,
               "0F 80+cc rel32 backward (-0x1234)");
    }

    // Unconditional EB (rel8) and E9 (rel32).
    expect(decode_vec({0xEB, 0x7F}, insn) && insn.op == Op::Jmp && insn.length == 2 &&
               insn.ends_block() && insn.target == kBase + 2 + 127,
           "EB rel8 forward (+127)");
    expect(decode_vec({0xEB, 0x80}, insn) && insn.op == Op::Jmp && insn.length == 2 &&
               insn.target == kBase + 2 - 128,
           "EB rel8 backward (-128)");
    expect(decode_vec({0xEB, 0xFE}, insn) && insn.op == Op::Jmp && insn.length == 2 &&
               insn.target == kBase,
           "EB rel8 self-loop (-2)");
    expect(decode_vec({0xE9, 0x78, 0x56, 0x34, 0x12}, insn) && insn.op == Op::Jmp &&
               insn.length == 5 && insn.ends_block() && insn.target == kBase + 5 + 0x12345678ULL,
           "E9 rel32 forward");
    expect(decode_vec({0xE9, 0xCC, 0xED, 0xFF, 0xFF}, insn) && insn.op == Op::Jmp &&
               insn.length == 5 && insn.target == kBase + 5 - 0x1234ULL,
           "E9 rel32 backward (-0x1234)");
}

void test_decode_test_insns() {
    Insn insn{};

    // 84: test r/m8, r8.
    expect(decode_vec({0x84, 0xC1}, insn) && insn.op == Op::Test && insn.length == 2 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && is_reg_eq(insn.src, 1, Reg::rax),
           "test 84 cl, al");
    expect(decode_vec({0x45, 0x84, 0xC1}, insn) && insn.op == Op::Test && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::r9) && is_reg_eq(insn.src, 1, Reg::r8),
           "test 84 r9b, r8b");
    expect(decode_vec({0x84, 0x11}, insn) && insn.op == Op::Test && insn.length == 2 &&
               is_mem_eq(insn.dst, 1, Reg::rcx, Reg::none, 1, 0) &&
               is_reg_eq(insn.src, 1, Reg::rdx),
           "test 84 byte [rcx], dl");

    // 85: test r/m, r.
    expect(decode_vec({0x85, 0xD2}, insn) && insn.op == Op::Test && insn.length == 2 &&
               is_reg_eq(insn.dst, 4, Reg::rdx) && is_reg_eq(insn.src, 4, Reg::rdx),
           "test 85 edx, edx");
    expect(decode_vec({0x48, 0x85, 0xD2}, insn) && insn.op == Op::Test && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rdx) && is_reg_eq(insn.src, 8, Reg::rdx),
           "test 85 rdx, rdx");
    expect(decode_vec({0x4D, 0x85, 0x0B}, insn) && insn.op == Op::Test && insn.length == 3 &&
               is_mem_eq(insn.dst, 8, Reg::r11, Reg::none, 1, 0) &&
               is_reg_eq(insn.src, 8, Reg::r9),
           "test 85 qword [r11], r9");

    // F6 /0 and F7 /0.
    expect(decode_vec({0xF6, 0xC1, 0x81}, insn) && insn.op == Op::Test && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && is_imm_eq(insn.src, 1, -127),
           "test F6 /0 cl, imm8");
    expect(decode_vec({0x41, 0xF6, 0x41, 0x08, 0x0F}, insn) && insn.op == Op::Test &&
               insn.length == 5 && is_mem_eq(insn.dst, 1, Reg::r9, Reg::none, 1, 8) &&
               is_imm_eq(insn.src, 1, 15),
           "test F6 /0 byte [r9+8], 0x0F");
    expect(decode_vec({0x44, 0xF6, 0xC0, 0x01}, insn) && insn.op == Op::Test && insn.length == 4 &&
               is_reg_eq(insn.dst, 1, Reg::rax) && is_imm_eq(insn.src, 1, 1),
           "test F6 /0 ignores REX.R for /0");

    const std::int32_t min32 = static_cast<std::int32_t>(0x80000000U);
    expect(decode_vec({0xF7, 0xC1, 0x00, 0x00, 0x00, 0x80}, insn) && insn.op == Op::Test &&
               insn.length == 6 && is_reg_eq(insn.dst, 4, Reg::rcx) &&
               is_imm_eq(insn.src, 4, min32),
           "test F7 /0 ecx, 0x80000000");
    expect(decode_vec({0x48, 0xF7, 0xC1, 0x00, 0x00, 0x00, 0x80}, insn) && insn.op == Op::Test &&
               insn.length == 7 && is_reg_eq(insn.dst, 8, Reg::rcx) &&
               is_imm_eq(insn.src, 8, static_cast<std::int64_t>(min32)),
           "test F7 /0 REX.W rcx, sign-extended imm32");
    expect(decode_vec({0x49, 0xF7, 0x00, 0xFF, 0x00, 0x00, 0x00}, insn) && insn.op == Op::Test &&
               insn.length == 7 && is_mem_eq(insn.dst, 8, Reg::r8, Reg::none, 1, 0) &&
               is_imm_eq(insn.src, 8, 0xFF),
           "test F7 /0 qword [r8], 0xFF");

    // F6 /1..7 and F7 /1..7 must be rejected.
    for (std::uint8_t ext = 1; ext < 8; ++ext) {
        const std::uint8_t modrm = static_cast<std::uint8_t>(0xC0U | (ext << 3U));
        expect(!decode_vec({0xF6, modrm, 0, 0, 0, 0}, insn), "F6 with /reg != 0 rejected");
        expect(!decode_vec({0xF7, modrm, 0, 0, 0, 0}, insn), "F7 with /reg != 0 rejected");
        expect(!decode_vec({0x48, 0xF7, modrm, 0, 0, 0, 0}, insn),
               "REX.W F7 with /reg != 0 rejected");
    }
}

void test_decode_inc_dec() {
    Insn insn{};

    // FE /0 /1 (8-bit).
    expect(decode_vec({0xFE, 0xC1}, insn) && insn.op == Op::Inc && insn.length == 2 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && insn.src.kind == Operand::Kind::None,
           "inc FE /0 cl");
    expect(decode_vec({0xFE, 0xC9}, insn) && insn.op == Op::Dec && insn.length == 2 &&
               is_reg_eq(insn.dst, 1, Reg::rcx) && insn.src.kind == Operand::Kind::None,
           "dec FE /1 cl");
    expect(decode_vec({0x40, 0xFE, 0xC4}, insn) && insn.op == Op::Inc && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::rsp),
           "inc FE /0 spl with REX");
    expect(decode_vec({0x41, 0xFE, 0xC0}, insn) && insn.op == Op::Inc && insn.length == 3 &&
               is_reg_eq(insn.dst, 1, Reg::r8),
           "inc FE /0 r8b");
    expect(decode_vec({0xFE, 0x00}, insn) && insn.op == Op::Inc && insn.length == 2 &&
               is_mem_eq(insn.dst, 1, Reg::rax, Reg::none, 1, 0),
           "inc FE /0 byte [rax]");
    expect(decode_vec({0xFE, 0x08}, insn) && insn.op == Op::Dec && insn.length == 2 &&
               is_mem_eq(insn.dst, 1, Reg::rax, Reg::none, 1, 0),
           "dec FE /1 byte [rax]");

    // FF /0 /1 (32-bit and 64-bit).
    expect(decode_vec({0xFF, 0xC1}, insn) && insn.op == Op::Inc && insn.length == 2 &&
               is_reg_eq(insn.dst, 4, Reg::rcx),
           "inc FF /0 ecx");
    expect(decode_vec({0xFF, 0xC9}, insn) && insn.op == Op::Dec && insn.length == 2 &&
               is_reg_eq(insn.dst, 4, Reg::rcx),
           "dec FF /1 ecx");
    expect(decode_vec({0x41, 0xFF, 0xC1}, insn) && insn.op == Op::Inc && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::r9),
           "inc FF /0 r9d");
    expect(decode_vec({0x48, 0xFF, 0xC1}, insn) && insn.op == Op::Inc && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rcx),
           "inc FF /0 rcx");
    expect(decode_vec({0x48, 0xFF, 0xC9}, insn) && insn.op == Op::Dec && insn.length == 3 &&
               is_reg_eq(insn.dst, 8, Reg::rcx),
           "dec FF /1 rcx");
    expect(decode_vec({0x49, 0xFF, 0x09}, insn) && insn.op == Op::Dec && insn.length == 3 &&
               is_mem_eq(insn.dst, 8, Reg::r9, Reg::none, 1, 0),
           "dec FF /1 qword [r9]");
    expect(decode_vec({0x44, 0xFF, 0xC0}, insn) && insn.op == Op::Inc && insn.length == 3 &&
               is_reg_eq(insn.dst, 4, Reg::rax),
           "inc FF /0 ignores REX.R for /0");

    // FE /2..7 and FF /2..7 must be rejected.
    for (std::uint8_t ext = 2; ext < 8; ++ext) {
        const std::uint8_t modrm_reg = static_cast<std::uint8_t>(0xC0U | (ext << 3U));
        const std::uint8_t modrm_mem = static_cast<std::uint8_t>(ext << 3U);
        expect(!decode_vec({0xFE, modrm_reg}, insn), "FE /2..7 rejected");
        expect(!decode_vec({0xFF, modrm_reg}, insn), "FF /2..7 reg rejected");
        expect(!decode_vec({0x48, 0xFF, modrm_reg}, insn), "REX.W FF /2..7 reg rejected");
        expect(!decode_vec({0xFF, modrm_mem}, insn), "FF /2..7 mem rejected");
    }
}

void test_decode_rejections() {
    Insn insn{};
    std::string err;

    // All 11 legacy prefixes must be rejected.
    static constexpr std::uint8_t kLegacyPrefixes[] = {
        0x66, 0x67, 0xF0, 0xF2, 0xF3, 0x2E, 0x26, 0x36, 0x3E, 0x64, 0x65,
    };
    for (const std::uint8_t p : kLegacyPrefixes) {
        err.clear();
        expect(!decode_vec({p, 0x90}, insn, kBase, &err) &&
                   err.find("legacy prefix") != std::string::npos,
               "legacy prefix before nop rejected");
        err.clear();
        expect(!decode_vec({p, 0x89, 0xC8}, insn, kBase, &err) &&
                   err.find("legacy prefix") != std::string::npos,
               "legacy prefix before mov rejected");
    }

    // AH/CH/DH/BH byte registers (reg 4..7, size=1, no REX) must be rejected; with REX they are SPL/BPL/SIL/DIL.
    for (std::uint8_t r = 4; r < 8; ++r) {
        const std::uint8_t modrm_reg = static_cast<std::uint8_t>(0xC0U | (r << 3U));
        const std::uint8_t modrm_rm = static_cast<std::uint8_t>(0xC0U | r);
        expect(!decode_vec({0x88, modrm_reg}, insn), "88 mov al, AH..BH rejected");
        expect(!decode_vec({0x88, modrm_rm}, insn), "88 mov AH..BH, al rejected");
        expect(!decode_vec({0x8A, modrm_reg}, insn), "8A mov AH..BH, al rejected");
        expect(!decode_vec({0x80, modrm_rm, 1}, insn), "80 add AH..BH, 1 rejected");
        expect(!decode_vec({0xC6, modrm_rm, 1}, insn), "C6 mov AH..BH, 1 rejected");
        expect(!decode_vec({0xF6, modrm_rm, 1}, insn), "F6 test AH..BH, 1 rejected");
        expect(!decode_vec({0xFE, modrm_rm}, insn), "FE inc AH..BH rejected");
        expect(!decode_vec({0x0F, 0xB6, modrm_rm}, insn), "0F B6 movzx eax, AH..BH rejected");
        expect(!decode_vec({0x0F, 0xBE, modrm_rm}, insn), "0F BE movsx eax, AH..BH rejected");

        expect(decode_vec({0x40, 0x88, modrm_reg}, insn) &&
                   is_reg_eq(insn.src, 1, static_cast<Reg>(r)),
               "0x40 REX allows SPL/BPL/SIL/DIL");
        expect(decode_vec({0x40, 0x0F, 0xB6, modrm_rm}, insn) &&
                   is_reg_eq(insn.src, 1, static_cast<Reg>(r)),
               "0x40 REX allows movzx eax, spl/bpl/sil/dil");
    }
    // Memory [rsp] in an 8-bit mov must not be misidentified as AH.
    expect(decode_vec({0x88, 0x04, 0x24}, insn) && insn.length == 3 &&
               is_mem_eq(insn.dst, 1, Reg::rsp, Reg::none, 1, 0) &&
               is_reg_eq(insn.src, 1, Reg::rax),
           "mov byte [rsp], al allowed (SIB base rsp is not AH)");
    expect(!decode_vec({0x88, 0x24, 0x24}, insn), "mov byte [rsp], ah rejected");

    // Truncated instructions at every byte boundary of long instructions.
    const auto check_truncated = [&](const std::vector<std::uint8_t>& full, const char* label) {
        for (std::size_t n = 0; n < full.size(); ++n) {
            expect(!decode_insn(full.data(), n, kBase, insn, &err), label);
        }
        expect(decode_insn(full.data(), full.size(), kBase, insn, &err) &&
                   insn.length == full.size(),
               label);
    };
    check_truncated({0x48, 0xC7, 0x84, 0x24, 0x10, 0x20, 0x30, 0x40, 0x01, 0x02, 0x03, 0x04},
                    "12-byte mov [rsp+disp32], imm32 truncation boundaries");
    check_truncated({0x48, 0xB8, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08},
                    "10-byte movabs rax, imm64 truncation boundaries");
    check_truncated({0x0F, 0x1F, 0x84, 0x00, 0x11, 0x22, 0x33, 0x44},
                    "8-byte 0F 1F nop truncation boundaries");
    check_truncated({0x48, 0x8B, 0x04, 0x25, 0x11, 0x22, 0x33, 0x44},
                    "8-byte SIB base=101 mod=00 truncation boundaries");
    check_truncated({0x48, 0x8D, 0x05, 0x11, 0x22, 0x33, 0x44},
                    "7-byte RIP-relative lea truncation boundaries");
    check_truncated({0x0F, 0x85, 0x11, 0x22, 0x33, 0x44},
                    "6-byte jcc rel32 truncation boundaries");
    expect(!decode_vec({0x0F}, insn), "lone 0F prefix rejected");
    expect(!decode_vec({0x48}, insn), "lone REX prefix rejected");

    // E8 call, 0F 05 syscall, and other unsupported opcodes.
    err.clear();
    expect(!decode_vec({0xE8, 0x00, 0x00, 0x00, 0x00}, insn, kBase, &err) &&
               err.find("e8") != std::string::npos,
           "E8 call rejected");
    err.clear();
    expect(!decode_vec({0x0F, 0x05}, insn, kBase, &err) &&
               err.find("0f") != std::string::npos && err.find("05") != std::string::npos,
           "0F 05 syscall rejected");
    expect(!decode_vec({0xC2, 0x08, 0x00}, insn), "C2 ret imm16 rejected");
    expect(!decode_vec({0xCC}, insn), "CC int3 rejected");
    expect(!decode_vec({0x0F, 0xAF, 0xC1}, insn), "0F AF imul rejected");
}

template <typename U>
bool indep_parity_even(U v) noexcept {
    const std::uint8_t low = static_cast<std::uint8_t>(v & 0xFFU);
    int ones = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if (((low >> bit) & 1U) != 0U) {
            ++ones;
        }
    }
    return (ones % 2) == 0;
}

template <typename U, typename S>
std::array<U, 14> make_flag_test_values() noexcept {
    constexpr U smax = static_cast<U>(std::numeric_limits<S>::max());
    constexpr U smin = static_cast<U>(std::numeric_limits<S>::min());
    constexpr U umax = std::numeric_limits<U>::max();
    constexpr U minus_one = static_cast<U>(static_cast<S>(-1));
    return {{
        U{0},
        U{1},
        U{2},
        U{3},
        U{7},
        minus_one,
        smax,
        static_cast<U>(smax - U{1}),
        smin,
        static_cast<U>(smin + U{1}),
        umax,
        static_cast<U>(umax - U{1}),
        static_cast<U>(0x55U),
        static_cast<U>(0xAAU),
    }};
}

template <typename U, typename S>
void check_flags_for_size(std::uint8_t size) {
    constexpr S kSmax = std::numeric_limits<S>::max();
    constexpr S kSmin = std::numeric_limits<S>::min();
    constexpr U kUmax = std::numeric_limits<U>::max();
    const auto vals = make_flag_test_values<U, S>();

    struct BinOpCase {
        Op op;
        std::uint8_t op8;
        std::uint8_t op32;
        bool writes_dst;
    };
    static constexpr std::array<BinOpCase, 7> kBinOps = {{
        {Op::Add, 0x00, 0x01, true},
        {Op::Sub, 0x28, 0x29, true},
        {Op::Cmp, 0x38, 0x39, false},
        {Op::And, 0x20, 0x21, true},
        {Op::Or, 0x08, 0x09, true},
        {Op::Xor, 0x30, 0x31, true},
        {Op::Test, 0x84, 0x85, false},
    }};

    for (const BinOpCase& c : kBinOps) {
        const std::uint8_t op_byte = (size == 1) ? c.op8 : c.op32;
        const std::vector<std::uint8_t> bytes =
            (size == 8) ? std::vector<std::uint8_t>{0x48, op_byte, 0xC8}
                        : std::vector<std::uint8_t>{op_byte, 0xC8};
        Insn insn{};
        expect(decode_vec(bytes, insn) && insn.op == c.op && insn.dst.size == size,
               "decode flag-test binary op");

        for (const U ua : vals) {
            for (const U ub : vals) {
                const S sa = static_cast<S>(ua);
                const S sb = static_cast<S>(ub);
                U exp_res = 0;
                bool exp_cf = false;
                bool exp_of = false;

                switch (c.op) {
                case Op::Add:
                    exp_res = static_cast<U>(ua + ub);
                    exp_cf = ua > static_cast<U>(kUmax - ub);
                    exp_of = (sb > 0 && sa > kSmax - sb) || (sb < 0 && sa < kSmin - sb);
                    break;
                case Op::Sub:
                case Op::Cmp:
                    exp_res = static_cast<U>(ua - ub);
                    exp_cf = ua < ub;
                    exp_of = (sb < 0 && sa > kSmax + sb) || (sb > 0 && sa < kSmin + sb);
                    break;
                case Op::And:
                case Op::Test:
                    exp_res = static_cast<U>(ua & ub);
                    exp_cf = false;
                    exp_of = false;
                    break;
                case Op::Or:
                    exp_res = static_cast<U>(ua | ub);
                    exp_cf = false;
                    exp_of = false;
                    break;
                case Op::Xor:
                    exp_res = static_cast<U>(ua ^ ub);
                    exp_cf = false;
                    exp_of = false;
                    break;
                default:
                    break;
                }

                const bool exp_zf = (exp_res == 0);
                const bool exp_sf = (static_cast<S>(exp_res) < 0);
                const bool exp_pf = indep_parity_even(exp_res);

                const std::uint64_t init_rax =
                    (size == 1) ? (0x1122334455667700ULL | static_cast<std::uint64_t>(ua))
                    : (size == 4) ? (0x1122334400000000ULL | static_cast<std::uint64_t>(ua))
                                  : static_cast<std::uint64_t>(ua);
                const std::uint64_t init_rcx =
                    (size == 1) ? (0xAABBCCDDEEFF9900ULL | static_cast<std::uint64_t>(ub))
                    : (size == 4) ? (0xAABBCCDD00000000ULL | static_cast<std::uint64_t>(ub))
                                  : static_cast<std::uint64_t>(ub);

                CpuState st{};
                st.rip = kBase;
                st.gpr[0] = init_rax;
                st.gpr[1] = init_rcx;
                // Pre-invert every flag to catch stale-flag bugs.
                st.cf = !exp_cf;
                st.zf = !exp_zf;
                st.sf = !exp_sf;
                st.of = !exp_of;
                st.pf = !exp_pf;

                Interpreter::execute(st, insn);

                std::uint64_t exp_rax = init_rax;
                if (c.writes_dst) {
                    exp_rax = (size == 1) ? ((init_rax & ~0xFFULL) |
                                             static_cast<std::uint64_t>(exp_res))
                                          : static_cast<std::uint64_t>(exp_res);
                }

                expect(st.cf == exp_cf && st.zf == exp_zf && st.sf == exp_sf && st.of == exp_of &&
                           st.pf == exp_pf && st.gpr[0] == exp_rax && st.gpr[1] == init_rcx &&
                           st.rip == kBase + insn.length,
                       "interpreter binary op flags and result match independent C++ oracle");
            }
        }
    }

    // inc and dec at sizes 1, 4, 8 (must preserve CF).
    static constexpr bool kBoolPair[] = {true, false};
    for (const bool is_inc : kBoolPair) {
        const std::uint8_t modrm = is_inc ? 0xC0 : 0xC8;
        const std::vector<std::uint8_t> bytes =
            (size == 1)   ? std::vector<std::uint8_t>{0xFE, modrm}
            : (size == 4) ? std::vector<std::uint8_t>{0xFF, modrm}
                          : std::vector<std::uint8_t>{0x48, 0xFF, modrm};
        Insn insn{};
        expect(decode_vec(bytes, insn) && insn.op == (is_inc ? Op::Inc : Op::Dec) &&
                   insn.dst.size == size,
               "decode inc/dec for flag table");

        for (const U ua : vals) {
            const S sa = static_cast<S>(ua);
            const U exp_res = is_inc ? static_cast<U>(ua + U{1}) : static_cast<U>(ua - U{1});
            const bool exp_of = is_inc ? (sa == kSmax) : (sa == kSmin);
            const bool exp_zf = (exp_res == 0);
            const bool exp_sf = (static_cast<S>(exp_res) < 0);
            const bool exp_pf = indep_parity_even(exp_res);

            const std::uint64_t init_rax =
                (size == 1) ? (0x1122334455667700ULL | static_cast<std::uint64_t>(ua))
                : (size == 4) ? (0x1122334400000000ULL | static_cast<std::uint64_t>(ua))
                              : static_cast<std::uint64_t>(ua);
            const std::uint64_t exp_rax =
                (size == 1) ? ((init_rax & ~0xFFULL) | static_cast<std::uint64_t>(exp_res))
                            : static_cast<std::uint64_t>(exp_res);

            for (const bool init_cf : kBoolPair) {
                CpuState st{};
                st.rip = kBase;
                st.gpr[0] = init_rax;
                st.cf = init_cf;
                st.zf = !exp_zf;
                st.sf = !exp_sf;
                st.of = !exp_of;
                st.pf = !exp_pf;

                Interpreter::execute(st, insn);

                expect(st.cf == init_cf && st.zf == exp_zf && st.sf == exp_sf && st.of == exp_of &&
                           st.pf == exp_pf && st.gpr[0] == exp_rax && st.rip == kBase + insn.length,
                       "interpreter inc/dec flags, CF preservation, and result match oracle");
            }
        }
    }
}

void test_interp_flags_exhaustive() {
    check_flags_for_size<std::uint8_t, std::int8_t>(1);
    check_flags_for_size<std::uint32_t, std::int32_t>(4);
    check_flags_for_size<std::uint64_t, std::int64_t>(8);
}

template <typename U, typename S>
void check_eval_cond_for_size(std::uint8_t size) {
    constexpr S kSmax = std::numeric_limits<S>::max();
    constexpr S kSmin = std::numeric_limits<S>::min();
    const auto vals = make_flag_test_values<U, S>();

    const std::vector<std::uint8_t> bytes =
        (size == 1)   ? std::vector<std::uint8_t>{0x38, 0xC8}
        : (size == 4) ? std::vector<std::uint8_t>{0x39, 0xC8}
                      : std::vector<std::uint8_t>{0x48, 0x39, 0xC8};
    Insn cmp_insn{};
    expect(decode_vec(bytes, cmp_insn) && cmp_insn.op == Op::Cmp && cmp_insn.dst.size == size,
           "decode cmp for eval_cond table");

    for (const U ua : vals) {
        for (const U ub : vals) {
            const S sa = static_cast<S>(ua);
            const S sb = static_cast<S>(ub);
            const U diff = static_cast<U>(ua - ub);
            const bool exp_of = (sb < 0 && sa > kSmax + sb) || (sb > 0 && sa < kSmin + sb);
            const bool exp_sf = (static_cast<S>(diff) < 0);
            const bool exp_pf = indep_parity_even(diff);

            CpuState st{};
            st.gpr[0] = static_cast<std::uint64_t>(ua);
            st.gpr[1] = static_cast<std::uint64_t>(ub);
            Interpreter::execute(st, cmp_insn);

            expect(eval_cond(st, Cond::O) == exp_of && eval_cond(st, Cond::NO) == !exp_of &&
                       eval_cond(st, Cond::B) == (ua < ub) &&
                       eval_cond(st, Cond::AE) == (ua >= ub) &&
                       eval_cond(st, Cond::E) == (ua == ub) &&
                       eval_cond(st, Cond::NE) == (ua != ub) &&
                       eval_cond(st, Cond::BE) == (ua <= ub) &&
                       eval_cond(st, Cond::A) == (ua > ub) &&
                       eval_cond(st, Cond::S) == exp_sf && eval_cond(st, Cond::NS) == !exp_sf &&
                       eval_cond(st, Cond::P) == exp_pf && eval_cond(st, Cond::NP) == !exp_pf &&
                       eval_cond(st, Cond::L) == (sa < sb) && eval_cond(st, Cond::GE) == (sa >= sb) &&
                       eval_cond(st, Cond::LE) == (sa <= sb) &&
                       eval_cond(st, Cond::G) == (sa > sb),
                   "eval_cond matches all 16 signed/unsigned comparisons after cmp");
        }
    }
}

void test_eval_cond_exhaustive() {
    check_eval_cond_for_size<std::uint8_t, std::int8_t>(1);
    check_eval_cond_for_size<std::uint32_t, std::int32_t>(4);
    check_eval_cond_for_size<std::uint64_t, std::int64_t>(8);
}

void test_register_and_memory_writes() {
    Insn insn{};
    CpuState st{};
    std::uint32_t mem32 = 0x80000001U;
    std::uint8_t mem8 = 0x99U;

    // 32-bit destinations zero the upper 32 bits.
    (void)decode_vec({0x89, 0xC8}, insn);  // mov eax, ecx
    st = CpuState{};
    st.gpr[0] = 0xDEADBEEF12345678ULL;
    st.gpr[1] = 0xCAFEBABE00000042ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x0000000000000042ULL, "32-bit mov zeroes upper half");

    (void)decode_vec({0x44, 0x8B, 0x01}, insn);  // mov r8d, dword [rcx]
    st = CpuState{};
    st.gpr[1] = reinterpret_cast<std::uintptr_t>(&mem32);
    st.gpr[8] = 0xFFFFFFFFFFFFFFFFULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[8] == 0x0000000080000001ULL, "32-bit load into r8d zeroes upper half");

    (void)decode_vec({0x41, 0xB9, 0x78, 0x56, 0x34, 0x82}, insn);  // mov r9d, 0x82345678
    st = CpuState{};
    st.gpr[9] = 0x1122334455667788ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[9] == 0x0000000082345678ULL, "32-bit B8+r into r9d zeroes upper half");

    (void)decode_vec({0x0F, 0xB6, 0xC1}, insn);  // movzx eax, cl
    st = CpuState{};
    st.gpr[0] = 0xFFFFFFFFFFFFFFFFULL;
    st.gpr[1] = 0xABCDULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000000000CDULL, "32-bit movzx zeroes upper half");

    (void)decode_vec({0x0F, 0xBE, 0xC1}, insn);  // movsx eax, cl
    st = CpuState{};
    st.gpr[0] = 0xFFFFFFFF00000000ULL;
    st.gpr[1] = 0x80ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000FFFFFF80ULL, "32-bit movsx zeroes upper half");

    (void)decode_vec({0x8D, 0x44, 0x51, 0x10}, insn);  // lea eax, [rcx + rdx*2 + 0x10]
    st = CpuState{};
    st.gpr[0] = 0xFFFFFFFF00000000ULL;
    st.gpr[1] = 0x100000000ULL;
    st.gpr[2] = 0x20ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x0000000000000050ULL, "32-bit lea zeroes upper half");

    (void)decode_vec({0x41, 0xFF, 0xC7}, insn);  // inc r15d
    st = CpuState{};
    st.gpr[15] = 0xDEADBEEF00000000ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[15] == 0x0000000000000001ULL, "32-bit inc zeroes upper half");

    (void)decode_vec({0xFF, 0xC8}, insn);  // dec eax
    st = CpuState{};
    st.gpr[0] = 0xDEADBEEF00000000ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x00000000FFFFFFFFULL, "32-bit dec zeroes upper half");

    (void)decode_vec({0x31, 0xC0}, insn);  // xor eax, eax
    st = CpuState{};
    st.gpr[0] = 0xDEADBEEF12345678ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0ULL, "32-bit xor eax, eax zeroes upper half");

    // 8-bit writes preserve bits 8..63.
    (void)decode_vec({0x40, 0x88, 0xCC}, insn);  // mov spl, cl
    st = CpuState{};
    st.gpr[4] = 0x1122334455667788ULL;
    st.gpr[1] = 0xABCDULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[4] == 0x11223344556677CDULL, "8-bit mov spl, cl keeps bits 8..63");

    (void)decode_vec({0x41, 0xC6, 0xC7, 0xEF}, insn);  // mov r15b, 0xEF
    st = CpuState{};
    st.gpr[15] = 0x123456789ABCDEF0ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[15] == 0x123456789ABCDEEFULL, "8-bit C6 into r15b keeps bits 8..63");

    (void)decode_vec({0x8A, 0x01}, insn);  // mov al, byte [rcx]
    st = CpuState{};
    st.gpr[0] = 0xAABBCCDDEEFF0011ULL;
    st.gpr[1] = reinterpret_cast<std::uintptr_t>(&mem8);
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0xAABBCCDDEEFF0099ULL, "8-bit memory load into al keeps bits 8..63");

    (void)decode_vec({0x04, 0x10}, insn);  // add al, 0x10
    st = CpuState{};
    st.gpr[0] = 0x11223344556677F8ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[0] == 0x1122334455667708ULL && st.cf,
           "8-bit add wrap does not carry into bits 8..63");

    (void)decode_vec({0x41, 0xFE, 0xC1}, insn);  // inc r9b
    st = CpuState{};
    st.gpr[9] = 0x11223344556677FFULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[9] == 0x1122334455667700ULL, "8-bit inc wrap keeps bits 8..63");

    (void)decode_vec({0x41, 0xFE, 0xC9}, insn);  // dec r9b
    st = CpuState{};
    st.gpr[9] = 0x1122334455667700ULL;
    Interpreter::execute(st, insn);
    expect(st.gpr[9] == 0x11223344556677FFULL, "8-bit dec borrow keeps bits 8..63");

    // Memory stores write exactly `size` bytes; neighboring sentinel bytes must be untouched.
    std::array<std::uint8_t, 24> baseline{};
    for (std::size_t k = 0; k < baseline.size(); ++k) {
        baseline[k] = static_cast<std::uint8_t>(0x10U + k);
    }
    const auto run_mem_store = [&](const std::vector<std::uint8_t>& code, std::uint64_t rdx,
                                   std::size_t expected_size, const std::vector<std::uint8_t>& expected_bytes,
                                   const char* label) {
        std::array<std::uint8_t, 24> buf = baseline;
        Insn store_insn{};
        expect(decode_vec(code, store_insn) && store_insn.dst.size == expected_size, label);
        CpuState ms{};
        ms.gpr[static_cast<int>(Reg::rcx)] = reinterpret_cast<std::uintptr_t>(buf.data() + 8);
        ms.gpr[static_cast<int>(Reg::rdx)] = rdx;
        Interpreter::execute(ms, store_insn);
        const bool prefix_ok = std::memcmp(buf.data(), baseline.data(), 8) == 0;
        const bool payload_ok = std::memcmp(buf.data() + 8, expected_bytes.data(), expected_size) == 0;
        const bool suffix_ok =
            std::memcmp(buf.data() + 8 + expected_size, baseline.data() + 8 + expected_size,
                        buf.size() - 8 - expected_size) == 0;
        expect(prefix_ok && payload_ok && suffix_ok, label);
    };

    run_mem_store({0x88, 0x11}, 0xAABBCCDDEEFF0042ULL, 1, {0x42}, "mem store 1B mov [rcx], dl");
    run_mem_store({0xC6, 0x01, 0x77}, 0, 1, {0x77}, "mem store 1B mov byte [rcx], imm8");
    run_mem_store({0x80, 0x01, 0x05}, 0, 1, {0x1D}, "mem store 1B add byte [rcx], 5");
    run_mem_store({0xFE, 0x01}, 0, 1, {0x19}, "mem store 1B inc byte [rcx]");
    run_mem_store({0xFE, 0x09}, 0, 1, {0x17}, "mem store 1B dec byte [rcx]");

    run_mem_store({0x89, 0x11}, 0x1122334455667788ULL, 4, {0x88, 0x77, 0x66, 0x55},
                  "mem store 4B mov [rcx], edx");
    run_mem_store({0xC7, 0x01, 0xAA, 0xBB, 0xCC, 0xDD}, 0, 4, {0xAA, 0xBB, 0xCC, 0xDD},
                  "mem store 4B mov dword [rcx], imm32");
    run_mem_store({0x29, 0x11}, 0x01010101ULL, 4, {0x17, 0x18, 0x19, 0x1A},
                  "mem store 4B sub [rcx], edx");
    run_mem_store({0xFF, 0x01}, 0, 4, {0x19, 0x19, 0x1A, 0x1B}, "mem store 4B inc dword [rcx]");

    run_mem_store({0x48, 0x89, 0x11}, 0x0102030405060708ULL, 8,
                  {0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01},
                  "mem store 8B mov [rcx], rdx");
    run_mem_store({0x48, 0xC7, 0x01, 0xFE, 0xFF, 0xFF, 0xFF}, 0, 8,
                  {0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},
                  "mem store 8B mov qword [rcx], -2 sign-extended");
    run_mem_store({0x48, 0x31, 0x11}, 0x00FF00FF00FF00FFULL, 8,
                  {0xE7, 0x19, 0xE5, 0x1B, 0xE3, 0x1D, 0xE1, 0x1F},
                  "mem store 8B xor [rcx], rdx");
    run_mem_store({0x48, 0xFF, 0x09}, 0, 8, {0x17, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F},
                  "mem store 8B dec qword [rcx]");

    // push writes exact 8 bytes at [rsp - 8] and pop restores rsp without touching neighbors.
    std::array<std::uint8_t, 24> stack_buf = baseline;
    Insn push_insn{};
    Insn pop_insn{};
    expect(decode_vec({0x41, 0x52}, push_insn) && decode_vec({0x5B}, pop_insn),
           "decode push r10 / pop rbx");
    CpuState ps{};
    const std::uint64_t initial_rsp = reinterpret_cast<std::uintptr_t>(stack_buf.data() + 16);
    ps.gpr[static_cast<int>(Reg::rsp)] = initial_rsp;
    ps.gpr[static_cast<int>(Reg::r10)] = 0x0807060504030201ULL;
    Interpreter::execute(ps, push_insn);
    static constexpr std::uint8_t kExpectedPush[8] = {
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
    };
    expect(ps.gpr[static_cast<int>(Reg::rsp)] == initial_rsp - 8 &&
               std::memcmp(stack_buf.data(), baseline.data(), 8) == 0 &&
               std::memcmp(stack_buf.data() + 8, kExpectedPush, 8) == 0 &&
               std::memcmp(stack_buf.data() + 16, baseline.data() + 16, 8) == 0,
           "push writes exact 8 bytes at [rsp - 8] leaving neighbors untouched");
    Interpreter::execute(ps, pop_insn);
    expect(ps.gpr[static_cast<int>(Reg::rsp)] == initial_rsp &&
               ps.gpr[static_cast<int>(Reg::rbx)] == 0x0807060504030201ULL,
           "pop reads pushed qword and restores rsp");
}

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void append_cv_record(std::vector<std::uint8_t>& out, std::uint16_t kind,
                      const std::vector<std::uint8_t>& payload, bool pad4 = true) {
    const std::size_t raw_total = 4U + payload.size();
    const std::size_t pad = pad4 ? ((4U - (raw_total % 4U)) % 4U) : 0U;
    const std::uint16_t rec_len = static_cast<std::uint16_t>(2U + payload.size() + pad);
    append_u16(out, rec_len);
    append_u16(out, kind);
    out.insert(out.end(), payload.begin(), payload.end());
    for (std::size_t i = 0; i < pad; ++i) {
        out.push_back(0U);
    }
}

void append_s_pub32(std::vector<std::uint8_t>& out, std::uint32_t flags, std::uint16_t section,
                    std::uint32_t offset, std::string_view name, bool pad4 = true) {
    std::vector<std::uint8_t> payload;
    payload.reserve(10U + name.size() + 1U);
    append_u32(payload, flags);
    append_u32(payload, offset);
    append_u16(payload, section);
    payload.insert(payload.end(), name.begin(), name.end());
    payload.push_back('\0');
    append_cv_record(out, 0x110EU, payload, pad4);
}

std::vector<std::uint8_t> make_pdb_info_stream(const PdbGuidAge& ga, std::size_t total_size = 28U) {
    std::vector<std::uint8_t> s(total_size < 28U ? 28U : total_size, 0U);
    put32(s, 0U, 20000404U);
    put32(s, 4U, 0x12345678U);
    put32(s, 8U, ga.age);
    std::memcpy(s.data() + 12U, ga.guid.data(), 16U);
    return s;
}

std::vector<std::uint8_t> make_dbi_stream(std::int32_t version_signature,
                                          std::uint16_t sym_record_stream, std::uint32_t age = 1U,
                                          std::size_t total_size = 64U) {
    std::vector<std::uint8_t> s(total_size < 64U ? 64U : total_size, 0U);
    put32(s, 0U, static_cast<std::uint32_t>(version_signature));
    put32(s, 4U, 19990903U);
    put32(s, 8U, age);
    put16(s, 12U, 0xFFFFU);
    put16(s, 16U, 0xFFFFU);
    put16(s, 20U, sym_record_stream);
    put16(s, 58U, 0x8664U);
    return s;
}

struct SyntheticMsfStream {
    bool empty = false;
    std::vector<std::uint8_t> data;
};

struct BuiltMsf {
    std::vector<std::uint8_t> bytes;
    std::uint32_t block_size = 0;
    std::uint32_t num_blocks = 0;
    std::uint32_t block_map_addr = 0;
    std::vector<std::uint32_t> dir_blocks;
    std::vector<std::size_t> dir_stream_size_offsets;
    std::vector<std::vector<std::size_t>> dir_stream_block_offsets;
    std::vector<std::vector<std::uint32_t>> stream_blocks;
};

std::size_t msf_dir_file_off(const BuiltMsf& m, std::size_t dir_off) {
    const std::size_t blk_idx = dir_off / m.block_size;
    const std::size_t in_blk = dir_off % m.block_size;
    return static_cast<std::size_t>(m.dir_blocks[blk_idx]) * m.block_size + in_blk;
}

BuiltMsf build_synthetic_msf(std::uint32_t block_size,
                             const std::vector<SyntheticMsfStream>& streams) {
    BuiltMsf out;
    out.block_size = block_size;
    out.block_map_addr = 3U;

    const std::uint32_t num_streams = static_cast<std::uint32_t>(streams.size());
    std::vector<std::uint32_t> stream_block_counts(streams.size(), 0U);
    std::vector<std::size_t> active_streams;
    std::uint32_t total_stream_blocks = 0U;
    for (std::size_t i = 0; i < streams.size(); ++i) {
        if (!streams[i].empty && !streams[i].data.empty()) {
            const std::uint32_t cnt = static_cast<std::uint32_t>(
                (streams[i].data.size() + block_size - 1U) / block_size);
            stream_block_counts[i] = cnt;
            total_stream_blocks += cnt;
            active_streams.push_back(i);
        }
    }

    const std::uint32_t dir_bytes = 4U + 4U * num_streams + 4U * total_stream_blocks;
    const std::uint32_t num_dir_blocks = (dir_bytes + block_size - 1U) / block_size;
    const std::uint32_t num_map_blocks = (num_dir_blocks * 4U + block_size - 1U) / block_size;
    const std::uint32_t needed_blocks = num_dir_blocks + total_stream_blocks;

    // Skip superblock (0), FPM1/FPM2 intervals, and the contiguous block map.
    const std::uint32_t fpm_interval = block_size * 8U;
    const std::uint32_t pool_target = needed_blocks + 4U;
    std::vector<std::uint32_t> pool;
    pool.reserve(pool_target);
    std::uint32_t cand = out.block_map_addr + num_map_blocks;
    while (pool.size() < pool_target) {
        const std::uint32_t mod = cand % fpm_interval;
        if (mod != 1U && mod != 2U) {
            pool.push_back(cand);
        }
        ++cand;
    }

    // Even slots then odd slots ensure multi-block streams and directories are non-contiguous,
    // leaving unused free blocks so the free block map contains both allocated and free bits.
    std::vector<std::uint32_t> alloc_order;
    alloc_order.reserve(needed_blocks);
    for (std::size_t i = 0; i < pool.size() && alloc_order.size() < needed_blocks; i += 2U) {
        alloc_order.push_back(pool[i]);
    }
    for (std::size_t i = 1U; i < pool.size() && alloc_order.size() < needed_blocks; i += 2U) {
        alloc_order.push_back(pool[i]);
    }

    out.num_blocks = pool.back() + 1U;
    out.bytes.assign(static_cast<std::size_t>(out.num_blocks) * block_size, 0U);

    out.dir_blocks.resize(num_dir_blocks);
    out.stream_blocks.resize(streams.size());
    for (const std::size_t i : active_streams) {
        out.stream_blocks[i].resize(stream_block_counts[i]);
    }

    std::size_t next_alloc = 0;
    std::uint32_t dir_assigned = 0;
    std::vector<std::uint32_t> stream_assigned(streams.size(), 0U);
    while (next_alloc < needed_blocks) {
        for (const std::size_t i : active_streams) {
            if (stream_assigned[i] < stream_block_counts[i]) {
                out.stream_blocks[i][stream_assigned[i]++] = alloc_order[next_alloc++];
            }
        }
        if (dir_assigned < num_dir_blocks) {
            out.dir_blocks[dir_assigned++] = alloc_order[next_alloc++];
        }
    }

    static constexpr std::uint8_t kMagic[32] = {
        'M', 'i', 'c', 'r', 'o', 's', 'o', 'f', 't', ' ', 'C', '/', 'C', '+', '+', ' ',
        'M', 'S', 'F', ' ', '7', '.', '0', '0', '\r', '\n', 0x1A, 'D', 'S', 0x00, 0x00, 0x00,
    };
    std::memcpy(out.bytes.data(), kMagic, sizeof(kMagic));
    put32(out.bytes, 32U, block_size);
    put32(out.bytes, 36U, 1U);
    put32(out.bytes, 40U, out.num_blocks);
    put32(out.bytes, 44U, dir_bytes);
    put32(out.bytes, 48U, 0U);
    put32(out.bytes, 52U, out.block_map_addr);

    for (const std::size_t i : active_streams) {
        const auto& s = streams[i];
        std::size_t copied = 0;
        for (const std::uint32_t blk : out.stream_blocks[i]) {
            const std::size_t rem = s.data.size() - copied;
            const std::size_t chunk = rem < block_size ? rem : block_size;
            std::memcpy(out.bytes.data() + static_cast<std::size_t>(blk) * block_size,
                        s.data.data() + copied, chunk);
            copied += chunk;
        }
    }

    std::vector<std::uint8_t> dir(dir_bytes, 0U);
    put32(dir, 0U, num_streams);
    out.dir_stream_size_offsets.resize(streams.size());
    out.dir_stream_block_offsets.resize(streams.size());
    for (std::size_t i = 0; i < streams.size(); ++i) {
        const std::size_t off = 4U + i * 4U;
        out.dir_stream_size_offsets[i] = off;
        const std::uint32_t sz = streams[i].empty
                                     ? 0xFFFFFFFFU
                                     : static_cast<std::uint32_t>(streams[i].data.size());
        put32(dir, off, sz);
    }
    std::size_t pos = 4U + static_cast<std::size_t>(num_streams) * 4U;
    for (std::size_t i = 0; i < streams.size(); ++i) {
        for (const std::uint32_t blk : out.stream_blocks[i]) {
            out.dir_stream_block_offsets[i].push_back(pos);
            put32(dir, pos, blk);
            pos += 4U;
        }
    }

    std::size_t dir_copied = 0;
    for (const std::uint32_t blk : out.dir_blocks) {
        const std::size_t rem = dir.size() - dir_copied;
        const std::size_t chunk = rem < block_size ? rem : block_size;
        std::memcpy(out.bytes.data() + static_cast<std::size_t>(blk) * block_size,
                    dir.data() + dir_copied, chunk);
        dir_copied += chunk;
    }

    const std::size_t map_off = static_cast<std::size_t>(out.block_map_addr) * block_size;
    for (std::size_t i = 0; i < out.dir_blocks.size(); ++i) {
        put32(out.bytes, map_off + i * 4U, out.dir_blocks[i]);
    }

    std::vector<bool> used(out.num_blocks, false);
    used[0] = true;
    for (std::uint32_t base = 0; base < out.num_blocks; base += fpm_interval) {
        if (base + 1U < out.num_blocks) {
            used[base + 1U] = true;
        }
        if (base + 2U < out.num_blocks) {
            used[base + 2U] = true;
        }
    }
    for (std::uint32_t b = 0; b < num_map_blocks; ++b) {
        used[out.block_map_addr + b] = true;
    }
    for (const std::uint32_t blk : out.dir_blocks) {
        used[blk] = true;
    }
    for (const auto& blks : out.stream_blocks) {
        for (const std::uint32_t blk : blks) {
            used[blk] = true;
        }
    }
    for (std::uint32_t base = 0; base < out.num_blocks; base += fpm_interval) {
        for (const std::uint32_t fpm_offset : {1U, 2U}) {
            if (base + fpm_offset >= out.num_blocks) {
                continue;
            }
            const std::size_t fpm_byte_off =
                static_cast<std::size_t>(base + fpm_offset) * block_size;
            std::memset(out.bytes.data() + fpm_byte_off, 0xFF, block_size);
            for (std::uint32_t rel = 0; rel < fpm_interval && base + rel < out.num_blocks; ++rel) {
                if (used[base + rel]) {
                    out.bytes[fpm_byte_off + (rel / 8U)] &=
                        static_cast<std::uint8_t>(~(1U << (rel % 8U)));
                }
            }
        }
    }

    return out;
}

std::vector<std::uint8_t> make_synthetic_pe_with_codeview(
    const std::array<std::uint8_t, 16>& guid, std::uint32_t age, std::string_view pdb_path) {
    std::vector<std::uint8_t> f = make_base_synthetic_pe();
    f.resize(0x800, 0U);
    put16(f, 0x46, 3);
    const std::size_t opt = 0x58;
    put32(f, opt + 56, 0x4000);
    put32(f, opt + 112 + 6 * 8, 0x3000);
    put32(f, opt + 112 + 6 * 8 + 4, 56);

    const std::size_t sec3 = opt + 0xF0 + 2U * 40U;
    std::memcpy(f.data() + sec3, ".rdata", 6);
    put32(f, sec3 + 8, 0x100);
    put32(f, sec3 + 12, 0x3000);
    put32(f, sec3 + 16, 0x200);
    put32(f, sec3 + 20, 0x600);
    put32(f, sec3 + 36, 0x40000040);

    // Entry 0: non-CodeView entry (IMAGE_DEBUG_TYPE_VC_FEATURE = 12) must be skipped.
    put32(f, 0x600 + 12, 12U);

    // Entry 1: CodeView RSDS entry pointing to raw file offset 0x640.
    const std::uint32_t rsds_size = static_cast<std::uint32_t>(24U + pdb_path.size() + 1U);
    put32(f, 0x61C + 12, 2U);
    put32(f, 0x61C + 16, rsds_size);
    put32(f, 0x61C + 20, 0x3040U);
    put32(f, 0x61C + 24, 0x640U);

    std::memcpy(f.data() + 0x640, "RSDS", 4);
    std::memcpy(f.data() + 0x644, guid.data(), 16);
    put32(f, 0x654, age);
    if (!pdb_path.empty()) {
        std::memcpy(f.data() + 0x658, pdb_path.data(), pdb_path.size());
    }
    f[0x658 + pdb_path.size()] = '\0';
    return f;
}

bool has_non_contiguous_blocks(const std::vector<std::uint32_t>& blocks) {
    for (std::size_t i = 1U; i < blocks.size(); ++i) {
        if (blocks[i] != blocks[i - 1U] + 1U) {
            return true;
        }
    }
    return false;
}

void test_pdb_reader() {
    const PdbGuidAge expected_ga{
        {0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
         0x98, 0xA9, 0xBA, 0xCB, 0xDC, 0xED, 0xFE, 0x0F},
        3U,
    };

    // 1. Extended PE CodeView RSDS parsing and rejections.
    const std::string expected_pdb_path = "C:\\WSE2\\mb_warband_wse2_x64.pdb";
    const std::vector<std::uint8_t> pe_cv =
        make_synthetic_pe_with_codeview(expected_ga.guid, expected_ga.age, expected_pdb_path);
    PeImage pe_img;
    PeCodeView cv;
    std::string err;
    expect(parse_pe(pe_cv.data(), pe_cv.size(), pe_img, &err) && pe_img.sections.size() == 3U &&
               pe_img.debug_rva == 0x3000U && pe_img.debug_size == 56U,
           "parse_pe reads data directory 6 and .rdata section");
    expect(read_pe_codeview(pe_cv.data(), pe_cv.size(), pe_img, cv, &err) &&
               cv.guid == expected_ga.guid && cv.age == expected_ga.age &&
               cv.pdb_path == expected_pdb_path,
           "read_pe_codeview extracts RSDS GUID, age and PDB path");

    {
        const std::vector<std::uint8_t> base_pe = make_base_synthetic_pe();
        PeImage base_img;
        expect(parse_pe(base_pe.data(), base_pe.size(), base_img, &err) &&
                   !read_pe_codeview(base_pe.data(), base_pe.size(), base_img, cv, &err) &&
                   !err.empty(),
               "read_pe_codeview rejects PE without a debug directory");
    }
    {
        err.clear();
        expect(!read_pe_codeview(nullptr, 0U, pe_img, cv, &err) && !err.empty(),
               "read_pe_codeview rejects empty buffer");
    }
    {
        std::vector<std::uint8_t> no_cv = pe_cv;
        put32(no_cv, 0x61C + 12, 12U);
        err.clear();
        expect(!read_pe_codeview(no_cv.data(), no_cv.size(), pe_img, cv, &err) && !err.empty(),
               "read_pe_codeview rejects debug directory with no CodeView entry");
    }
    {
        std::vector<std::uint8_t> wrong_sig = pe_cv;
        std::memcpy(wrong_sig.data() + 0x640, "NB10", 4);
        err.clear();
        expect(!read_pe_codeview(wrong_sig.data(), wrong_sig.size(), pe_img, cv, &err) &&
                   !err.empty(),
               "read_pe_codeview rejects non-RSDS CodeView signature");
    }
    for (const std::uint32_t bad_len : {3U, 10U, 24U}) {
        std::vector<std::uint8_t> trunc_cv = pe_cv;
        put32(trunc_cv, 0x61C + 16, bad_len);
        err.clear();
        expect(!read_pe_codeview(trunc_cv.data(), trunc_cv.size(), pe_img, cv, &err) &&
                   !err.empty(),
               "read_pe_codeview rejects truncated RSDS record");
    }
    {
        std::vector<std::uint8_t> unterminated = pe_cv;
        put32(unterminated, 0x61C + 16, 28U);
        std::memcpy(unterminated.data() + 0x658, "abcd", 4);
        err.clear();
        expect(!read_pe_codeview(unterminated.data(), unterminated.size(), pe_img, cv, &err) &&
                   !err.empty(),
               "read_pe_codeview rejects unterminated RSDS PDB path");
    }
    {
        std::vector<std::uint8_t> oob_cv = pe_cv;
        put32(oob_cv, 0x61C + 16, 32U);
        put32(oob_cv, 0x61C + 24, 0x7F0U);
        err.clear();
        expect(!read_pe_codeview(oob_cv.data(), oob_cv.size(), pe_img, cv, &err) && !err.empty(),
               "read_pe_codeview rejects CodeView raw range past EOF");
    }
    {
        PeImage bad_dir_img = pe_img;
        bad_dir_img.debug_rva = 0x9000U;
        err.clear();
        expect(!read_pe_codeview(pe_cv.data(), pe_cv.size(), bad_dir_img, cv, &err) &&
                   !err.empty(),
               "read_pe_codeview rejects unbacked debug directory RVA");
    }

    // 2. Synthetic 512-byte MSF PDB: empty streams, multi-block non-contiguous streams and
    //    directory, interleaved non-S_PUB32 records, unaligned RecordLen, and VA resolution.
    std::vector<std::uint8_t> sym512;
    append_cv_record(sym512, 0x110DU, std::vector<std::uint8_t>(16U, 0xABU));  // S_GDATA32
    append_s_pub32(sym512, 2U, 1U, 0x10U, "?smax@@YAHHH@Z", true);
    append_cv_record(sym512, 0x0006U, {});  // RecordLen == 2, zero payload
    append_s_pub32(sym512, 0U, 2U, 0x04U, "__pdata_sym", false);  // unaligned (26 bytes)
    append_cv_record(sym512, 0x1108U, {1U, 0U, 0U, 0U, 'T', '\0'});  // S_UDT
    append_s_pub32(sym512, 1U, 3U, 0x40U, "??_C@_04HIBGFPH@RSDS?$AA@", true);
    append_s_pub32(sym512, 0U, 0U, 0x1234U, "__abs_sym", true);
    append_s_pub32(sym512, 0U, 99U, 0U, "__oob_sec_sym", true);
    for (int k = 0; k < 40; ++k) {
        append_cv_record(sym512, 0x1107U, std::vector<std::uint8_t>(24U, 0x55U));  // S_CONSTANT
    }

    std::vector<SyntheticMsfStream> streams512(140U);
    streams512[0].empty = true;
    streams512[1].data = make_pdb_info_stream(expected_ga, 600U);
    streams512[2].empty = true;
    streams512[3].data = make_dbi_stream(-1, 4U, expected_ga.age, 580U);
    streams512[4].data = sym512;
    for (std::size_t i = 5U; i < streams512.size(); ++i) {
        streams512[i].empty = true;
    }

    const BuiltMsf msf512 = build_synthetic_msf(512U, streams512);
    expect(msf512.dir_blocks.size() >= 2U && has_non_contiguous_blocks(msf512.dir_blocks) &&
               msf512.stream_blocks[1].size() >= 2U &&
               msf512.stream_blocks[3].size() >= 2U &&
               msf512.stream_blocks[4].size() >= 3U &&
               has_non_contiguous_blocks(msf512.stream_blocks[4]),
           "synthetic 512B MSF spans non-contiguous directory and stream blocks");

    std::vector<PdbPublic> publics;
    PdbGuidAge ga;
    expect(read_pdb_publics(msf512.bytes.data(), msf512.bytes.size(), publics, &ga, &err) &&
               ga.guid == expected_ga.guid && ga.age == expected_ga.age,
           "read_pdb_publics extracts matching GUID/age from stream 1 across 512B blocks");
    expect(publics.size() == 5U &&
               publics[0].name == "?smax@@YAHHH@Z" && publics[0].section == 1U &&
               publics[0].offset == 0x10U && publics[0].flags == 2U &&
               publics[1].name == "__pdata_sym" && publics[1].section == 2U &&
               publics[1].offset == 0x04U && publics[1].flags == 0U &&
               publics[2].name == "??_C@_04HIBGFPH@RSDS?$AA@" && publics[2].section == 3U &&
               publics[2].offset == 0x40U && publics[2].flags == 1U &&
               publics[3].name == "__abs_sym" && publics[3].section == 0U &&
               publics[4].name == "__oob_sec_sym" && publics[4].section == 99U,
           "read_pdb_publics collects S_PUB32 records and honours exact RecordLen");

    expect(pdb_public_va(publics, "?smax@@YAHHH@Z", pe_img.sections, pe_img.image_base) ==
                   0x140001010ULL &&
               pdb_public_va(publics, "__pdata_sym", pe_img.sections, pe_img.image_base) ==
                   0x140002004ULL &&
               pdb_public_va(publics, "??_C@_04HIBGFPH@RSDS?$AA@", pe_img.sections,
                             pe_img.image_base) == 0x140003040ULL &&
               !pdb_public_va(publics, "?smax", pe_img.sections, pe_img.image_base).has_value() &&
               !pdb_public_va(publics, "missing", pe_img.sections, pe_img.image_base).has_value() &&
               !pdb_public_va(publics, "__abs_sym", pe_img.sections, pe_img.image_base)
                    .has_value() &&
               !pdb_public_va(publics, "__oob_sec_sym", pe_img.sections, pe_img.image_base)
                    .has_value(),
           "pdb_public_va resolves 1-based sections and rejects absent or invalid sections");

    {
        std::vector<PdbPublic> publics_no_info;
        expect(read_pdb_publics(msf512.bytes.data(), msf512.bytes.size(), publics_no_info, nullptr,
                                &err) &&
                   publics_no_info.size() == 5U,
               "read_pdb_publics accepts null PdbGuidAge output pointer");
    }

    // 3. Block size 4096 with multi-block stream and multi-block directory, plus 1024 and 2048.
    {
        std::vector<std::uint8_t> sym4096;
        append_s_pub32(sym4096, 2U, 1U, 0x100U, "_first_4k");
        for (int k = 0; k < 180; ++k) {
            append_cv_record(sym4096, 0x1107U, std::vector<std::uint8_t>(24U, 0x33U));
        }
        append_s_pub32(sym4096, 0U, 3U, 0x200U, "_second_4k");

        std::vector<SyntheticMsfStream> streams4096(1105U);
        streams4096[0].empty = true;
        streams4096[1].data = make_pdb_info_stream(expected_ga);
        streams4096[2].empty = true;
        streams4096[3].data = make_dbi_stream(-1, 4U, expected_ga.age);
        streams4096[4].data = sym4096;
        for (std::size_t i = 5U; i < streams4096.size(); ++i) {
            streams4096[i].empty = true;
        }
        const BuiltMsf msf4096 = build_synthetic_msf(4096U, streams4096);
        expect(msf4096.dir_blocks.size() >= 2U && msf4096.stream_blocks[4].size() >= 2U &&
                   read_pdb_publics(msf4096.bytes.data(), msf4096.bytes.size(), publics, &ga,
                                    &err) &&
                   publics.size() == 2U && publics[0].name == "_first_4k" &&
                   publics[1].name == "_second_4k" && ga.guid == expected_ga.guid,
               "read_pdb_publics handles 4096-byte blocks with multi-block stream and directory");

        for (const std::uint32_t bs : {1024U, 2048U}) {
            std::vector<SyntheticMsfStream> streams_mid(5U);
            streams_mid[0].empty = true;
            streams_mid[1].data = make_pdb_info_stream(expected_ga);
            streams_mid[2].empty = true;
            streams_mid[3].data = make_dbi_stream(-1, 4U, expected_ga.age);
            append_s_pub32(streams_mid[4].data, 2U, 1U, 0x20U, "_mid_bs");
            const BuiltMsf msf_mid = build_synthetic_msf(bs, streams_mid);
            expect(read_pdb_publics(msf_mid.bytes.data(), msf_mid.bytes.size(), publics, &ga,
                                    &err) &&
                       publics.size() == 1U && publics[0].name == "_mid_bs",
                   "read_pdb_publics handles 1024- and 2048-byte block sizes");
        }
    }

    // 4. Multi-block block map (512B blocks, >128 directory blocks => >1 block-map block).
    {
        std::vector<SyntheticMsfStream> streams_map(16500U);
        streams_map[0].empty = true;
        streams_map[1].data = make_pdb_info_stream(expected_ga);
        streams_map[2].empty = true;
        streams_map[3].data = make_dbi_stream(-1, 4U, expected_ga.age);
        append_s_pub32(streams_map[4].data, 2U, 1U, 0x80U, "_multi_map");
        for (std::size_t i = 5U; i < streams_map.size(); ++i) {
            streams_map[i].empty = true;
        }
        const BuiltMsf msf_map = build_synthetic_msf(512U, streams_map);
        expect(msf_map.dir_blocks.size() > 128U &&
                   read_pdb_publics(msf_map.bytes.data(), msf_map.bytes.size(), publics, &ga,
                                    &err) &&
                   publics.size() == 1U && publics[0].name == "_multi_map" &&
                   ga.age == expected_ga.age,
               "read_pdb_publics handles a block map spanning multiple blocks");
    }

    // 5. Empty SymRecordStream (both 0xFFFFFFFF and zero-byte stream) yields 0 publics cleanly.
    {
        std::vector<SyntheticMsfStream> empty_sym_streams(5U);
        empty_sym_streams[0].empty = true;
        empty_sym_streams[1].data = make_pdb_info_stream(expected_ga);
        empty_sym_streams[2].empty = true;
        empty_sym_streams[3].data = make_dbi_stream(-1, 4U, expected_ga.age);
        empty_sym_streams[4].empty = true;
        const BuiltMsf msf_empty_ff = build_synthetic_msf(512U, empty_sym_streams);
        expect(read_pdb_publics(msf_empty_ff.bytes.data(), msf_empty_ff.bytes.size(), publics,
                                &ga, &err) &&
                   publics.empty() && ga.guid == expected_ga.guid,
               "read_pdb_publics accepts empty (0xFFFFFFFF) SymRecordStream");

        empty_sym_streams[4].empty = false;
        const BuiltMsf msf_empty_0 = build_synthetic_msf(512U, empty_sym_streams);
        expect(read_pdb_publics(msf_empty_0.bytes.data(), msf_empty_0.bytes.size(), publics, &ga,
                                &err) &&
                   publics.empty(),
               "read_pdb_publics accepts zero-byte SymRecordStream");
    }

    // 6. Rejections: every malformed MSF, DBI and CodeView case returns false with an error.
    const auto expect_pdb_reject = [&](const std::uint8_t* ptr, std::size_t len,
                                       const char* label) {
        std::vector<PdbPublic> out = {{"stale", 1U, 0U, 0U}};
        PdbGuidAge out_ga{};
        out_ga.age = 999U;
        std::string rej_err;
        const bool ok = read_pdb_publics(ptr, len, out, &out_ga, &rej_err);
        expect(!ok && out.empty() && out_ga.age == 0U && !rej_err.empty(), label);
    };

    std::vector<SyntheticMsfStream> base_streams(5U);
    base_streams[0].empty = true;
    base_streams[1].data = make_pdb_info_stream(expected_ga);
    base_streams[2].empty = true;
    base_streams[3].data = make_dbi_stream(-1, 4U, expected_ga.age);
    append_s_pub32(base_streams[4].data, 2U, 1U, 0x0U, "_ok");
    const BuiltMsf base_msf = build_synthetic_msf(512U, base_streams);

    expect_pdb_reject(nullptr, 0U, "read_pdb_publics rejects null buffer");
    expect_pdb_reject(base_msf.bytes.data(), 55U,
                      "read_pdb_publics rejects truncated superblock");

    {
        auto bad = base_msf.bytes;
        bad[0] = 'X';
        expect_pdb_reject(bad.data(), bad.size(), "read_pdb_publics rejects bad MSF magic");
    }
    for (const std::uint32_t bad_bs : {0U, 256U, 1536U, 8192U}) {
        auto bad = base_msf.bytes;
        put32(bad, 32U, bad_bs);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects unsupported block size");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, 40U, 0U);
        expect_pdb_reject(bad.data(), bad.size(), "read_pdb_publics rejects zero block count");
    }
    {
        auto bad = base_msf.bytes;
        bad.pop_back();
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects NumBlocks * BlockSize > size");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, 44U, 3U);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects NumDirectoryBytes < 4");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, 52U, base_msf.num_blocks);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects BlockMapAddr past end");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, static_cast<std::size_t>(base_msf.block_map_addr) * base_msf.block_size,
              base_msf.num_blocks);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects directory block index past end");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, msf_dir_file_off(base_msf, base_msf.dir_stream_block_offsets[4][0]),
              base_msf.num_blocks);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects stream block index past end");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, msf_dir_file_off(base_msf, base_msf.dir_stream_size_offsets[4]), 513U);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects stream size larger than its blocks");
    }
    {
        auto bad = base_msf.bytes;
        put32(bad, msf_dir_file_off(base_msf, base_msf.dir_stream_size_offsets[4]), 0xFFFFFFFEU);
        expect_pdb_reject(bad.data(), bad.size(),
                          "read_pdb_publics rejects stream size larger than file");
    }
    {
        auto bad_streams = base_streams;
        bad_streams[1].data.resize(27U);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects truncated PDB info stream");
    }
    {
        auto bad_streams = base_streams;
        bad_streams[3].data.resize(63U);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects truncated DBI stream header");
    }
    {
        auto bad_streams = base_streams;
        bad_streams[3].data = make_dbi_stream(0, 4U, expected_ga.age);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects DBI with bad VersionSignature");
    }
    for (const std::uint16_t bad_sym_idx : {std::uint16_t{5U}, std::uint16_t{0xFFFFU}}) {
        auto bad_streams = base_streams;
        bad_streams[3].data = make_dbi_stream(-1, bad_sym_idx, expected_ga.age);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects SymRecordStream index out of range");
    }
    for (const std::size_t tail : {1U, 2U, 3U}) {
        auto bad_streams = base_streams;
        bad_streams[4].data.insert(bad_streams[4].data.end(), tail, 0x01U);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects truncated trailing CodeView header");
    }
    {
        auto bad_streams = base_streams;
        append_u16(bad_streams[4].data, 1U);  // RecordLen < 2
        append_u16(bad_streams[4].data, 0x110EU);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects CodeView RecordLen < 2");
    }
    {
        auto bad_streams = base_streams;
        append_u16(bad_streams[4].data, 10U);  // payload 8 < 10 required for S_PUB32
        append_u16(bad_streams[4].data, 0x110EU);
        bad_streams[4].data.insert(bad_streams[4].data.end(), 8U, 0U);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects truncated S_PUB32 fields");
    }
    {
        auto bad_streams = base_streams;
        append_u16(bad_streams[4].data, 14U);  // 2 + 10 fixed + 2 non-NUL name bytes
        append_u16(bad_streams[4].data, 0x110EU);
        append_u32(bad_streams[4].data, 2U);
        append_u32(bad_streams[4].data, 0U);
        append_u16(bad_streams[4].data, 1U);
        bad_streams[4].data.push_back('a');
        bad_streams[4].data.push_back('b');
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects unterminated S_PUB32 name");
    }
    for (const std::uint16_t rec_kind : {std::uint16_t{0x110EU}, std::uint16_t{0x110DU}}) {
        auto bad_streams = base_streams;
        append_u16(bad_streams[4].data, 0x20U);
        append_u16(bad_streams[4].data, rec_kind);
        bad_streams[4].data.insert(bad_streams[4].data.end(), 12U, 0U);
        const BuiltMsf bad = build_synthetic_msf(512U, bad_streams);
        expect_pdb_reject(bad.bytes.data(), bad.bytes.size(),
                          "read_pdb_publics rejects CodeView record length past stream");
    }
}

// --- R1 runtime (`runtime.h`): plain C++ functions stand in for translated ones -------------

namespace rt_test {

constexpr std::uint64_t kLeafVa = 0x140010000ULL;
constexpr std::uint64_t kCallerVa = 0x140010100ULL;
constexpr std::uint64_t kSlotVa = 0x1400F0008ULL;

void guest_ret(CpuState* s) {
    std::uint64_t ret = 0;
    std::memcpy(&ret, reinterpret_cast<const void*>(s->gpr[4]), 8);
    s->gpr[4] += 8;
    s->rip = ret;
}

void leaf(CpuState* s) {  // rax = rcx * 3
    s->gpr[0] = s->gpr[1] * 3;
    guest_ret(s);
}

// What the lifter emits for `call [dispatch target]`: push the return VA, flush, call the
// dispatch hook, then check `rip`.
void push_and_hook(CpuState* s, std::uint64_t ret_va, std::uint64_t target, bool import) {
    s->gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s->gpr[4]), &ret_va, 8);
    if (import) {
        s->hooks->import_call(s, target);
    } else {
        s->hooks->dispatch(s, target);
    }
    if (s->rip != ret_va) {
        s->hooks->bad_return(s, ret_va);
    }
}

void caller(CpuState* s) {  // rax = leaf(rcx) + 1 through the dispatcher
    push_and_hook(s, kCallerVa + 0x10, kLeafVa, false);
    s->gpr[0] += 1;
    guest_ret(s);
}

}  // namespace rt_test

void test_runtime_dispatch() {
    using namespace rt_test;
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    const FnRow rows[] = {{kCallerVa, &caller}, {kLeafVa, &leaf}, {kCallerVa, &leaf}};
    rt.add_table(rows, 3);
    expect(rt.function_count() == 2, "runtime: duplicate VAs collapse to one row");
    expect(rt.find(kLeafVa) == &leaf && rt.find(kCallerVa) == &caller,
           "runtime: unsorted rows sort; the first function of a duplicate VA wins");
    expect(rt.find(kLeafVa + 1) == nullptr && rt.find(0) == nullptr && rt.find(~0ULL) == nullptr,
           "runtime: VAs between, below and above the table are not found");

    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    s.gpr[1] = 14;
    const std::uint64_t rsp0 = s.gpr[4];
    expect(rt.run(s, kCallerVa) && s.gpr[0] == 43 && s.rip == GuestStack::kReturnSentinel &&
               s.gpr[4] == rsp0 + 8 && faults.empty(),
           "runtime: nested dispatch runs and returns to the sentinel with rsp popped");
    expect(s.hooks == rt.hooks() && rt.hooks()->context == &rt, "runtime: attach sets the hook table");

    stack.prepare(s);
    expect(!rt.run(s, 0x140099999ULL) && faults.size() == 1 &&
               faults[0].kind == FaultKind::missing_function && faults[0].va == 0x140099999ULL &&
               s.rip == Runtime::kFaultRip,
           "runtime: an unknown entry VA faults with its address");

    // A dispatched call to a missing VA faults once (the caller's return check stays quiet).
    faults.clear();
    stack.prepare(s);
    rt.attach(s);
    push_and_hook(&s, 0x140020000ULL, 0x140077777ULL, false);
    expect(faults.size() == 1 && faults[0].kind == FaultKind::missing_function &&
               faults[0].va == 0x140077777ULL,
           "runtime: a missing dispatch target reports once, not again as a bad return");

    // Imports: no shim -> fault; a shim pops the return VA like the real callee.
    faults.clear();
    stack.prepare(s);
    rt.attach(s);
    push_and_hook(&s, 0x140020010ULL, kSlotVa, true);
    expect(faults.size() == 1 && faults[0].kind == FaultKind::missing_import && faults[0].va == kSlotVa,
           "runtime: an import with no shim faults with its IAT slot");
    rt.set_import(kSlotVa, [](CpuState& st) {
        st.gpr[0] = 0x5151;
        Runtime::return_from_import(st);
    });
    faults.clear();
    stack.prepare(s);
    rt.attach(s);
    const std::uint64_t rsp1 = s.gpr[4];
    push_and_hook(&s, 0x140020020ULL, kSlotVa, true);
    expect(faults.empty() && s.gpr[0] == 0x5151 && s.rip == 0x140020020ULL && s.gpr[4] == rsp1,
           "runtime: an import shim returns to the caller with rsp balanced");

    // A callee that returns elsewhere is reported with the expected VA.
    faults.clear();
    stack.prepare(s);
    rt.attach(s);
    s.rip = 0x140030000ULL;
    s.hooks->bad_return(&s, 0x140020030ULL);
    expect(faults.size() == 1 && faults[0].kind == FaultKind::bad_return &&
               faults[0].va == 0x140020030ULL && faults[0].rip == 0x140030000ULL,
           "runtime: bad_return reports the expected VA and the actual rip");

    // Unsupported code carries the translator's reason.
    faults.clear();
    s.hooks->unsupported(&s, 0x140040000ULL, "fld");
    expect(faults.size() == 1 && faults[0].kind == FaultKind::unsupported && faults[0].what == "fld" &&
               s.rip == Runtime::kFaultRip,
           "runtime: unsupported reports the instruction VA and reason");

    // Segment bases.
    faults.clear();
    s.rip = 0x140050000ULL;
    expect(s.hooks->segment_base(&s, Runtime::kSegGs) == 0 && faults.size() == 1 &&
               faults[0].kind == FaultKind::segment && s.rip == 0x140050000ULL,
           "runtime: an unset segment base faults and keeps rip");
    rt.set_segment_base(Runtime::kSegGs, 0x7FF000000000ULL);
    rt.set_segment_base(Runtime::kSegFs, 0x1000ULL);
    expect(s.hooks->segment_base(&s, Runtime::kSegGs) == 0x7FF000000000ULL &&
               s.hooks->segment_base(&s, Runtime::kSegFs) == 0x1000ULL && faults.size() == 1,
           "runtime: set segment bases are returned");
    expect(rt.fault_count == 6, "runtime: every fault is counted");

    // div128: rdx:rax / divisor, quotient -> rax, remainder -> rdx, 0 on #DE.
    CpuState q;
    rt.attach(q);
    q.gpr[2] = 1;
    q.gpr[0] = 5;  // 2^64 + 5
    expect(q.hooks->div128(&q, 3, 0) == 1 && q.gpr[0] == 0x5555555555555557ULL && q.gpr[2] == 0,
           "runtime: div128 unsigned (2^64 + 5) / 3");
    q.gpr[2] = 7;
    q.gpr[0] = 0;
    expect(q.hooks->div128(&q, 7, 0) == 0 && q.gpr[2] == 7, "runtime: div128 unsigned quotient overflow is #DE");
    expect(q.hooks->div128(&q, 0, 0) == 0 && q.hooks->div128(&q, 0, 1) == 0, "runtime: div128 by zero is #DE");
    q.gpr[2] = ~0ULL;
    q.gpr[0] = 0xFFFFFFFF00000000ULL;  // -2^32 as a 128-bit value
    expect(q.hooks->div128(&q, static_cast<std::uint64_t>(-3), 1) == 1 && q.gpr[0] == 0x55555555ULL &&
               q.gpr[2] == static_cast<std::uint64_t>(-1),
           "runtime: div128 signed -2^32 / -3 = 1431655765 rem -1");
    q.gpr[2] = 0;
    q.gpr[0] = 0x8000000000000000ULL;  // +2^63: positive 128-bit value
    expect(q.hooks->div128(&q, 1, 1) == 0, "runtime: div128 signed 2^63 / 1 overflows (#DE)");
    q.gpr[2] = ~0ULL;
    q.gpr[0] = 0x8000000000000000ULL;  // -2^63
    expect(q.hooks->div128(&q, static_cast<std::uint64_t>(-1), 1) == 0,
           "runtime: div128 signed INT64_MIN / -1 overflows (#DE)");

    // cpuid: the fixed profile (vendor, SSE..SSE4.1 + POPCNT, no AVX / SSE4.2 / OSXSAVE).
    auto cpuid = [&](std::uint32_t leaf) {
        q.gpr[0] = leaf;
        q.gpr[1] = 0;
        q.hooks->cpuid(&q);
    };
    cpuid(0);
    char vendor[13] = {};
    std::memcpy(vendor, &q.gpr[3], 4);
    std::memcpy(vendor + 4, &q.gpr[2], 4);
    std::memcpy(vendor + 8, &q.gpr[1], 4);
    expect(q.gpr[0] == 1 && std::string(vendor) == "WSE2AArch64 ", "runtime: cpuid 0 vendor and max leaf");
    cpuid(1);
    const auto ecx = static_cast<std::uint32_t>(q.gpr[1]);
    const auto edx = static_cast<std::uint32_t>(q.gpr[2]);
    expect((edx >> 25 & 1U) == 1 && (edx >> 26 & 1U) == 1 && (ecx & 1U) == 1 && (ecx >> 9 & 1U) == 1 &&
               (ecx >> 19 & 1U) == 1 && (ecx >> 23 & 1U) == 1,
           "runtime: cpuid 1 advertises SSE SSE2 SSE3 SSSE3 SSE4.1 POPCNT");
    expect((ecx >> 20 & 1U) == 0 && (ecx >> 27 & 1U) == 0 && (ecx >> 28 & 1U) == 0 && (ecx >> 12 & 1U) == 0,
           "runtime: cpuid 1 hides SSE4.2, OSXSAVE, AVX and FMA");
    cpuid(7);
    expect(q.gpr[0] == 0 && q.gpr[3] == 0 && q.gpr[1] == 0 && q.gpr[2] == 0, "runtime: cpuid 7 (AVX2, BMI) reads zero");
    cpuid(0x80000001U);
    expect((q.gpr[2] >> 29 & 1U) == 1, "runtime: cpuid 0x80000001 advertises long mode");
}

// --- R2 rig (`r2_rig.h`): the same inputs and hashes on every side ----------------------------
void test_r2_rig() {
    namespace r2 = wse::recomp::r2;
    const r2::CaseInputs a = r2::make_case(0x140001000ULL, 3);
    const r2::CaseInputs b = r2::make_case(0x140001000ULL, 3);
    const r2::CaseInputs c = r2::make_case(0x140001000ULL, 4);
    bool same = std::memcmp(a.xmm, b.xmm, sizeof(a.xmm)) == 0;
    bool differs = std::memcmp(a.xmm, c.xmm, sizeof(a.xmm)) != 0;
    for (int i = 0; i < 4; ++i) {
        same = same && a.gpr[i].buffer == b.gpr[i].buffer && a.gpr[i].offset == b.gpr[i].offset &&
               a.gpr[i].literal == b.gpr[i].literal;
    }
    expect(same && differs, "r2: make_case is deterministic per (va, case) and differs between cases");
    const r2::Regions rg = r2::fixed_regions();
    expect(rg.buffer[0] == r2::kRegionBase + r2::kBufferBytes && rg.buffer[3] == r2::kRegionBase + 7 * r2::kBufferBytes &&
               r2::kRegionBase + r2::kRegionBytes <= r2::kStackBase && r2::kStackBase + r2::kStackBytes <= r2::kReturnVa &&
               (r2::kGuestRsp + 8) % 16 == 0 && r2::kStackClearLo >= r2::kStackBase,
           "r2: fixed layout: guarded buffers, then the stack, then the return VA; rsp + 8 is 16-aligned");
    std::vector<std::uint8_t> store(4 * r2::kBufferBytes);
    std::vector<std::uint8_t> keep(4 * r2::kBufferBytes);
    std::uint8_t* bufs[r2::kBuffers];
    const std::uint8_t* pristine[r2::kBuffers];
    for (int i = 0; i < r2::kBuffers; ++i) {
        bufs[i] = store.data() + i * r2::kBufferBytes;
        pristine[i] = keep.data() + i * r2::kBufferBytes;
    }
    r2::fill_buffers(0x140002000ULL, bufs, rg);
    keep = store;
    std::uint64_t w0 = 0;
    std::memcpy(&w0, bufs[1], 8);
    expect(w0 >= rg.buffer[0] && w0 < rg.buffer[3] + r2::kBufferBytes, "r2: even buffer words hold buffer pointers");
    const std::uint8_t* const cb[r2::kBuffers] = {bufs[0], bufs[1], bufs[2], bufs[3]};
    r2::Hasher h1;
    r2::Hasher h2;
    r2::Hasher h3;
    r2::Hasher hf;
    r2::hash_case(h1, false, 7, 9, cb, pristine, rg);
    r2::hash_case(h2, false, 7, 9, cb, pristine, rg);
    bufs[2][100] ^= 1;
    r2::hash_case(h3, false, 7, 9, cb, pristine, rg);
    r2::restore_buffers(bufs, pristine);
    r2::hash_case(hf, true, 7, 9, cb, pristine, rg);
    expect(h1.h == h2.h && h1.h != h3.h && hf.h != h1.h && store == keep,
           "r2: hash_case sees a changed byte and faults; restore_buffers undoes the change");
    expect(r2::normalize(rg.buffer[2] + 24, rg) == (0xB000000000000000ULL | (2ULL << 32) | 24) &&
               r2::normalize(0x140001000ULL, rg) == 0x140001000ULL,
           "r2: buffer pointers normalize to (region, offset); image addresses stay");
}

// --- R3 import bridge (`read_pe_imports`, `Runtime::set_import` by name, `call_guest`) -------
namespace bridge_test {

constexpr std::uint64_t kSum6Va = 0x140020000ULL;

// A stand-in guest function: rax = a1 + 2*a2 + ... + 6*a6 (Win64: four registers, two on the stack).
void sum6(CpuState* s) {
    std::uint64_t r = 0;
    for (int i = 0; i < 6; ++i) {
        r += static_cast<std::uint64_t>(i + 1) * win64_arg(*s, i);
    }
    s->gpr[1] = 0xDEAD;  // clobbers a volatile register; call_guest must restore it
    s->gpr[0] = r;
    rt_test::guest_ret(s);
}

}  // namespace bridge_test

void test_import_bridge() {
    using namespace bridge_test;
    // A synthetic mapped image: one descriptor, one import by name and one by ordinal.
    std::vector<std::uint8_t> img(0x2000, 0);
    auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(img.data() + off, &v, 4); };
    auto put64 = [&](std::size_t off, std::uint64_t v) { std::memcpy(img.data() + off, &v, 8); };
    put32(0x3C, 0x80);
    put32(0x80 + 24 + 112 + 8, 0x1000);   // import directory RVA
    put32(0x80 + 24 + 112 + 12, 40);
    put32(0x1000 + 0, 0x1100);            // OriginalFirstThunk
    put32(0x1000 + 12, 0x1200);           // Name
    put32(0x1000 + 16, 0x1300);           // FirstThunk
    put64(0x1100, 0x1400);                // -> hint/name
    put64(0x1108, 0x8000000000000005ULL); // ordinal 5
    std::memcpy(img.data() + 0x1200, "KERNEL32.dll", 13);
    std::memcpy(img.data() + 0x1402, "TlsAlloc", 9);
    std::vector<PeImport> imps;
    std::string err;
    expect(read_pe_imports(img.data(), img.size(), kBase, imps, &err) && imps.size() == 2 &&
               imps[0].slot_va == kBase + 0x1300 && imps[0].dll == "KERNEL32.dll" && imps[0].name == "TlsAlloc" &&
               imps[1].slot_va == kBase + 0x1308 && imps[1].name.empty() && imps[1].ordinal == 5,
           "imports: names, ordinals and IAT slots are read");
    put32(0x1000 + 12, 0x1FFC);  // a DLL name running off the end of the image
    std::memcpy(img.data() + 0x1FFC, "ABCD", 4);
    expect(!read_pe_imports(img.data(), img.size(), kBase, imps, &err), "imports: a name past the image fails");

    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    std::vector<PeImport> named(2);
    named[0] = {kBase + 0x1300, "KERNEL32.dll", "TlsAlloc", 0};
    named[1] = {kBase + 0x1308, "KERNEL32.dll", "", 5};
    rt.name_imports(named);
    expect(rt.set_import("kernel32.DLL", "TlsAlloc", [](CpuState& st) { win64_return(st, 7); }) == 1 &&
               rt.set_import("KERNEL32.dll", "TlsFree", [](CpuState& st) { win64_return(st, 0); }) == 0,
           "imports: a shim binds by name, case-insensitive DLL; an import the exe lacks binds nothing");
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    rt_test::push_and_hook(&s, 0x140030000ULL, kBase + 0x1300, true);
    expect(faults.empty() && s.gpr[0] == 7 && s.rip == 0x140030000ULL, "imports: the bound shim runs and returns");
    stack.prepare(s);
    rt.attach(s);
    rt_test::push_and_hook(&s, 0x140030010ULL, kBase + 0x1308, true);
    expect(faults.size() == 1 && faults[0].kind == FaultKind::missing_import && faults[0].what == "KERNEL32.dll!#5",
           "imports: an unbound import faults with its DLL and name (or ordinal)");

    // call_guest: Win64 arguments in registers and on the stack; registers restored after.
    const FnRow rows[] = {{kSum6Va, &sum6}};
    rt.add_table(rows, 1);
    faults.clear();
    stack.prepare(s);
    rt.attach(s);
    s.gpr[1] = 0x1111;
    s.gpr[3] = 0x3333;
    const std::uint64_t rsp0 = s.gpr[4];
    bool ok = false;
    const std::uint64_t r = rt.call_guest(s, kSum6Va, {1, 10, 100, 1000, 10000, 100000}, &ok);
    expect(ok && faults.empty() && r == 1 + 20 + 300 + 4000 + 50000 + 600000 && s.gpr[0] == r && s.gpr[1] == 0x1111 &&
               s.gpr[3] == 0x3333 && s.gpr[4] == rsp0,
           "call_guest: six Win64 arguments, rax returned, other registers and rsp restored");

    // fill_iat: a slot in real memory holds its own VA; calling that value through `dispatch`
    // (an import loaded into a register) runs the import.
    alignas(8) static std::uint64_t iat_slot = 0x1234;
    const auto iat_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&iat_slot));
    Runtime rt2;
    std::vector<Fault> faults2;
    rt2.on_fault = [&](const Fault& f) { faults2.push_back(f); };
    rt2.name_imports({PeImport{iat_va, "KERNEL32.dll", "GetTickCount", 0}});
    (void)rt2.set_import("KERNEL32.dll", "GetTickCount", [](CpuState& st) { win64_return(st, 0x7777); });
    rt2.fill_iat();
    stack.prepare(s);
    rt2.attach(s);
    rt_test::push_and_hook(&s, 0x140030020ULL, iat_slot, false);
    expect(iat_slot == iat_va && faults2.empty() && s.gpr[0] == 0x7777 && s.rip == 0x140030020ULL,
           "imports: fill_iat writes each slot's VA, and an indirect call to it runs the import");
}

// --- R3 thread environment (`teb.h`): TEB, static TLS, TLS/FLS slots, callbacks -------------------
namespace teb_test {

constexpr std::uint64_t kImgBase = 0x150000000ULL;
constexpr std::uint64_t kTlsCbVa = kImgBase + 0x1000;  // inside the image, as TLS callbacks are
constexpr std::uint64_t kFlsCbVa = 0x140022000ULL;
std::vector<std::uint64_t> g_tls_cb;  // base, reason per call
std::vector<std::uint64_t> g_fls_cb;  // values

void tls_callback(CpuState* s) {
    g_tls_cb.push_back(win64_arg(*s, 0));
    g_tls_cb.push_back(win64_arg(*s, 1));
    rt_test::guest_ret(s);
}
void fls_callback(CpuState* s) {
    g_fls_cb.push_back(win64_arg(*s, 0));
    rt_test::guest_ret(s);
}

}  // namespace teb_test

void test_thread_environment() {
    using namespace teb_test;
    namespace tb = wse::recomp::teb;
    std::vector<std::uint8_t> img(0x3000, 0);
    auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(img.data() + off, &v, 4); };
    auto put64 = [&](std::size_t off, std::uint64_t v) { std::memcpy(img.data() + off, &v, 8); };
    put32(0x3C, 0x80);
    put32(0x80 + 24 + 112 + 9 * 8, 0x2000);  // TLS directory RVA
    put32(0x80 + 24 + 112 + 9 * 8 + 4, 40);
    put64(0x2000, kImgBase + 0x2100);         // StartAddressOfRawData
    put64(0x2008, kImgBase + 0x2110);         // EndAddressOfRawData
    put64(0x2010, kImgBase + 0x2200);         // AddressOfIndex
    put64(0x2018, kImgBase + 0x2300);         // AddressOfCallBacks
    put32(0x2020, 16);                        // SizeOfZeroFill
    put32(0x2024, 0x00600000);                // IMAGE_SCN_ALIGN_32BYTES
    for (int i = 0; i < 16; ++i) {
        img[0x2100 + i] = static_cast<std::uint8_t>(0xA0 + i);
    }
    put32(0x2200, 0xFFFFFFFFU);
    put64(0x2300, kTlsCbVa);  // one callback, then null
    PeTls tls;
    std::string err;
    expect(read_pe_tls(img.data(), img.size(), kImgBase, tls, &err) && tls.present &&
               tls.raw_end - tls.raw_begin == 16 && tls.index_va == kImgBase + 0x2200 && tls.zero_fill == 16 &&
               tls.alignment == 32 && tls.callbacks.size() == 1 && tls.callbacks[0] == kTlsCbVa,
           "teb: the TLS directory is read (template, index, zero fill, alignment, callbacks)");
    put64(0x2300, 0x1000);  // a callback outside the image
    expect(!read_pe_tls(img.data(), img.size(), kImgBase, tls, &err), "teb: a callback outside the image fails");
    put64(0x2300, kTlsCbVa);

    PeImage pe;
    pe.image_base = kImgBase;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    const char* names[] = {"TlsAlloc", "TlsFree", "TlsGetValue", "TlsSetValue", "FlsAlloc", "FlsFree",
                           "FlsGetValue", "FlsSetValue", "GetLastError", "SetLastError", "GetCurrentThreadId",
                           "GetCurrentThread"};
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(names); ++i) {
        named.push_back({0x140040000ULL + 8 * i, "KERNEL32.dll", names[i], 0});
    }
    rt.name_imports(named);
    const FnRow rows[] = {{kTlsCbVa, &tls_callback}, {kFlsCbVa, &fls_callback}};
    rt.add_table(rows, 2);
    tb::Process proc(rt, pe, img.data());
    expect(proc.init(&err) && proc.install() == std::size(names), "teb: the process initializes and binds its shims");
    std::uint32_t index = 1;
    std::memcpy(&index, img.data() + 0x2200, 4);
    expect(index == 0 && *reinterpret_cast<const std::uint64_t*>(proc.peb() + tb::pebo::image_base) == kImgBase,
           "teb: _tls_index is written 0; the PEB holds the image base");

    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& t1 = proc.create_thread(0x9000, 0x8000);
    tb::Process::attach(s, t1);
    auto rd = [](std::uint64_t va) { return *reinterpret_cast<const std::uint64_t*>(va); };
    const std::uint64_t block = rd(rd(t1.teb + tb::tebo::tls_pointer));
    bool tmpl = (block & 31) == 0;
    for (int i = 0; i < 32; ++i) {
        tmpl = tmpl && reinterpret_cast<const std::uint8_t*>(block)[i] == (i < 16 ? 0xA0 + i : 0);
    }
    expect(rd(t1.teb + tb::tebo::self) == t1.teb && rd(t1.teb + tb::tebo::peb) == proc.peb() &&
               rd(t1.teb + tb::tebo::stack_base) == 0x9000 && rd(t1.teb + tb::tebo::stack_limit) == 0x8000 &&
               rd(t1.teb + tb::tebo::client_tid) == t1.id && rd(t1.teb + tb::tebo::client_pid) == tb::kProcessId && tmpl,
           "teb: the TEB fields and the static TLS block (template, zero fill, 32-byte aligned)");
    expect(rt.hooks()->segment_base(&s, Runtime::kSegGs) == t1.teb && faults.empty(),
           "teb: gs: is the attached thread's TEB");

    auto call = [&](const char* name, std::uint64_t a0 = 0, std::uint64_t a1 = 0) {
        std::size_t i = 0;
        while (std::string(names[i]) != name) {
            ++i;
        }
        s.gpr[1] = a0;
        s.gpr[2] = a1;
        rt_test::push_and_hook(&s, 0x140030000ULL, 0x140040000ULL + 8 * i, true);
        return s.gpr[0];
    };
    const std::uint64_t slot0 = call("TlsAlloc");
    expect(slot0 == 0 && call("TlsSetValue", 0, 0x55) == 1 && call("TlsGetValue", 0) == 0x55 &&
               rd(t1.teb + tb::tebo::tls_slots) == 0x55 && call("GetLastError") == 0,
           "teb: TlsAlloc / TlsSetValue / TlsGetValue use the TEB slots");
    for (int i = 1; i <= 64; ++i) {
        (void)call("TlsAlloc");
    }
    expect(call("TlsSetValue", 64, 0x64) == 1 && call("TlsGetValue", 64) == 0x64 &&
               rd(rd(t1.teb + tb::tebo::tls_expansion)) == 0x64,
           "teb: slot 64 lives in the expansion array");
    tb::GuestThread& t2 = proc.create_thread(0, 0);
    tb::Process::attach(s, t2);
    expect(call("TlsGetValue", 0) == 0 && call("GetCurrentThreadId") == t2.id && t2.id != t1.id,
           "teb: a second thread has its own slots and id");
    tb::Process::attach(s, t1);
    expect(call("TlsFree", 0) == 1 && rd(t1.teb + tb::tebo::tls_slots) == 0 && call("TlsFree", 0) == 0 &&
               call("GetLastError") == tb::kErrorInvalidParameter && call("TlsGetValue", 5000) == 0 &&
               call("TlsAlloc") == 0,
           "teb: TlsFree clears the slot; a bad index fails with ERROR_INVALID_PARAMETER; the slot is reused");
    expect(call("SetLastError", 1234) == 0 && call("GetLastError") == 1234 &&
               call("GetCurrentThread") == tb::kCurrentThread,
           "teb: SetLastError / GetLastError and the current-thread pseudo-handle");

    g_fls_cb.clear();
    const std::uint64_t fls = call("FlsAlloc", kFlsCbVa);
    tb::Process::attach(s, t2);
    (void)call("FlsSetValue", fls, 0x88);
    tb::Process::attach(s, t1);
    expect(fls == 0 && call("FlsSetValue", fls, 0x77) == 1 && call("FlsGetValue", fls) == 0x77 &&
               call("FlsFree", fls) == 1 && g_fls_cb.size() == 2 && g_fls_cb[0] + g_fls_cb[1] == 0x77 + 0x88 &&
               call("FlsGetValue", fls) == 0 && call("GetLastError") == tb::kErrorInvalidParameter,
           "teb: FlsFree runs the callback for every thread's value, then the slot is invalid");

    // TLS callbacks: process attach, then thread exit.
    g_tls_cb.clear();
    g_fls_cb.clear();
    const std::uint64_t fls2 = call("FlsAlloc", kFlsCbVa);
    tb::Process::attach(s, t2);
    (void)call("FlsSetValue", fls2, 0x99);
    const bool attach_ok = proc.run_tls_callbacks(s, tb::kDllProcessAttach);
    proc.exit_thread(s, t2);
    expect(attach_ok && faults.empty() && g_tls_cb.size() == 4 && g_tls_cb[0] == kImgBase &&
               g_tls_cb[1] == tb::kDllProcessAttach && g_tls_cb[3] == tb::kDllThreadDetach && g_fls_cb.size() == 1 &&
               g_fls_cb[0] == 0x99,
           "teb: TLS callbacks get (base, reason); thread exit runs its FLS callbacks, then DLL_THREAD_DETACH");

    s.teb = 0;
    (void)call("TlsGetValue", 0);
    expect(!faults.empty() && faults[0].kind == FaultKind::unsupported, "teb: a shim on a thread with no TEB faults");
}

// --- R3 threads and sync (`threads.h`, `kernel.h`): stand-in guest functions on host threads ----
namespace thr_test {

constexpr std::uint64_t kSlotBase = 0x140050000ULL;
const char* const kNames[] = {
    "CreateThread", "ExitThread", "ResumeThread", "GetExitCodeThread", "OpenThread", "TerminateThread",
    "SetThreadPriority", "GetThreadPriority", "WaitForSingleObject", "CloseHandle", "DuplicateHandle", "Sleep",
    "CreateEventA", "CreateEventW", "SetEvent", "ResetEvent", "CreateMutexW", "ReleaseMutex", "CreateSemaphoreA",
    "ReleaseSemaphore", "InitializeCriticalSection", "EnterCriticalSection", "TryEnterCriticalSection",
    "LeaveCriticalSection", "DeleteCriticalSection", "SleepConditionVariableCS", "WakeAllConditionVariable",
    "InitializeSListHead", "InterlockedPushEntrySList", "InterlockedPopEntrySList", "InterlockedFlushSList",
    "QueryDepthSList", "GetCurrentThreadId", "GetLastError", "CreateThreadpoolTimer", "SetThreadpoolTimer",
    "WaitForThreadpoolTimerCallbacks", "CloseThreadpoolTimer", "CreateThreadpoolWait", "SetThreadpoolWait",
    "CloseThreadpoolWait", "RegisterWaitForSingleObject", "UnregisterWait", "UnregisterWaitEx",
    "QueryPerformanceCounter", "QueryPerformanceFrequency", "GetTickCount", "GetSystemTimeAsFileTime",
    "SystemTimeToFileTime", "FileTimeToSystemTime", "GetTimeZoneInformation", "SystemTimeToTzSpecificLocalTime",
    "EncodePointer", "DecodePointer", "IsProcessorFeaturePresent", "GetCommandLineA", "GetCommandLineW",
    "GetEnvironmentStringsW", "FreeEnvironmentStringsW", "SetEnvironmentVariableA", "InitOnceExecuteOnce",
    "ExitProcess", "GetSystemInfo", "GetLogicalProcessorInformation", "GetSystemCpuSetInformation", "GetVersionExW",
    "GlobalMemoryStatusEx",
    "SetUnhandledExceptionFilter", "UnhandledExceptionFilter", "CreateTimerQueue", "CreateTimerQueueTimer",
    "ChangeTimerQueueTimer", "DeleteTimerQueueTimer", "GetACP", "GetOEMCP", "MultiByteToWideChar",
    "WideCharToMultiByte", "LCMapStringEx", "CompareStringEx", "GetLocaleInfoEx", "FormatMessageA", "LocalFree",
    "GetProcessHeap", "HeapAlloc", "HeapFree", "HeapSize", "HeapReAlloc", "HeapValidate", "VirtualAlloc", "VirtualQuery", "VirtualFree",
    "CreateFileA", "ReadFile", "WriteFile", "DeleteFileA", "GetFileAttributesA", "FindFirstFileA", "FindNextFileA", "FindFirstFileW", "FindNextFileW",
    "FindClose", "GetCurrentDirectoryA", "GetTempPathA", "CreateDirectoryA", "CreateFileW"};

std::uint64_t slot(const char* name) {
    for (std::size_t i = 0; i < std::size(kNames); ++i) {
        if (std::strcmp(kNames[i], name) == 0) {
            return kSlotBase + 8 * i;
        }
    }
    return 0;
}

// Calls an import as translated code would: Win64 arguments (the 5th and up above the shadow
// area), the return address pushed, then the import hook. Returns rax; `s.rip` tells whether the
// shim returned (a thread exit leaves `unwind_rsp` set instead).
std::uint64_t call(CpuState& s, const char* name, std::initializer_list<std::uint64_t> args) {
    constexpr std::uint64_t kRet = 0x140031000ULL;
    const std::uint64_t rsp0 = s.gpr[4];
    s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
    static constexpr int kArgReg[4] = {1, 2, 8, 9};
    std::size_t i = 0;
    for (const std::uint64_t a : args) {
        if (i < 4) {
            s.gpr[kArgReg[i]] = a;
        } else {
            std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
        }
        ++i;
    }
    s.gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
    s.hooks->import_call(&s, slot(name));
    const std::uint64_t rax = s.gpr[0];
    if (s.unwind_rsp == 0) {
        s.gpr[4] = rsp0;
    }
    return rax;
}

constexpr std::uint64_t kDouble = 0x140060000ULL, kExit = 0x140060010ULL, kSleeper = 0x140060020ULL,
                        kMutexTaker = 0x140060030ULL, kCounter = 0x140060040ULL, kWaiter = 0x140060050ULL;
std::atomic<int> g_ran{0};
std::uint64_t g_cs = 0;          // guest address of a CRITICAL_SECTION
std::uint64_t g_cv = 0;          // guest address of a CONDITION_VARIABLE
std::uint64_t g_shared = 0;      // incremented under g_cs
volatile int g_flag = 0;
std::uint64_t g_mutex = 0;

// rax = 2 * parameter; checks the TEB is attached and names this thread.
void entry_double(CpuState* s) {
    const std::uint64_t p = win64_arg(*s, 0);
    ++g_ran;
    const std::uint64_t tid = call(*s, "GetCurrentThreadId", {});
    s->gpr[0] = (s->teb != 0 && tid == wse::recomp::teb::current(*s)->id) ? 2 * p : 0xBAD;
    rt_test::guest_ret(s);
}
void entry_exit(CpuState* s) {
    (void)call(*s, "ExitThread", {77});
    if (s->unwind_rsp != 0) {
        return;  // as translated code: every frame returns at once
    }
    s->gpr[0] = 0xBAD;
    rt_test::guest_ret(s);
}
void entry_sleeper(CpuState* s) {
    ++g_ran;
    (void)call(*s, "Sleep", {0xFFFFFFFFULL});
    if (s->unwind_rsp != 0) {
        return;
    }
    s->gpr[0] = 0xBAD;
    rt_test::guest_ret(s);
}
void entry_mutex_taker(CpuState* s) {
    s->gpr[0] = call(*s, "WaitForSingleObject", {g_mutex, 0xFFFFFFFFULL});  // never released
    rt_test::guest_ret(s);
}
void entry_counter(CpuState* s) {
    for (int i = 0; i < 2000; ++i) {
        (void)call(*s, "EnterCriticalSection", {g_cs});
        g_shared = g_shared + 1;
        (void)call(*s, "LeaveCriticalSection", {g_cs});
    }
    s->gpr[0] = 1;
    rt_test::guest_ret(s);
}
void entry_waiter(CpuState* s) {
    (void)call(*s, "EnterCriticalSection", {g_cs});
    while (g_flag == 0) {
        (void)call(*s, "SleepConditionVariableCS", {g_cv, g_cs, 0xFFFFFFFFULL});
    }
    (void)call(*s, "LeaveCriticalSection", {g_cs});
    s->gpr[0] = 42;
    rt_test::guest_ret(s);
}

}  // namespace thr_test

void test_threads_and_sync() {
    using namespace thr_test;
    namespace tb = wse::recomp::teb;
    namespace kn = wse::recomp::kernel;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::mutex fault_m;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) {
        std::lock_guard<std::mutex> lock(fault_m);
        faults.push_back(f);
    };
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(kNames); ++i) {
        named.push_back({kSlotBase + 8 * i, "KERNEL32.dll", kNames[i], 0});
    }
    rt.name_imports(named);
    const FnRow rows[] = {{kDouble, &entry_double},        {kExit, &entry_exit},       {kSleeper, &entry_sleeper},
                          {kMutexTaker, &entry_mutex_taker}, {kCounter, &entry_counter}, {kWaiter, &entry_waiter}};
    rt.add_table(rows, std::size(rows));
    std::string err;
    tb::Process proc(rt, pe, img.data());
    kn::Kernel kern(rt);
    wse::recomp::threads::Threads thr(rt, proc, kern);
    expect(proc.init(&err) && proc.install() >= 2 && kern.install() >= 20 && thr.install() >= 6,
           "threads: the process, kernel and thread shims bind");

    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& main_thread = proc.create_thread(0, 0);
    tb::Process::attach(s, main_thread);
    const std::uint64_t inf = 0xFFFFFFFFULL;

    alignas(8) std::uint32_t tid = 0;
    const std::uint64_t h1 = call(s, "CreateThread", {0, 0, kDouble, 21, 0, reinterpret_cast<std::uintptr_t>(&tid)});
    alignas(8) std::uint32_t code = 0;
    const auto pcode = reinterpret_cast<std::uintptr_t>(&code);
    expect(h1 != 0 && tid != 0 && tid != main_thread.id && call(s, "WaitForSingleObject", {h1, inf}) == kn::kWaitObject0 &&
               call(s, "GetExitCodeThread", {h1, pcode}) == 1 && code == 42,
           "threads: CreateThread runs the entry on its own thread with its TEB; the handle signals with rax");
    expect(call(s, "CloseHandle", {h1}) == 1 && call(s, "CloseHandle", {h1}) == 0 &&
               call(s, "GetLastError", {}) == kn::kErrorInvalidHandle,
           "threads: CloseHandle once; a closed handle is invalid");

    g_ran = 0;
    const std::uint64_t h2 = call(s, "CreateThread", {0, 0, kDouble, 1, threads::kCreateSuspended, 0});
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const bool still = call(s, "GetExitCodeThread", {h2, pcode}) == 1 && code == kn::kStillActive && g_ran == 0;
    expect(still && call(s, "ResumeThread", {h2}) == 1 && call(s, "WaitForSingleObject", {h2, inf}) == 0 && g_ran == 1,
           "threads: CREATE_SUSPENDED waits for ResumeThread");

    const std::uint64_t h3 = call(s, "CreateThread", {0, 0, kExit, 0, 0, 0});
    expect(call(s, "WaitForSingleObject", {h3, inf}) == 0 && call(s, "GetExitCodeThread", {h3, pcode}) == 1 && code == 77,
           "threads: ExitThread unwinds out of the entry with its code");

    g_ran = 0;
    const std::uint64_t h4 = call(s, "CreateThread", {0, 0, kSleeper, 0, 0, 0});
    while (g_ran == 0) {
        std::this_thread::yield();
    }
    expect(call(s, "WaitForSingleObject", {h4, 20}) == kn::kWaitTimeout && call(s, "TerminateThread", {h4, 99}) == 1 &&
               call(s, "WaitForSingleObject", {h4, inf}) == 0 && call(s, "GetExitCodeThread", {h4, pcode}) == 1 &&
               code == 99,
           "threads: TerminateThread ends a sleeping thread at its wait (deferred), with the code");

    // Events, named objects, semaphores, mutexes.
    const std::uint64_t ev = call(s, "CreateEventW", {0, 0, 0, 0});
    expect(call(s, "WaitForSingleObject", {ev, 0}) == kn::kWaitTimeout && call(s, "SetEvent", {ev}) == 1 &&
               call(s, "WaitForSingleObject", {ev, 0}) == 0 && call(s, "WaitForSingleObject", {ev, 0}) == kn::kWaitTimeout,
           "kernel: an auto-reset event signals one wait");
    const char name[] = "wse_test_event";
    const auto pname = reinterpret_cast<std::uintptr_t>(name);
    const std::uint64_t n1 = call(s, "CreateEventA", {0, 1, 1, pname});
    const std::uint64_t e1 = call(s, "GetLastError", {});
    const std::uint64_t n2 = call(s, "CreateEventA", {0, 1, 0, pname});
    expect(n1 != 0 && n2 != 0 && n1 != n2 && e1 == 0 && call(s, "GetLastError", {}) == kn::kErrorAlreadyExists &&
               call(s, "ResetEvent", {n1}) == 1 && call(s, "WaitForSingleObject", {n2, 0}) == kn::kWaitTimeout,
           "kernel: a second CreateEvent with the same name opens the same event (ERROR_ALREADY_EXISTS)");
    alignas(8) std::int32_t prev = -1;
    const std::uint64_t sem = call(s, "CreateSemaphoreA", {0, 1, 2, 0});
    expect(call(s, "ReleaseSemaphore", {sem, 1, reinterpret_cast<std::uintptr_t>(&prev)}) == 1 && prev == 1 &&
               call(s, "ReleaseSemaphore", {sem, 1, 0}) == 0 && call(s, "GetLastError", {}) == kn::kErrorTooManyPosts &&
               call(s, "WaitForSingleObject", {sem, 0}) == 0 && call(s, "WaitForSingleObject", {sem, 0}) == 0 &&
               call(s, "WaitForSingleObject", {sem, 0}) == kn::kWaitTimeout,
           "kernel: a semaphore counts to its maximum");
    const std::uint64_t mx = call(s, "CreateMutexW", {0, 1, 0});
    expect(call(s, "ReleaseMutex", {mx}) == 1 && call(s, "ReleaseMutex", {mx}) == 0, "kernel: ReleaseMutex by the owner only");
    g_mutex = mx;
    const std::uint64_t h5 = call(s, "CreateThread", {0, 0, kMutexTaker, 0, 0, 0});
    expect(call(s, "WaitForSingleObject", {h5, inf}) == 0 && call(s, "WaitForSingleObject", {mx, inf}) == kn::kWaitAbandoned,
           "kernel: a mutex its owner never released is abandoned when the owner exits");
    alignas(8) std::uint64_t dup = 0;
    expect(call(s, "DuplicateHandle", {tb::kCurrentProcess, tb::kCurrentThread, tb::kCurrentProcess,
                                       reinterpret_cast<std::uintptr_t>(&dup), 0, 0, 0}) == 1 &&
               dup != 0 && call(s, "GetExitCodeThread", {dup, pcode}) == 1 && code == kn::kStillActive &&
               call(s, "OpenThread", {0, 0, main_thread.id}) != 0,
           "kernel: DuplicateHandle of the current-thread pseudo-handle; OpenThread by id");

    // Critical sections: recursion, ownership fields, TryEnter from another thread, mutual exclusion.
    alignas(16) std::uint8_t cs[40] = {};
    alignas(16) std::uint8_t cv[8] = {};
    g_cs = reinterpret_cast<std::uintptr_t>(cs);
    g_cv = reinterpret_cast<std::uintptr_t>(cv);
    (void)call(s, "InitializeCriticalSection", {g_cs});
    (void)call(s, "EnterCriticalSection", {g_cs});
    (void)call(s, "EnterCriticalSection", {g_cs});
    std::int32_t rec = 0;
    std::uint64_t owner = 0;
    std::memcpy(&rec, cs + 12, 4);
    std::memcpy(&owner, cs + 16, 8);
    std::uint64_t other_try = 9;
    std::thread other([&] {
        GuestStack st2;
        CpuState s2;
        st2.prepare(s2);
        rt.attach(s2);
        tb::GuestThread& t2 = proc.create_thread(0, 0);
        tb::Process::attach(s2, t2);
        other_try = call(s2, "TryEnterCriticalSection", {g_cs});
        proc.exit_thread(s2, t2);
    });
    other.join();
    (void)call(s, "LeaveCriticalSection", {g_cs});
    (void)call(s, "LeaveCriticalSection", {g_cs});
    expect(rec == 2 && owner == main_thread.id && other_try == 0, "kernel: a critical section is recursive and owned");
    g_shared = 0;
    std::uint64_t hs[4];
    for (std::uint64_t& h : hs) {
        h = call(s, "CreateThread", {0, 0, kCounter, 0, 0, 0});
    }
    for (int i = 0; i < 2000; ++i) {
        (void)call(s, "EnterCriticalSection", {g_cs});
        g_shared = g_shared + 1;
        (void)call(s, "LeaveCriticalSection", {g_cs});
    }
    for (const std::uint64_t h : hs) {
        (void)call(s, "WaitForSingleObject", {h, inf});
    }
    expect(g_shared == 5 * 2000, "kernel: EnterCriticalSection excludes (five threads, 10000 increments)");

    // A condition variable (zero-initialized word) with the critical section.
    g_flag = 0;
    const std::uint64_t hw = call(s, "CreateThread", {0, 0, kWaiter, 0, 0, 0});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    (void)call(s, "EnterCriticalSection", {g_cs});
    g_flag = 1;
    (void)call(s, "LeaveCriticalSection", {g_cs});
    (void)call(s, "WakeAllConditionVariable", {g_cv});
    expect(call(s, "WaitForSingleObject", {hw, inf}) == 0 && call(s, "GetExitCodeThread", {hw, pcode}) == 1 && code == 42,
           "kernel: SleepConditionVariableCS releases the section and wakes on WakeAll");
    (void)call(s, "DeleteCriticalSection", {g_cs});

    // SLists: LIFO push / pop / flush and the depth.
    alignas(16) std::uint8_t head[16] = {};
    alignas(16) std::uint8_t entries[3][16] = {};
    const auto ph = reinterpret_cast<std::uintptr_t>(head);
    (void)call(s, "InitializeSListHead", {ph});
    for (auto& e : entries) {
        (void)call(s, "InterlockedPushEntrySList", {ph, reinterpret_cast<std::uintptr_t>(e)});
    }
    const std::uint64_t depth3 = call(s, "QueryDepthSList", {ph});
    const std::uint64_t popped = call(s, "InterlockedPopEntrySList", {ph});
    const std::uint64_t rest = call(s, "InterlockedFlushSList", {ph});
    expect(depth3 == 3 && popped == reinterpret_cast<std::uintptr_t>(entries[2]) &&
               rest == reinterpret_cast<std::uintptr_t>(entries[1]) &&
               *reinterpret_cast<const std::uint64_t*>(entries[1]) == reinterpret_cast<std::uintptr_t>(entries[0]) &&
               call(s, "QueryDepthSList", {ph}) == 0 && call(s, "InterlockedPopEntrySList", {ph}) == 0,
           "kernel: SList push / pop / flush are LIFO with the depth");

    thr.join_all();
    expect(faults.empty(), "threads: no faults");
    if (!faults.empty()) {
        std::printf("  first fault: %s %s\n", fault_name(faults[0].kind), faults[0].what.c_str());
    }
}

// --- R3 thread-pool timers and waits (`threadpool.h`) --------------------------------------------
namespace pool_test {

constexpr std::uint64_t kTimerCb = 0x140070000ULL, kWaitCb = 0x140070010ULL, kRegCb = 0x140070020ULL;
std::mutex g_m;
std::vector<std::uint64_t> g_timer;  // context, timer, worker tid per call
std::vector<std::uint64_t> g_wait;   // context, wait result per call
std::vector<std::uint64_t> g_reg;    // context, TimerOrWaitFired per call

std::uint64_t tid_of(CpuState* s) {
    const wse::recomp::teb::GuestThread* t = wse::recomp::teb::current(*s);
    return t == nullptr ? 0 : t->id;
}
void timer_cb(CpuState* s) {  // (instance, context, timer)
    std::lock_guard<std::mutex> lock(g_m);
    g_timer.insert(g_timer.end(), {win64_arg(*s, 1), win64_arg(*s, 2), tid_of(s)});
    rt_test::guest_ret(s);
}
void wait_cb(CpuState* s) {  // (instance, context, wait, result)
    std::lock_guard<std::mutex> lock(g_m);
    g_wait.insert(g_wait.end(), {win64_arg(*s, 1), win64_arg(*s, 3) & 0xFFFFFFFF});
    rt_test::guest_ret(s);
}
void reg_cb(CpuState* s) {  // (context, timerOrWaitFired)
    std::lock_guard<std::mutex> lock(g_m);
    g_reg.insert(g_reg.end(), {win64_arg(*s, 0), win64_arg(*s, 1) & 0xFF});
    rt_test::guest_ret(s);
}
// Polls until `n` entries are in `v` or 2 s pass.
bool until(const std::vector<std::uint64_t>& v, std::size_t n) {
    for (int i = 0; i < 400; ++i) {
        {
            std::lock_guard<std::mutex> lock(g_m);
            if (v.size() >= n) {
                return true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}
std::size_t size_of(const std::vector<std::uint64_t>& v) {
    std::lock_guard<std::mutex> lock(g_m);
    return v.size();
}

}  // namespace pool_test

void test_threadpool() {
    using namespace pool_test;
    using thr_test::call;
    namespace tb = wse::recomp::teb;
    namespace kn = wse::recomp::kernel;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::mutex fault_m;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) {
        std::lock_guard<std::mutex> lock(fault_m);
        faults.push_back(f);
    };
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
        named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
    }
    rt.name_imports(named);
    const FnRow rows[] = {{kTimerCb, &timer_cb}, {kWaitCb, &wait_cb}, {kRegCb, &reg_cb}};
    rt.add_table(rows, std::size(rows));
    std::string err;
    tb::Process proc(rt, pe, img.data());
    kn::Kernel kern(rt);
    wse::recomp::threadpool::Pool pool(rt, proc, kern);
    expect(proc.init(&err) && kern.install() >= 10 && pool.install() >= 10, "pool: the thread-pool shims bind");
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& main_thread = proc.create_thread(0, 0);
    tb::Process::attach(s, main_thread);

    // A one-shot timer 10 ms out, then a periodic one, then cancelled.
    alignas(8) std::int64_t due = -100000;  // 10 ms, relative
    const auto pdue = reinterpret_cast<std::uintptr_t>(&due);
    const std::uint64_t t = call(s, "CreateThreadpoolTimer", {kTimerCb, 0xC0, 0});
    (void)call(s, "SetThreadpoolTimer", {t, pdue, 0, 0});
    const bool once = until(g_timer, 3);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    expect(t != 0 && once && size_of(g_timer) == 3 && g_timer[0] == 0xC0 && g_timer[1] == t && g_timer[2] != 0 &&
               g_timer[2] != main_thread.id,
           "pool: a one-shot timer calls back once on its own guest thread (context, timer)");
    (void)call(s, "SetThreadpoolTimer", {t, pdue, 5, 0});
    const bool periodic = until(g_timer, 3 * 4);
    (void)call(s, "SetThreadpoolTimer", {t, 0, 0, 0});
    (void)call(s, "WaitForThreadpoolTimerCallbacks", {t, 1});
    const std::size_t after_cancel = size_of(g_timer);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    expect(periodic && size_of(g_timer) == after_cancel, "pool: a periodic timer repeats until a null due time cancels it");
    (void)call(s, "CloseThreadpoolTimer", {t});

    // A thread-pool wait on an auto-reset event, then one that times out.
    const std::uint64_t ev = call(s, "CreateEventW", {0, 0, 0, 0});
    const std::uint64_t w = call(s, "CreateThreadpoolWait", {kWaitCb, 0xD0, 0});
    (void)call(s, "SetThreadpoolWait", {w, ev, 0});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool none_yet = size_of(g_wait) == 0;
    (void)call(s, "SetEvent", {ev});
    const bool fired = until(g_wait, 2);
    expect(none_yet && fired && g_wait[0] == 0xD0 && g_wait[1] == kn::kWaitObject0 &&
               call(s, "WaitForSingleObject", {ev, 0}) == kn::kWaitTimeout,
           "pool: a thread-pool wait fires when the event is set, and consumes the auto-reset event");
    alignas(8) std::int64_t timeout = -200000;  // 20 ms
    (void)call(s, "SetThreadpoolWait", {w, ev, reinterpret_cast<std::uintptr_t>(&timeout)});
    expect(until(g_wait, 4) && g_wait[3] == kn::kWaitTimeout, "pool: a thread-pool wait with a timeout reports WAIT_TIMEOUT");
    (void)call(s, "CloseThreadpoolWait", {w});

    // RegisterWaitForSingleObject: repeats per signal until unregistered; WT_EXECUTEONLYONCE.
    alignas(8) std::uint64_t reg = 0;
    const auto preg = reinterpret_cast<std::uintptr_t>(&reg);
    const bool registered = call(s, "RegisterWaitForSingleObject", {preg, ev, kRegCb, 0xE0, 0xFFFFFFFFULL, 0}) == 1;
    (void)call(s, "SetEvent", {ev});
    const bool r1 = until(g_reg, 2);
    (void)call(s, "SetEvent", {ev});
    const bool r2 = until(g_reg, 4);
    const bool unreg = call(s, "UnregisterWaitEx", {reg, threadpool::kInvalidHandle}) == 1;
    (void)call(s, "SetEvent", {ev});
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    expect(registered && reg != 0 && r1 && r2 && unreg && size_of(g_reg) == 4 && g_reg[0] == 0xE0 && g_reg[1] == 0 &&
               g_reg[3] == 0,
           "pool: a registered wait calls back on every signal until UnregisterWaitEx");
    (void)call(s, "ResetEvent", {ev});
    alignas(8) std::uint64_t reg2 = 0;
    (void)call(s, "RegisterWaitForSingleObject",
               {reinterpret_cast<std::uintptr_t>(&reg2), ev, kRegCb, 0xE1, 10, threadpool::kExecuteOnlyOnce});
    const bool timed = until(g_reg, 6);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    expect(timed && size_of(g_reg) == 6 && g_reg[4] == 0xE1 && g_reg[5] == 1 && call(s, "UnregisterWait", {reg2}) == 1,
           "pool: WT_EXECUTEONLYONCE with a timeout calls back once with TimerOrWaitFired = TRUE");
    expect(faults.empty(), "pool: no faults");
}

// --- R4 time, CRT support, system information, timer queues (`shim_time.h`, `shim_crt.h`) -------
namespace crt_test {

constexpr std::uint64_t kInitFn = 0x140080000ULL, kFilter = 0x140080010ULL, kQueueCb = 0x140080020ULL;
std::atomic<int> g_init_calls{0};
std::mutex g_m;
std::vector<std::uint64_t> g_queue;  // parameter, fired per call

void init_fn(CpuState* s) {  // BOOL CALLBACK (once, param, ctx)
    ++g_init_calls;
    const std::uint64_t ctx = win64_arg(*s, 2);
    if (ctx != 0) {
        const std::uint64_t value = 0x12345678ULL;
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(ctx)), &value, sizeof(value));
    }
    s->gpr[0] = win64_arg(*s, 1) == 0x77 ? 1 : 0;
    rt_test::guest_ret(s);
}
void filter(CpuState* s) {  // LONG (EXCEPTION_POINTERS*)
    s->gpr[0] = win64_arg(*s, 0) == 0x1234 ? 1 : 0;  // EXCEPTION_EXECUTE_HANDLER
    rt_test::guest_ret(s);
}
void queue_cb(CpuState* s) {  // (parameter, TimerOrWaitFired)
    std::lock_guard<std::mutex> lock(g_m);
    g_queue.insert(g_queue.end(), {win64_arg(*s, 0), win64_arg(*s, 1) & 0xFF});
    rt_test::guest_ret(s);
}

}  // namespace crt_test

void test_time_crt_sysinfo() {
    using namespace crt_test;
    using thr_test::call;
    namespace tb = wse::recomp::teb;
    namespace sh = wse::recomp::shim;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::vector<Fault> faults;
    std::mutex fault_m;
    rt.on_fault = [&](const Fault& f) {
        std::lock_guard<std::mutex> lock(fault_m);
        faults.push_back(f);
    };
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
        named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
    }
    rt.name_imports(named);
    const FnRow rows[] = {{kInitFn, &init_fn}, {kFilter, &filter}, {kQueueCb, &queue_cb}};
    rt.add_table(rows, std::size(rows));
    std::string err;
    tb::Process proc(rt, pe, img.data());
    wse::recomp::kernel::Kernel kern(rt);
    wse::recomp::threadpool::Pool pool(rt, proc, kern);
    sh::Time tm(rt);
    sh::ProcessConfig cfg;
    cfg.command_line = "mb_warband_wse2_x64.exe --module Native";
    cfg.environment["WSE_A"] = "1";
    cfg.environment["Path"] = "C:\\Windows";
    cfg.processors = 4;
    sh::Crt crt(rt, cfg);
    expect(proc.init(&err) && proc.install() >= 2 && kern.install() >= 10 && pool.install() >= 13 && tm.install() >= 8 &&
               crt.install() >= 16,
           "crt: the time, CRT and system-information shims bind");
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& main_thread = proc.create_thread(0, 0);
    tb::Process::attach(s, main_thread);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };

    // Counters: 10 MHz, monotonic, and consistent with GetTickCount.
    alignas(8) std::int64_t f = 0, c0 = 0, c1 = 0;
    (void)call(s, "QueryPerformanceFrequency", {va(&f)});
    (void)call(s, "QueryPerformanceCounter", {va(&c0)});
    const std::uint64_t t0 = call(s, "GetTickCount", {});
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    (void)call(s, "QueryPerformanceCounter", {va(&c1)});
    const std::uint64_t t1 = call(s, "GetTickCount", {});
    expect(f == 10000000 && c1 - c0 >= 200000 && c1 - c0 < 50000000 && t1 - t0 >= 20 && t1 - t0 < 5000,
           "time: QueryPerformanceFrequency is 10 MHz; the counter and GetTickCount advance with real time");

    // SYSTEMTIME <-> FILETIME: 2000-01-01 00:00:00 UTC is 125911584000000000 and a Saturday.
    alignas(8) std::uint16_t st[8] = {2000, 1, 0, 1, 0, 0, 0, 0};
    alignas(8) std::uint64_t ft = 0;
    const bool to_ft = call(s, "SystemTimeToFileTime", {va(st), va(&ft)}) == 1;
    alignas(8) std::uint16_t back[8] = {};
    ft += 10000ULL * (((13 * 60 + 45) * 60 + 30) * 1000ULL + 123) + 864000000000ULL * 59;  // 2000-02-29 13:45:30.123
    const bool to_st = call(s, "FileTimeToSystemTime", {va(&ft), va(back)}) == 1;
    alignas(8) std::uint16_t bad[8] = {2023, 2, 0, 29, 0, 0, 0, 0};
    alignas(8) std::uint64_t dummy = 0;
    expect(to_ft && to_st && back[0] == 2000 && back[1] == 2 && back[3] == 29 && back[2] == 2 && back[4] == 13 &&
               back[5] == 45 && back[6] == 30 && back[7] == 123 && call(s, "SystemTimeToFileTime", {va(bad), va(&dummy)}) == 0 &&
               call(s, "GetLastError", {}) == tb::kErrorInvalidParameter,
           "time: SystemTimeToFileTime / FileTimeToSystemTime (2000-01-01 is 125911584000000000; Feb 29 2023 fails)");
    {
        alignas(8) std::uint64_t ft2000 = 0;
        alignas(8) std::uint16_t y2k[8] = {2000, 1, 0, 1, 0, 0, 0, 0};
        (void)call(s, "SystemTimeToFileTime", {va(y2k), va(&ft2000)});
        alignas(8) std::uint64_t now = 0;
        (void)call(s, "GetSystemTimeAsFileTime", {va(&now)});
        expect(ft2000 == 125911584000000000ULL && now > 133000000000000000ULL, "time: the FILETIME epoch and the current time");
    }
    tm.utc_offset_minutes = 120;
    alignas(8) std::uint8_t tz[172] = {};
    alignas(8) std::uint16_t utc[8] = {2024, 12, 0, 31, 23, 30, 0, 0};
    alignas(8) std::uint16_t local[8] = {};
    std::int32_t bias = 0;
    const std::uint64_t tz_id = call(s, "GetTimeZoneInformation", {va(tz)});
    std::memcpy(&bias, tz, 4);
    expect(tz_id == sh::kTimeZoneIdUnknown && bias == -120 &&
               call(s, "SystemTimeToTzSpecificLocalTime", {0, va(utc), va(local)}) == 1 && local[0] == 2025 &&
               local[1] == 1 && local[3] == 1 && local[4] == 1 && local[5] == 30 && local[2] == 3,
           "time: a +2 h zone: Bias -120, 2024-12-31 23:30 UTC is 2025-01-01 01:30 (a Wednesday)");

    // Pointer encoding, processor features, command line, environment.
    bool encodes = true;
    for (const std::uint64_t p : {0ULL, 1ULL, 0x140001234ULL, ~0ULL}) {
        const std::uint64_t e = call(s, "EncodePointer", {p});
        encodes = encodes && e != p && call(s, "DecodePointer", {e}) == p;
    }
    expect(encodes && call(s, "IsProcessorFeaturePresent", {10}) == 1 && call(s, "IsProcessorFeaturePresent", {37}) == 1 &&
               call(s, "IsProcessorFeaturePresent", {38}) == 0 && call(s, "IsProcessorFeaturePresent", {39}) == 0,
           "crt: EncodePointer / DecodePointer round-trip; features match the CPU profile (SSE4.1 yes, SSE4.2 and AVX no)");
    const auto* cmd_a = reinterpret_cast<const char*>(static_cast<std::uintptr_t>(call(s, "GetCommandLineA", {})));
    const auto* cmd_w = reinterpret_cast<const char16_t*>(static_cast<std::uintptr_t>(call(s, "GetCommandLineW", {})));
    expect(std::string(cmd_a) == cfg.command_line && std::u16string(cmd_w) == u"mb_warband_wse2_x64.exe --module Native",
           "crt: GetCommandLineA / W");
    const char unset[] = "wse_a";
    (void)call(s, "SetEnvironmentVariableA", {va(unset), 0});
    const char name[] = "NEW";
    const char value[] = "x";
    (void)call(s, "SetEnvironmentVariableA", {va(name), va(value)});
    const std::uint64_t block = call(s, "GetEnvironmentStringsW", {});
    std::u16string all;
    for (const auto* p = reinterpret_cast<const char16_t*>(static_cast<std::uintptr_t>(block)); *p != 0;) {
        const std::u16string entry(p);
        all += entry + u";";
        p += entry.size() + 1;
    }
    expect(all == u"NEW=x;Path=C:\\Windows;" && call(s, "FreeEnvironmentStringsW", {block}) == 1 &&
               call(s, "FreeEnvironmentStringsW", {block}) == 0,
           "crt: SetEnvironmentVariableA (case-insensitive delete) and the environment block");

    // InitOnceExecuteOnce runs its callback once; the top-level exception filter.
    alignas(8) std::uint64_t once = 0;
    g_init_calls = 0;
    const bool i1 = call(s, "InitOnceExecuteOnce", {va(&once), kInitFn, 0x77, 0}) == 1;
    const bool i2 = call(s, "InitOnceExecuteOnce", {va(&once), kInitFn, 0x77, 0}) == 1;
    expect(i1 && i2 && g_init_calls == 1 && once == 2, "crt: InitOnceExecuteOnce runs the callback once");
    alignas(8) std::uint64_t once_ctx = 0;
    std::uint64_t ctx_out = 0;
    std::uint64_t ctx_out2 = 0;
    g_init_calls = 0;
    const bool ic1 = call(s, "InitOnceExecuteOnce", {va(&once_ctx), kInitFn, 0x77, va(&ctx_out)}) == 1;
    const bool ic2 = call(s, "InitOnceExecuteOnce", {va(&once_ctx), kInitFn, 0x77, va(&ctx_out2)}) == 1;
    expect(ic1 && ic2 && g_init_calls == 1 && ctx_out == 0x12345678ULL && ctx_out2 == 0x12345678ULL &&
               once_ctx == (0x12345678ULL | 2ULL),
           "crt: InitOnceExecuteOnce preserves and returns the callback context pointer");
    expect(call(s, "UnhandledExceptionFilter", {0x1234}) == 0 && call(s, "SetUnhandledExceptionFilter", {kFilter}) == 0 &&
               call(s, "SetUnhandledExceptionFilter", {kFilter}) == kFilter && call(s, "UnhandledExceptionFilter", {0x1234}) == 1,
           "crt: UnhandledExceptionFilter calls the filter SetUnhandledExceptionFilter installed");

    // System information.
    alignas(8) std::uint8_t si[48] = {};
    (void)call(s, "GetSystemInfo", {va(si)});
    std::uint32_t page = 0, cpus = 0;
    std::memcpy(&page, si + 4, 4);
    std::memcpy(&cpus, si + 32, 4);
    alignas(8) std::uint32_t len = 8;
    alignas(8) std::uint8_t lpi[4 * 32] = {};
    const bool small = call(s, "GetLogicalProcessorInformation", {va(lpi), va(&len)}) == 0 &&
                       call(s, "GetLastError", {}) == sh::kErrorInsufficientBuffer && len == 128;
    const bool full = call(s, "GetLogicalProcessorInformation", {va(lpi), va(&len)}) == 1 && lpi[32] == 2;
    alignas(8) std::uint8_t ver[276] = {};
    ver[0] = 20;  // 276 = 0x114
    ver[1] = 1;
    alignas(8) std::uint8_t mem[64] = {64};
    const bool v = call(s, "GetVersionExW", {va(ver)}) == 1 && ver[4] == 6 && ver[8] == 2 && ver[12] == 0xF0 && ver[13] == 0x23;
    const bool m = call(s, "GlobalMemoryStatusEx", {va(mem)}) == 1 && mem[8 + 4] == 2;  // 8 GiB = 2 << 32
    expect(page == 4096 && cpus == 4 && small && full && v && m,
           "sysinfo: GetSystemInfo, GetLogicalProcessorInformation (sizes), GetVersionExW 6.2.9200, GlobalMemoryStatusEx");
    // GetSystemCpuSetInformation (WSE2 finds its performance cores with it): the size it needs,
    // then one 32-byte entry per processor, ids 0x100 + i.
    {
        alignas(8) std::uint8_t sets[4 * 32] = {};
        alignas(8) std::uint32_t need = 0;
        const bool ask = call(s, "GetSystemCpuSetInformation", {0, 0, va(&need), 0, 0}) == 0 && need == 128;
        const bool got = call(s, "GetSystemCpuSetInformation", {va(sets), 128, va(&need), 0, 0}) == 1;
        std::uint32_t size0 = 0, id0 = 0, id3 = 0;
        std::memcpy(&size0, sets, 4);
        std::memcpy(&id0, sets + 8, 4);
        std::memcpy(&id3, sets + 96 + 8, 4);
        expect(ask && got && size0 == 32 && id0 == 0x100 && id3 == 0x103 && sets[96 + 14] == 3,
               "sysinfo: GetSystemCpuSetInformation (size, then one entry per processor)");
    }

    // ntdll!RtlGetVersion (reached through GetProcAddress): 10.0.19045 whatever the size, and the
    // EX fields only for exactly 284, as on Windows 10.0.19045.
    auto rtl_get_version = [&](std::uint8_t* buf) {
        const Runtime::ImportShim* shim = rt.named_shim("ntdll.dll", "RtlGetVersion");
        if (shim == nullptr) {
            return std::uint64_t{0xBADBADBAD};
        }
        constexpr std::uint64_t kRet = 0x140031000ULL;
        const std::uint64_t rsp0 = s.gpr[4];
        s.gpr[4] = ((rsp0 - 0x80) & ~std::uint64_t{15}) - 8;
        std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
        s.gpr[1] = va(buf);
        s.gpr[0] = 0xBADBADBAD;
        (*shim)(s);
        s.gpr[4] = rsp0;
        return s.gpr[0];
    };
    auto u32_at = [](const std::uint8_t* b, std::size_t off) {
        std::uint32_t x = 0;
        std::memcpy(&x, b + off, 4);
        return x;
    };
    alignas(8) std::uint8_t rv[300];
    bool rtl = true;
    for (const std::uint32_t size : {276U, 284U, 100U, 300U}) {
        std::memset(rv, 0xCC, sizeof rv);
        std::memcpy(rv, &size, 4);
        const bool ex = size == 284;
        rtl = rtl && rtl_get_version(rv) == 0 && u32_at(rv, 4) == 10 && u32_at(rv, 8) == 0 &&
              u32_at(rv, 12) == 19045 && u32_at(rv, 16) == 2 && rv[20] == 0 && rv[21] == 0 && rv[22] == 0xCC &&
              (ex ? (rv[276] == 0 && rv[278] == 0 && rv[280] == 0 && rv[281] == 1 && rv[282] == 1)
                  : (rv[276] == 0xCC && rv[282] == 0xCC)) &&
              rv[283] == 0xCC;
    }
    expect(rtl, "sysinfo: RtlGetVersion 10.0.19045 for any size, EX fields only at 284 (as on Windows)");

    // ConcRT Win7/Win8 APIs: SetThreadGroupAffinity, GetThreadGroupAffinity,
    // GetCurrentProcessorNumberEx, GetLogicalProcessorInformationEx(RelationAll), UMS stubs, Ro*.
    {
        auto call_shim = [&](const char* dll, const char* name, std::initializer_list<std::uint64_t> args) {
            const Runtime::ImportShim* shim = rt.named_shim(dll, name);
            if (shim == nullptr) {
                return std::uint64_t{0xBADBADBAD};
            }
            constexpr std::uint64_t kRet = 0x140031000ULL;
            const std::uint64_t rsp0 = s.gpr[4];
            s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
            static constexpr int kArgReg[4] = {1, 2, 8, 9};
            std::size_t idx = 0;
            for (const std::uint64_t a : args) {
                if (idx < 4) s.gpr[kArgReg[idx]] = a;
                ++idx;
            }
            s.gpr[4] -= 8;
            std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
            s.gpr[0] = 0xBADBADBAD;
            (*shim)(s);
            s.gpr[4] = rsp0;
            return s.gpr[0];
        };
        auto k32_ex = [&](const char* name, std::initializer_list<std::uint64_t> args) {
            return call_shim("KERNEL32.dll", name, args);
        };
        alignas(8) std::uint8_t aff[16] = {};
        alignas(8) std::uint8_t prev[16] = {};
        std::memset(prev, 0xCC, sizeof prev);
        const bool gga = k32_ex("GetThreadGroupAffinity", {teb::kCurrentThread, va(aff)}) == 1 &&
                         u32_at(aff, 0) == 0xF && u32_at(aff, 8) == 0;
        const bool sga = k32_ex("SetThreadGroupAffinity", {teb::kCurrentThread, va(aff), va(prev)}) == 1 &&
                         u32_at(prev, 0) == 0xF && u32_at(prev, 8) == 0;
        alignas(8) std::uint32_t pn = 0xDEADBEEFU;
        const bool cpn = k32_ex("GetCurrentProcessorNumberEx", {va(&pn)}) == 0 && pn == 0;

        alignas(8) std::uint32_t ex_len = 0;
        const std::uint32_t want_len = 4U * 48U + 176U;  // 4 cores + numa + package + group
        const bool ex_probe = k32_ex("GetLogicalProcessorInformationEx", {0xFFFFU, 0, va(&ex_len)}) == 0 &&
                              call(s, "GetLastError", {}) == sh::kErrorInsufficientBuffer && ex_len == want_len;
        std::vector<std::uint8_t> ex_buf(want_len, 0U);
        const bool ex_ok =
            k32_ex("GetLogicalProcessorInformationEx", {0xFFFFU, va(ex_buf.data()), va(&ex_len)}) == 1 &&
            ex_len == want_len;
        bool saw_pkg = false, saw_numa = false, saw_grp = false;
        for (std::size_t off = 0; off + 8 <= ex_buf.size();) {
            const std::uint32_t rel = u32_at(ex_buf.data(), off);
            const std::uint32_t sz = u32_at(ex_buf.data(), off + 4);
            if (sz == 0 || off + sz > ex_buf.size()) break;
            if (rel == 1 && sz >= 48) saw_numa = u32_at(ex_buf.data(), off + 32) == 0xF;
            if (rel == 3 && sz >= 48) {
                std::uint16_t gc = 0;
                std::memcpy(&gc, ex_buf.data() + off + 30, 2);
                saw_pkg = gc == 1 && u32_at(ex_buf.data(), off + 32) == 0xF;
            }
            if (rel == 4 && sz >= 80) saw_grp = ex_buf[off + 32] == 4 && u32_at(ex_buf.data(), off + 72) == 0xF;
            off += sz;
        }

        sh::Modules mods(rt);
        mods.install();
        const char k32_s[] = "kernel32.dll";
        const char combase_s[] = "combase.dll";
        const char ro_init_s[] = "RoInitialize";
        const char ro_uninit_s[] = "RoUninitialize";
        const char ums_s[] = "CreateUmsCompletionList";
        const std::uint64_t h_k32 = k32_ex("GetModuleHandleA", {va(k32_s)});
        const std::uint64_t h_cb = k32_ex("LoadLibraryExA", {va(combase_s), 0, 0x800});
        const bool procs = h_k32 != 0 && h_cb != 0 &&
                           k32_ex("GetProcAddress", {h_k32, va(ums_s)}) != 0 &&
                           k32_ex("GetProcAddress", {h_cb, va(ro_init_s)}) != 0 &&
                           k32_ex("GetProcAddress", {h_cb, va(ro_uninit_s)}) != 0 &&
                           k32_ex("CreateUmsCompletionList", {0}) == 0 &&
                           call(s, "GetLastError", {}) == 50 &&
                           call_shim("combase.dll", "RoInitialize", {0}) == 0 &&
                           call_shim("combase.dll", "RoUninitialize", {}) == 0;
        expect(gga && sga && cpn && ex_probe && ex_ok && saw_numa && saw_pkg && saw_grp && procs,
               "sysinfo: ConcRT Win7/Win8 affinity, GetLogicalProcessorInformationEx, UMS stubs, combase Ro*");
    }

    // Timer queues: a one-shot timer, then a periodic one deleted with INVALID_HANDLE_VALUE.
    const std::uint64_t q = call(s, "CreateTimerQueue", {});
    alignas(8) std::uint64_t t = 0;
    const bool made = call(s, "CreateTimerQueueTimer", {va(&t), q, kQueueCb, 0xF0, 5, 0, 0}) == 1 && t != 0;
    const bool fired = pool_test::until(g_queue, 2);
    alignas(8) std::uint64_t t2 = 0;
    (void)call(s, "CreateTimerQueueTimer", {va(&t2), q, kQueueCb, 0xF1, 1, 2, 0});
    const bool periodic = pool_test::until(g_queue, 8);
    const bool deleted = call(s, "DeleteTimerQueueTimer", {q, t2, threadpool::kInvalidHandle}) == 1;
    const std::size_t after = pool_test::size_of(g_queue);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    expect(made && fired && g_queue[0] == 0xF0 && g_queue[1] == 1 && periodic && deleted &&
               pool_test::size_of(g_queue) == after && call(s, "DeleteTimerQueueTimer", {q, t, 0}) == 1,
           "timer queues: one-shot and periodic CreateTimerQueueTimer; DeleteTimerQueueTimer stops it");

    // ExitProcess: the exit callback gets the code and the thread unwinds out.
    std::uint32_t exit_seen = 0;
    crt.on_exit = [&](std::uint32_t code) { exit_seen = code; };
    (void)call(s, "ExitProcess", {3});
    expect(exit_seen == 3 && crt.exited() && crt.exit_code() == 3 && s.unwind_rsp == tb::kThreadExitUnwind,
           "crt: ExitProcess reports the code and unwinds the calling thread");
    expect(faults.empty(), "crt: no faults");
}

// --- R4 strings, locale and memory (`shim_strings.h`, `shim_memory.h`) ---------------------------
void test_strings_memory() {
    using thr_test::call;
    namespace tb = wse::recomp::teb;
    namespace sh = wse::recomp::shim;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
        named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
    }
    rt.name_imports(named);
    std::string err;
    tb::Process proc(rt, pe, img.data());
    sh::Memory mem(rt);
    sh::Strings str(rt, mem);
    expect(proc.init(&err) && proc.install() >= 2 && mem.install() >= 7 && str.install() >= 8,
           "strings: the string, locale and memory shims bind");
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& t = proc.create_thread(0, 0);
    tb::Process::attach(s, t);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };

    expect(call(s, "GetACP", {}) == 1252 && call(s, "GetOEMCP", {}) == 437,
           "strings: the process runs with ANSI code page 1252 and OEM code page 437 (English defaults)");
    // CP_ACP / CP_OEMCP resolve to those: 0x80 is the euro sign in 1252 and C-cedilla in 437.
    const char hi[] = {static_cast<char>(0x80), 0};
    alignas(4) char16_t w[4] = {};
    const bool acp = call(s, "MultiByteToWideChar", {0, 0, va(hi), 1, va(w), 4}) == 1 && w[0] == 0x20AC;
    const bool oem = call(s, "MultiByteToWideChar", {1, 0, va(hi), 1, va(w), 4}) == 1 && w[0] == 0xC7;
    expect(acp && oem, "strings: CP_ACP is 1252 and CP_OEMCP is 437");
    // A string comparison the corpus also checks against Windows: "_a" < "ab" < "a-b".
    const char16_t u1[] = u"_a", u2[] = u"ab", u3[] = u"a-b";
    expect(call(s, "CompareStringEx", {0, 0, va(u1), ~0ULL, va(u2), ~0ULL}) == 1 &&
               call(s, "CompareStringEx", {0, 0, va(u2), ~0ULL, va(u3), ~0ULL}) == 1,
           "strings: word-sort order (punctuation first, hyphens ignored until the tie-break)");

    // FormatMessage into a buffer it allocates, freed with LocalFree.
    alignas(8) std::uint64_t text = 0;
    const std::uint64_t n = call(s, "FormatMessageA", {0x100 | 0x200 | 0x1000, 0, 5, 0, va(&text), 0, 0});
    expect(n == 19 && text != 0 &&
               std::string(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(text))) == "Access is denied.\r\n" &&
               call(s, "LocalFree", {text}) == 0,
           "strings: FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER) for error 5, then LocalFree");

    // Heap blocks: a foreign pointer is not freed; growing keeps contents; VirtualQuery.
    const std::uint64_t heap = call(s, "GetProcessHeap", {});
    auto& hst = wse::recomp::shim::Memory::stats();
    const std::int64_t bytes0 = hst.bytes[0].load();
    const std::int64_t blocks0 = hst.blocks[0].load();
    const std::int64_t big0 = hst.big_bytes.load();
    const std::uint64_t big = call(s, "HeapAlloc", {heap, 0, 2U << 20});
    const bool counted = hst.bytes[0].load() == bytes0 + (2 << 20) && hst.blocks[0].load() == blocks0 + 1 &&
                         hst.big_bytes.load() == big0 + (2 << 20);
    const std::uint64_t shrunk = call(s, "HeapReAlloc", {heap, 0, big, 100});
    const bool shrunk_counted = shrunk == big && hst.bytes[0].load() == bytes0 + 100 && hst.big_bytes.load() == big0;
    expect(big != 0 && counted && shrunk_counted && call(s, "HeapFree", {heap, 0, shrunk}) == 1 &&
               hst.bytes[0].load() == bytes0 && hst.blocks[0].load() == blocks0,
           "memory: the report's heap counters follow HeapAlloc, an in-place shrink and HeapFree");
    const std::uint64_t p = call(s, "HeapAlloc", {heap, 8, 24});
    alignas(16) static std::uint8_t foreign[64];
    const bool freed_foreign = call(s, "HeapFree", {heap, 0, va(foreign + 16)}) != 0;
    *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p)) = 0x42;
    const std::uint64_t q = call(s, "HeapReAlloc", {heap, 8, p, 4096});
    expect(p != 0 && !freed_foreign && q != 0 && call(s, "HeapSize", {heap, 0, q}) == 4096 &&
               *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(q)) == 0x42 &&
               *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(q + 4000)) == 0 && call(s, "HeapFree", {heap, 0, q}) == 1,
           "memory: HeapReAlloc with HEAP_ZERO_MEMORY keeps contents and zeroes the growth; a foreign pointer is refused");
    // Default mode: out-of-band headers are OFF (inline header used for all sizes).
    expect(!mem.oob_headers() && mem.oob_tail_guard() == wse::recomp::shim::Memory::kDefaultTailGuard,
           "memory: out-of-band headers are OFF by default with 16-byte default tail guard");
    {
        const std::int64_t u0 = hst.usable_bytes.load();
        const std::uint64_t p_def = call(s, "HeapAlloc", {heap, 8, 4096});
        expect(p_def != 0 && (p_def & 15U) == 0U && call(s, "HeapSize", {heap, 0, p_def}) == 4096 &&
                   call(s, "HeapValidate", {heap, 0, p_def}) == 1 && call(s, "HeapFree", {heap, 0, p_def}) == 1 &&
                   hst.usable_bytes.load() == u0,
               "memory: default-off 4 KiB HeapAlloc/HeapSize/HeapValidate/HeapFree round-trip cleanly");
    }
    // Enabled mode: out-of-band headers for >= 1 KiB with 16-byte tail guard and full Heap*/Local* parity.
    {
        mem.set_oob_headers(true, 16U);
        const std::int64_t u0 = hst.usable_bytes.load();
        const std::int64_t b0 = hst.bytes[0].load();
        const std::int64_t n0 = hst.blocks[0].load();
        const std::uint64_t p4k = call(s, "HeapAlloc", {heap, 8, 4096});
        const std::int64_t u_p4k = hst.usable_bytes.load() - u0;
        bool all_zero = (p4k != 0 && (p4k & 15U) == 0U);
        for (std::size_t i = 0; all_zero && i < 4096U; ++i) {
            if (reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p4k))[i] != 0U) all_zero = false;
        }
        // Tail guard safety: writing 16 bytes past the requested size stays inside the allocated
        // slack and does not corrupt HeapSize, HeapValidate, or HeapFree.
        if (p4k != 0) {
            std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p4k + 4096U)), 0xCC, 16U);
        }
        expect(all_zero && u_p4k >= static_cast<std::int64_t>(4096U + 16U) &&
                   call(s, "HeapSize", {heap, 0, p4k}) == 4096 &&
                   call(s, "HeapValidate", {heap, 0, p4k}) == 1,
               "memory: OOB 4 KiB HeapAlloc keeps 16-byte tail guard and exact HeapSize");
        // HEAP_REALLOC_IN_PLACE_ONLY: grow fails (original intact), shrink succeeds in place.
        *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p4k + 123)) = 0x7A;
        expect(call(s, "HeapReAlloc", {heap, 0x10, p4k, 8192}) == 0 &&
                   call(s, "HeapSize", {heap, 0, p4k}) == 4096,
               "memory: side-table HEAP_REALLOC_IN_PLACE_ONLY refuses growth");
        const std::uint64_t p_shrunk = call(s, "HeapReAlloc", {heap, 0x10, p4k, 512});
        expect(p_shrunk == p4k && call(s, "HeapSize", {heap, 0, p_shrunk}) == 512 &&
                   *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p_shrunk + 123)) == 0x7A,
               "memory: side-table HEAP_REALLOC_IN_PLACE_ONLY shrinks in place below threshold");
        // Grow side-table block across 64 KiB boundary with HEAP_ZERO_MEMORY, verify tail guard, then shrink.
        const std::uint64_t p64k = call(s, "HeapReAlloc", {heap, 8, p_shrunk, 65536});
        if (p64k != 0) {
            std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p64k + 65536U)), 0xDD, 16U);
        }
        expect(p64k != 0 && (p64k & 15U) == 0U && call(s, "HeapSize", {heap, 0, p64k}) == 65536 &&
                   *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p64k + 123)) == 0x7A &&
                   *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p64k + 65535)) == 0,
               "memory: side-table HeapReAlloc grows to 64 KiB with zero-fill and tail guard");
        const std::uint64_t p_small = call(s, "HeapReAlloc", {heap, 8, p64k, 256});
        expect(p_small != 0 && call(s, "HeapSize", {heap, 0, p_small}) == 256 &&
                   *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p_small + 123)) == 0x7A &&
                   call(s, "HeapFree", {heap, 0, p_small}) == 1,
               "memory: side-table HeapReAlloc transitions cleanly back to inline block and frees");
        expect(hst.usable_bytes.load() == u0 && hst.bytes[0].load() == b0 && hst.blocks[0].load() == n0,
               "memory: side-table counters return to exact baseline after frees");
        mem.set_oob_headers(false);
    }
    const std::uint64_t v = call(s, "VirtualAlloc", {0, 3 * 65536, 0x3000, 0x04});
    alignas(8) std::uint64_t mbi[6] = {};
    const bool q1 = call(s, "VirtualQuery", {v + 0x1234, va(mbi), 48}) == 48 && mbi[0] == v + 0x1000 && mbi[1] == v &&
                    mbi[3] == 3 * 65536 - 0x1000;
    expect(v != 0 && (v & 0xFFFF) == 0 && q1 && call(s, "VirtualFree", {v, 0, 0x8000}) == 1,
           "memory: VirtualAlloc is 64 KiB aligned; VirtualQuery reports the region; VirtualFree releases it");
    expect(faults.empty(), "strings: no faults");
}

// --- R4 files (`shim_files.h`): mounts, the install overlay, virtual directories ------------------
void test_files() {
    using thr_test::call;
    namespace tb = wse::recomp::teb;
    namespace sh = wse::recomp::shim;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    std::vector<PeImport> named;
    for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
        named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
    }
    named.push_back({thr_test::kSlotBase + 8 * std::size(thr_test::kNames), "SHELL32.dll", "SHGetFolderPathA", 0});
    rt.name_imports(named);
    const std::uint64_t sh_slot = thr_test::kSlotBase + 8 * std::size(thr_test::kNames);
    std::string err;
    tb::Process proc(rt, pe, img.data());
    wse::recomp::kernel::Kernel kern(rt);
    wse::platform::MemoryVfs install;
    wse::platform::MemoryVfs user;
    (void)install.write_text("Modules/Native/module.ini", "native");
    (void)install.write_text("Modules/Native/Data/old.txt", "old");
    (void)install.write_text("Modules/Native/Textures/Keep.TXT", "abc");
    sh::FilesConfig cfg;
    cfg.install = &install;
    cfg.user = &user;
    sh::Files files(rt, kern, cfg);
    expect(proc.init(&err) && proc.install() >= 2 && kern.install() >= 10 && files.install() >= 11,
           "files: the file shims bind");
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& t = proc.create_thread(0, 0);
    tb::Process::attach(s, t);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };

    char cwd[64] = {};
    expect(call(s, "GetCurrentDirectoryA", {64, va(cwd)}) == 7 && std::string(cwd) == "C:\\WSE2" &&
               files.canonical("modules\\.\\native\\..\\Native\\module.ini.") == "C:\\WSE2\\modules\\Native\\module.ini",
           "files: the process starts in C:\\WSE2; paths are made absolute and canonical (trailing dot dropped)");

    // Reading from the install (case-insensitively), writing to the layer, the install untouched.
    const char ini[] = "MODULES\\NATIVE\\Module.INI";
    const std::uint64_t h = call(s, "CreateFileA", {va(ini), 0xC0000000ULL, 0, 0, 3, 0x80, 0});
    char buf[16] = {};
    alignas(4) std::uint32_t n = 0;
    const bool read = h != ~0ULL && call(s, "ReadFile", {h, va(buf), 16, va(&n), 0}) == 1 && n == 6 &&
                      std::string(buf, 6) == "native";
    const char more[] = "!";
    (void)call(s, "WriteFile", {h, va(more), 1, va(&n), 0});
    (void)call(s, "CloseHandle", {h});

    // A file the game keeps open to the end (rgl_log.txt): the run ends with std::_Exit, which
    // closes no handle, so each write must already be in the layer.
    {
        const char log_name[] = "rgl_log.txt";
        const std::uint64_t lh = call(s, "CreateFileA", {va(log_name), 0x40000000ULL, 1, 0, 2, 0x80, 0});
        const char line1[] = "Loading Module...\n";
        const char line2[] = "Finished All...\n";
        alignas(4) std::uint32_t wn = 0;
        (void)call(s, "WriteFile", {lh, va(line1), sizeof(line1) - 1, va(&wn), 0});
        std::string after1;
        const bool first = user.read_text("install/rgl_log.txt", after1) && after1 == line1;
        (void)call(s, "WriteFile", {lh, va(line2), sizeof(line2) - 1, va(&wn), 0});
        std::string after2;
        const bool second = user.read_text("install/rgl_log.txt", after2) && after2 == std::string(line1) + line2;
        expect(lh != ~0ULL && first && second,
               "files: a file still open has each write in the layer (a run ending in _Exit keeps its log)");
        (void)call(s, "CloseHandle", {lh});
    }
    std::string layer;
    std::string original;
    expect(read && user.read_text("install/Modules/Native/module.ini", layer) && layer == "native!" &&
               install.read_text("Modules/Native/module.ini", original) && original == "native",
           "files: an install file reads through the overlay; a change goes to the writable layer only");

    // Deleting an install file hides it; the install still has it.
    const char old[] = "C:\\WSE2\\Modules\\Native\\Data\\old.txt";
    expect(call(s, "DeleteFileA", {va(old)}) == 1 && call(s, "GetFileAttributesA", {va(old)}) == 0xFFFFFFFFU &&
               install.is_file("Modules/Native/Data/old.txt"),
           "files: deleting an install file hides it from the guest without touching the install");

    // FindFirstFile on one exact name (how the game checks each texture): the spelling on disk and
    // the size, as a directory listing would give; a missing or deleted name is not found.
    {
        alignas(4) std::uint8_t fd1[320] = {};
        const char keep[] = "C:\\WSE2\\modules\\native\\TEXTURES\\keep.txt";
        const std::uint64_t fh = call(s, "FindFirstFileA", {va(keep), va(fd1)});
        std::uint32_t size_low = 0;
        std::memcpy(&size_low, fd1 + 32, 4);
        const bool found = fh != ~0ULL && std::string(reinterpret_cast<const char*>(fd1 + 44)) == "Keep.TXT" &&
                           size_low == 3U && call(s, "FindNextFileA", {fh, va(fd1)}) == 0;
        if (fh != ~0ULL) (void)call(s, "FindClose", {fh});
        const char nope[] = "C:\\WSE2\\Modules\\Native\\Textures\\nope.txt";
        const bool missing = call(s, "FindFirstFileA", {va(nope), va(fd1)}) == sh::kInvalidHandleValue;
        const bool deleted = call(s, "FindFirstFileA", {va(old), va(fd1)}) == sh::kInvalidHandleValue;
        expect(found && missing && deleted,
               "files: FindFirstFile on an exact name gives the on-disk spelling and size; missing and deleted names fail");
    }

    // A name the narrow API cannot spell is left out of its listing; the wide API still gives it.
    {
        alignas(4) std::uint8_t fd1[592] = {};
        (void)install.write_text("Modules/Mixed/a.txt", "a");
        (void)install.write_text("Modules/Mixed/\xE8\xAF\xB4\xE6\x98\x8E.txt", "b");
        const char all[] = "C:\\WSE2\\Modules\\Mixed\\*.txt";
        const std::uint64_t fh = call(s, "FindFirstFileA", {va(all), va(fd1)});
        const bool only_a = fh != ~0ULL && std::string(reinterpret_cast<const char*>(fd1 + 44)) == "a.txt" &&
                            call(s, "FindNextFileA", {fh, va(fd1)}) == 0;
        const char16_t wall[] = u"C:\\WSE2\\Modules\\Mixed\\*.txt";
        const std::uint64_t wh = call(s, "FindFirstFileW", {va(wall), va(fd1)});
        expect(only_a && wh != ~0ULL && call(s, "FindNextFileW", {wh, va(fd1)}) == 1,
               "files: a narrow listing leaves out names outside the code page, a wide one keeps them");
    }

    // The install's font for a module's one: the language's pair, else the root pair.
    {
        const auto font = [&](const char* lang, const char* rel) { return sh::files_detail::base_font_rel(install, lang, rel); };
        const bool none = font("cns", "Modules/X/Textures/font.dds").empty();
        for (const char* p : {"Textures/font.dds", "Data/font_data.xml", "Textures/languages/cns/font.dds",
                              "Data/languages/cns/font_data.xml", "Textures/languages/ru/font.dds"}) {
            (void)install.write_text(p, "x");
        }
        expect(none && font("cns", "modules/X/textures/FONT.dds") == "Textures/languages/cns/font.dds" &&
                   font("cns", "Modules/X/Data/languages/cns/font_data.xml") == "Data/languages/cns/font_data.xml" &&
                   font("ru", "Modules/X/Textures/font.dds") == "Textures/font.dds" &&
                   font("cns", "Textures/font.dds").empty() && font("cns", "Modules/X/Textures/a.dds").empty(),
               "files: a module's font maps to the install's matching pair");
        (void)install.write_text("Modules/X/Textures/font.dds", "module's");
        const char mod_font[] = "C:\\WSE2\\Modules\\X\\Textures\\font.dds";
        n = 0;
        const auto size_now = [&] {
            const std::uint64_t h = call(s, "CreateFileA", {va(mod_font), 0x80000000U, 1, 0, 3, 0, 0});
            const std::uint64_t got = h != ~0ULL ? call(s, "ReadFile", {h, va(buf), 16, va(&n), 0}) * n : 0;
            (void)call(s, "CloseHandle", {h});
            return got;
        };
        const std::uint64_t own = size_now();
        sh::base_font_language() = "cns";
        const std::uint64_t base = size_now();
        sh::base_font_language().clear();
        expect(own == 8 && base == 1 && size_now() == 8, "files: the font switch reads the install's font, and only while on");
    }

    // Ancestors of mounts are read-only directories that list the mounts below them.
    alignas(4) std::uint8_t fd[320] = {};
    const char users[] = "C:\\Users\\*";
    const std::uint64_t f = call(s, "FindFirstFileA", {va(users), va(fd)});
    std::vector<std::string> names;
    if (f != ~0ULL) {
        do {
            names.emplace_back(reinterpret_cast<const char*>(fd + 44));
        } while (call(s, "FindNextFileA", {f, va(fd)}) == 1);
        (void)call(s, "FindClose", {f});
    }
    const char root[] = "C:\\";
    const char newdir[] = "C:\\NewTop";
    expect(names == std::vector<std::string>{".", "..", "Player"} && (call(s, "GetFileAttributesA", {va(root)}) & 0x10) != 0 &&
               call(s, "CreateDirectoryA", {va(newdir), 0}) == 0,
           "files: C:\\Users lists the profile; C:\\ is a directory; nothing can be created outside the mounts");

    // SHGetFolderPathA(CSIDL_PERSONAL) names the layer's Documents, which then exists.
    char docs[260] = {};
    s.gpr[1] = 0;
    s.gpr[2] = 5;
    s.gpr[8] = 0;
    s.gpr[9] = 0;
    {
        // Five arguments: the fifth (the buffer) above the shadow area, as `thr_test::call` lays out.
        const std::uint64_t rsp0 = s.gpr[4];
        s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
        const std::uint64_t buf_va = va(docs);
        std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20), &buf_va, 8);
        rt_test::push_and_hook(&s, 0x140031000ULL, sh_slot, true);
        s.gpr[4] = rsp0;
    }
    expect(s.gpr[0] == 0 && std::string(docs) == "C:\\Users\\Player\\Documents" && user.is_dir("Documents"),
           "files: SHGetFolderPathA(CSIDL_PERSONAL) is the profile's Documents in the writable layer");
    expect(faults.empty(), "files: no faults");
}

// --- R3 unwinder (`unwind.h`): hand-built functions, unwind codes and stacks ---------------------
void test_unwinder() {
    namespace uw = wse::recomp::unwind;
    std::vector<std::uint8_t> img(0x1000, 0x90);
    auto put = [&](std::size_t off, std::initializer_list<std::uint8_t> bytes) {
        std::size_t i = off;
        for (const std::uint8_t b : bytes) {
            img[i++] = b;
        }
    };
    // F: push rbx; push rbp; sub rsp, 0x28; ...; add rsp, 0x28; pop rbp; pop rbx; ret
    put(0x100, {0x53, 0x55, 0x48, 0x83, 0xEC, 0x28});
    put(0x130, {0x48, 0x83, 0xC4, 0x28, 0x5D, 0x5B, 0xC3});
    // UNWIND_INFO v1, prolog 6, 3 codes: ALLOC_SMALL 0x28 @6, PUSH rbp @2, PUSH rbx @1
    put(0x200, {0x01, 6, 3, 0, 0x06, 0x42, 0x02, 0x50, 0x01, 0x30, 0, 0});
    // G: push rbp; sub rsp, 0x40; mov [rsp+0x30], rsi; lea rbp, [rsp+0x20]; exception handler
    put(0x300, {0x55, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x89, 0x74, 0x24, 0x30, 0x48, 0x8D, 0x6C, 0x24, 0x20});
    // UNWIND_INFO v1, EHANDLER, prolog 15, 5 slots, frame rbp offset 2 (0x20):
    // SET_FPREG @15, SAVE_NONVOL rsi @10 (+6*8), ALLOC_SMALL 0x40 @5, PUSH rbp @1; handler 0x999
    put(0x280, {0x09, 15, 5, 0x25, 0x0F, 0x03, 0x0A, 0x64, 6, 0, 0x05, 0x72, 0x01, 0x50, 0, 0,
                0x99, 0x09, 0, 0, 0xAB, 0xCD, 0, 0});
    // H: a fragment of F (chained UNWIND_INFO pointing at F's RUNTIME_FUNCTION)
    put(0x500, {0x21, 0, 0, 0, 0x00, 0x01, 0, 0, 0x40, 0x01, 0, 0, 0x00, 0x02, 0, 0});
    const std::vector<PeFunctionRange> fns = {{0x100, 0x140, 0x200, 0}, {0x300, 0x380, 0x280, 0}, {0x400, 0x420, 0x500, 0}};
    const uw::Image image{img.data(), img.size(), kBase, &fns};

    expect(uw::lookup_function(image, kBase + 0x13F) == &fns[0] && uw::lookup_function(image, kBase + 0x140) == nullptr &&
               uw::lookup_function(image, kBase + 0x410) == &fns[2] && uw::lookup_function(image, kBase + 0x50) == nullptr,
           "unwind: lookup_function finds the containing .pdata entry only");

    std::uint64_t s[16] = {};
    const auto at = [&](int i) { return reinterpret_cast<std::uint64_t>(&s[i]); };
    s[5] = 0xB0B0;           // saved rbp
    s[6] = 0xB1B1;           // saved rbx
    s[7] = 0x140009999ULL;   // return address
    auto body = [&] {
        CpuState c;
        c.gpr[4] = at(0);
        c.gpr[3] = 1;
        c.gpr[5] = 2;
        return c;
    };
    CpuState c = body();
    c.rip = kBase + 0x110;
    uw::Result r = uw::virtual_unwind(image, c, uw::kFlagExceptionHandler);
    expect(r.ok && c.rip == 0x140009999ULL && c.gpr[4] == at(8) && c.gpr[3] == 0xB1B1 && c.gpr[5] == 0xB0B0 &&
               r.establisher_frame == at(0) && r.handler == 0,
           "unwind: body of F restores rbx, rbp, rsp and rip");

    c = body();
    c.gpr[4] = at(6);
    c.rip = kBase + 0x101;  // only `push rbx` has run
    r = uw::virtual_unwind(image, c, 0);
    expect(r.ok && c.rip == 0x140009999ULL && c.gpr[4] == at(8) && c.gpr[3] == 0xB1B1 && c.gpr[5] == 2,
           "unwind: a partly run prolog undoes only what ran");

    for (const std::uint64_t pc : {0x130ULL, 0x134ULL, 0x135ULL}) {
        c = body();
        c.gpr[4] = pc == 0x130 ? at(0) : (pc == 0x134 ? at(5) : at(6));
        if (pc == 0x135) {
            c.gpr[5] = 0xB0B0;  // rbp already popped
        }
        c.rip = kBase + pc;
        const std::uint64_t frame_rsp = c.gpr[4];
        r = uw::virtual_unwind(image, c, uw::kFlagExceptionHandler);
        expect(r.ok && c.rip == 0x140009999ULL && c.gpr[4] == at(8) && c.gpr[3] == 0xB1B1 && c.gpr[5] == 0xB0B0,
               "unwind: inside the epilog it is emulated from the instructions");
        expect(r.establisher_frame == frame_rsp && r.handler == 0,
               "unwind: in an epilog the establisher is the frame's rsp before it runs, and no handler");
    }

    c = body();
    c.gpr[4] = at(7);
    c.rip = kBase + 0x50;  // no .pdata: a leaf
    r = uw::virtual_unwind(image, c, 0);
    expect(r.ok && c.rip == 0x140009999ULL && c.gpr[4] == at(8), "unwind: a leaf returns through [rsp]");

    std::uint64_t t[16] = {};
    const auto tat = [&](int i) { return reinterpret_cast<std::uint64_t>(&t[i]); };
    t[6] = 0x5151;            // saved rsi at frame + 0x30
    t[8] = 0xBEEF;            // saved rbp at frame + 0x40
    t[9] = 0x14000AAAAULL;    // return address
    c = CpuState{};
    c.gpr[5] = tat(0) + 0x20;  // rbp = frame + 0x20
    c.gpr[4] = 0x1234;         // rsp is not trusted past SET_FPREG
    c.gpr[6] = 7;
    c.rip = kBase + 0x320;
    r = uw::virtual_unwind(image, c, uw::kFlagExceptionHandler);
    expect(r.ok && c.rip == 0x14000AAAAULL && c.gpr[4] == tat(10) && c.gpr[5] == 0xBEEF && c.gpr[6] == 0x5151 &&
               r.establisher_frame == tat(0) && r.handler == kBase + 0x999 && r.handler_data == kBase + 0x280 + 20,
           "unwind: frame register, SAVE_NONVOL and the exception handler with its data");
    c = CpuState{};
    c.gpr[5] = tat(0) + 0x20;
    c.rip = kBase + 0x320;
    r = uw::virtual_unwind(image, c, uw::kFlagTerminationHandler);
    expect(r.ok && r.handler == 0, "unwind: an exception-only handler is not returned while unwinding");

    c = body();
    c.rip = kBase + 0x410;
    r = uw::virtual_unwind(image, c, 0);
    expect(r.ok && c.rip == 0x140009999ULL && c.gpr[4] == at(8) && c.gpr[3] == 0xB1B1 && c.gpr[5] == 0xB0B0,
           "unwind: a chained fragment unwinds through its parent's codes");
}

// --- R4 modules (`pe_image.h` exports, relocations, resources; `runtime.h` late binding;
// `shim_modules.h`): synthetic images in host memory, plain C++ functions for their code ----------
namespace mod_test {

// A mapped image in host memory, 64 KiB-aligned: PE32+ headers with 16 empty data directories.
struct Img {
    static constexpr std::uint32_t kSize = 0x4000;
    std::vector<std::uint8_t> raw;
    std::uint8_t* p = nullptr;
    std::uint64_t base = 0;
    explicit Img(std::uint64_t preferred) : raw(kSize + 0x10000, 0) {
        const auto a = reinterpret_cast<std::uintptr_t>(raw.data());
        base = (static_cast<std::uint64_t>(a) + 0xFFFF) & ~std::uint64_t{0xFFFF};
        p = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(base));
        put16(0, 0x5A4D);
        put32(0x3C, 0x80);
        put32(0x80, 0x4550);
        put16(0x84, 0x8664);
        put16(0x80 + 20, 0xF0);
        put16(0x80 + 24, 0x20B);
        put64(0x80 + 24 + 24, preferred);
        put32(0x80 + 24 + 56, kSize);
        put32(0x80 + 24 + 108, 16);
    }
    void put16(std::size_t off, std::uint16_t v) { std::memcpy(p + off, &v, 2); }
    void put32(std::size_t off, std::uint32_t v) { std::memcpy(p + off, &v, 4); }
    void put64(std::size_t off, std::uint64_t v) { std::memcpy(p + off, &v, 8); }
    [[nodiscard]] std::uint64_t get64(std::size_t off) const {
        std::uint64_t v = 0;
        std::memcpy(&v, p + off, 8);
        return v;
    }
    [[nodiscard]] std::uint32_t get32(std::size_t off) const {
        std::uint32_t v = 0;
        std::memcpy(&v, p + off, 4);
        return v;
    }
    void dir(unsigned i, std::uint32_t rva, std::uint32_t size) {
        put32(0x80 + 24 + 112 + 8 * std::size_t{i}, rva);
        put32(0x80 + 24 + 112 + 8 * std::size_t{i} + 4, size);
    }
    void str(std::size_t off, const char* s) { std::memcpy(p + off, s, std::strlen(s) + 1); }
    [[nodiscard]] PeImage pe(std::uint32_t entry_rva = 0) const {
        PeImage i;
        i.image_base = base;
        i.size_of_image = kSize;
        i.entry_rva = entry_rva;
        return i;
    }
};

std::uint64_t g_main_args[4];
int g_main_calls = 0;
void mod_alpha(CpuState* s) {
    s->gpr[0] = 77;
    rt_test::guest_ret(s);
}
void mod_six(CpuState* s) {
    s->gpr[0] = 6;
    rt_test::guest_ret(s);
}
void mod_dllmain(CpuState* s) {  // DllMain(h, reason, reserved) -> TRUE
    g_main_args[0] = s->gpr[1];
    g_main_args[1] = s->gpr[2];
    g_main_args[2] = s->gpr[8];
    ++g_main_calls;
    s->gpr[0] = 1;
    rt_test::guest_ret(s);
}

// Calls the shim registered as KERNEL32.dll!`name` as translated code would (Win64 arguments, the
// return address pushed). Returns rax; `returned` is false when the shim did not return.
std::uint64_t call(Runtime& rt, CpuState& s, const char* name, std::initializer_list<std::uint64_t> args,
                   bool* returned = nullptr) {
    constexpr std::uint64_t kRet = 0x140031000ULL;
    const std::uint64_t rsp0 = s.gpr[4];
    s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
    static constexpr int kArgReg[4] = {1, 2, 8, 9};
    std::size_t i = 0;
    for (const std::uint64_t a : args) {
        if (i < 4) {
            s.gpr[kArgReg[i]] = a;
        } else {
            std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
        }
        ++i;
    }
    s.gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
    const Runtime::ImportShim* shim = rt.named_shim("KERNEL32.dll", name);
    if (shim != nullptr) {
        (*shim)(s);
    }
    if (returned != nullptr) {
        *returned = shim != nullptr && s.rip == kRet;
    }
    s.gpr[4] = rsp0;
    return s.gpr[0];
}

std::uint64_t va(const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); }

}  // namespace mod_test

void test_modules() {
    using namespace mod_test;
    namespace sh = wse::recomp::shim;
    std::string err;

    // --- PE readers -------------------------------------------------------------------------
    // The DLL: exports alpha/alias (ordinal 5), an ordinal-only 6, a forwarder fwd (ordinal 7).
    Img dll(0x180000000ULL);
    dll.dir(0, 0x1000, 0x100);
    dll.put32(0x100C, 0x1080);  // Name
    dll.str(0x1080, "TEST.dll");
    dll.put32(0x1010, 5);  // Base
    dll.put32(0x1014, 4);  // NumberOfFunctions
    dll.put32(0x1018, 3);  // NumberOfNames
    dll.put32(0x101C, 0x1040);
    dll.put32(0x1020, 0x1060);
    dll.put32(0x1024, 0x1070);
    dll.put32(0x1040, 0x2000);
    dll.put32(0x1044, 0x2010);
    dll.put32(0x1048, 0x10C0);  // inside the export directory: a forwarder
    dll.put32(0x104C, 0);
    dll.put32(0x1060, 0x10A0);
    dll.put32(0x1064, 0x10A8);
    dll.put32(0x1068, 0x10B0);
    dll.put16(0x1070, 0);
    dll.put16(0x1072, 0);
    dll.put16(0x1074, 2);
    dll.str(0x10A0, "alias");
    dll.str(0x10A8, "alpha");
    dll.str(0x10B0, "fwd");
    dll.str(0x10C0, "KERNEL32.GetTickCount");
    PeExports ex;
    expect(read_pe_exports(dll.p, Img::kSize, ex, &err) && ex.dll_name == "TEST.dll" && ex.entries.size() == 4 &&
               ex.entries[0].name == "alias" && ex.entries[1].name == "alpha" && ex.entries[1].ordinal == 5 &&
               ex.entries[1].rva == 0x2000 && ex.entries[2].name.empty() && ex.entries[2].ordinal == 6 &&
               ex.entries[3].name == "fwd" && ex.entries[3].forwarder == "KERNEL32.GetTickCount",
           "exports: names, ordinals, an ordinal-only entry and a forwarder are read");
    // Base relocations: a DIR64 and a HIGHLOW, moving the DLL from 0x180000000 to where it is.
    dll.dir(5, 0x1400, 0x10);
    dll.put32(0x1400, 0x2000);
    dll.put32(0x1404, 0x10);
    dll.put16(0x1408, static_cast<std::uint16_t>((10U << 12) | 0x100));
    dll.put16(0x140A, static_cast<std::uint16_t>((3U << 12) | 0x108));
    dll.put64(0x2100, 0x180002000ULL);
    dll.put32(0x2108, 0x11223344U);
    const std::uint64_t delta = dll.base - 0x180000000ULL;
    std::size_t applied = 0;
    expect(apply_pe_relocations(dll.p, Img::kSize, dll.base, &applied, &err) && applied == 2 &&
               dll.get64(0x2100) == dll.base + 0x2000 &&
               dll.get32(0x2108) == static_cast<std::uint32_t>(0x11223344U + delta) && dll.get64(0x80 + 24 + 24) == dll.base,
           "relocations: DIR64 and HIGHLOW move by the delta, and the header's ImageBase follows");
    expect(apply_pe_relocations(dll.p, Img::kSize, dll.base, &applied, &err) && applied == 0,
           "relocations: an image already at its base is left alone");
    {
        Img bad(0x180000000ULL);
        bad.dir(5, 0x1400, 0x0C);
        bad.put32(0x1400, 0x2000);
        bad.put32(0x1404, 0x0C);
        bad.put16(0x1408, static_cast<std::uint16_t>((4U << 12) | 0x10));
        expect(!apply_pe_relocations(bad.p, Img::kSize, bad.base, &applied, &err), "relocations: an unknown type fails");
        bad.put16(0x80 + 22, 1);  // IMAGE_FILE_RELOCS_STRIPPED
        expect(!apply_pe_relocations(bad.p, Img::kSize, bad.base, &applied, &err) &&
                   err.find("stripped") != std::string::npos,
               "relocations: an image with relocations stripped cannot move");
    }

    // The exe: imports TEST.dll!alpha, TEST.dll!#6, TEST.dll!missing and KERNEL32.dll!GetTickCount;
    // resources: type 256 { "ABC" (0x409), 7 (0x407 "de", 0x409 "en") }.
    Img exe(0x140000000ULL);
    exe.dir(1, 0x1000, 60);
    exe.put32(0x1000, 0x1100);
    exe.put32(0x100C, 0x1200);
    exe.put32(0x1010, 0x1300);
    exe.put32(0x1014, 0x1140);
    exe.put32(0x1020, 0x1210);
    exe.put32(0x1024, 0x1340);
    exe.str(0x1200, "TEST.dll");
    exe.str(0x1210, "KERNEL32.dll");
    exe.put64(0x1100, 0x1400);
    exe.put64(0x1108, 0x8000000000000006ULL);
    exe.put64(0x1110, 0x1420);
    exe.put64(0x1140, 0x1410);
    exe.str(0x1402, "alpha");
    exe.str(0x1412, "GetTickCount");
    exe.str(0x1422, "missing");
    for (const std::size_t slot : {std::size_t{0x1300}, std::size_t{0x1308}, std::size_t{0x1310}, std::size_t{0x1340}}) {
        exe.put64(slot, 0xDEAD);  // the loader overwrites these
    }
    exe.dir(2, 0x2000, 0x300);
    exe.put16(0x2000 + 14, 1);  // root: one ID entry
    exe.put32(0x2010, 256);
    exe.put32(0x2014, 0x80000000U | 0x18);
    exe.put16(0x2018 + 12, 1);  // type 256: one named, one ID entry
    exe.put16(0x2018 + 14, 1);
    exe.put32(0x2028, 0x80000000U | 0x100);
    exe.put32(0x202C, 0x80000000U | 0x40);
    exe.put32(0x2030, 7);
    exe.put32(0x2034, 0x80000000U | 0x60);
    exe.put16(0x2040 + 14, 1);  // "ABC": 0x409
    exe.put32(0x2050, 0x409);
    exe.put32(0x2054, 0xA0);
    exe.put16(0x2060 + 14, 2);  // 7: 0x407, 0x409
    exe.put32(0x2070, 0x407);
    exe.put32(0x2074, 0xB0);
    exe.put32(0x2078, 0x409);
    exe.put32(0x207C, 0xC0);
    exe.put32(0x20A0, 0x2200);
    exe.put32(0x20A4, 3);
    exe.put32(0x20B0, 0x2210);
    exe.put32(0x20B4, 2);
    exe.put32(0x20C0, 0x2220);
    exe.put32(0x20C4, 2);
    exe.put16(0x2100, 3);
    exe.put16(0x2102, u'A');
    exe.put16(0x2104, u'B');
    exe.put16(0x2106, u'C');
    exe.str(0x2200, "abc");
    exe.str(0x2210, "de");
    exe.str(0x2220, "en");
    PeResourceKey t256;
    t256.id = 256;
    PeResourceKey k7;
    k7.id = 7;
    PeResourceKey abc;
    abc.name = u"abc";
    PeResourceMiss miss = PeResourceMiss::none;
    expect(find_pe_resource(exe.p, Img::kSize, t256, k7, -1, &miss) == 0x20C0 &&
               find_pe_resource(exe.p, Img::kSize, t256, k7, 0x407, &miss) == 0x20B0 &&
               find_pe_resource(exe.p, Img::kSize, t256, abc, -1, &miss) == 0x20A0 && miss == PeResourceMiss::none,
           "resources: by ID and by case-insensitive name; no neutral language picks en-US, or the language asked");
    PeResourceKey k8;
    k8.id = 8;
    PeResourceKey t9;
    t9.id = 9;
    expect(find_pe_resource(exe.p, Img::kSize, t256, k7, 0x40C, &miss) == 0 && miss == PeResourceMiss::language &&
               find_pe_resource(exe.p, Img::kSize, t256, k8, -1, &miss) == 0 && miss == PeResourceMiss::name &&
               find_pe_resource(exe.p, Img::kSize, t9, k7, -1, &miss) == 0 && miss == PeResourceMiss::type &&
               find_pe_resource(dll.p, Img::kSize, t256, k7, -1, &miss) == 0 && miss == PeResourceMiss::no_directory,
           "resources: a missing language, name, type or directory says which");

    // --- the registry -------------------------------------------------------------------------
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    const FnRow rows[] = {{dll.base + 0x2000, &mod_alpha}, {dll.base + 0x2010, &mod_six}, {dll.base + 0x2200, &mod_dllmain}};
    rt.add_table(rows, 3);
    // Late binding: a shim registered before any image imports it binds when the image is named.
    expect(rt.set_import("KERNEL32.dll", "GetTickCount", [](CpuState& st) { win64_return(st, 1234); }) == 0 &&
               rt.has_shims_for("kernel32.DLL") && !rt.has_shims_for("user32.dll"),
           "late binding: a shim registers by name before any image imports it");
    sh::Modules mods(rt);
    expect(mods.add_image("C:\\WSE2\\game.exe", exe.pe(), exe.p, true, &err) != nullptr &&
               mods.add_image("C:\\WSE2\\TEST.DLL", dll.pe(0x2200), dll.p, false, &err) != nullptr,
           "modules: the exe and a DLL register");
    std::vector<std::string> unresolved;
    expect(mods.link(&unresolved) == 2 && unresolved.size() == 1 && unresolved[0] == "TEST.dll!missing",
           "modules: imports from a translated DLL bind to its exports (by name and ordinal); a missing one is listed");
    rt.fill_iat();
    expect(exe.get64(0x1300) == dll.base + 0x2000 && exe.get64(0x1308) == dll.base + 0x2010 &&
               exe.get64(0x1340) == exe.base + 0x1340,
           "modules: the IAT holds the DLL's code for its imports and the slot itself for a shim");
    (void)mods.install();  // binds no slot here (the exe imports none): the shims register by name
    expect(rt.named_shim("KERNEL32.dll", "GetProcAddress") != nullptr &&
               rt.named_shim("KERNELBASE.dll", "LoadLibraryExW") != nullptr &&
               rt.named_shim("ntdll.dll", "RtlPcToFileHeader") != nullptr,
           "modules: the module shims register (KERNEL32, KERNELBASE, ntdll spellings)");
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    alignas(16) static std::uint8_t teb[0x2000];
    s.teb = va(teb);
    auto last_error = [&]() {
        std::uint32_t e = 0;
        std::memcpy(&e, teb + 0x68, 4);
        return e;
    };
    rt_test::push_and_hook(&s, 0x140030000ULL, exe.base + 0x1300, true);
    const std::uint64_t r_alpha = s.gpr[0];
    rt_test::push_and_hook(&s, 0x140030010ULL, exe.base + 0x1340, true);
    expect(faults.empty() && r_alpha == 77 && s.gpr[0] == 1234 && s.rip == 0x140030010ULL,
           "modules: a call through the IAT reaches the DLL's code, and a late-bound shim");
    g_main_calls = 0;
    expect(mods.attach_dlls(s) && g_main_calls == 1 && g_main_args[0] == dll.base && g_main_args[1] == 1 &&
               g_main_args[2] != 0 && mods.attach_dlls(s) && g_main_calls == 1,
           "modules: DllMain runs once with (handle, DLL_PROCESS_ATTACH, non-null for a static load)");

    // GetModuleHandle*
    const std::uint64_t k32 = call(rt, s, "GetModuleHandleA", {va("kernel32.dll")});
    expect(call(rt, s, "GetModuleHandleA", {va("test")}) == dll.base &&
               call(rt, s, "GetModuleHandleA", {va("TEST.DLL")}) == dll.base &&
               call(rt, s, "GetModuleHandleW", {va(u"Test")}) == dll.base && call(rt, s, "GetModuleHandleA", {0}) == exe.base &&
               k32 != 0 && (k32 & 0xFFFF) == 0 &&
               call(rt, s, "GetModuleHandleA", {va("api-ms-win-core-synch-l1-2-0")}) == k32 &&
               call(rt, s, "GetModuleHandleA", {va("C:\\Windows\\System32\\KERNEL32.DLL")}) == k32,
           "GetModuleHandle: by name (case, extension, path), NULL is the exe, API sets are KERNEL32");
    expect(call(rt, s, "GetModuleHandleA", {va("nope.dll")}) == 0 && last_error() == 126,
           "GetModuleHandle: an unloaded module fails with ERROR_MOD_NOT_FOUND");
    std::uint64_t h = 1;
    expect(call(rt, s, "GetModuleHandleExW", {4, dll.base + 0x2005, va(&h)}) == 1 && h == dll.base &&
               call(rt, s, "GetModuleHandleExW", {0, 0, va(&h)}) == 1 && h == exe.base &&
               call(rt, s, "GetModuleHandleExW", {0, va(u"nope"), va(&h)}) == 0 && h == 0 && last_error() == 126,
           "GetModuleHandleEx: from an address, NULL, a missing name (handle NULL, ERROR_MOD_NOT_FOUND)");
    std::uint64_t pc_base = 1;
    expect(call(rt, s, "RtlPcToFileHeader", {dll.base + 0x2005, va(&pc_base)}) == dll.base && pc_base == dll.base &&
               call(rt, s, "RtlPcToFileHeader", {0x10, va(&pc_base)}) == 0 && pc_base == 0,
           "RtlPcToFileHeader: the module containing the address, or NULL");

    // GetProcAddress
    const std::uint64_t tick = call(rt, s, "GetProcAddress", {k32, va("GetTickCount")});
    expect(call(rt, s, "GetProcAddress", {dll.base, va("alpha")}) == dll.base + 0x2000 &&
               call(rt, s, "GetProcAddress", {dll.base, va("alias")}) == dll.base + 0x2000 &&
               call(rt, s, "GetProcAddress", {dll.base, 6}) == dll.base + 0x2010 &&
               call(rt, s, "GetProcAddress", {dll.base, 5}) == dll.base + 0x2000 && tick > k32 && tick < k32 + 0x10000 &&
               call(rt, s, "GetProcAddress", {dll.base, va("fwd")}) == tick &&
               call(rt, s, "GetProcAddress", {k32, va("GetTickCount")}) == tick,
           "GetProcAddress: by name, alias, ordinal; a forwarder and KERNEL32 give the same shim address");
    expect(call(rt, s, "GetProcAddress", {dll.base, va("Alpha")}) == 0 && last_error() == 127 &&
               call(rt, s, "GetProcAddress", {k32, va("WseNoSuchExport")}) == 0 && last_error() == 127 &&
               call(rt, s, "GetProcAddress", {dll.base, 9}) == 0,
           "GetProcAddress: names are case-sensitive; a missing export fails with ERROR_PROC_NOT_FOUND");
    s.gpr[0] = 0;
    rt_test::push_and_hook(&s, 0x140030020ULL, tick, false);
    expect(faults.empty() && s.gpr[0] == 1234 && s.rip == 0x140030020ULL,
           "GetProcAddress: calling a system export through a pointer runs its shim");
    rt_test::push_and_hook(&s, 0x140030030ULL, k32 + 0x1000 + 16 * 500, false);
    expect(faults.size() == 1 && faults[0].kind == FaultKind::missing_function,
           "modules: a call into a system module where no export was handed out faults");
    faults.clear();

    // LoadLibrary / FreeLibrary
    expect(call(rt, s, "LoadLibraryA", {va("user32.dll")}) == 0 && last_error() == 126,
           "LoadLibrary: a DLL with no shims is not found");
    (void)rt.set_import("USER32.dll", "GetFocus", [](CpuState& st) { win64_return(st, 0); });
    const std::uint64_t u32 = call(rt, s, "LoadLibraryExW", {va(u"USER32"), 0, 0});
    expect(u32 != 0 && u32 != k32 && call(rt, s, "GetProcAddress", {u32, va("GetFocus")}) != 0 &&
               call(rt, s, "LoadLibraryA", {va("TEST.dll")}) == dll.base && g_main_calls == 1 &&
               call(rt, s, "FreeLibrary", {dll.base}) == 1 && call(rt, s, "FreeLibrary", {0x10}) == 0,
           "LoadLibrary: a DLL with shims loads; a loaded DLL returns its handle without a second DllMain");

    // GetModuleFileName
    char buf[64];
    char16_t wbuf[64];
    expect(call(rt, s, "GetModuleFileNameA", {dll.base, va(buf), 64}) == 16 && std::strcmp(buf, "C:\\WSE2\\TEST.DLL") == 0,
           "GetModuleFileName: the path the module was registered with");
    expect(call(rt, s, "GetModuleFileNameA", {dll.base, va(buf), 4}) == 4 && std::strcmp(buf, "C:\\") == 0 &&
               last_error() == 122,
           "GetModuleFileName: a short buffer truncates, returns its size and sets ERROR_INSUFFICIENT_BUFFER");
    expect(call(rt, s, "GetModuleFileNameW", {0, va(wbuf), 64}) == 16 && std::u16string(wbuf) == u"C:\\WSE2\\game.exe" &&
               call(rt, s, "GetModuleFileNameA", {k32, va(buf), 64}) == 32 &&
               std::strcmp(buf, "C:\\Windows\\System32\\KERNEL32.dll") == 0,
           "GetModuleFileName: NULL is the exe (wide); a system DLL is in System32");

    // Resources
    const std::uint64_t r7 = call(rt, s, "FindResourceA", {exe.base, 7, 256});
    expect(r7 == exe.base + 0x20C0 && call(rt, s, "LoadResource", {exe.base, r7}) == exe.base + 0x2220 &&
               call(rt, s, "SizeofResource", {exe.base, r7}) == 2 &&
               call(rt, s, "LockResource", {exe.base + 0x2220}) == exe.base + 0x2220 &&
               call(rt, s, "FindResourceA", {0, va("#7"), va("#256")}) == r7 &&
               call(rt, s, "FindResourceW", {exe.base, va(u"abc"), 256}) == exe.base + 0x20A0 &&
               call(rt, s, "FindResourceExW", {exe.base, 256, 7, 0x407}) == exe.base + 0x20B0 &&
               call(rt, s, "FindResourceExW", {exe.base, 256, 7, 0}) == r7,
           "FindResource: by ID, \"#n\", name; FindResourceEx by language (0: the default choice)");
    expect(call(rt, s, "FindResourceExW", {exe.base, 256, 7, 0x40C}) == 0 && last_error() == 1815 &&
               call(rt, s, "FindResourceA", {exe.base, 8, 256}) == 0 && last_error() == 1814 &&
               call(rt, s, "FindResourceA", {exe.base, 7, 257}) == 0 && last_error() == 1813 &&
               call(rt, s, "FindResourceA", {dll.base, 7, 256}) == 0 && last_error() == 1812 &&
               call(rt, s, "FindResourceA", {k32, 7, 256}) == 0 && last_error() == 1812,
           "FindResource: language, name, type missing; no resources (DLL, system DLL)");
    expect(faults.empty(), "modules: no faults");
}

// --- R4 ADVAPI32 (`shim_advapi.h`): the registry hive and Crypt* hashes ------------------------
namespace adv_test {

std::uint64_t call(Runtime& rt, CpuState& s, const char* name, std::initializer_list<std::uint64_t> args) {
    constexpr std::uint64_t kRet = 0x140031000ULL;
    const std::uint64_t rsp0 = s.gpr[4];
    s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
    static constexpr int kArgReg[4] = {1, 2, 8, 9};
    std::size_t i = 0;
    for (const std::uint64_t a : args) {
        if (i < 4) {
            s.gpr[kArgReg[i]] = a;
        } else {
            std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
        }
        ++i;
    }
    s.gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
    const Runtime::ImportShim* shim = rt.named_shim("ADVAPI32.dll", name);
    s.gpr[0] = 0xBADBADBAD;
    if (shim != nullptr) {
        (*shim)(s);
    }
    s.gpr[4] = rsp0;
    return s.gpr[0];
}

std::string hex(const std::vector<std::uint8_t>& v) {
    std::string out;
    for (const std::uint8_t b : v) {
        char x[3];
        std::snprintf(x, sizeof(x), "%02x", b);
        out += x;
    }
    return out;
}

}  // namespace adv_test

void test_advapi() {
    using adv_test::call;
    using adv_test::hex;
    namespace sh = wse::recomp::shim;
    const std::vector<std::uint8_t> abc = {'a', 'b', 'c'};
    std::vector<std::uint8_t> million(1000000, 'a');
    expect(hex(sh::md5({})) == "d41d8cd98f00b204e9800998ecf8427e" && hex(sh::md5(abc)) == "900150983cd24fb0d6963f7d28e17f72" &&
               hex(sh::sha1(abc)) == "a9993e364706816aba3e25717850c26c9cd0d89d" &&
               hex(sh::sha1(million)) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f" &&
               hex(sh::sha256(abc)) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" &&
               hex(sh::sha256({})) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
           "advapi: MD5, SHA-1 and SHA-256 match the RFC 1321 / FIPS 180 test vectors");

    Runtime rt;
    wse::platform::MemoryVfs user;
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    alignas(16) static std::uint8_t teb[0x2000];
    s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(teb));
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    auto last_error = [&]() {
        std::uint32_t e = 0;
        std::memcpy(&e, teb + 0x68, 4);
        return e;
    };
    {
        sh::Advapi adv(rt, &user);
        (void)adv.install();
        std::uint64_t key = 0;
        std::uint32_t disp = 0;
        expect(call(rt, s, "RegCreateKeyExA", {sh::kHkeyCurrentUser, va("Software\\WSE2\\Test"), 0, 0, 0, 0xF003F, 0, va(&key), va(&disp)}) == 0 &&
                   key != 0 && disp == sh::kRegCreatedNewKey,
               "registry: RegCreateKeyExA creates the key path");
        std::uint64_t key2 = 0;
        expect(call(rt, s, "RegCreateKeyExA", {sh::kHkeyCurrentUser, va("software\\wse2\\TEST"), 0, 0, 0, 0xF003F, 0, va(&key2), va(&disp)}) == 0 &&
                   disp == sh::kRegOpenedExistingKey,
               "registry: key names compare case-insensitively");
        std::uint64_t key3 = 0;
        expect(sh::kHkeyCurrentUser == 0xFFFFFFFF80000001ULL &&
                   call(rt, s, "RegCreateKeyExA", {0x80000001ULL, va("Software\\WSE2\\Test"), 0, 0, 0, 0xF003F, 0, va(&key3), va(&disp)}) == 0 &&
                   disp == sh::kRegOpenedExistingKey && call(rt, s, "RegCloseKey", {key3}) == 0,
               "registry: HKCU is the sign-extended Win64 value; only the low 32 bits count, as on Windows");
        alignas(8) std::uint8_t rnd[19];
        std::memset(rnd, 0, sizeof rnd);
        const bool filled = call(rt, s, "SystemFunction036", {va(rnd), 18}) == 1 && call(rt, s, "SystemFunction036", {va(rnd), 0}) == 1;
        int nonzero = 0;
        for (int i = 0; i < 18; ++i) nonzero += rnd[i] != 0;
        expect(filled && nonzero >= 8 && rnd[18] == 0,
               "advapi: SystemFunction036 (RtlGenRandom) fills exactly the buffer and returns TRUE (LuaJIT's PRNG seed)");
        std::uint64_t trace_reg = 0;
        expect(call(rt, s, "RegisterTraceGuidsW", {0, 0, 0, 0, 0, 0, 0, va(&trace_reg)}) == 0 && trace_reg == 1 &&
                   call(rt, s, "GetTraceLoggerHandle", {0}) == 0 &&
                   call(rt, s, "GetTraceEnableLevel", {0}) == 0 &&
                   call(rt, s, "GetTraceEnableFlags", {0}) == 0 &&
                   call(rt, s, "TraceEvent", {0, 0}) == 0 &&
                   call(rt, s, "UnregisterTraceGuids", {trace_reg}) == 0,
               "advapi: ConcRT ETW tracing stubs return success and RegisterTraceGuidsW writes handle");
        const char text[] = "hello";
        const std::uint32_t dword = 0x12345678;
        expect(call(rt, s, "RegSetValueExA", {key, va("Greeting"), 0, sh::kRegSz, va(text), sizeof(text)}) == 0 &&
                   call(rt, s, "RegSetValueExA", {key2, va("Count"), 0, sh::kRegDword, va(&dword), 4}) == 0,
               "registry: RegSetValueExA stores string and DWORD values");
        char buf[16] = {};
        std::uint32_t type = 0;
        std::uint32_t size = sizeof(buf);
        expect(call(rt, s, "RegQueryValueExA", {key2, va("GREETING"), 0, va(&type), va(buf), va(&size)}) == 0 && type == sh::kRegSz &&
                   size == 6 && std::strcmp(buf, "hello") == 0,
               "registry: RegQueryValueExA reads a value back (name case-insensitive)");
        size = 3;
        expect(call(rt, s, "RegQueryValueExA", {key, va("Greeting"), 0, 0, va(buf), va(&size)}) == sh::kErrorMoreData && size == 6,
               "registry: a short buffer gets ERROR_MORE_DATA and the size needed");
        size = 0;
        expect(call(rt, s, "RegQueryValueExA", {key, va("Count"), 0, va(&type), 0, va(&size)}) == 0 && size == 4 && type == sh::kRegDword &&
                   call(rt, s, "RegQueryValueExA", {key, va("Missing"), 0, 0, 0, va(&size)}) == 2,
               "registry: a NULL buffer asks the size; a missing value is ERROR_FILE_NOT_FOUND");
        expect(call(rt, s, "RegCloseKey", {key}) == 0 && call(rt, s, "RegCloseKey", {key}) == 6 &&
                   call(rt, s, "RegCloseKey", {sh::kHkeyLocalMachine}) == 0 &&
                   call(rt, s, "RegQueryValueExA", {key, va("Count"), 0, 0, 0, va(&size)}) == 6,
               "registry: RegCloseKey closes once; a closed handle is ERROR_INVALID_HANDLE");

        // Crypt* over the same hashes.
        std::uint64_t prov = 0;
        std::uint64_t hash = 0;
        expect(call(rt, s, "CryptAcquireContextA", {va(&prov), 0, 0, 1, 0xF0000000}) == 1 &&
                   call(rt, s, "CryptCreateHash", {prov, sh::kCalgMd5, 0, 0, va(&hash)}) == 1 &&
                   call(rt, s, "CryptHashData", {hash, va("ab"), 2, 0}) == 1 && call(rt, s, "CryptHashData", {hash, va("c"), 1, 0}) == 1,
               "crypt: acquire, create an MD5 hash, hash data in two parts");
        std::uint8_t digest[32] = {};
        std::uint32_t len = 0;
        expect(call(rt, s, "CryptGetHashParam", {hash, sh::kHpHashVal, 0, va(&len), 0}) == 1 && len == 16 &&
                   call(rt, s, "CryptGetHashParam", {hash, sh::kHpHashVal, va(digest), va(&len), 0}) == 1 &&
                   hex(std::vector<std::uint8_t>(digest, digest + 16)) == "900150983cd24fb0d6963f7d28e17f72",
               "crypt: CryptGetHashParam(HP_HASHVAL) gives the size, then the MD5 of the data");
        expect(call(rt, s, "CryptHashData", {hash, va("x"), 1, 0}) == 0 && last_error() == 0x8009000BU &&
                   call(rt, s, "CryptDestroyHash", {hash}) == 1 && call(rt, s, "CryptDestroyHash", {hash}) == 0,
               "crypt: a finished hash takes no more data (NTE_BAD_HASH_STATE); destroy once");
        std::uint64_t h2 = 0;
        len = 4;
        expect(call(rt, s, "CryptCreateHash", {prov, sh::kCalgSha1, 0, 0, va(&h2)}) == 1 &&
                   call(rt, s, "CryptGetHashParam", {h2, sh::kHpHashSize, va(digest), va(&len), 0}) == 1 && digest[0] == 20 &&
                   call(rt, s, "CryptCreateHash", {prov, 0x6610, 0, 0, va(&h2)}) == 0 && last_error() == sh::kNteBadAlgid &&
                   call(rt, s, "CryptReleaseContext", {prov, 0}) == 1,
               "crypt: HP_HASHSIZE of SHA-1 is 20; an unknown algorithm is NTE_BAD_ALGID");
    }
    // The hive persists in the writable layer and loads into a new instance.
    sh::Advapi again(rt, &user);
    std::uint32_t type = 0;
    std::vector<std::uint8_t> data;
    expect(user.is_file(sh::Advapi::kHiveFile) && again.get_value("HKCU\\Software\\WSE2\\Test", "count", type, data) &&
               type == sh::kRegDword && data.size() == 4 && data[0] == 0x78 && data[3] == 0x12 &&
               again.get_value("HKEY_CURRENT_USER\\software\\wse2\\test", "Greeting", type, data) && data.size() == 6,
           "registry: the hive is written to NTUSER.DAT and read back");
}

// --- R4 USER32 (`shim_user32.h`): classes, fake windows, message queues --------------------------
namespace u32_test {

constexpr std::uint64_t kProcVa = 0x140070000ULL;
struct Seen {
    std::uint64_t hwnd, msg, w, l;
};
std::vector<Seen> g_seen;
std::uint64_t g_cs_cx = 0;
std::uint64_t g_cs_param = 0;

void wndproc(CpuState* s) {  // LRESULT proc(hwnd, msg, wParam, lParam)
    const Seen e{s->gpr[1], s->gpr[2] & 0xFFFFFFFF, s->gpr[8], s->gpr[9]};
    g_seen.push_back(e);
    if (e.msg == wse::recomp::shim::kWmCreate) {
        std::int32_t cx = 0;
        std::memcpy(&cx, reinterpret_cast<const void*>(e.l + 36), 4);
        g_cs_cx = static_cast<std::uint64_t>(cx);
        std::memcpy(&g_cs_param, reinterpret_cast<const void*>(e.l), 8);
    }
    s->gpr[0] = e.msg == wse::recomp::shim::kWmNcCreate ? 1 : (e.msg == wse::recomp::shim::kWmUser ? 0x55 : 0);
    rt_test::guest_ret(s);
}

std::uint64_t call(Runtime& rt, CpuState& s, const char* dll, const char* name, std::initializer_list<std::uint64_t> args) {
    constexpr std::uint64_t kRet = 0x140031000ULL;
    const std::uint64_t rsp0 = s.gpr[4];
    s.gpr[4] = (rsp0 - 0x100) & ~std::uint64_t{15};
    static constexpr int kArgReg[4] = {1, 2, 8, 9};
    std::size_t i = 0;
    for (const std::uint64_t a : args) {
        if (i < 4) {
            s.gpr[kArgReg[i]] = a;
        } else {
            std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
        }
        ++i;
    }
    s.gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
    const Runtime::ImportShim* shim = rt.named_shim(dll, name);
    s.gpr[0] = 0xBADBADBAD;
    if (shim != nullptr) {
        (*shim)(s);
    }
    s.gpr[4] = rsp0;
    return s.gpr[0];
}

}  // namespace u32_test

void test_user32() {
    using namespace u32_test;
    namespace sh = wse::recomp::shim;
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    const FnRow rows[] = {{kProcVa, &wndproc}};
    rt.add_table(rows, 1);
    sh::User32 user(rt);
    (void)user.install();
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    alignas(16) static std::uint8_t teb[0x2000];
    s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(teb));
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    auto last_error = [&]() {
        std::uint32_t e = 0;
        std::memcpy(&e, teb + 0x68, 4);
        return e;
    };
    auto U = [&](const char* name, std::initializer_list<std::uint64_t> args) { return call(rt, s, "USER32.dll", name, args); };

    alignas(8) std::uint8_t wc[80] = {};
    const std::uint32_t wc_size = 80;
    std::memcpy(wc, &wc_size, 4);
    std::memcpy(wc + 8, &kProcVa, 8);
    const std::uint64_t cname = va(u"WSE2Test");
    std::memcpy(wc + 64, &cname, 8);
    const std::uint64_t atom = U("RegisterClassExW", {va(wc)});
    expect(atom >= 0xC000 && U("RegisterClassExW", {va(wc)}) == 0 && last_error() == sh::kErrorClassAlreadyExists,
           "user32: RegisterClassExW returns an atom; registering the name twice fails");
    g_seen.clear();
    const std::uint64_t hwnd = U("CreateWindowExW", {0, va(u"wse2test"), va(u"Mount&Blade"), 0x00CF0000, sh::kCwUseDefault, 0,
                                                     sh::kCwUseDefault, 0, 0, 0, 0, 0x1234});
    expect(hwnd != 0 && g_seen.size() == 2 && g_seen[0].msg == sh::kWmNcCreate && g_seen[1].msg == sh::kWmCreate &&
               g_seen[1].hwnd == hwnd && g_cs_cx == 1920 && g_cs_param == 0x1234 && faults.empty(),
           "user32: CreateWindowExW sends WM_NCCREATE and WM_CREATE with the CREATESTRUCT (default size: the screen)");
    expect(U("CreateWindowExW", {0, va(u"NoSuchClass"), 0, 0, 0, 0, 10, 10, 0, 0, 0, 0}) == 0 &&
               last_error() == sh::kErrorCannotFindWndClass,
           "user32: an unknown class fails with ERROR_CANNOT_FIND_WND_CLASS");
    g_seen.clear();
    expect(U("ShowWindow", {hwnd, 1}) == 0 && g_seen.size() == 2 && g_seen[0].msg == sh::kWmShowWindow &&
               g_seen[1].msg == sh::kWmSize && g_seen[1].l == (1920U | (1080U << 16)) && U("ShowWindow", {hwnd, 1}) == 1 &&
               g_seen.size() == 2,
           "user32: ShowWindow sends WM_SHOWWINDOW and WM_SIZE once, and returns the previous visibility");
    std::int32_t r[4] = {};
    g_seen.clear();
    expect(U("SetWindowPos", {hwnd, 0, 10, 20, 800, 600, 0}) == 1 && g_seen.size() == 1 && g_seen[0].msg == sh::kWmSize &&
               U("GetClientRect", {hwnd, va(r)}) == 1 && r[0] == 0 && r[2] == 800 && r[3] == 600 &&
               U("GetWindowRect", {hwnd, va(r)}) == 1 && r[0] == 10 && r[1] == 20 && r[2] == 810 && r[3] == 620,
           "user32: SetWindowPos moves and resizes (WM_SIZE); the client rect is the window's size");
    std::int32_t pt[2] = {5, 6};
    expect(U("ClientToScreen", {hwnd, va(pt)}) == 1 && pt[0] == 15 && pt[1] == 26 && U("ScreenToClient", {hwnd, va(pt)}) == 1 &&
               pt[0] == 5 && pt[1] == 6,
           "user32: ClientToScreen and ScreenToClient offset by the window position");
    expect(U("SetWindowLongA", {hwnd, static_cast<std::uint64_t>(-21), 0xABCD}) == 0 &&
               U("GetWindowLongA", {hwnd, static_cast<std::uint64_t>(-21)}) == 0xABCD &&
               U("GetWindowLongA", {hwnd, static_cast<std::uint64_t>(-16)}) == 0x00CF0000,
           "user32: window longs (GWL_USERDATA, GWL_STYLE)");

    // Messages: queued by the embedder, peeked, removed and dispatched to the procedure.
    alignas(8) std::uint8_t msg[48] = {};
    expect(user.post(hwnd, sh::kWmKeyDown, 0x41, 0x1E0001) && U("PeekMessageW", {va(msg), 0, 0, 0, 0}) == 1 &&
               U("PeekMessageW", {va(msg), 0, 0, 0, sh::kPmRemove}) == 1 && U("PeekMessageW", {va(msg), 0, 0, 0, sh::kPmRemove}) == 0,
           "user32: PeekMessageW without PM_REMOVE leaves the message; with it, takes it once");
    U("PeekMessageW", {va(msg), 0, 0, 0, 0});
    user.post(hwnd, sh::kWmKeyDown, 0x42, 7);
    std::uint32_t mtype = 0;
    (void)U("PeekMessageW", {va(msg), 0, 0, 0, sh::kPmRemove});
    std::memcpy(&mtype, msg + 8, 4);
    g_seen.clear();
    expect(mtype == sh::kWmKeyDown && U("DispatchMessageW", {va(msg)}) == 0 && g_seen.size() == 1 && g_seen[0].w == 0x42 &&
               g_seen[0].l == 7,
           "user32: DispatchMessageW calls the window procedure with the message");
    expect(U("SendMessageA", {hwnd, sh::kWmUser, 1, 2}) == 0x55, "user32: SendMessageA returns the procedure's result");
    user.post(hwnd, sh::kWmMouseMove, 0, 0);
    user.post(hwnd, sh::kWmKeyDown, 0, 0);
    expect(U("PeekMessageW", {va(msg), 0, sh::kWmKeyDown, sh::kWmKeyDown, sh::kPmRemove}) == 1 &&
               std::memcmp(msg + 8, &sh::kWmKeyDown, 4) == 0 && U("PeekMessageW", {va(msg), 0, 0, 0, sh::kPmRemove}) == 1 &&
               std::memcmp(msg + 8, &sh::kWmMouseMove, 4) == 0,
           "user32: a message range filter picks a later message and leaves the others in order");
    // GetMessageW blocks until another thread posts, and returns 0 for WM_QUIT.
    std::thread poster([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        user.post(hwnd, sh::kWmUser + 1, 9, 0);
    });
    const std::uint64_t got = U("GetMessageW", {va(msg), 0, 0, 0});
    poster.join();
    std::uint64_t wparam = 0;
    std::memcpy(&wparam, msg + 16, 8);
    expect(got == 1 && wparam == 9, "user32: GetMessageW waits for a message posted from another thread");
    U("PostQuitMessage", {7});
    expect(U("GetMessageW", {va(msg), 0, 0, 0}) == 0 && std::memcmp(msg + 8, &sh::kWmQuit, 4) == 0 && msg[16] == 7,
           "user32: PostQuitMessage makes GetMessageW return 0 with the exit code");

    // Metrics, cursor, clipboard, message box, IMM32.
    std::string boxed;
    user.on_message_box = [&](const std::string& c, const std::string& t) { boxed = c + ": " + t; };
    std::int32_t cur[2] = {};
    expect(U("GetSystemMetrics", {0}) == 1920 && U("GetSystemMetrics", {1}) == 1080 && U("SetCursorPos", {100, 200}) == 1 &&
               U("GetCursorPos", {va(cur)}) == 1 && cur[0] == 100 && cur[1] == 200 &&
               U("MessageBoxA", {hwnd, va("text"), va("Caption"), 0}) == 1 && boxed == "Caption: text",
           "user32: screen metrics, the cursor position, MessageBoxA (reported, IDOK)");
    char clip[] = "copied";
    expect(U("OpenClipboard", {hwnd}) == 1 && U("EmptyClipboard", {}) == 1 && U("SetClipboardData", {1, va(clip)}) == va(clip) &&
               U("IsClipboardFormatAvailable", {1}) == 1 && U("IsClipboardFormatAvailable", {13}) == 0 &&
               std::strcmp(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(U("GetClipboardData", {1}))), "copied") == 0 &&
               U("CloseClipboard", {}) == 1,
           "user32: text through the clipboard");
    expect(call(rt, s, "IMM32.dll", "ImmGetContext", {hwnd}) == 0 && call(rt, s, "IMM32.dll", "ImmAssociateContextEx", {hwnd, 0, 0}) == 1 &&
               call(rt, s, "GDI32.dll", "GetStockObject", {4}) != 0,
           "user32: no IME context; GDI stock objects are handles");
    g_seen.clear();
    expect(U("DestroyWindow", {hwnd}) == 1 && g_seen.size() == 2 && g_seen[0].msg == sh::kWmDestroy &&
               g_seen[1].msg == sh::kWmNcDestroy && U("GetClientRect", {hwnd, va(r)}) == 0 &&
               last_error() == sh::kErrorInvalidWindowHandle,
           "user32: DestroyWindow sends WM_DESTROY and WM_NCDESTROY; the handle is then invalid");
    expect(faults.empty(), "user32: no faults");
}

// --- R4 offline network and small system DLLs (`shim_net.h`, `shim_system.h`) ------------------
void test_net_system() {
    using u32_test::call;
    namespace sh = wse::recomp::shim;
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    // Imports by ordinal bind to shims registered as "#n" (WS2_32 htons is ordinal 9).
    alignas(8) static std::uint64_t slots[2] = {0, 0};
    const auto slot0 = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&slots[0]));
    rt.name_imports({PeImport{slot0, "WS2_32.dll", "", 9}, PeImport{slot0 + 8, "OLEAUT32.dll", "", 2}});
    sh::Net net(rt);
    sh::SystemDlls sys(rt);
    expect(net.install() >= 1 && sys.install() >= 1, "net/system: imports by ordinal bind to shims registered as \"#n\"");
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    alignas(16) static std::uint8_t teb[0x2000];
    s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(teb));
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    s.gpr[1] = 0x1234;
    rt_test::push_and_hook(&s, 0x140030000ULL, slot0, true);
    expect(faults.empty() && s.gpr[0] == 0x3412, "net: htons through an import by ordinal");
    auto W = [&](const char* name, std::initializer_list<std::uint64_t> args) { return call(rt, s, "WS2_32.dll", name, args); };
    alignas(8) std::uint8_t wsa[408] = {};
    expect(W("WSAStartup", {0x0202, va(wsa)}) == 0 && wsa[0] == 2 && wsa[1] == 2 && W("socket", {2, 1, 6}) == sh::kInvalidSocket &&
               W("WSAGetLastError", {}) == sh::kWsaeNetDown && W("connect", {5, 0, 16}) == sh::kSocketError &&
               W("WSAGetLastError", {}) == sh::kWsaeNotSock && W("gethostbyname", {va("example.com")}) == 0 &&
               W("WSAGetLastError", {}) == sh::kWsaHostNotFound && W("WSACleanup", {}) == 0 && W("WSACleanup", {}) == sh::kSocketError,
           "net: Winsock starts, but sockets and lookups fail with WSAENETDOWN / WSAENOTSOCK / WSAHOST_NOT_FOUND");
    const std::uint64_t addr = W("inet_addr", {va("192.168.1.20")});
    std::uint32_t pton = 0;
    char ntop[16] = {};
    const std::uint32_t loop = 0x0100007FU;
    expect(addr == 0x1401A8C0U && W("inet_addr", {va("1.2.3")}) == 0xFFFFFFFFU && W("inet_addr", {va("256.1.1.1")}) == 0xFFFFFFFFU &&
               std::strcmp(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(W("inet_ntoa", {addr}))), "192.168.1.20") == 0 &&
               W("inet_pton", {2, va("10.0.0.1"), va(&pton)}) == 1 && pton == 0x0100000AU &&
               W("inet_ntop", {2, va(&loop), va(ntop), sizeof(ntop)}) == va(ntop) && std::strcmp(ntop, "127.0.0.1") == 0 &&
               W("htonl", {0x11223344}) == 0x44332211U,
           "net: inet_addr / inet_ntoa / inet_pton / inet_ntop / htonl are real");
    expect(call(rt, s, "WINHTTP.dll", "WinHttpOpen", {0, 0, 0, 0, 0}) != 0 &&
               call(rt, s, "WINHTTP.dll", "WinHttpSendRequest", {1, 0, 0, 0, 0, 0, 0}) == 0 &&
               call(rt, s, "urlmon.dll", "URLDownloadToFileA", {0, va("http://x"), va("f"), 0, 0}) == sh::kInetEResourceNotFound,
           "net: WinHTTP handles exist but a request fails; URLDownloadToFileA fails");
    {
        alignas(4) std::uint32_t code = 0xDEADBEEF;
        std::uint32_t err = 0;
        const bool cur = call(rt, s, "KERNEL32.dll", "GetExitCodeProcess", {~std::uint64_t{0}, va(&code)}) == 1 && code == 259;
        code = 0xDEADBEEF;
        const bool bad = call(rt, s, "KERNEL32.dll", "GetExitCodeProcess", {0, va(&code)}) == 0 && code == 0xDEADBEEF;
        std::memcpy(&err, teb + 0x68, 4);
        expect(cur && bad && err == 6,
               "system: GetExitCodeProcess is STILL_ACTIVE for the current process, ERROR_INVALID_HANDLE otherwise");
    }

    // OLEAUT32 BSTRs (#2 SysAllocString, #149 SysStringByteLen, #6 SysFreeString), SHLWAPI, COM, XInput.
    const std::uint64_t bstr = call(rt, s, "OLEAUT32.dll", "#2", {va(u"abc")});
    std::uint16_t c0 = 0;
    std::memcpy(&c0, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(bstr)), 2);
    expect(bstr != 0 && c0 == u'a' && call(rt, s, "OLEAUT32.dll", "#149", {bstr}) == 6 && call(rt, s, "OLEAUT32.dll", "#6", {bstr}) == 0,
           "system: BSTRs carry their byte length and free once");
    char p1[] = "C:\\dir.x\\file.txt";
    char p2[] = "C:\\dir\\name.ext";
    char url[64] = {};
    std::uint32_t n = sizeof(url);
    call(rt, s, "SHLWAPI.dll", "PathRemoveExtensionA", {va(p1)});
    call(rt, s, "SHLWAPI.dll", "PathStripPathA", {va(p2)});
    expect(std::strcmp(p1, "C:\\dir.x\\file") == 0 && std::strcmp(p2, "name.ext") == 0 &&
               call(rt, s, "SHLWAPI.dll", "UrlUnescapeA", {va("a%20b%2Fc"), va(url), va(&n), 0}) == 0 && std::strcmp(url, "a b/c") == 0 &&
               n == 5,
           "system: PathRemoveExtensionA, PathStripPathA, UrlUnescapeA");
    std::uint64_t obj = 1;
    expect(call(rt, s, "ole32.dll", "CoInitializeEx", {0, 2}) == 0 && call(rt, s, "ole32.dll", "CoInitializeEx", {0, 2}) == 1 &&
               call(rt, s, "ole32.dll", "CoCreateInstance", {0, 0, 1, 0, va(&obj)}) == sh::kRegdbEClassNotReg && obj == 0 &&
               call(rt, s, "XINPUT1_3.dll", "#2", {0, va(wsa)}) == sh::kErrorDeviceNotConnected,
           "system: COM starts but creates nothing; no XInput controller");
    expect(faults.empty(), "net/system: no faults");
}

// --- R4 D3DX math (`shim_d3dx.h`; also compared with d3dx9_43.dll on Windows) ---------------------
void test_d3dx_math() {
    namespace dx = wse::recomp::shim::d3dx;
    auto near = [](const float* a, const float* b, int n) {
        for (int i = 0; i < n; ++i) {
            if (std::fabs(a[i] - b[i]) > 1e-5F * std::fmax(1.0F, std::fabs(b[i]))) return false;
        }
        return true;
    };
    const float m[16] = {2, 0, 0, 0, 0, 4, 0, 0, 0, 0, 8, 0, 1, 2, 3, 1};  // scale then translate
    const float want_inv[16] = {0.5F, 0, 0, 0, 0, 0.25F, 0, 0, 0, 0, 0.125F, 0, -0.5F, -0.5F, -0.375F, 1};
    float inv[16];
    float det = 7;
    float id[16];
    const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    expect(dx::inverse(inv, &det, m) && det == 64.0F && near(inv, want_inv, 16), "d3dx: inverse of scale+translate, determinant");
    dx::multiply(id, m, inv);
    expect(near(id, ident, 16), "d3dx: M * inverse(M) = I (output may alias)");
    const float sing[16] = {1, 2, 3, 4, 2, 4, 6, 8, 0, 1, 0, 0, 0, 0, 1, 0};
    det = 5;
    expect(!dx::inverse(inv, &det, sing) && det == 5, "d3dx: a singular matrix gives NULL and leaves the determinant");
    float t[16];
    dx::transpose(t, m);
    expect(t[3] == 1 && t[7] == 2 && t[11] == 3 && t[12] == 0, "d3dx: transpose");
    float o[16];
    dx::ortho_off_center_rh(o, 0, 800, 600, 0, 0, 1);  // a 2D screen projection
    const float v[3] = {800, 600, 0};
    float out[4];
    dx::transform(out, v, 3, o);
    expect(near(out, std::array<float, 4>{1, -1, 0, 1}.data(), 4), "d3dx: OrthoOffCenterRH maps the screen corner to (1, -1)");
    float p[16];
    dx::perspective_off_center_rh(p, -1, 1, -1, 1, 1, 100);
    const float far_pt[3] = {0, 0, -100};
    dx::transform(out, far_pt, 3, p);
    expect(std::fabs(out[2] / out[3] - 1.0F) < 1e-5F && out[3] == 100.0F, "d3dx: PerspectiveOffCenterRH maps the far plane to z = 1");
    const float vv[4] = {3, 0, 4, 9};
    float n3[3];
    float pl[4];
    dx::normalize(n3, vv, 3, 3);
    dx::normalize(pl, vv, 4, 3);
    expect(near(n3, std::array<float, 3>{0.6F, 0, 0.8F}.data(), 3) && near(pl, std::array<float, 4>{0.6F, 0, 0.8F, 1.8F}.data(), 4),
           "d3dx: Vec3Normalize and PlaneNormalize (by |(a,b,c)|)");
}

// --- R4 recording D3D9 device, D3DX objects, DirectInput (`shim_d3d9.h`) ------------------------
namespace d3d_test {

// Calls method `name` of COM object `obj` as translated code does: the vtable slot through dispatch.
std::uint64_t com(CpuState& s, std::uint64_t obj, const wse::recomp::com::Interface& iface, const char* name,
                  std::initializer_list<std::uint64_t> args) {
    std::size_t index = iface.count;
    for (std::size_t i = 0; i < iface.count; ++i) {
        if (std::strcmp(iface.methods[i], name) == 0) index = i;
    }
    if (index == iface.count) return 0xDEADDEAD;
    std::uint64_t vtbl = 0;
    std::uint64_t fn = 0;
    std::memcpy(&vtbl, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(obj)), 8);
    std::memcpy(&fn, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(vtbl + 8 * index)), 8);
    constexpr std::uint64_t kRet = 0x140031000ULL;
    const std::uint64_t rsp0 = s.gpr[4];
    s.gpr[4] = (rsp0 - 0x100) & ~std::uint64_t{15};
    static constexpr int kArgReg[4] = {1, 2, 8, 9};
    std::size_t i = 0;
    for (const std::uint64_t a : std::initializer_list<std::uint64_t>{obj}) s.gpr[kArgReg[i++]] = a;
    for (const std::uint64_t a : args) {
        if (i < 4) {
            s.gpr[kArgReg[i]] = a;
        } else {
            std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
        }
        ++i;
    }
    s.gpr[4] -= 8;
    std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
    s.gpr[0] = 0xBADBADBAD;
    s.hooks->dispatch(&s, fn);
    s.gpr[4] = rsp0;
    return s.gpr[0] & 0xFFFFFFFFFFFFFFFFULL;
}

}  // namespace d3d_test

void test_d3d9() {
    using d3d_test::com;
    using u32_test::call;
    namespace sh = wse::recomp::shim;
    namespace ci = wse::recomp::com;
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    sh::D3d9 d3d(rt);
    std::vector<std::string> recorded;
    d3d.on_first_call = [&](const std::string& m) { recorded.push_back(m); };
    (void)d3d.install();
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    auto lo = [](std::uint64_t v) { return static_cast<std::uint32_t>(v); };

    const std::uint64_t d9 = call(rt, s, "d3d9.dll", "Direct3DCreate9", {32});
    std::uint32_t mode[4] = {};
    alignas(8) std::uint8_t caps[304] = {};
    const std::uint64_t mode_count = com(s, d9, ci::kIDirect3D9, "GetAdapterModeCount", {0, sh::kD3dFmtX8R8G8B8});
    std::uint32_t tablet_mode[4] = {};
    expect(d9 != 0 && com(s, d9, ci::kIDirect3D9, "GetAdapterCount", {}) == 1 &&
               mode_count == 13 &&
               com(s, d9, ci::kIDirect3D9, "EnumAdapterModes", {0, sh::kD3dFmtX8R8G8B8, 4, va(tablet_mode)}) == 0 &&
               tablet_mode[0] == 1280 && tablet_mode[1] == 800 &&
               com(s, d9, ci::kIDirect3D9, "EnumAdapterModes", {0, sh::kD3dFmtX8R8G8B8, mode_count - 1, va(mode)}) == 0 && mode[0] == 1920 &&
               mode[1] == 1080 && lo(com(s, d9, ci::kIDirect3D9, "EnumAdapterModes", {0, sh::kD3dFmtX8R8G8B8, mode_count, va(mode)})) == sh::kD3dErrInvalidCall &&
               com(s, d9, ci::kIDirect3D9, "GetDeviceCaps", {0, 1, va(caps)}) == 0,
           "d3d9: Direct3DCreate9, adapter count, display modes, caps");
    auto cap = [&](std::size_t off) {
        std::uint32_t v = 0;
        std::memcpy(&v, caps + off, 4);
        return v;
    };
    // The engine's device check: VertexShaderVersion, PixelShaderVersion >= 2.0, MaxStreams >= 16,
    // DevCaps2 & D3DDEVCAPS2_STREAMOFFSET.
    expect(cap(196) == 0xFFFE0300U && cap(204) == 0xFFFF0300U && cap(188) >= 16 && (cap(212) & 1) != 0 &&
               cap(232) == 1 && cap(0) == 1,
           "d3d9: caps report shader model 3.0, 16 streams, STREAMOFFSET, one adapter in the group");
    // D3DPRESENT_PARAMETERS: 800 x 600, auto depth D24S8.
    alignas(8) std::uint8_t pp[64] = {};
    const std::uint32_t w = 800, h = 600, one = 1, d24 = sh::kD3dFmtD24S8;
    std::memcpy(pp, &w, 4);
    std::memcpy(pp + 4, &h, 4);
    std::memcpy(pp + 44, &one, 4);
    std::memcpy(pp + 48, &d24, 4);
    std::uint64_t device = 0;
    expect(com(s, d9, ci::kIDirect3D9, "CreateDevice", {0, 1, 0x10012, 0x40, va(pp), va(&device)}) == 0 && device != 0,
           "d3d9: CreateDevice");
    std::uint64_t bb = 0;
    std::uint32_t desc[8] = {};
    expect(com(s, device, ci::kIDirect3DDevice9, "GetBackBuffer", {0, 0, 0, va(&bb)}) == 0 && bb != 0 &&
               com(s, bb, ci::kIDirect3DSurface9, "GetDesc", {va(desc)}) == 0 && desc[6] == 800 && desc[7] == 600,
           "d3d9: the back buffer is the size the device was created with");
    std::uint64_t tex = 0;
    expect(com(s, device, ci::kIDirect3DDevice9, "CreateTexture", {256, 128, 0, 0, sh::kD3dFmtA8R8G8B8, 1, va(&tex), 0}) == 0 &&
               com(s, tex, ci::kIDirect3DTexture9, "GetLevelCount", {}) == 9 &&
               com(s, tex, ci::kIDirect3DTexture9, "GetLevelDesc", {1, va(desc)}) == 0 && desc[6] == 128 && desc[7] == 64,
           "d3d9: CreateTexture with a full mip chain; level sizes halve");
    alignas(8) std::uint8_t lr[16] = {};
    alignas(8) std::uint8_t lr2[16] = {};
    std::uint64_t surf = 0;
    std::int32_t pitch = 0;
    std::uint64_t bits = 0;
    std::uint64_t bits2 = 0;
    expect(com(s, tex, ci::kIDirect3DTexture9, "LockRect", {0, va(lr), 0, 0}) == 0 &&
               com(s, tex, ci::kIDirect3DTexture9, "GetSurfaceLevel", {0, va(&surf)}) == 0 &&
               com(s, surf, ci::kIDirect3DSurface9, "LockRect", {va(lr2), 0, 0}) == 0,
           "d3d9: a texture level locks, directly and through its surface");
    std::memcpy(&pitch, lr, 4);
    std::memcpy(&bits, lr + 8, 8);
    std::memcpy(&bits2, lr2 + 8, 8);
    expect(pitch == 1024 && bits != 0 && bits == bits2, "d3d9: the lock gives the level's pitch and the same memory both ways");
    std::uint32_t value = 0;
    std::uint64_t vb = 0;
    std::uint64_t vbmem = 0;
    expect(com(s, device, ci::kIDirect3DDevice9, "SetRenderState", {7, 1}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "GetRenderState", {7, va(&value)}) == 0 && value == 1 &&
               com(s, device, ci::kIDirect3DDevice9, "CreateVertexBuffer", {1024, 0, 0, 0, va(&vb), 0}) == 0 &&
               com(s, vb, ci::kIDirect3DVertexBuffer9, "Lock", {0, 0, va(&vbmem), 0}) == 0 && vbmem != 0 &&
               com(s, vb, ci::kIDirect3DVertexBuffer9, "Unlock", {}) == 0,
           "d3d9: render state is stored; vertex buffers lock to real memory");
    {
        // The object index grows past its first table (1024 slots) and every object stays found;
        // Get* return the last value set or zero, for array keys and for keys past the arrays.
        std::vector<std::uint64_t> many;
        bool made = true;
        for (int i = 0; i < 2000 && made; ++i) {
            std::uint64_t b = 0;
            made = com(s, device, ci::kIDirect3DDevice9, "CreateVertexBuffer", {64, 0, 0, 0, va(&b), 0}) == 0 && b != 0;
            many.push_back(b);
        }
        std::uint32_t desc_ok = 0;
        for (const std::uint64_t b : many) {
            std::uint32_t vdesc[6] = {};
            if (com(s, b, ci::kIDirect3DVertexBuffer9, "GetDesc", {va(vdesc)}) == 0 && vdesc[4] == 64U) ++desc_ok;
        }
        std::uint32_t rs_unset = 7, rs_far = 0, smp = 0, smp_far = 0, smp_unset = 9;
        std::uint64_t got_tex = 1, got_far = 0;
        const bool get_ok =
            com(s, device, ci::kIDirect3DDevice9, "GetRenderState", {200, va(&rs_unset)}) == 0 && rs_unset == 0U &&
            com(s, device, ci::kIDirect3DDevice9, "SetRenderState", {300, 5}) == 0 &&
            com(s, device, ci::kIDirect3DDevice9, "GetRenderState", {300, va(&rs_far)}) == 0 && rs_far == 5U &&
            com(s, device, ci::kIDirect3DDevice9, "SetSamplerState", {3, 5, 2}) == 0 &&
            com(s, device, ci::kIDirect3DDevice9, "GetSamplerState", {3, 5, va(&smp)}) == 0 && smp == 2U &&
            com(s, device, ci::kIDirect3DDevice9, "SetSamplerState", {257, 6, 3}) == 0 &&  // D3DVERTEXTEXTURESAMPLER0
            com(s, device, ci::kIDirect3DDevice9, "GetSamplerState", {257, 6, va(&smp_far)}) == 0 && smp_far == 3U &&
            com(s, device, ci::kIDirect3DDevice9, "GetSamplerState", {4, 5, va(&smp_unset)}) == 0 && smp_unset == 0U &&
            com(s, device, ci::kIDirect3DDevice9, "GetTexture", {2, va(&got_tex)}) == 0 && got_tex == 0U &&
            com(s, device, ci::kIDirect3DDevice9, "SetTexture", {257, tex}) == 0 &&
            com(s, device, ci::kIDirect3DDevice9, "GetTexture", {257, va(&got_far)}) == 0 && got_far == tex;
        expect(made && desc_ok == many.size() && get_ok,
               "d3d9: 2000 more objects stay found as the object index grows; Get* keep set-or-zero for every key");
    }
    expect(d3d.cpu_memory_bytes().buffers >= 1024U,
           "d3d9: the shim counts the CPU copy a locked vertex buffer holds (report mem: line)");
    recorded.clear();
    expect(com(s, device, ci::kIDirect3DDevice9, "BeginScene", {}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "DrawPrimitive", {4, 0, 2}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "EndScene", {}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "Present", {0, 0, 0, 0}) == 0 && d3d.frames() == 1 && recorded.size() == 3 &&
               recorded[1] == "IDirect3DDevice9::DrawPrimitive" && faults.empty(),
           "d3d9: drawing is recorded; Present counts frames");
    recorded.clear();
    const std::uint64_t calls_before = d3d.com_calls();
    expect(com(s, device, ci::kIDirect3DDevice9, "BeginScene", {}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "DrawPrimitive", {4, 0, 2}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "DrawPrimitive", {4, 0, 2}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "EndScene", {}) == 0 &&
               com(s, device, ci::kIDirect3DDevice9, "Present", {0, 0, 0, 0}) == 0 && recorded.empty() &&
               d3d.com_calls() == calls_before + 5U,
           "d3d9: a method's first call is reported once (later calls take the lock-free path); COM calls are counted");
    std::uint64_t self = 0;
    const unsigned char bogus[16] = {1, 2, 3};
    expect(com(s, device, ci::kIDirect3DDevice9, "QueryInterface", {va(ci::kIDirect3DDevice9.iid), va(&self)}) == 0 && self == device &&
               lo(com(s, device, ci::kIDirect3DDevice9, "QueryInterface", {va(bogus), va(&self)})) == sh::kENoInterface && self == 0,
           "d3d9: QueryInterface answers its own IID and refuses others");
    (void)com(s, device, ci::kIDirect3DDevice9, "GetLight", {0, 0});
    expect(faults.size() == 1 && faults[0].kind == FaultKind::unsupported &&
               faults[0].what.find("IDirect3DDevice9::GetLight") != std::string::npos,
           "d3d9: a method the recording device lacks faults with its name");
    faults.clear();

    // D3DX: an effect, and a texture sized from a DDS header (64 x 32, DXT5, 3 levels).
    std::uint64_t effect = 0;
    std::uint32_t passes = 0;
    expect(call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA", {device, va("x.fx"), 0, 0, 0, 0, va(&effect), 0}) == 0 &&
               effect != 0 && com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("world")}) != 0 &&
               com(s, effect, ci::kID3DXEffect, "Begin", {va(&passes), 0}) == 0 && passes == 1 &&
               com(s, effect, ci::kID3DXEffect, "SetMatrix", {1, va(caps)}) == 0,
           "d3dx: effects give parameter handles, one pass, and accept values");
    {
        const std::uint64_t h = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("iLightIndices")});
        alignas(8) std::uint8_t desc[56];
        std::memset(desc, 0xCC, sizeof desc);
        std::uint64_t name = 0;
        std::uint32_t elements = 0xCC;
        const bool ok = com(s, effect, ci::kID3DXEffect, "GetParameterDesc", {h, va(desc)}) == 0;
        std::memcpy(&name, desc, 8);
        std::memcpy(&elements, desc + 32, 4);
        expect(ok && name != 0 && std::strcmp(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(name)), "iLightIndices") == 0 &&
                   elements == 0 && desc[55] == 0 &&
                   lo(com(s, effect, ci::kID3DXEffect, "GetParameterDesc", {0x1234, va(desc)})) == sh::kD3dErrInvalidCall,
               "d3dx: GetParameterDesc names the parameter, zero elsewhere; an unknown handle is D3DERR_INVALIDCALL");
    }
    std::uint8_t dds[128] = {'D', 'D', 'S', ' '};
    const std::uint32_t dh = 32, dw = 64, mips = 3, fourcc = 4, dxt5 = 0x35545844U;
    std::memcpy(dds + 12, &dh, 4);
    std::memcpy(dds + 16, &dw, 4);
    std::memcpy(dds + 28, &mips, 4);
    std::memcpy(dds + 80, &fourcc, 4);
    std::memcpy(dds + 84, &dxt5, 4);
    std::uint32_t info[7] = {};
    std::uint64_t ftex = 0;
    expect(call(rt, s, "d3dx9_43.dll", "D3DXCreateTextureFromFileInMemoryEx",
                {device, va(dds), sizeof(dds), sh::kD3dxDefault, sh::kD3dxDefault, 0xFFFFFFFEU, 0, 0, 1, sh::kD3dxDefault,
                 sh::kD3dxDefault, 0, va(info), 0, va(&ftex)}) == 0 &&
               info[0] == 64 && info[1] == 32 && info[3] == 3 && info[4] == dxt5 &&
               com(s, ftex, ci::kIDirect3DTexture9, "GetLevelCount", {}) == 3 &&
               com(s, ftex, ci::kIDirect3DTexture9, "LockRect", {0, va(lr), 0, 0}) == 0,
           "d3dx: a texture from a DDS file in memory takes its size, format and levels");
    std::memcpy(&pitch, lr, 4);
    expect(pitch == 16 * 16, "d3d9: a DXT5 level's pitch is per 4x4 block row (16 blocks x 16 bytes)");
    // A DDS with the DX10 header extension: D3DX9 reads none (real d3dx9_43, a BC7 and a BC1 file).
    {
        std::uint8_t dx10[148] = {};
        std::memcpy(dx10, dds, 128);
        std::memcpy(dx10 + 84, "DX10", 4);
        const std::uint32_t bc1 = 71, tex2d = 3, one = 1;
        std::memcpy(dx10 + 128, &bc1, 4);
        std::memcpy(dx10 + 132, &tex2d, 4);
        std::memcpy(dx10 + 140, &one, 4);
        std::uint64_t none = 0;
        const std::uint64_t hr = call(rt, s, "d3dx9_43.dll", "D3DXCreateTextureFromFileInMemoryEx",
                                      {device, va(dx10), sizeof(dx10), sh::kD3dxDefault, sh::kD3dxDefault, 0xFFFFFFFEU, 0, 0,
                                       1, sh::kD3dxDefault, sh::kD3dxDefault, 0, 0, 0, va(&none)});
        expect(lo(hr) == sh::kD3dxErrInvalidData && none == 0,
               "d3dx: a DDS file with a DX10 header is D3DXERR_INVALIDDATA, as d3dx9_43 on Windows");
    }
    // The fx pass log names a texture loaded from a file (the output pointer is a stack argument).
    {
        const auto saved_read = d3d.read_file;
        d3d.read_file = [&](const std::string& path, std::vector<std::uint8_t>& out) {
            out.assign(dds, dds + sizeof(dds));
            return path == "Textures\\map_steppe.dds";
        };
        d3d.on_fx_note = [](const std::string&) {};
        std::uint64_t named = 0;
        const bool made = call(rt, s, "d3dx9_43.dll", "D3DXCreateTextureFromFileExA",
                               {device, va("Textures\\map_steppe.dds"), sh::kD3dxDefault, sh::kD3dxDefault, 0xFFFFFFFEU, 0, 0, 1,
                                sh::kD3dxDefault, sh::kD3dxDefault, 0, 0, 0, va(&named)}) == 0 && named != 0;
        expect(made && d3d.fx_texture_name(named) == "map_steppe.dds",
               "d3dx: with the fx pass log on, a texture from a file is known by its file name");
        d3d.on_fx_note = nullptr;
        d3d.read_file = saved_read;
    }

    // DirectInput 8: a keyboard with nothing pressed.
    std::uint64_t di = 0;
    std::uint64_t kbd = 0;
    std::uint8_t keys[256];
    std::memset(keys, 0xFF, sizeof(keys));
    expect(call(rt, s, "DINPUT8.dll", "DirectInput8Create", {0, 0x800, va(ci::kIDirectInput8A.iid), va(&di), 0}) == 0 && di != 0 &&
               com(s, di, ci::kIDirectInput8A, "CreateDevice", {va(bogus), va(&kbd), 0}) == 0 &&
               com(s, kbd, ci::kIDirectInputDevice8A, "SetCooperativeLevel", {0x10012, 6}) == 0 &&
               com(s, kbd, ci::kIDirectInputDevice8A, "Acquire", {}) == 0 &&
               com(s, kbd, ci::kIDirectInputDevice8A, "GetDeviceState", {256, va(keys)}) == 0 && keys[0] == 0 && keys[255] == 0 &&
               lo(call(rt, s, "DINPUT8.dll", "DirectInput8Create", {0, 0x800, va(bogus), va(&di), 0})) == sh::kENoInterface,
           "dinput: DirectInput8Create (A), a device with nothing pressed; an unknown IID is refused");
    expect(faults.empty(), "d3d9: no faults");
}

// --- R4 delay-loaded FMOD Ex and Steam (`shim_fmod_steam.h`), loaded as the exe's helper does ---
void test_fmod_steam() {
    using u32_test::call;
    namespace sh = wse::recomp::shim;
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    sh::Modules mods(rt);
    sh::FmodSteam fs(rt);
    (void)mods.install();
    (void)fs.install();
    GuestStack stack;
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    alignas(16) static std::uint8_t teb[0x2000];
    s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(teb));
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    auto K = [&](const char* name, std::initializer_list<std::uint64_t> args) { return call(rt, s, "KERNEL32.dll", name, args); };
    // __delayLoadHelper2: LoadLibraryExA, then GetProcAddress by name, then a call through the pointer.
    const std::uint64_t fmod = K("LoadLibraryExA", {va("fmodex64.dll"), 0, 0});
    const std::uint64_t create = K("GetProcAddress", {fmod, va("FMOD_System_Create")});
    const std::uint64_t version = K("GetProcAddress", {fmod, va("?getVersion@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAI@Z")});
    expect(fmod != 0 && create != 0 && version != 0, "fmod: the delay-load helper's LoadLibraryExA and GetProcAddress succeed");
    std::uint64_t system = 0;
    s.gpr[1] = va(&system);
    rt_test::push_and_hook(&s, 0x140030000ULL, create, false);
    const std::uint64_t r_create = s.gpr[0];
    std::uint32_t v = 0;
    s.gpr[1] = system;
    s.gpr[2] = va(&v);
    rt_test::push_and_hook(&s, 0x140030010ULL, version, false);
    expect(faults.empty() && r_create == 0 && system != 0 && s.gpr[0] == 0 && v == sh::kFmodVersion,
           "fmod: FMOD_System_Create hands out a system; getVersion reports FMOD Ex 4.44.64");
    // playSound(this, index, sound, paused, Channel**) then the channel keeps what is set.
    const char* play = "?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z";
    std::uint64_t channel = 0;
    std::uint64_t user = 0;
    std::uint8_t playing = 1;
    expect(call(rt, s, "fmodex64.dll", play, {system, 0, 0x7F000100, 0, va(&channel)}) == 0 && channel != 0 &&
               call(rt, s, "fmodex64.dll", "?setUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAX@Z", {channel, 0xABCD}) == 0 &&
               call(rt, s, "fmodex64.dll", "?getUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAPEAX@Z", {channel, va(&user)}) == 0 &&
               user == 0xABCD &&
               call(rt, s, "fmodex64.dll", "?isPlaying@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEA_N@Z", {channel, va(&playing)}) == 0 &&
               playing == 0,
           "fmod: a played channel exists, keeps its user data, and is not playing (silent)");
    // Steam: present but not running.
    const std::uint64_t steam = K("LoadLibraryExA", {va("steam_api64.dll"), 0, 0});
    expect(steam != 0 && K("GetProcAddress", {steam, va("SteamAPI_Init")}) != 0 &&
               call(rt, s, "steam_api64.dll", "SteamAPI_Init", {}) == 0 && call(rt, s, "steam_api64.dll", "SteamAPI_RunCallbacks", {}) == 0 &&
               call(rt, s, "steam_api64.dll", "SteamInternal_FindOrCreateUserInterface", {0, va("SteamUser021")}) == 0,
           "steam: the DLL loads, SteamAPI_Init returns false (Steam not running), interfaces are NULL");
    expect(faults.empty(), "fmod/steam: no faults");
}

// --- R4 shim edge cases (checked against real Windows) -------------------------------------------
void test_r4_shim_edge_cases() {
    namespace tb = wse::recomp::teb;
    namespace sh = wse::recomp::shim;
    std::vector<std::uint8_t> img(0x1000, 0);
    img[0x3C] = 0x80;
    PeImage pe;
    pe.image_base = 0x150000000ULL;
    pe.size_of_image = static_cast<std::uint32_t>(img.size());
    Runtime rt;
    std::vector<Fault> faults;
    rt.on_fault = [&](const Fault& f) { faults.push_back(f); };
    std::string err;
    tb::Process proc(rt, pe, img.data());
    wse::recomp::kernel::Kernel kern(rt);
    sh::Time tm(rt);
    sh::ProcessConfig pcfg;
    pcfg.processors = 4;
    sh::Crt crt(rt, pcfg);
    sh::Memory mem(rt);
    sh::Strings str(rt, mem);
    // Custom VFS wrapper so one virtual file can report a >4 GiB size without allocating 4 GiB.
    struct LargeSizeVfs final : wse::platform::Vfs {
        wse::platform::MemoryVfs inner;
        std::string large_rel = "huge.bin";
        std::uint64_t large_size = 0x100001234ULL;
        bool read_file(std::string_view p, std::vector<std::uint8_t>& o) override { return inner.read_file(p, o); }
        bool write_file(std::string_view p, std::span<const std::uint8_t> d) override { return inner.write_file(p, d); }
        bool remove_file(std::string_view p) override { return inner.remove_file(p); }
        bool list_dir(std::string_view p, std::vector<wse::platform::VfsEntry>& o) override { return inner.list_dir(p, o); }
        bool is_file(std::string_view p) override { return inner.is_file(p); }
        bool is_dir(std::string_view p) override { return inner.is_dir(p); }
        bool make_dir(std::string_view p) override { return inner.make_dir(p); }
        bool remove_dir(std::string_view p) override { return inner.remove_dir(p); }
        bool file_size(std::string_view rel, std::uint64_t& out) override {
            if (rel == large_rel) {
                out = large_size;
                return true;
            }
            return inner.file_size(rel, out);
        }
    };
    LargeSizeVfs install;
    wse::platform::MemoryVfs user;
    (void)install.write_text("huge.bin", "stub");
    (void)user.make_dir("install");
    (void)user.make_dir("install/sub");
    sh::FilesConfig fcfg;
    fcfg.install = &install;
    fcfg.user = &user;
    sh::Files files(rt, kern, fcfg);
    expect(proc.init(&err), "edge: process init");
    (void)proc.install();
    (void)kern.install();
    (void)tm.install();
    (void)crt.install();
    (void)mem.install();
    (void)str.install();
    (void)files.install();

    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    tb::GuestThread& t = proc.create_thread(0, 0);
    tb::Process::attach(s, t);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    auto K = [&](const char* name, std::initializer_list<std::uint64_t> args) -> std::uint64_t {
        const Runtime::ImportShim* shim = rt.named_shim("KERNEL32.dll", name);
        if (shim == nullptr) return 0xBADBADBADULL;
        constexpr std::uint64_t kRet = 0x140031000ULL;
        const std::uint64_t rsp0 = s.gpr[4];
        s.gpr[4] = (rsp0 - 0x80) & ~std::uint64_t{15};
        static constexpr int kArgReg[4] = {1, 2, 8, 9};
        std::size_t i = 0;
        for (const std::uint64_t a : args) {
            if (i < 4) s.gpr[kArgReg[i]] = a;
            else std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x20 + 8 * (i - 4)), &a, 8);
            ++i;
        }
        s.gpr[4] -= 8;
        std::memcpy(reinterpret_cast<void*>(s.gpr[4]), &kRet, 8);
        s.gpr[0] = 0xBADBADBADULL;
        (*shim)(s);
        s.gpr[4] = rsp0;
        return s.gpr[0];
    };
    constexpr std::uint32_t kSentinel = 12345;
    auto set_err = [&](std::uint32_t e = kSentinel) { (void)K("SetLastError", {e}); };
    auto get_err = [&]() { return static_cast<std::uint32_t>(K("GetLastError", {})); };

    // 1. Time: FILETIME/SYSTEMTIME boundaries, leap years, TZ underflow/overflow, LastError.
    {
        alignas(8) std::uint64_t ft = 0;
        alignas(8) std::uint16_t st[8] = {};
        set_err();
        const bool ft0_ok = K("FileTimeToSystemTime", {va(&ft), va(st)}) == 1 && get_err() == kSentinel &&
                            st[0] == 1601 && st[1] == 1 && st[2] == 1 && st[3] == 1 && st[4] == 0 && st[5] == 0 &&
                            st[6] == 0 && st[7] == 0;
        ft = 0x7FFFFFFFFFFFFFFFULL;
        set_err();
        const bool ftmax_ok = K("FileTimeToSystemTime", {va(&ft), va(st)}) == 1 && get_err() == kSentinel &&
                              st[0] == 30828 && st[1] == 9 && st[2] == 4 && st[3] == 14 && st[4] == 2 &&
                              st[5] == 48 && st[6] == 5 && st[7] == 477;
        // Windows rejects year 30828 in SystemTimeToFileTime (max year is 30827).
        set_err();
        alignas(8) std::uint64_t out_ft = 0;
        const bool y30828_fail = K("SystemTimeToFileTime", {va(st), va(&out_ft)}) == 0 && get_err() == 87;
        alignas(8) std::uint16_t max_valid[8] = {30827, 12, 0, 31, 23, 59, 59, 999};
        set_err();
        const bool y30827_ok = K("SystemTimeToFileTime", {va(max_valid), va(&out_ft)}) == 1 &&
                               out_ft == 0x7FFF35F4F06C58F0ULL && get_err() == kSentinel;
        ft = 0x8000000000000000ULL;
        set_err();
        const bool ft_neg_fail = K("FileTimeToSystemTime", {va(&ft), va(st)}) == 0 && get_err() == 87;
        set_err();
        const bool ft2local_hi = K("FileTimeToLocalFileTime", {va(&ft), va(&out_ft)}) == 1 && get_err() == kSentinel;
        // Invalid calendar dates and leap-year rules.
        const std::uint16_t bad_dates[][8] = {
            {1600, 12, 0, 31, 0, 0, 0, 0}, {1900, 2, 0, 29, 0, 0, 0, 0}, {2023, 2, 0, 29, 0, 0, 0, 0},
            {2024, 13, 0, 1, 0, 0, 0, 0},  {2024, 1, 0, 1, 24, 0, 0, 0}, {2024, 1, 0, 1, 0, 0, 0, 1000}};
        bool bad_ok = true;
        for (const auto& d : bad_dates) {
            set_err();
            bad_ok = bad_ok && K("SystemTimeToFileTime", {va(d), va(&out_ft)}) == 0 && get_err() == 87;
        }
        alignas(8) std::uint16_t leap2024[8] = {2024, 2, 0, 29, 0, 0, 0, 0};
        set_err();
        const bool leap_ok = K("SystemTimeToFileTime", {va(leap2024), va(&out_ft)}) == 1 && get_err() == kSentinel;
        // TZ conversion underflow before 1601-01-01.
        alignas(8) std::uint8_t tz[172] = {};
        const std::int32_t plus60 = 60;
        std::memcpy(tz, &plus60, 4);
        alignas(8) std::uint16_t epoch[8] = {1601, 1, 1, 1, 0, 0, 0, 0};
        set_err();
        const bool tz_under = K("SystemTimeToTzSpecificLocalTime", {va(tz), va(epoch), va(st)}) == 0 && get_err() == 87;
        expect(ft0_ok && ftmax_ok && y30828_fail && y30827_ok && ft_neg_fail && ft2local_hi && bad_ok && leap_ok &&
                   tz_under,
               "edge(time): FILETIME/SYSTEMTIME limits, leap years, TZ underflow, LastError preservation");
    }

    // 2. CRT / sysinfo: NULL/empty/bad-size buffers, SetEnvironmentVariableA/W edge cases.
    {
        alignas(4) std::uint32_t len = 0;
        set_err();
        const bool lpi_null_buf = K("GetLogicalProcessorInformation", {0, va(&len)}) == 0 && get_err() == 122 && len == 128;
        set_err();
        const bool lpi_null_len = K("GetLogicalProcessorInformation", {0, 0}) == 0 && get_err() == 87;
        alignas(8) std::uint8_t ms[64] = {16};
        set_err();
        const bool gms_bad = K("GlobalMemoryStatusEx", {va(ms)}) == 0 && get_err() == 87;
        alignas(8) std::uint8_t ver[276] = {16};
        set_err();
        const bool ver_bad = K("GetVersionExW", {va(ver)}) == 0 && get_err() == 122;
        set_err();
        const bool env_del_missing = K("SetEnvironmentVariableA", {va("WSE_NO_SUCH_VAR"), 0}) == 1 && get_err() == kSentinel;
        set_err();
        const bool env_empty = K("SetEnvironmentVariableA", {va(""), va("x")}) == 0 && get_err() == 87;
        set_err();
        const bool env_null = K("SetEnvironmentVariableA", {0, va("x")}) == 0 && get_err() == 87;
        const char16_t wempty[] = u"";
        set_err();
        const bool env_wempty = K("SetEnvironmentVariableW", {va(wempty), 0}) == 0 && get_err() == 87;
        expect(lpi_null_buf && lpi_null_len && gms_bad && ver_bad && env_del_missing && env_empty && env_null &&
                   env_wempty,
               "edge(crt): bad sizes, NULL pointers, empty/NULL/missing SetEnvironmentVariable");
    }

    // 3. Strings: empty/NULL/too-small buffers, invalid UTF-8, code-page round trips, CompareString/LCMapString flags.
    {
        alignas(4) char16_t wbuf[16] = {};
        set_err();
        const bool mb_empty = K("MultiByteToWideChar", {65001, 0, va(""), ~0ULL, va(wbuf), 16}) == 1 &&
                              wbuf[0] == 0 && get_err() == kSentinel;
        set_err();
        const bool mb_size_query = K("MultiByteToWideChar", {65001, 0, va(""), ~0ULL, 0, 0}) == 1 && get_err() == kSentinel;
        set_err();
        const bool mb_small = K("MultiByteToWideChar", {65001, 0, va("hello"), ~0ULL, va(wbuf), 3}) == 0 && get_err() == 122;
        set_err();
        const bool mb_null = K("MultiByteToWideChar", {65001, 0, 0, ~0ULL, va(wbuf), 16}) == 0 && get_err() == 87;
        set_err();
        const bool mb_len0 = K("MultiByteToWideChar", {65001, 0, va("a"), 0, va(wbuf), 16}) == 0 && get_err() == 87;
        set_err();
        const bool mb_nulldst = K("MultiByteToWideChar", {65001, 0, va("a"), 1, 0, 4}) == 0 && get_err() == 87;

        // Invalid UTF-8 sequences: exact U+FFFD counts without MB_ERR_INVALID_CHARS; 1113 with it.
        struct BadUtf8 {
            const std::uint8_t bytes[5];
            std::size_t len;
            std::uint64_t fffd_count;
        };
        const BadUtf8 cases[] = {
            {{0x80}, 1, 1},                     // lone continuation
            {{0xC0, 0xAF}, 2, 2},               // 2-byte overlong
            {{0xE0, 0x80, 0xAF}, 3, 2},         // 3-byte overlong
            {{0xED, 0xA0, 0x80}, 3, 2},         // UTF-16 surrogate
            {{0xF4, 0x90, 0x80, 0x80}, 4, 3},   // > U+10FFFF
            {{0xE2, 0x82}, 2, 1},               // truncated 3-byte
            {{0xF5, 0x80, 0x80, 0x80}, 4, 4},   // invalid lead 0xF5
        };
        bool utf8_bad_ok = true;
        for (const auto& c : cases) {
            set_err();
            const std::uint64_t n = K("MultiByteToWideChar", {65001, 0, va(c.bytes), c.len, va(wbuf), 16});
            bool all_fffd = n == c.fffd_count && get_err() == kSentinel;
            for (std::uint64_t i = 0; i < n && all_fffd; ++i) all_fffd = wbuf[i] == 0xFFFD;
            set_err();
            const bool rejected = K("MultiByteToWideChar", {65001, sh::kMbErrInvalidChars, va(c.bytes), c.len, va(wbuf), 16}) == 0 &&
                                  get_err() == sh::kErrorNoUnicodeTranslation;
            utf8_bad_ok = utf8_bad_ok && all_fffd && rejected;
        }
        // Unpaired surrogate in WC2MB UTF-8, and WC_ERR_INVALID_CHARS rejected on CP1252.
        const char16_t lone_surr[2] = {0xD800, 0};
        char mbuf[16] = {};
        set_err();
        const bool surr_repl = K("WideCharToMultiByte", {65001, 0, va(lone_surr), ~0ULL, va(mbuf), 16, 0, 0}) == 4 &&
                               static_cast<std::uint8_t>(mbuf[0]) == 0xEF && static_cast<std::uint8_t>(mbuf[1]) == 0xBF &&
                               static_cast<std::uint8_t>(mbuf[2]) == 0xBD && mbuf[3] == 0 && get_err() == kSentinel;
        set_err();
        const bool surr_err = K("WideCharToMultiByte", {65001, sh::kWcErrInvalidChars, va(lone_surr), ~0ULL, va(mbuf), 16, 0, 0}) == 0 &&
                              get_err() == sh::kErrorNoUnicodeTranslation;
        set_err();
        const bool cp1252_wc_err = K("WideCharToMultiByte", {1252, sh::kWcErrInvalidChars, va(u"a"), 1, va(mbuf), 16, 0, 0}) == 0 &&
                                   get_err() == sh::kErrorInvalidFlags;
        // Unmappable character on CP1252 uses defaultChar and sets usedDefaultChar.
        const char16_t snow[1] = {0x2603};
        const char defch[2] = "#";
        alignas(4) std::int32_t used = 0;
        set_err();
        const bool snow_ok = K("WideCharToMultiByte", {1252, 0, va(snow), 1, va(mbuf), 16, va(defch), va(&used)}) == 1 &&
                             mbuf[0] == '#' && used == 1 && get_err() == kSentinel;

        // Full 256-byte code-page round-trips for CP1252 and CP437.
        bool cp_roundtrip = true;
        for (const std::uint32_t cp : {1252U, 437U}) {
            std::uint8_t all[256];
            for (int i = 0; i < 256; ++i) all[i] = static_cast<std::uint8_t>(i);
            alignas(4) char16_t wide[256] = {};
            std::uint8_t back[256] = {};
            used = 99;
            const bool to_w = K("MultiByteToWideChar", {cp, 0, va(all), 256, va(wide), 256}) == 256;
            const bool to_b = K("WideCharToMultiByte", {cp, 0, va(wide), 256, va(back), 256, 0, va(&used)}) == 256;
            cp_roundtrip = cp_roundtrip && to_w && to_b && used == 0 && std::memcmp(all, back, 256) == 0;
            if (cp == 1252U) cp_roundtrip = cp_roundtrip && wide[0x80] == 0x20AC && wide[0x81] == 0x0081 && wide[0x9F] == 0x0178;
            if (cp == 437U) cp_roundtrip = cp_roundtrip && wide[0x80] == 0x00C7 && wide[0xE9] == 0x0398 && wide[0xFF] == 0x00A0;
        }
        expect(mb_empty && mb_size_query && mb_small && mb_null && mb_len0 && mb_nulldst && utf8_bad_ok && surr_repl &&
                   surr_err && cp1252_wc_err && snow_ok && cp_roundtrip,
               "edge(strings): MB2WC/WC2MB empty/NULL/small buffers, invalid UTF-8, CP1252/CP437 round-trips");

        // CompareStringW/Ex flags & NULL/empty checks.
        const char16_t s_ab[] = u"ab", s_ahb[] = u"a-b", s_aeb[] = u"a!b", s_a2[] = u"a2", s_a10[] = u"a10",
                       s_lo[] = u"a", s_hi[] = u"A", s_empty[] = u"";
        set_err();
        const bool cmp_null = K("CompareStringW", {0x0409, 0, 0, ~0ULL, va(s_ab), ~0ULL}) == 0 && get_err() == 87;
        set_err();
        const bool cmp_null0 = K("CompareStringW", {0x0409, 0, 0, 0, va(s_ab), ~0ULL}) == 0 && get_err() == 87;
        const bool cmp_flags =
            K("CompareStringW", {0x0409, 0, va(s_empty), ~0ULL, va(s_empty), ~0ULL}) == 2 &&
            K("CompareStringW", {0x0409, 0, va(s_lo), ~0ULL, va(s_empty), ~0ULL}) == 3 &&
            K("CompareStringW", {0x0409, 0, va(s_ahb), ~0ULL, va(s_ab), ~0ULL}) == 3 &&
            K("CompareStringW", {0x0409, sh::kSortStringSort, va(s_ahb), ~0ULL, va(s_ab), ~0ULL}) == 1 &&
            K("CompareStringW", {0x0409, sh::kNormIgnoreSymbols, va(s_aeb), ~0ULL, va(s_ab), ~0ULL}) == 2 &&
            K("CompareStringW", {0x0409, sh::kNormIgnoreSymbols, va(s_ahb), ~0ULL, va(s_ab), ~0ULL}) == 2 &&
            K("CompareStringW", {0x0409, 0, va(s_a2), ~0ULL, va(s_a10), ~0ULL}) == 3 &&
            K("CompareStringW", {0x0409, sh::kSortDigitsAsNumbers, va(s_a2), ~0ULL, va(s_a10), ~0ULL}) == 1 &&
            K("CompareStringW", {0x0409, 0, va(s_lo), ~0ULL, va(s_hi), ~0ULL}) == 1 &&
            K("CompareStringW", {0x0409, sh::kNormIgnoreCase, va(s_lo), ~0ULL, va(s_hi), ~0ULL}) == 2;

        // LCMapStringW/Ex flags & buffer checks (including LCMAP_TITLECASE = 0x300).
        const char16_t mixed[] = u"hELLO wORLD";
        alignas(4) char16_t mapped[32] = {};
        set_err();
        const bool lc_title = K("LCMapStringW", {0x0409, sh::kLcmapTitlecase, va(mixed), ~0ULL, va(mapped), 32}) == 12 &&
                              std::u16string(mapped) == u"Hello World" && get_err() == kSentinel;
        set_err();
        const bool lc_fl0 = K("LCMapStringW", {0x0409, 0, va(mixed), ~0ULL, va(mapped), 32}) == 0 && get_err() == 1004;
        set_err();
        const bool lc_up_sk = K("LCMapStringW", {0x0409, sh::kLcmapUppercase | sh::kLcmapSortkey, va(mixed), ~0ULL, va(mapped), 32}) == 0 &&
                              get_err() == 1004;
        set_err();
        const bool lc_null = K("LCMapStringW", {0x0409, sh::kLcmapUppercase, 0, ~0ULL, va(mapped), 32}) == 0 && get_err() == 87;
        set_err();
        const bool lc_len0 = K("LCMapStringW", {0x0409, sh::kLcmapUppercase, va(mixed), 0, va(mapped), 32}) == 0 && get_err() == 87;
        set_err();
        const bool lc_nulldst = K("LCMapStringW", {0x0409, sh::kLcmapUppercase, va(mixed), ~0ULL, 0, 4}) == 0 && get_err() == 87;
        set_err();
        const bool lc_small = K("LCMapStringW", {0x0409, sh::kLcmapUppercase, va(mixed), ~0ULL, va(mapped), 2}) == 0 && get_err() == 122;
        set_err();
        const bool lc_query = K("LCMapStringW", {0x0409, sh::kLcmapUppercase, va(mixed), ~0ULL, 0, 0}) == 12 && get_err() == kSentinel;

        // GetStringTypeW: len=-1 includes NUL; NULL/len=0 fail with 87.
        alignas(4) std::uint16_t ct[4] = {0xAAAA, 0xAAAA, 0xAAAA, 0xAAAA};
        set_err();
        const bool st_ok = K("GetStringTypeW", {1, va(u"A"), ~0ULL, va(ct)}) == 1 &&
                           ct[0] == 0x0381 && ct[1] == 0x0220 && ct[2] == 0xAAAA && get_err() == kSentinel;
        set_err();
        const bool st_err = K("GetStringTypeW", {1, va(u"A"), 0, va(ct)}) == 0 && get_err() == 87 &&
                            K("GetStringTypeW", {1, 0, ~0ULL, va(ct)}) == 0 && get_err() == 87 &&
                            K("GetStringTypeW", {1, va(u"A"), 1, 0}) == 0 && get_err() == 87;

        // GetLocaleInfoW, GetDateFormatW, GetTimeFormatW, GetUserDefaultLocaleName, FormatMessageA small/NULL.
        set_err();
        const bool loc_ok = K("GetLocaleInfoW", {0x0409, 0x59, 0, 0}) == 3 && get_err() == kSentinel &&
                            K("GetLocaleInfoW", {0x0409, 0x59, va(wbuf), 2}) == 0 && get_err() == 122 &&
                            K("GetLocaleInfoW", {0x0409, 0x59, 0, 4}) == 0 && get_err() == 87;
        set_err();
        const bool dt_ok = K("GetDateFormatW", {0x0409, 0, 0, 0, 0, 0}) > 0 &&
                           K("GetDateFormatW", {0x0409, 0, 0, 0, va(wbuf), 2}) == 0 && get_err() == 122 &&
                           K("GetTimeFormatW", {0x0409, 0, 0, 0, va(wbuf), 2}) == 0 && get_err() == 122;
        set_err();
        const bool uln_ok = K("GetUserDefaultLocaleName", {va(wbuf), 2}) == 0 && get_err() == 122 &&
                            K("GetUserDefaultLocaleName", {0, 6}) == 0 && get_err() == 87 &&
                            K("GetUserDefaultLocaleName", {va(wbuf), 6}) == 6 && std::u16string(wbuf) == u"en-US";
        set_err();
        const bool fm_ok = K("FormatMessageA", {0x400 | 0x200, va("hello"), 0, 0, va(mbuf), 3, 0}) == 0 && get_err() == 122 &&
                           K("FormatMessageA", {0x400 | 0x200, va("hello"), 0, 0, 0, 0, 0}) == 0 && get_err() == 122 &&
                           K("FormatMessageA", {0x400 | 0x200, 0, 0, 0, va(mbuf), 16, 0}) == 0 && get_err() == 87 &&
                           K("FormatMessageA", {0x400 | 0x200, va("hello"), 0, 0, 0, 16, 0}) == 0 && get_err() == 87;
        expect(cmp_null && cmp_null0 && cmp_flags && lc_title && lc_fl0 && lc_up_sk && lc_null && lc_len0 &&
                   lc_nulldst && lc_small && lc_query && st_ok && st_err && loc_ok && dt_ok && uln_ok && fm_ok,
               "edge(strings): CompareString/LCMapString flags, GetStringTypeW NUL, locale/date/FormatMessage bounds");
    }

    // 4. Memory: VirtualAlloc 64 KiB alignment, reserve vs commit, VirtualProtect, VirtualFree, VirtualQuery.
    {
        auto u32 = [](const std::uint8_t* p, std::size_t off) {
            std::uint32_t v = 0;
            std::memcpy(&v, p + off, 4);
            return v;
        };
        auto u64 = [](const std::uint8_t* p, std::size_t off) {
            std::uint64_t v = 0;
            std::memcpy(&v, p + off, 8);
            return v;
        };
        set_err();
        const bool va_bad = K("VirtualAlloc", {0, 0, sh::kMemCommit | sh::kMemReserve, 0x04}) == 0 && get_err() == 87 &&
                            K("VirtualAlloc", {0, 4096, 0, 0x04}) == 0 && get_err() == 87;
        set_err();
        const std::uint64_t base = K("VirtualAlloc", {0, 2 * 65536, sh::kMemReserve, 0x01 /* PAGE_NOACCESS */});
        alignas(8) std::uint8_t mbi[48] = {};
        const bool res_ok = base != 0 && (base & 0xFFFF) == 0 && get_err() == kSentinel &&
                            K("VirtualQuery", {base, va(mbi), 48}) == 48 &&
                            u32(mbi, 16) == 0x01 && u64(mbi, 24) == 2 * 65536 && u32(mbi, 32) == sh::kMemReserve &&
                            u32(mbi, 36) == 0;
        // Re-reserving an already-reserved base fails with ERROR_INVALID_ADDRESS (487).
        set_err();
        const bool reres_fail = K("VirtualAlloc", {base, 65536, sh::kMemReserve, 0x01}) == 0 && get_err() == 487;
        // VirtualProtect on reserved (uncommitted) page fails with 487; NULL oldProtect fails with 998.
        alignas(4) std::uint32_t oldp = 99;
        set_err();
        const bool vp_res = K("VirtualProtect", {base, 4096, 0x04, va(&oldp)}) == 0 && get_err() == 487;
        // Commit at unaligned base+4096+123 for 4096 bytes -> commits 2 pages (base+4096 .. base+12288).
        set_err();
        const std::uint64_t c = K("VirtualAlloc", {base + 4096 + 123, 4096, sh::kMemCommit, 0x04});
        const bool commit_ok = c == base + 4096 && get_err() == kSentinel &&
                               K("VirtualQuery", {base, va(mbi), 48}) == 48 &&
                               u32(mbi, 32) == sh::kMemReserve && u32(mbi, 36) == 0 && u64(mbi, 24) == 0x1000 &&
                               K("VirtualQuery", {base + 4096, va(mbi), 48}) == 48 &&
                               u32(mbi, 32) == sh::kMemCommit && u32(mbi, 36) == 0x04 && u64(mbi, 24) == 0x2000;
        // VirtualProtect NULL oldProtect does not mutate page protection; valid call updates it.
        set_err();
        const bool vp_null = K("VirtualProtect", {c, 4096, 0x02, 0}) == 0 && get_err() == 998 &&
                             K("VirtualQuery", {c, va(mbi), 48}) == 48 && u32(mbi, 36) == 0x04;
        set_err();
        const bool vp_ok = K("VirtualProtect", {c, 4096, 0x02, va(&oldp)}) == 1 && oldp == 0x04 &&
                           get_err() == kSentinel && K("VirtualQuery", {c, va(mbi), 48}) == 48 && u32(mbi, 36) == 0x02;
        // Decommit page 1: zeroes bytes and restores MEM_RESERVE / Protect=0. Non-base size=0 decommit fails 487.
        *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(c)) = 0x5A;
        set_err();
        const bool vf_decommit_nonbase0 = K("VirtualFree", {base + 4096, 0, sh::kMemDecommit}) == 0 && get_err() == 487;
        set_err();
        const bool vf_decommit_p1 = K("VirtualFree", {c, 4096, sh::kMemDecommit}) == 1 && get_err() == kSentinel &&
                                    *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(c)) == 0 &&
                                    K("VirtualQuery", {c, va(mbi), 48}) == 48 &&
                                    u32(mbi, 32) == sh::kMemReserve && u32(mbi, 36) == 0;
        // Release error codes and VirtualQuery short buffer.
        set_err();
        const bool vf_errs = K("VirtualFree", {base, 4096, sh::kMemRelease}) == 0 && get_err() == 87 &&
                             K("VirtualFree", {base + 4096, 0, sh::kMemRelease}) == 0 && get_err() == 487 &&
                             K("VirtualFree", {0, 0, sh::kMemRelease}) == 0 && get_err() == 487 &&
                             K("VirtualQuery", {base, va(mbi), 16}) == 0 && get_err() == 24 &&
                             K("VirtualFree", {base, 0, sh::kMemRelease}) == 1;
        // Commit on released address fails with 487.
        set_err();
        const bool commit_free = K("VirtualAlloc", {base, 4096, sh::kMemCommit, 0x04}) == 0 && get_err() == 487;
        expect(va_bad && res_ok && reres_fail && vp_res && commit_ok && vp_null && vp_ok && vf_decommit_nonbase0 &&
                   vf_decommit_p1 && vf_errs && commit_free,
               "edge(memory): VirtualAlloc alignment, reserve/commit per page, VirtualProtect, VirtualFree, VirtualQuery");
        // Page-aligned madvise safety on 16 KiB host pages: decommitting 4 KiB-aligned sub-ranges
        // must zero [start, end) without touching live neighbor bytes in the same 16 KiB page.
        {
            void* raw = sh::mem_detail::host_reserve(65536);
            auto* b = static_cast<std::uint8_t*>(raw);
            bool p16_ok = (raw != nullptr);
            if (p16_ok) {
                auto all_eq = [](const std::uint8_t* ptr, std::size_t len, std::uint8_t v) {
                    for (std::size_t i = 0; i < len; ++i) {
                        if (ptr[i] != v) return false;
                    }
                    return true;
                };
                // Case A: sub-page 4 KiB range inside a single 16 KiB page.
                std::memset(b, 0xA5, 65536);
                sh::mem_detail::host_decommit_pages(b + 4096, 4096, 16384);
                p16_ok = p16_ok && all_eq(b, 4096, 0xA5) && all_eq(b + 4096, 4096, 0) &&
                         all_eq(b + 8192, 65536 - 8192, 0xA5);
                // Case B: unaligned head [4096,16384) + whole 16 KiB middle [16384,32768) + unaligned tail [32768,40960).
                std::memset(b, 0x5A, 65536);
                sh::mem_detail::host_decommit_pages(b + 4096, 36864, 16384);
                p16_ok = p16_ok && all_eq(b, 4096, 0x5A) && all_eq(b + 4096, 36864, 0) &&
                         all_eq(b + 40960, 65536 - 40960, 0x5A);
                sh::mem_detail::host_release(raw, 65536);
            }
            expect(p16_ok, "edge(memory): host_decommit_pages preserves live neighbors on 16 KiB pages");
        }
    }

    // 5. Files: sharing violations, >4 GiB sizes & seeks, .. and trailing separator, LastError.
    {
        const char p_sh[] = "C:\\WSE2\\share.bin";
        set_err();
        const std::uint64_t h1 = K("CreateFileA", {va(p_sh), sh::kGenericRead | sh::kGenericWrite, 0, 0, sh::kCreateAlways, 0x80, 0});
        const bool cf_new = h1 != sh::kInvalidHandleValue && get_err() == 0;
        set_err();
        const bool sh_block_r = K("CreateFileA", {va(p_sh), sh::kGenericRead, sh::kFileShareRead | sh::kFileShareWrite, 0, sh::kOpenExisting, 0x80, 0}) ==
                                    sh::kInvalidHandleValue &&
                                get_err() == sh::kErrorSharingViolation;
        set_err();
        const bool sh_block_del = K("DeleteFileA", {va(p_sh)}) == 0 && get_err() == sh::kErrorSharingViolation;
        (void)K("CloseHandle", {h1});

        // FILE_SHARE_READ allows 2nd reader with FILE_SHARE_READ, rejects writer or non-sharing reader.
        const std::uint64_t hr1 = K("CreateFileA", {va(p_sh), sh::kGenericRead, sh::kFileShareRead, 0, sh::kOpenExisting, 0x80, 0});
        const std::uint64_t hr2 = K("CreateFileA", {va(p_sh), sh::kGenericRead, sh::kFileShareRead, 0, sh::kOpenExisting, 0x80, 0});
        set_err();
        const bool sh_block_w = K("CreateFileA", {va(p_sh), sh::kGenericWrite, sh::kFileShareRead, 0, sh::kOpenExisting, 0x80, 0}) ==
                                    sh::kInvalidHandleValue &&
                                get_err() == sh::kErrorSharingViolation;
        set_err();
        const bool sh_block_nosh = K("CreateFileA", {va(p_sh), sh::kGenericRead, 0, 0, sh::kOpenExisting, 0x80, 0}) ==
                                       sh::kInvalidHandleValue &&
                                   get_err() == sh::kErrorSharingViolation;
        (void)K("CloseHandle", {hr2});
        (void)K("CloseHandle", {hr1});

        // FILE_SHARE_DELETE permits DeleteFile while open.
        const std::uint64_t hd = K("CreateFileA", {va(p_sh), sh::kGenericRead, sh::kFileShareDelete, 0, sh::kOpenExisting, 0x80, 0});
        set_err();
        const bool sh_allow_del = hd != sh::kInvalidHandleValue && K("DeleteFileA", {va(p_sh)}) == 1 && get_err() == kSentinel;
        (void)K("CloseHandle", {hd});

        // Dispositions & LastError: CREATE_ALWAYS/OPEN_ALWAYS existing -> 183; CREATE_NEW existing -> 80.
        const char p_disp[] = "C:\\WSE2\\disp.bin";
        set_err();
        const std::uint64_t d1 = K("CreateFileA", {va(p_disp), sh::kGenericRead | sh::kGenericWrite, 0, 0, sh::kOpenAlways, 0x80, 0});
        const bool oa_new = d1 != sh::kInvalidHandleValue && get_err() == 0;
        (void)K("CloseHandle", {d1});
        set_err();
        const std::uint64_t d2 = K("CreateFileA", {va(p_disp), sh::kGenericRead | sh::kGenericWrite, 0, 0, sh::kOpenAlways, 0x80, 0});
        const bool oa_ex = d2 != sh::kInvalidHandleValue && get_err() == 183;
        (void)K("CloseHandle", {d2});
        set_err();
        const bool cn_ex = K("CreateFileA", {va(p_disp), sh::kGenericWrite, 0, 0, sh::kCreateNew, 0x80, 0}) == sh::kInvalidHandleValue &&
                           get_err() == 80;
        expect(cf_new && sh_block_r && sh_block_del && hr1 != sh::kInvalidHandleValue && hr2 != sh::kInvalidHandleValue &&
                   sh_block_w && sh_block_nosh && sh_allow_del && oa_new && oa_ex && cn_ex,
               "edge(files): dwShareMode sharing violations, FILE_SHARE_DELETE, dispositions & LastError");

        // Sizes over 4 GiB: SetFilePointerEx + SetEndOfFile + GetFileSize/Ex + SetFilePointer 0x1FFFFFFFF.
        const std::uint64_t hb = K("CreateFileA", {va(p_disp), sh::kGenericRead | sh::kGenericWrite, 0, 0, sh::kOpenExisting, 0x80, 0});
        alignas(8) std::uint64_t newpos = 0, sz64 = 0;
        alignas(4) std::uint32_t hi = 0;
        set_err();
        const bool seek_big = K("SetFilePointerEx", {hb, 0x100001234ULL, va(&newpos), 0}) == 1 &&
                              newpos == 0x100001234ULL && get_err() == kSentinel &&
                              K("SetEndOfFile", {hb}) == 1;
        set_err();
        const std::uint64_t lo = K("GetFileSize", {hb, va(&hi)});
        const bool gfs_big = lo == 0x1234 && hi == 1 && get_err() == kSentinel &&
                             K("GetFileSizeEx", {hb, va(&sz64)}) == 1 && sz64 == 0x100001234ULL;
        // Seeking to 0x1FFFFFFFF clears LastError to 0; seeking to 4 preserves LastError; negative seek fails 131.
        hi = 1;
        set_err();
        const bool sfp_ffff = K("SetFilePointer", {hb, 0xFFFFFFFFULL, va(&hi), 0}) == 0xFFFFFFFFULL && hi == 1 && get_err() == 0;
        set_err();
        const bool sfp_small = K("SetFilePointer", {hb, 4, 0, 0}) == 4 && get_err() == kSentinel;
        set_err();
        const bool sfp_neg = K("SetFilePointer", {hb, static_cast<std::uint64_t>(-5LL), 0, 0}) == 0xFFFFFFFFULL &&
                             get_err() == sh::kErrorNegativeSeek;
        // Back to 4 bytes (the position) before closing, so the save writes 4 bytes, not 4 GiB.
        const bool shrink = K("SetEndOfFile", {hb}) == 1 && K("GetFileSizeEx", {hb, va(&sz64)}) == 1 && sz64 == 4;
        (void)K("CloseHandle", {hb});
        // A file grown by SetEndOfFile keeps that length once saved, reads zeros there, and maps
        // at that length.
        const std::uint64_t hg = K("CreateFileA", {va(p_disp), sh::kGenericRead | sh::kGenericWrite, 0, 0, sh::kOpenExisting, 0x80, 0});
        const bool grow = K("SetFilePointerEx", {hg, 0x2000, va(&newpos), 0}) == 1 && K("SetEndOfFile", {hg}) == 1;
        (void)K("CloseHandle", {hg});
        const std::uint64_t hr = K("CreateFileA", {va(p_disp), sh::kGenericRead, 0, 0, sh::kOpenExisting, 0x80, 0});
        alignas(4) std::uint8_t tail[4] = {1, 1, 1, 1};
        alignas(4) std::uint32_t got = 0;
        sz64 = 0;
        const bool regrown = K("GetFileSizeEx", {hr, va(&sz64)}) == 1 && sz64 == 0x2000 &&
                             K("SetFilePointer", {hr, 0x1FFC, 0, 0}) == 0x1FFC &&
                             K("ReadFile", {hr, va(tail), 4, va(&got), 0}) == 1 && got == 4 &&
                             tail[0] == 0 && tail[1] == 0 && tail[2] == 0 && tail[3] == 0;
        const std::uint64_t hm = K("CreateFileMappingA", {hr, 0, 0x02 /* PAGE_READONLY */, 0, 0, 0});
        const std::uint64_t view = hm != 0 ? K("MapViewOfFile", {hm, 0x4 /* FILE_MAP_READ */, 0, 0, 0}) : 0;
        const bool mapped = view != 0;
        if (view != 0) (void)K("UnmapViewOfFile", {view});
        if (hm != 0) (void)K("CloseHandle", {hm});
        (void)K("CloseHandle", {hr});
        expect(shrink && grow && regrown && mapped,
               "edge(files): SetEndOfFile growth is saved with its length and maps at that length");
        // GetFileAttributesEx and FindFirstFile split >4 GiB VFS file sizes into nFileSizeHigh/Low.
        alignas(4) std::uint8_t fad[36] = {};
        alignas(4) std::uint8_t fd[320] = {};
        const char p_huge[] = "C:\\WSE2\\huge.bin";
        set_err();
        std::uint32_t fhi = 0, flo = 0, dhi = 0, dlo = 0;
        const bool gfae_big = K("GetFileAttributesExA", {va(p_huge), 0, va(fad)}) == 1 && get_err() == kSentinel;
        std::memcpy(&fhi, fad + 28, 4);
        std::memcpy(&flo, fad + 32, 4);
        const std::uint64_t fh = K("FindFirstFileA", {va(p_huge), va(fd)});
        if (fh != sh::kInvalidHandleValue) {
            std::memcpy(&dhi, fd + 28, 4);
            std::memcpy(&dlo, fd + 32, 4);
            (void)K("FindClose", {fh});
        }
        expect(seek_big && gfs_big && sfp_ffff && sfp_small && sfp_neg && gfae_big && fhi == 1 && flo == 0x1234 &&
                   fh != sh::kInvalidHandleValue && dhi == 1 && dlo == 0x1234,
               "edge(files): >4 GiB SetEndOfFile/GetFileSize/SetFilePointer/GetFileAttributesEx/FindFirstFile");

        // Paths with .. and trailing separator, plus buffer-size queries.
        const char p_fslash[] = "C:\\WSE2\\disp.bin\\";
        const char p_dslash[] = "C:\\WSE2\\sub\\";
        set_err();
        const bool trail_cf = K("CreateFileA", {va(p_fslash), sh::kGenericRead, 0, 0, sh::kOpenExisting, 0x80, 0}) == sh::kInvalidHandleValue &&
                              get_err() == sh::kErrorInvalidName;
        set_err();
        const bool trail_attr = K("GetFileAttributesA", {va(p_fslash)}) == sh::kInvalidFileAttributes && get_err() == sh::kErrorInvalidName &&
                                K("GetFileAttributesA", {va(p_dslash)}) == sh::kFileAttributeDirectory &&
                                K("GetFileAttributesExA", {va(p_fslash), 0, va(fad)}) == 0 && get_err() == sh::kErrorInvalidName &&
                                K("GetFileAttributesExA", {va(p_disp), 99, va(fad)}) == 0 && get_err() == 87 &&
                                K("DeleteFileA", {va(p_fslash)}) == 0 && get_err() == sh::kErrorInvalidName;
        set_err();
        const bool trail_find = K("FindFirstFileA", {va(""), va(fd)}) == sh::kInvalidHandleValue && get_err() == 3 &&
                                K("FindFirstFileA", {va(p_fslash), va(fd)}) == sh::kInvalidHandleValue && get_err() == 267 &&
                                K("FindFirstFileA", {va(p_dslash), va(fd)}) == sh::kInvalidHandleValue && get_err() == 2;
        char pbuf[128] = {};
        alignas(8) std::uint64_t part = 0;
        set_err();
        const std::uint64_t fp1 = K("GetFullPathNameA", {va("sub\\..\\disp.bin"), 128, va(pbuf), va(&part)});
        const bool dotdot = fp1 == 16 && std::string(pbuf) == "C:\\WSE2\\disp.bin" &&
                            part == va(pbuf) + 8 && get_err() == kSentinel;
        part = 0xDEAD;
        const std::uint64_t fp2 = K("GetFullPathNameA", {va("sub\\..\\"), 128, va(pbuf), va(&part)});
        const bool dotdot_slash = fp2 == 8 && std::string(pbuf) == "C:\\WSE2\\" && part == 0;
        set_err();
        const bool path_bounds = K("GetFullPathNameA", {va("disp.bin"), 4, va(pbuf), 0}) == 17 && get_err() == kSentinel &&
                                 K("GetFullPathNameA", {va(""), 128, va(pbuf), 0}) == 0 && get_err() == 123 &&
                                 K("GetCurrentDirectoryA", {2, va(pbuf)}) == 8 && get_err() == 123 &&
                                 K("GetTempPathA", {2, va(pbuf)}) == 36 &&
                                 K("SetCurrentDirectoryA", {va(p_disp)}) == 0 && get_err() == 267;
        expect(trail_cf && trail_attr && trail_find && dotdot && dotdot_slash && path_bounds,
               "edge(files): trailing separator errors, .. normalization, GetFullPathName/CWD/TempPath buffer sizing");
    }

    expect(faults.empty(), "edge: no faults");
}

// R5a step 3: the D3D9 shim reports each call with its data (wse/recomp/d3d9_capture.h), and a
// capture survives writing and reading back.
void test_d3d9_capture() {
    using d3d_test::com;
    using u32_test::call;
    namespace sh = wse::recomp::shim;
    namespace ci = wse::recomp::com;
    namespace cap = wse::recomp::d3dcap;
    Runtime rt;
    sh::D3d9 d3d(rt);
    std::vector<cap::Call> calls;
    d3d.on_call = [&](const cap::Call& c) { calls.push_back(c); };
    (void)d3d.install();
    GuestStack stack(256 * 1024);
    CpuState s;
    stack.prepare(s);
    rt.attach(s);
    auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
    const std::uint64_t d9 = call(rt, s, "d3d9.dll", "Direct3DCreate9", {32});
    alignas(8) std::uint8_t pp[64] = {};
    const std::uint32_t w = 640, h = 480, one = 1, d24 = sh::kD3dFmtD24S8;
    std::memcpy(pp, &w, 4);
    std::memcpy(pp + 4, &h, 4);
    std::memcpy(pp + 44, &one, 4);
    std::memcpy(pp + 48, &d24, 4);
    std::uint64_t device = 0;
    (void)com(s, d9, ci::kIDirect3D9, "CreateDevice", {0, 1, 0x10012, 0x40, va(pp), va(&device)});
    const std::uint32_t viewport[6] = {0, 0, 640, 480, 0, 0x3F800000U};
    (void)com(s, device, ci::kIDirect3DDevice9, "SetViewport", {va(viewport)});
    std::uint64_t vb = 0;
    (void)com(s, device, ci::kIDirect3DDevice9, "CreateVertexBuffer", {64, 0, 0, 0, va(&vb), 0});
    std::uint64_t data = 0;
    (void)com(s, vb, ci::kIDirect3DVertexBuffer9, "Lock", {16, 8, va(&data), 0});
    if (data != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(data)), 0xAB, 8);
    (void)com(s, vb, ci::kIDirect3DVertexBuffer9, "Unlock", {});
    std::uint64_t effect = 0;
    (void)call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA", {device, va("x.fx"), 0, 0, 0, 0, va(&effect), 0});
    (void)com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("world")});
    (void)com(s, device, ci::kIDirect3DDevice9, "Present", {0, 0, 0, 0});

    auto find = [&](const char* method) -> const cap::Call* {
        for (const cap::Call& c : calls) {
            if (c.method == method) return &c;
        }
        return nullptr;
    };
    const cap::Call* create = find("CreateDevice");
    const cap::Call* vp = find("SetViewport");
    const cap::Call* cvb = find("CreateVertexBuffer");
    const cap::Call* unlock = find("Unlock");
    const cap::Call* fxc = find("D3DXCreateEffectFromFileA");
    const cap::Call* byname = find("GetParameterByName");
    std::uint64_t out_dev = 0, out_vb = 0;
    if (create != nullptr && create->find(cap::kTagOut + 5) != nullptr) std::memcpy(&out_dev, create->find(cap::kTagOut + 5)->bytes.data(), 8);
    if (cvb != nullptr && cvb->find(cap::kTagOut + 4) != nullptr) std::memcpy(&out_vb, cvb->find(cap::kTagOut + 4)->bytes.data(), 8);
    const cap::Data* locked = unlock != nullptr ? unlock->find(cap::kTagLocked) : nullptr;
    std::uint32_t lock_off = 0, lock_size = 0;
    if (locked != nullptr && locked->bytes.size() >= 8) {
        std::memcpy(&lock_off, locked->bytes.data(), 4);
        std::memcpy(&lock_size, locked->bytes.data() + 4, 4);
    }
    expect(calls.size() >= 8 && calls.front().method == "Direct3DCreate9" && out_dev == device && create->find(cap::kTagArg + 4) != nullptr &&
               vp != nullptr && vp->find(cap::kTagArg + 0) != nullptr && vp->find(cap::kTagArg + 0)->bytes.size() == 24 && out_vb == vb,
           "capture: calls in order, created objects and pointed-to data recorded");
    expect(locked != nullptr && lock_off == 16 && lock_size == 8 && locked->bytes.size() == 16 && locked->bytes[8] == 0xAB &&
               fxc != nullptr && fxc->find(cap::kTagArg + 1) != nullptr &&
               std::string(fxc->find(cap::kTagArg + 1)->bytes.begin(), fxc->find(cap::kTagArg + 1)->bytes.end()) == "x.fx" &&
               byname != nullptr && byname->find(cap::kTagArg + 1) != nullptr && calls.back().method == "Present",
           "capture: the locked range on unlock, effect paths and parameter names");
    // Round trip: encode as the writer does, decode, compare; a cut-short file keeps whole records.
    std::vector<std::uint8_t> file(cap::kMagic, cap::kMagic + 8);
    const std::uint32_t version = cap::kVersion;
    file.insert(file.end(), reinterpret_cast<const std::uint8_t*>(&version), reinterpret_cast<const std::uint8_t*>(&version) + 4);
    for (const cap::Call& c : calls) {
        const std::vector<std::uint8_t> rec = cap::encode(c);
        const auto n = static_cast<std::uint32_t>(rec.size());
        file.insert(file.end(), reinterpret_cast<const std::uint8_t*>(&n), reinterpret_cast<const std::uint8_t*>(&n) + 4);
        file.insert(file.end(), rec.begin(), rec.end());
    }
    std::vector<cap::Call> back;
    const bool decoded = cap::decode(file, back);
    bool same = decoded && back.size() == calls.size();
    for (std::size_t i = 0; same && i < calls.size(); ++i) {
        same = back[i].iface == calls[i].iface && back[i].method == calls[i].method && back[i].self == calls[i].self &&
               back[i].ret == calls[i].ret && back[i].data.size() == calls[i].data.size() &&
               std::memcmp(back[i].args, calls[i].args, sizeof(calls[i].args)) == 0;
    }
    std::vector<cap::Call> partial;
    const bool cut = cap::decode(std::span<const std::uint8_t>(file.data(), file.size() - 3), partial);
    expect(same && !cut && partial.size() == calls.size() - 1, "capture: a file reads back the same calls; a cut-short file keeps whole records");
}

// Host stacks for translated code (wse/recomp/host_stack.h): APK bbf4531 overflowed the ~1 MiB
// default stack at startup. A HostThread gets kHostStackBytes, survives 8 MiB of nested frames
// (more than any default thread stack here), knows its bounds, and names an address just below
// its stack as an overflow but not one in its middle.
std::size_t deep_frames(int depth) {
    volatile char frame[1 << 20];
    frame[0] = static_cast<char>(depth);
    frame[sizeof(frame) - 1] = static_cast<char>(depth);
    const std::size_t below = depth > 1 ? deep_frames(depth - 1) : 0;
    return below + static_cast<unsigned char>(frame[0]) + static_cast<unsigned char>(frame[sizeof(frame) - 1]);
}

void test_host_stack() {
    std::size_t stack = 0;
    std::size_t sum = 0;
    bool overflow_below = false;
    bool overflow_middle = true;
    wse::recomp::HostThread t([&] {
        stack = wse::recomp::current_host_stack_bytes();
        sum = deep_frames(8);
        // The frame address, not a local's: under ASan locals live on a heap "fake stack".
        const auto mid = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
        overflow_middle = wse::recomp::is_host_stack_overflow(mid);
        // This frame sits a few KiB below the top, so one stack size further down is just below
        // the bottom, inside the guard window.
        overflow_below = wse::recomp::is_host_stack_overflow(mid - stack);
    });
    t.join();
    expect(!t.joinable(), "host stack: a joined HostThread is not joinable");
    expect(stack + (std::size_t{1} << 20) >= wse::recomp::kHostStackBytes, "host stack: a HostThread has about kHostStackBytes (a guard page may be carved out)");
    expect(sum == 2 * (1 + 2 + 3 + 4 + 5 + 6 + 7 + 8), "host stack: 8 MiB of nested frames run on a HostThread");
    expect(!overflow_middle, "host stack: an address in use is not an overflow");
    expect(overflow_below, "host stack: an address below the stack is an overflow");
    expect(!wse::recomp::is_host_stack_overflow(0x1000), "host stack: an address far from any stack is not an overflow");
}

// The automatic touch layout reads `g_gameScreen->m_openWindows` (+0x130, {begin, end, cap}) and
// maps the top window slot (mbGameScreen::createWindows 0x1400ef870) to a layout. A fake
// 328-byte mbGameScreen stands in for the game's.
void test_game_screen_scene() {
    using wse::recomp::shim::TouchScene;
    using wse::recomp::shim::scene_for_open_window;
    using wse::recomp::shim::top_open_window;
    alignas(8) std::array<std::uint8_t, 328> screen{};
    std::array<std::int32_t, 4> stack{4, 6, 7, 0};
    // m_windows (+0x0) holds 38 window pointers; fill it with pointer-like junk, as in the game.
    for (std::size_t i = 0; i < 38; ++i) {
        const std::uint64_t p = 0x7a0000001000ULL + i * 0x400ULL;
        std::memcpy(screen.data() + i * 8U, &p, 8U);
    }
    auto set_stack = [&](std::size_t n) {
        const auto begin = reinterpret_cast<std::uint64_t>(stack.data());
        const std::uint64_t end = begin + n * sizeof(std::int32_t);
        std::memcpy(screen.data() + 0x130U, &begin, 8U);
        std::memcpy(screen.data() + 0x138U, &end, 8U);
        std::memcpy(screen.data() + 0x140U, &end, 8U);
    };
    set_stack(2);
    expect(top_open_window(screen.data()) == 6 && scene_for_open_window(6) == TouchScene::campaign_map,
           "scene: the top of m_openWindows (+0x130) is read; map window 6 is the campaign map");
    set_stack(3);
    expect(scene_for_open_window(top_open_window(screen.data())) == TouchScene::trade &&
               top_open_window(screen.data(), 0x138U) == -1,  // 1.1.5.9's place
           "scene: window 7 (mbInventoryWindow) is the trade layout");
    set_stack(0);
    expect(top_open_window(screen.data()) == -1, "scene: an empty window stack reads as none");
    const std::uint64_t junk = 3;
    std::memcpy(screen.data() + 0x138U, &junk, 8U);
    expect(top_open_window(screen.data()) == -1, "scene: an end below begin reads as none");
    expect(scene_for_open_window(4) == TouchScene::main_menu && scene_for_open_window(8) == TouchScene::party &&
               scene_for_open_window(10) == TouchScene::battle && scene_for_open_window(12) == TouchScene::dialog &&
               scene_for_open_window(0) == TouchScene::screens && scene_for_open_window(18) == TouchScene::screens,
           "scene: window slots 4 menu, 8 party, 10 battle, 12 dialog; yes/no (0) and game menus (18) are screens");
}

// R5a step 1: the fx_2_0 effect parser (wse/recomp/fx_effect.h) on a synthetic effect built here,
// then, when the user's install is present, on its seven effect files.
void test_fx_effects() {
    namespace fx = wse::recomp::fx;
    // Builds the bytes after the 8-byte header; offsets are relative to the start of `d`.
    std::vector<std::uint8_t> d;
    auto put = [&](std::uint32_t v) {
        const std::size_t at = d.size();
        d.resize(at + 4);
        std::memcpy(d.data() + at, &v, 4);
        return static_cast<std::uint32_t>(at);
    };
    auto putf = [&](float f) {
        std::uint32_t v = 0;
        std::memcpy(&v, &f, 4);
        return put(v);
    };
    auto name = [&](const char* s) {
        const std::uint32_t n = static_cast<std::uint32_t>(std::strlen(s) + 1);
        const std::uint32_t at = put(n);
        for (std::uint32_t i = 0; i < n; ++i) d.push_back(static_cast<std::uint8_t>(s[i]));
        while (d.size() % 4 != 0) d.push_back(0);
        return at;
    };
    // Typedefs need their names first; lay names out, then typedef records.
    const std::uint32_t empty = name("");
    const std::uint32_t n_color = name("color");
    const std::uint32_t n_sampler = name("tex_sampler");
    const std::uint32_t n_tex = name("tex");
    const std::uint32_t n_vs = name("vs_array");
    const std::uint32_t n_tech = name("t0");
    const std::uint32_t n_pass = name("p0");
    auto td = [&](std::uint32_t type, std::uint32_t cls, std::uint32_t nm, std::uint32_t elements, std::uint32_t rows,
                  std::uint32_t cols) {
        const std::uint32_t at = put(type);
        put(cls);
        put(nm);
        put(empty);
        put(elements);
        if (cls <= 3) {
            put(rows);
            put(cols);
        }
        return at;
    };
    const std::uint32_t t_color = td(fx::kFloat, 1, n_color, 0, 1, 4);
    const std::uint32_t v_color = putf(1.0F);
    putf(0.5F);
    putf(0.25F);
    putf(2.0F);
    const std::uint32_t t_sampler = td(fx::kSampler, 4, n_sampler, 0, 0, 0);
    const std::uint32_t t_tex = td(fx::kTexture, 4, n_tex, 0, 0, 0);
    const std::uint32_t v_tex = put(2);  // object id of the texture
    const std::uint32_t v_sampler = put(1);  // one sampler state
    put(164);  // Texture
    put(0);
    put(t_tex);
    put(v_tex);
    const std::uint32_t t_vs = td(fx::kVertexShader, 4, n_vs, 2, 0, 0);
    const std::uint32_t v_vs = put(3);
    put(4);
    const std::uint32_t t_vs1 = td(fx::kVertexShader, 4, n_vs, 0, 0, 0);
    const std::uint32_t t_ps1 = td(fx::kPixelShader, 4, n_vs, 0, 0, 0);
    const std::uint32_t v_obj5 = put(5);
    const std::uint32_t v_obj6 = put(6);
    // The table.
    const std::uint32_t table = put(3);  // parameters
    put(1);  // techniques
    put(0);
    put(7);  // object slots
    for (auto [t, v] : {std::pair{t_color, v_color}, std::pair{t_sampler, v_sampler}, std::pair{t_vs, v_vs}}) {
        put(t);
        put(v);
        put(0);  // flags
        put(0);  // annotations
    }
    put(n_tech);
    put(0);  // annotations
    put(1);  // passes
    put(n_pass);
    put(0);
    put(2);  // states
    put(146);  // VertexShader
    put(0);
    put(t_vs1);
    put(v_obj5);
    put(147);  // PixelShader
    put(0);
    put(t_ps1);
    put(v_obj6);
    put(2);  // objects
    put(2);  // resources
    put(5);  // object 5: vs_2_0 bytecode
    put(8);
    put(0xFFFE0200U);
    put(0x0000FFFFU);
    put(6);  // object 6: ps_2_0 bytecode
    put(8);
    put(0xFFFF0200U);
    put(0x0000FFFFU);
    put(0);  // resource: an inline vs_3_0 shader for technique 0, pass 0, state 0
    put(0);
    put(fx::kNoTechnique);
    put(0);
    put(0);
    put(8);
    put(0xFFFE0300U);
    put(0x0000FFFFU);
    put(0);  // resource: technique 0, pass 0, state 1 names the parameter holding its shader
    put(0);
    put(fx::kNoTechnique);
    put(1);
    put(1);
    name("ps_main_compiled");

    std::vector<std::uint8_t> file(8);
    const std::uint32_t tag = fx::kFx20Tag;
    std::memcpy(file.data(), &tag, 4);
    std::memcpy(file.data() + 4, &table, 4);
    file.insert(file.end(), d.begin(), d.end());

    fx::Effect e;
    std::string err;
    const bool ok = fx::parse(file, e, &err);
    expect(ok, "fx: synthetic effect parses");
    if (ok) {
        const fx::Parameter* color = e.parameter("color");
        float c[4] = {};
        if (color != nullptr && color->value.size() == 16) std::memcpy(c, color->value.data(), 16);
        expect(e.parameters.size() == 3 && e.techniques.size() == 1 && e.object_slots == 7 && color != nullptr &&
                   color->type.cls == fx::ParamClass::vector && color->type.columns == 4 && c[0] == 1.0F && c[3] == 2.0F,
               "fx: parameter types and default values");
        const fx::Parameter* sampler = e.parameter("tex_sampler");
        std::uint32_t tex_id = 0;
        if (sampler != nullptr && sampler->sampler_states.size() == 1 && sampler->sampler_states[0].value.size() == 4) {
            std::memcpy(&tex_id, sampler->sampler_states[0].value.data(), 4);
        }
        expect(sampler != nullptr && sampler->type.is_sampler() && sampler->sampler_states.size() == 1 &&
                   sampler->sampler_states[0].operation == 164 && tex_id == 2,
               "fx: sampler states and the texture they bind");
        const fx::Parameter* vs = e.parameter("vs_array");
        expect(vs != nullptr && vs->type.elements == 2 && vs->value.size() == 8, "fx: object array holds one id per element");
        const fx::Technique* t = e.technique("t0");
        expect(t != nullptr && t->passes.size() == 1 && t->passes[0].name == "p0" && t->passes[0].states.size() == 2 &&
                   t->passes[0].states[0].operation == 146 && t->passes[0].states[1].operation == 147,
               "fx: technique, pass and shader states");
        expect(e.objects.size() == 2 && e.resources.size() == 2 && e.resources[0].usage == 0 &&
                   e.resources[1].name == "ps_main_compiled" && fx::shader_count(e) == 3,
               "fx: objects, inline shaders and named resources");
    }
    // Every truncation fails cleanly (never reads past the end), as do a wrong tag and a huge count.
    bool truncations_fail = true;
    for (std::size_t n = 0; n < file.size(); n += 4) {
        fx::Effect cut;
        if (fx::parse(std::span<const std::uint8_t>(file.data(), n), cut)) truncations_fail = false;
    }
    std::vector<std::uint8_t> bad_tag = file;
    bad_tag[0] ^= 1;
    std::vector<std::uint8_t> huge = file;
    const std::uint32_t big = 0x7FFFFFFFU;
    std::memcpy(huge.data() + 8 + table, &big, 4);
    fx::Effect scratch;
    expect(truncations_fail && !fx::parse(bad_tag, scratch) && !fx::parse(huge, scratch),
           "fx: truncated, mistagged and oversized effects are refused");

    // Post effects compiled on the PC (post_effect.h, tools/compile_post_effects.ps1): the key is
    // the PC tool's (FNV-1a over the source, its includes once each, then the settings sorted,
    // the scene's values left out), and the scene's values go into the wse_postfx_* parameters.
    {
        namespace pe = wse::recomp::post_effect;
        const std::string src = "#include \"inc.h\"\nfloat4 a;\n";
        const std::string inc = "float4 b;\n#include \"src.fx\"\n";
        auto read = [&](const std::string& path, std::vector<std::uint8_t>& out) {
            const std::string& t = path == "dir\\src.fx" ? src : path == "dir\\inc.h" ? inc : std::string();
            if (t.empty()) return false;
            out.assign(t.begin(), t.end());
            return true;
        };
        const pe::Defines defines = {{"postfxParams1", "(float4( 1.00000f, 2.50000f, -3.00000f, 4.00000f))"},
                                     {"PS_3", "1"},
                                     {"postfxTonemapOp", "((int)2)"},
                                     {"FXAA", "2"}};
        // The same input through the PC tool's hash gives 4029b7f74c5d9558.
        expect(pe::key(read, "dir\\src.fx", defines) == "4029b7f74c5d9558" && pe::key(read, "dir\\none.fx", defines).empty(),
               "post effect: the phone's key for a source and its settings is the PC tool's");
        fx::Effect e;
        const bool parsed = fx::parse(file, e);
        long color = -1;
        for (std::size_t i = 0; i < e.parameters.size(); ++i) {
            if (e.parameters[i].type.name == "color") color = static_cast<long>(i);
        }
        float got[4] = {};
        float op[4] = {};
        if (parsed && color >= 0) {
            e.parameters[static_cast<std::size_t>(color)].type.name = "wse_postfx_p1";
            fx::Parameter opp = e.parameters[static_cast<std::size_t>(color)];
            opp.type.name = "wse_postfx_op";
            e.parameters.push_back(opp);
            pe::apply_scene_values(e, defines);
            std::memcpy(got, e.parameters[static_cast<std::size_t>(color)].value.data(), 16);
            std::memcpy(op, e.parameters.back().value.data(), 16);
        }
        expect(parsed && color >= 0 && got[0] == 1.0F && got[1] == 2.5F && got[2] == -3.0F && got[3] == 4.0F && op[0] == 2.0F,
               "post effect: the scene's values the game passed as defines become the parameters' values");

        // In the D3D9 shim: HLSL source loads the compiled file of its key; without one it fails,
        // as D3DX does when it cannot compile, so the game turns its post effects off.
        using d3d_test::com;
        using u32_test::call;
        namespace sh = wse::recomp::shim;
        Runtime rt;
        sh::D3d9 d3d(rt);
        d3d.read_file = read;
        std::string asked;
        bool have_compiled = true;
        d3d.read_compiled_effect = [&](const std::string& name, std::vector<std::uint8_t>& out) {
            asked = name;
            if (!have_compiled) return false;
            out = file;
            return true;
        };
        (void)d3d.install();
        GuestStack stack(256 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        const char* names[] = {"postfxParams1", "PS_3", "postfxTonemapOp", "FXAA"};
        const char* values[] = {"(float4( 1.00000f, 2.50000f, -3.00000f, 4.00000f))", "1", "((int)2)", "2"};
        std::uint64_t macros[10] = {};
        for (int i = 0; i < 4; ++i) {
            macros[2 * i] = va(names[i]);
            macros[2 * i + 1] = va(values[i]);
        }
        std::uint64_t effect = 0;
        const bool loaded = call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                 {0, va("dir\\src.fx"), va(macros), 0, 0, 0, va(&effect), 0}) == 0 &&
                            effect != 0 && asked == "4029b7f74c5d9558.fxo" &&
                            com(s, effect, wse::recomp::com::kID3DXEffect, "GetParameterByName", {0, va("color")}) != 0;
        have_compiled = false;
        std::uint64_t none = 1;
        const bool refused = static_cast<std::uint32_t>(call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                                             {0, va("dir\\src.fx"), va(macros), 0, 0, 0, va(&none), 0})) ==
                                 sh::kD3dxErrInvalidData &&
                             none == 0;
        d3d.read_compiled_effect = [](const std::string&, std::vector<std::uint8_t>& out) {
            out = {0, 0, 0, 0};  // corrupt .fxo (missing fx_2_0 tag)
            return true;
        };
        std::uint64_t bad = 1;
        const bool refused_bad = static_cast<std::uint32_t>(call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                                                 {0, va("dir\\src.fx"), va(macros), 0, 0, 0, va(&bad), 0})) ==
                                     sh::kD3dxErrInvalidData &&
                                 bad == 0;
        expect(loaded && refused && refused_bad,
               "post effect: HLSL source loads the PC-compiled file of its key, and fails cleanly without a valid one");
        // Issue 26: a compiled effect that is missing or empty still "loads" (the picture is black),
        // so whoever runs the game is told its name; source files and good ones are not reported.
        std::vector<std::string> reported;
        d3d.on_effect_unreadable = [&](const std::string& path) { reported.push_back(path); };
        d3d.read_file = [&](const std::string& path, std::vector<std::uint8_t>& out) {
            out.clear();
            if (path == "good.fxo") out = file;
            if (path == "cut.fxo") out.assign(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(file.size() / 2U));
            return path != "gone.fxo" && path != "gone.fx";
        };
        std::vector<std::uint32_t> results;
        for (const char* name : {"good.fxo", "gone.fxo", "Modules\\Native\\EMPTY.FXO", "gone.fx"}) {
            std::uint64_t made = 0;
            results.push_back(static_cast<std::uint32_t>(call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                                              {0, va(name), 0, 0, 0, 0, va(&made), 0})));
        }
        expect(results == std::vector<std::uint32_t>(4U, 0U) &&
                   reported == std::vector<std::string>{"gone.fxo", "Modules\\Native\\EMPTY.FXO"},
               "effects: a missing or empty compiled effect is reported by name");
        std::uint64_t cut_made = 0;
        reported.clear();
        expect(static_cast<std::uint32_t>(call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                               {0, va("cut.fxo"), 0, 0, 0, 0, va(&cut_made), 0})) != 0U &&
                   cut_made == 0U && reported == std::vector<std::string>{"cut.fxo"},
               "effects: a half copied one is reported too");
    }

    // The ID3DXEffect of the D3D9 shim answers from a parsed effect.
    {
        using d3d_test::com;
        using u32_test::call;
        namespace sh = wse::recomp::shim;
        namespace ci = wse::recomp::com;
        Runtime rt;
        sh::D3d9 d3d(rt);
        d3d.read_file = [&](const std::string& path, std::vector<std::uint8_t>& out) {
            if (path != "synthetic.fxo") return false;
            out = file;
            return true;
        };
        (void)d3d.install();
        GuestStack stack(256 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        std::uint64_t effect = 0;
        const bool created = call(rt, s, "d3dx9_43.dll", "D3DXCreateEffectFromFileA",
                                  {0, va("synthetic.fxo"), 0, 0, 0, 0, va(&effect), 0}) == 0 && effect != 0;
        const std::uint64_t h_color = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("color")});
        const std::uint64_t h_missing = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("missing")});
        const std::uint64_t h_tech = com(s, effect, ci::kID3DXEffect, "GetTechniqueByName", {va("t0")});
        std::uint64_t first = 0, after = 1;
        std::uint32_t passes = 0;
        const bool walk = com(s, effect, ci::kID3DXEffect, "FindNextValidTechnique", {0, va(&first)}) == 0 && first == h_tech &&
                          com(s, effect, ci::kID3DXEffect, "FindNextValidTechnique", {h_tech, va(&after)}) == 0 && after == 0 &&
                          com(s, effect, ci::kID3DXEffect, "SetTechnique", {va("t0")}) == 0 &&
                          com(s, effect, ci::kID3DXEffect, "Begin", {va(&passes), 0}) == 0 && passes == 1 &&
                          com(s, effect, ci::kID3DXEffect, "GetPass", {h_tech, 0}) != 0 &&
                          com(s, effect, ci::kID3DXEffect, "GetPass", {h_tech, 1}) == 0;
        expect(created && h_color != 0 && h_missing == 0 && h_tech != 0 && walk,
               "fx shim: real handles, NULL for unknown names, techniques and passes from the file");
        alignas(8) std::uint8_t desc[56] = {};
        std::uint64_t name_ptr = 0;
        std::uint32_t dw[9] = {};
        const bool desc_ok = com(s, effect, ci::kID3DXEffect, "GetParameterDesc", {h_color, va(desc)}) == 0;
        std::memcpy(&name_ptr, desc, 8);
        std::memcpy(dw, desc + 16, sizeof(dw));
        expect(desc_ok && name_ptr != 0 && std::string(reinterpret_cast<const char*>(static_cast<std::uintptr_t>(name_ptr))) == "color" &&
                   dw[0] == 1 && dw[1] == fx::kFloat && dw[2] == 1 && dw[3] == 4 && dw[4] == 0 && dw[8] == 16,
               "fx shim: GetParameterDesc gives the parameter's name, class, type, size and length");
        // Array elements by name ("vs[1]", as WSE2 asks for "matWorldArray[%d]") and by
        // GetParameterElement: one handle per element, and a set writes that element only.
        {
            const std::uint64_t h_vs = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("vs_array")});
            const std::uint64_t h_vs1 = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("vs_array[1]")});
            const std::uint64_t h_vs1b = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("vs_array[1]")});
            const std::uint64_t h_vs1c = com(s, effect, ci::kID3DXEffect, "GetParameterElement", {h_vs, 1});
            const std::uint64_t h_vs2 = com(s, effect, ci::kID3DXEffect, "GetParameterByName", {0, va("vs_array[2]")});
            const std::uint32_t id = 0x77;
            const bool set1 = com(s, effect, ci::kID3DXEffect, "SetValue", {h_vs1, va(&id), 4}) == 0;
            const std::vector<std::uint8_t> v = d3d.effect_value(effect, "vs_array");
            std::uint32_t e0 = 0, e1 = 0;
            if (v.size() == 8) {
                std::memcpy(&e0, v.data(), 4);
                std::memcpy(&e1, v.data() + 4, 4);
            }
            expect(h_vs != 0 && h_vs1 != 0 && h_vs1 != h_vs && h_vs1b == h_vs1 && h_vs1c == h_vs1 && h_vs2 == 0 && set1 &&
                       e1 == 0x77 && e0 != 0x77,
                   "fx shim: \"name[i]\" and GetParameterElement give an element's handle; a set writes that element");
        }
        const float vec[4] = {3.0F, 4.0F, 5.0F, 6.0F};
        const float half = 0.5F;
        const bool set_vec = com(s, effect, ci::kID3DXEffect, "SetVector", {h_color, va(vec)}) == 0;
        const std::vector<std::uint8_t> after_vec = d3d.effect_value(effect, "color");
        std::memcpy(s.xmm[2], &half, 4);  // SetFloat's float argument
        const bool set_float = com(s, effect, ci::kID3DXEffect, "SetFloat", {va("color"), 0}) == 0;
        const std::vector<std::uint8_t> after_float = d3d.effect_value(effect, "color");
        float got_vec[4] = {}, got_float[4] = {};
        if (after_vec.size() == 16) std::memcpy(got_vec, after_vec.data(), 16);
        if (after_float.size() == 16) std::memcpy(got_float, after_float.data(), 16);
        expect(set_vec && set_float && got_vec[0] == 3.0F && got_vec[3] == 6.0F && got_float[0] == 0.5F && got_float[1] == 4.0F &&
                   static_cast<std::uint32_t>(com(s, effect, ci::kID3DXEffect, "SetVector", {h_missing, va(vec)})) == sh::kD3dErrInvalidCall,
               "fx shim: setters store values (a name pointer works as a handle); an unknown handle is refused");

        // D3DX9 scalar/array type coercion: SetInt / SetBool / SetIntArray on a float parameter
        // must convert int/bool -> float rather than storing raw integer bits (1 -> 1.4e-45f).
        {
            const bool set_i = com(s, effect, ci::kID3DXEffect, "SetInt", {h_color, 2}) == 0;
            const std::vector<std::uint8_t> after_i = d3d.effect_value(effect, "color");
            float gi[4] = {};
            if (after_i.size() == 16) std::memcpy(gi, after_i.data(), 16);
            const bool set_b = com(s, effect, ci::kID3DXEffect, "SetBool", {h_color, 1}) == 0;
            const std::vector<std::uint8_t> after_b = d3d.effect_value(effect, "color");
            float gb[4] = {};
            if (after_b.size() == 16) std::memcpy(gb, after_b.data(), 16);
            const std::int32_t iarr[4] = {1, -2, 3, 0};
            const bool set_ia = com(s, effect, ci::kID3DXEffect, "SetIntArray", {h_color, va(iarr), 4}) == 0;
            const std::vector<std::uint8_t> after_ia = d3d.effect_value(effect, "color");
            float gia[4] = {};
            if (after_ia.size() == 16) std::memcpy(gia, after_ia.data(), 16);
            expect(set_i && gi[0] == 2.0F && set_b && gb[0] == 1.0F && set_ia &&
                       gia[0] == 1.0F && gia[1] == -2.0F && gia[2] == 3.0F && gia[3] == 0.0F,
                   "fx shim: SetInt/SetBool/SetIntArray coerce to the parameter's declared float type");
        }
    }

    // The user's install (local only): each effect parses to its last byte, with the shader count an
    // independent bytecode scan measured (2026-11-22).
    const char* env_root = std::getenv("WSE_WARBAND_ROOT");
    const std::string root = env_root != nullptr ? env_root : "C:/GOG Games/Mount and Blade - Warband";
    const std::pair<const char*, std::size_t> retail[] = {{"earlyz.fxo", 5},       {"earlyz_wse2.fxo", 20}, {"mb_2a.fxo", 356},
                                                          {"mb_2b.fxo", 356},       {"mb_wse2_2a.fxo", 377}, {"mb_wse2_2b.fxo", 377},
                                                          {"mb_wse2_3_0.fxo", 399}};
    std::ifstream probe(root + "/mb_wse2_3_0.fxo", std::ios::binary);
    if (probe) {
        bool all = true;
        for (const auto& [file_name, shaders] : retail) {
            std::ifstream in(root + "/" + file_name, std::ios::binary);
            std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            fx::Effect effect;
            if (!fx::parse(bytes, effect) || fx::shader_count(effect) != shaders) all = false;
        }
        expect(all, "fx: the install's seven effects parse with the measured shader counts");
    }
}

// R5a step 4: CTAB + PRES preshader parsing/evaluation, fx pass/sampler resolution,
// D3d9EffectInstance + D3d9CaptureReplayer, and live shim::D3d9 -> D3d9Backend forwarding.
void test_d3d9_backend_and_preshader() {
    namespace fx = wse::recomp::fx;
    namespace sh = wse::recomp::d3d9sh;
    namespace cap = wse::recomp::d3dcap;
    namespace comi = wse::recomp::com;
    using wse::recomp::D3d9Backend;
    using wse::recomp::D3d9CaptureReplayer;
    using wse::recomp::D3d9DrawState;
    using wse::recomp::D3d9DriverReport;
    using wse::recomp::D3d9EffectInstance;
    using wse::recomp::D3d9Rect;
    using wse::recomp::D3d9VertexElement;

    // 1. Build a synthetic vs_2_0 bytecode containing both CTAB and PRES (FXLC) comment chunks.
    auto put32 = [](std::vector<std::uint8_t>& b, std::uint32_t v) {
        const std::size_t at = b.size();
        b.resize(at + 4);
        std::memcpy(b.data() + at, &v, 4);
    };
    auto put16 = [](std::vector<std::uint8_t>& b, std::uint16_t v) {
        const std::size_t at = b.size();
        b.resize(at + 2);
        std::memcpy(b.data() + at, &v, 2);
    };
    auto make_comment = [&](std::uint32_t fourcc, const std::vector<std::uint8_t>& payload) {
        std::vector<std::uint8_t> pad = payload;
        while (pad.size() % 4 != 0) pad.push_back(0);
        const std::uint32_t dwords = static_cast<std::uint32_t>(1 + pad.size() / 4);
        std::vector<std::uint8_t> out;
        put32(out, 0x0000FFFEU | (dwords << 16));
        put32(out, fourcc);
        out.insert(out.end(), pad.begin(), pad.end());
        return out;
    };
    // Helper to build a CTAB payload with (name, reg_set, reg_index, reg_count, cls, type, rows, cols).
    struct CtabSpec {
        const char* name;
        std::uint16_t reg_set, reg_index, reg_count, cls, type, rows, cols;
    };
    auto build_ctab = [&](const std::vector<CtabSpec>& specs) {
        std::vector<std::uint8_t> p(28, 0);
        const std::uint32_t sz = 28, cnt = static_cast<std::uint32_t>(specs.size()), info_off = 28;
        std::memcpy(p.data() + 0, &sz, 4);
        std::memcpy(p.data() + 12, &cnt, 4);
        std::memcpy(p.data() + 16, &info_off, 4);
        p.resize(28 + cnt * 20, 0);
        for (std::size_t i = 0; i < specs.size(); ++i) {
            const std::uint32_t name_off = static_cast<std::uint32_t>(p.size());
            const char* nm = specs[i].name;
            p.insert(p.end(), nm, nm + std::strlen(nm) + 1);
            while (p.size() % 4 != 0) p.push_back(0);
            const std::uint32_t type_off = static_cast<std::uint32_t>(p.size());
            put16(p, specs[i].cls);
            put16(p, specs[i].type);
            put16(p, specs[i].rows);
            put16(p, specs[i].cols);
            put16(p, 1);  // elements
            put16(p, 0);  // struct members
            put32(p, 0);  // member info offset
            const std::size_t e = 28 + i * 20;
            std::memcpy(p.data() + e + 0, &name_off, 4);
            std::memcpy(p.data() + e + 4, &specs[i].reg_set, 2);
            std::memcpy(p.data() + e + 6, &specs[i].reg_index, 2);
            std::memcpy(p.data() + e + 8, &specs[i].reg_count, 2);
            std::memcpy(p.data() + e + 12, &type_off, 4);
        }
        return p;
    };

    // Main CTAB: matWVP at c0..c3 (col-major matrix, cls=3), vScale at c4 (vector, cls=1), sDiff at s0 (reg_set=3).
    const std::vector<std::uint8_t> main_ctab = build_ctab({
        {"matWVP", 2, 0, 4, 3, 3, 4, 4},
        {"vScale", 2, 4, 1, 1, 3, 1, 4},
        {"sDiff", 3, 0, 1, 4, 10, 1, 1},
    });
    // Preshader: input vScale at c0 (scalar slots 0..3), CLIT = {2.0, -1.0, 0.0, 3.0}.
    // CLIT holds a 32-bit count followed by doubles, as in the retail .fxo files.
    // FXLC insn 1: scalar-broadcast mul (0x80000A05, ncomp=1) r0.x = c0.x * clit[0]
    // FXLC insn 2: add (0x00000204, ncomp=1) oc[40] (c10.x) = r0.x + clit[3]
    // FXLC insn 3: lt (0x00000A02, ncomp=1) ob[0] (b0.x) = (clit[1] < c0.x)
    std::vector<std::uint8_t> clit;
    put32(clit, 4);
    for (const double d : {2.0, -1.0, 0.0, 3.0}) {
        std::uint8_t raw[8];
        std::memcpy(raw, &d, 8);
        clit.insert(clit.end(), raw, raw + 8);
    }
    std::vector<std::uint8_t> fxlc;
    put32(fxlc, 3);  // 3 instructions
    // insn 1: mul_s r[0] = c[0] * clit[0]
    put32(fxlc, 0x80000000U | (0x205U << 20) | 1U);
    put32(fxlc, 2);  // 2 srcs
    put32(fxlc, 0); put32(fxlc, 2); put32(fxlc, 0);  // INPUT[0]
    put32(fxlc, 0); put32(fxlc, 1); put32(fxlc, 0);  // CLIT[0]
    put32(fxlc, 0); put32(fxlc, 7); put32(fxlc, 0);  // dst TEMP[0]
    // insn 2: add oc[40] = r[0] + clit[3]
    put32(fxlc, (0x204U << 20) | 1U);
    put32(fxlc, 2);
    put32(fxlc, 0); put32(fxlc, 7); put32(fxlc, 0);  // TEMP[0]
    put32(fxlc, 0); put32(fxlc, 1); put32(fxlc, 3);  // CLIT[3]
    put32(fxlc, 0); put32(fxlc, 4); put32(fxlc, 40); // dst OUT_F[40] -> c10.x
    // insn 3: lt ob[0] = clit[1] < c[0]
    put32(fxlc, (0x202U << 20) | 1U);
    put32(fxlc, 2);
    put32(fxlc, 0); put32(fxlc, 1); put32(fxlc, 1);  // CLIT[1] = -1.0
    put32(fxlc, 0); put32(fxlc, 2); put32(fxlc, 0);  // INPUT[0]
    put32(fxlc, 0); put32(fxlc, 5); put32(fxlc, 0);  // dst OUT_B[0] -> b0.x
    put32(fxlc, 0xF0F0F0F0U);  // end marker

    std::vector<std::uint8_t> pres_body;
    put32(pres_body, 0x46580200U);  // preshader header
    const auto p_ctab = make_comment(0x42415443U, build_ctab({{"vScale", 2, 0, 1, 1, 3, 1, 4}}));
    const auto p_clit = make_comment(0x54494C43U, clit);
    const auto p_fxlc = make_comment(0x434C5846U, fxlc);
    pres_body.insert(pres_body.end(), p_ctab.begin(), p_ctab.end());
    pres_body.insert(pres_body.end(), p_clit.begin(), p_clit.end());
    pres_body.insert(pres_body.end(), p_fxlc.begin(), p_fxlc.end());
    put32(pres_body, 0x0000FFFFU);

    // Full vs_2_0 bytecode with CTAB + PRES + minimal valid body.
    std::vector<std::uint8_t> vs_bc;
    put32(vs_bc, 0xFFFE0200U);
    const auto c_ctab = make_comment(0x42415443U, main_ctab);
    const auto c_pres = make_comment(0x53455250U, pres_body);
    vs_bc.insert(vs_bc.end(), c_ctab.begin(), c_ctab.end());
    vs_bc.insert(vs_bc.end(), c_pres.begin(), c_pres.end());
    put32(vs_bc, 0x0200001FU); put32(vs_bc, 0x80000000U); put32(vs_bc, 0x900F0000U);  // dcl_position v0
    put32(vs_bc, 0x02000001U); put32(vs_bc, 0xC00F0000U); put32(vs_bc, 0x90E40000U);  // mov oPos, v0
    put32(vs_bc, 0x0000FFFFU);

    // The position stream of a 92-byte skinned vertex: POSITION (0..11) and BLENDWEIGHT +
    // BLENDINDICES (60..91) pack into 44 bytes; NORMAL, COLOR, TEXCOORD, TANGENT, BINORMAL stay out.
    {
        using wse::recomp::D3d9VertexElement;
        const std::vector<D3d9VertexElement> skin{
            {0, 0, 2, 0, 0, 0},  {0, 12, 2, 0, 3, 0}, {0, 24, 4, 0, 10, 0}, {0, 28, 1, 0, 5, 0},
            {0, 36, 2, 0, 6, 0}, {0, 48, 2, 0, 7, 0}, {0, 60, 3, 0, 1, 0},  {0, 76, 3, 0, 2, 0},
        };
        wse::recomp::PositionStreamLayout lay;
        const bool ok = wse::recomp::position_stream_layout(skin, 92U, lay);
        expect(ok && lay.stride == 44U && lay.runs == 2U && lay.packed_offset(0U) == 0U &&
                   lay.packed_offset(60U) == 12U && lay.packed_offset(76U) == 28U,
               "position stream: a 92-byte skinned vertex packs POSITION and the skinning inputs into 44 bytes");
        const std::vector<D3d9VertexElement> rigid{{0, 0, 2, 0, 0, 0}, {0, 12, 2, 0, 3, 0}, {0, 24, 1, 0, 5, 0}};
        expect(!wse::recomp::position_stream_layout(rigid, 32U, lay),
               "position stream: a layout without skinning inputs keeps one stream");
        const std::vector<D3d9VertexElement> past_end{{0, 0, 2, 0, 0, 0}, {0, 12, 3, 0, 1, 0}, {0, 28, 2, 0, 3, 0}};
        expect(!wse::recomp::position_stream_layout(past_end, 32U, lay),
               "position stream: an element past the stride keeps one stream");

        // A write into the buffer, applied to the packed copy, gives what packing the whole new
        // buffer gives: whole vertices, and partial ones at both ends of the write.
        const bool lay_ok = wse::recomp::position_stream_layout(skin, 92U, lay);
        constexpr std::size_t kVerts = 5U;
        std::vector<std::uint8_t> src(kVerts * 92U);
        for (std::size_t i = 0; i < src.size(); ++i) src[i] = static_cast<std::uint8_t>(i % 251U);
        auto pack_all = [&](const std::vector<std::uint8_t>& from) {
            std::vector<std::uint8_t> out(kVerts * lay.stride, 0U);
            for (std::size_t v = 0; v < kVerts; ++v) {
                for (std::uint32_t r = 0; r < lay.runs; ++r) {
                    std::memcpy(out.data() + v * lay.stride + lay.run[r].dst, from.data() + v * 92U + lay.run[r].src,
                                lay.run[r].len);
                }
            }
            return out;
        };
        bool writes_ok = lay_ok;
        const std::array<std::pair<std::size_t, std::size_t>, 4> writes{{{0U, kVerts * 92U}, {100U, 92U}, {5U, 3U}, {180U, 200U}}};
        for (const auto& [off, n] : writes) {
            std::vector<std::uint8_t> pos = pack_all(src);
            std::vector<std::uint8_t> next = src;
            for (std::size_t i = 0; i < n; ++i) next[off + i] = static_cast<std::uint8_t>(next[off + i] ^ 0x5AU);
            std::vector<std::uint8_t> packed;
            std::vector<wse::recomp::PositionStreamCopy> copies;
            wse::recomp::position_stream_write(lay, kVerts, off, std::span<const std::uint8_t>(next.data() + off, n),
                                               packed, copies);
            for (const auto& c : copies) std::memcpy(pos.data() + c.dst, packed.data() + c.src, c.size);
            writes_ok = writes_ok && !copies.empty() && pos == pack_all(next);
        }
        expect(writes_ok, "position stream: a write keeps the packed copy equal to packing the new bytes");
    }

    // A relative constant access uploads only the registers the CTAB lists (bones c0..c95, a
    // matrix at c100..c103), not all 256: mova a0.x, v0.x; mov oPos, c0[a0.x].
    {
        std::vector<std::uint8_t> rel_bc;
        put32(rel_bc, 0xFFFE0200U);
        const auto rel_ctab = make_comment(0x42415443U, build_ctab({
                                                            {"bones", 2, 0, 96, 1, 3, 1, 4},
                                                            {"world", 2, 100, 4, 2, 3, 4, 4},
                                                        }));
        rel_bc.insert(rel_bc.end(), rel_ctab.begin(), rel_ctab.end());
        put32(rel_bc, 0x0200001FU); put32(rel_bc, 0x80000000U); put32(rel_bc, 0x900F0000U);  // dcl_position v0
        put32(rel_bc, 0x0200002EU); put32(rel_bc, 0xB0010000U); put32(rel_bc, 0x90000000U);  // mova a0.x, v0.x
        put32(rel_bc, 0x03000001U); put32(rel_bc, 0xC00F0000U); put32(rel_bc, 0xA0E42000U);  // mov oPos, c0[a0.x]
        put32(rel_bc, 0xB0000000U);
        put32(rel_bc, 0x0000FFFFU);
        sh::Shader rel;
        const bool rel_ok = sh::translate(std::span<const std::uint8_t>(rel_bc), rel);
        expect(rel_ok && rel.glsl.find(", 0, 103)]") != std::string::npos && rel.glsl.find(", 0, 255)]") == std::string::npos,
               "d3d9 shader: a relative constant index stays inside the registers the CTAB bounds");
        expect(rel_ok && rel.rel_lo == 0U && rel.rel_hi == 96U,
               "d3d9 shader: a relative access names its CTAB array (the bones, c0..c95)");
        expect(rel_ok && rel.uses_rel_c && rel.max_c_reg == 104U,
               "d3d9 shader: a relative constant access is bounded by the CTAB's float registers (104, not 256)");

        // Direct constant read AFTER a relative constant read must NOT poison max_c_reg_named to 256:
        // mova a0.x, v0.x; mov r0, c0[a0.x]; add oPos, r0, c100.
        std::vector<std::uint8_t> rel_post_bc;
        put32(rel_post_bc, 0xFFFE0200U);
        rel_post_bc.insert(rel_post_bc.end(), rel_ctab.begin(), rel_ctab.end());
        put32(rel_post_bc, 0x0200001FU); put32(rel_post_bc, 0x80000000U); put32(rel_post_bc, 0x900F0000U);  // dcl_position v0
        put32(rel_post_bc, 0x0200002EU); put32(rel_post_bc, 0xB0010000U); put32(rel_post_bc, 0x90000000U);  // mova a0.x, v0.x
        put32(rel_post_bc, 0x03000001U); put32(rel_post_bc, 0x800F0000U); put32(rel_post_bc, 0xA0E42000U);  // mov r0, c0[a0.x]
        put32(rel_post_bc, 0xB0000000U);
        put32(rel_post_bc, 0x03000002U); put32(rel_post_bc, 0xC00F0000U); put32(rel_post_bc, 0x80E40000U);  // add oPos, r0, c100
        put32(rel_post_bc, 0xA0E40064U);
        put32(rel_post_bc, 0x0000FFFFU);
        sh::Shader rel_post;
        const bool rel_post_ok = sh::translate(std::span<const std::uint8_t>(rel_post_bc), rel_post);
        expect(rel_post_ok && rel_post.uses_rel_c && rel_post.max_c_reg == 104U &&
                   rel_post.glsl.find(", 0, 103)]") != std::string::npos &&
                   rel_post.glsl.find(", 0, 255)]") == std::string::npos,
               "d3d9 shader: direct constant read after relative read keeps CTAB bound (104, not 256)");
    }

    sh::Ctab parsed_ctab;
    sh::Preshader parsed_pres;
    const bool ctab_ok = sh::parse_ctab(vs_bc, parsed_ctab);
    const bool pres_ok = sh::parse_preshader(vs_bc, parsed_pres);
    std::array<float, 1024> in_c{}, out_c{};
    std::array<std::int32_t, 64> out_i{}, out_b{};
    in_c[0] = 5.0F;
    if (pres_ok) sh::eval_preshader(parsed_pres, in_c, out_c, out_i, out_b);
    expect(ctab_ok && parsed_ctab.entries.size() == 3 && parsed_ctab.entries[0].name == "matWVP" &&
               parsed_ctab.entries[0].cls == 3 && parsed_ctab.entries[2].reg_set == 3,
           "d3d9 ctab: parses matrix, vector, and sampler entries");
    expect(pres_ok && parsed_pres.insns.size() == 3 && std::fabs(out_c[40] - 13.0F) < 1e-5F && out_b[0] == 1,
           "d3d9 preshader: parses and evaluates FXLC (5.0 * 2.0 + 3.0 == 13.0, -1.0 < 5.0 -> b0=1)");
    {
        // An int loop count in i0 packs as {count, 0, 1, 0}, as native D3DX9 does, so `loop aL, i0` steps by 1.
        sh::CtabEntry ie;
        ie.reg_set = 1;
        ie.reg_index = 0;
        ie.reg_count = 1;
        ie.cls = 0;
        ie.type = 2;
        ie.rows = 1;
        ie.cols = 1;
        const std::int32_t count = 3;
        std::vector<std::uint8_t> val(4);
        std::memcpy(val.data(), &count, 4);
        D3d9StageConstants sc{};
        d3d9_fx_detail::pack_ctab_entry(ie, val, 1, 1, 2, sc);
        expect(sc.i[0] == 3 && sc.i[1] == 0 && sc.i[2] == 1 && sc.i[3] == 0,
               "d3d9 effect: an int loop count packs as {count, 0, 1, 0}");
    }

    // 2. Recording mock D3d9Backend to test D3d9CaptureReplayer + live shim::D3d9 forwarding.
    struct MockBackend : D3d9Backend {
        D3d9DriverReport rep{};
        bool inited = false;
        std::uint32_t init_w = 0, init_h = 0;
        std::map<std::uint64_t, std::vector<std::uint8_t>> bufs;
        std::size_t shaders = 0, decls = 0, clears = 0, draws = 0, presents = 0;
        D3d9DrawState last_draw{};
        bool init(std::uint32_t w, std::uint32_t h, std::uint32_t, std::uint32_t, std::string*) override {
            inited = true; init_w = w; init_h = h; rep.ok = true; return true;
        }
        bool reset(std::uint32_t w, std::uint32_t h, std::uint32_t, std::uint32_t, std::string*) override {
            init_w = w; init_h = h; return true;
        }
        const D3d9DriverReport& report() const noexcept override { return rep; }
        void create_buffer(std::uint64_t id, bool, std::uint32_t sz, bool, std::uint32_t) override { bufs[id].assign(sz, 0); }
        void update_buffer(std::uint64_t id, std::uint32_t off, std::span<const std::uint8_t> b, std::uint32_t) override {
            auto& dst = bufs[id];
            if (dst.size() < off + b.size()) dst.resize(off + b.size(), 0);
            if (!b.empty()) std::memcpy(dst.data() + off, b.data(), b.size());
        }
        void destroy_buffer(std::uint64_t id) override { bufs.erase(id); }
        void create_texture(std::uint64_t, int, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override {}
        void upload_texture_level(std::uint64_t, std::uint32_t, std::uint32_t, std::span<const std::uint8_t>, std::uint32_t) override {}
        std::vector<std::uint8_t> last_dds;
        std::vector<std::uint64_t> gen_mips;
        void upload_texture_dds(std::uint64_t, std::span<const std::uint8_t> b) override { last_dds.assign(b.begin(), b.end()); }
        void generate_mipmaps(std::uint64_t id) override { gen_mips.push_back(id); }
        bool read_surface(std::uint64_t, std::vector<std::uint8_t>& px, std::uint32_t& w, std::uint32_t& h) override {
            px.clear();
            for (std::uint8_t i = 0; i < 16; ++i) px.push_back(static_cast<std::uint8_t>(0x10U + i));
            w = 2;
            h = 2;
            return true;
        }
        std::vector<std::uint64_t> destroyed_textures;
        void destroy_texture(std::uint64_t id) override { destroyed_textures.push_back(id); }
        std::map<std::uint64_t, std::uint32_t> surface_samples;
        void create_surface(std::uint64_t id, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, std::uint32_t, std::uint32_t,
                            std::uint32_t samples) override {
            surface_samples[id] = samples;
        }
        bool supports_multisample(std::uint32_t fmt, std::uint32_t samples) override { return fmt == 21U && samples == 4U; }
        struct Stretch { std::uint64_t src = 0, dst = 0; bool src_rect = false, dst_rect = false; D3d9Rect dr{}; };
        std::vector<Stretch> stretches;
        void stretch_rect(std::uint64_t src, const D3d9Rect* sr, std::uint64_t dst, const D3d9Rect* dr) override {
            stretches.push_back({src, dst, sr != nullptr, dr != nullptr, dr != nullptr ? *dr : D3d9Rect{}});
        }
        void destroy_surface(std::uint64_t) override {}
        void create_vertex_decl(std::uint64_t, std::span<const D3d9VertexElement>) override { ++decls; }
        void destroy_vertex_decl(std::uint64_t) override {}
        void create_shader(std::uint64_t, bool, std::span<const std::uint8_t>) override { ++shaders; }
        void destroy_shader(std::uint64_t) override {}
        void clear(const D3d9DrawState&, std::uint32_t, std::uint32_t, float, std::uint32_t, std::span<const D3d9Rect>) override { ++clears; }
        void draw_indexed(const D3d9DrawState& st, std::uint32_t, std::int32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override {
            ++draws; last_draw = st;
        }
        void draw_primitive(const D3d9DrawState& st, std::uint32_t, std::uint32_t, std::uint32_t) override {
            ++draws; last_draw = st;
        }
        bool present(std::vector<std::uint8_t>* out, std::uint32_t* w, std::uint32_t* h) override {
            ++presents;
            if (w != nullptr) *w = init_w;
            if (h != nullptr) *h = init_h;
            if (out != nullptr) out->assign(static_cast<std::size_t>(init_w) * init_h * 4U, 0x7FU);
            return true;
        }
    };

    // 3. Test D3d9EffectInstance CTAB matrix (SetMatrixTranspose + cls=3) + PRES evaluation.
    {
        fx::Effect eff;
        fx::Parameter p_mat{};
        p_mat.type.name = "matWVP";
        p_mat.type.cls = fx::ParamClass::matrix_columns;
        p_mat.type.type = fx::kFloat;
        p_mat.type.rows = 4;
        p_mat.type.columns = 4;
        p_mat.value.assign(64, 0);
        fx::Parameter p_scale{};
        p_scale.type.name = "vScale";
        p_scale.type.cls = fx::ParamClass::vector;
        p_scale.type.type = fx::kFloat;
        p_scale.type.rows = 1;
        p_scale.type.columns = 4;
        p_scale.value.assign(16, 0);
        eff.parameters.push_back(p_mat);
        eff.parameters.push_back(p_scale);
        fx::Technique tech{};
        tech.name = "t0";
        fx::Pass pass{};
        pass.name = "p0";
        fx::State st_vs{};
        st_vs.operation = 146;
        st_vs.value.resize(4);
        const std::uint32_t obj1 = 1;
        std::memcpy(st_vs.value.data(), &obj1, 4);
        pass.states.push_back(st_vs);
        tech.passes.push_back(pass);
        eff.techniques.push_back(tech);
        eff.objects.push_back(fx::Object{1, vs_bc});

        MockBackend mock;
        std::uint64_t next_sh = 100;
        D3d9EffectInstance inst;
        inst.init(std::move(eff), mock, next_sh);
        // SetMatrixTranspose of row-major M where row 3 is (-1, -1, 0.5, 1) -> stored transposed.
        float m[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -1.0F, -1.0F, 0.5F, 1.0F};
        float tr[16];
        for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) tr[r * 4 + c] = m[c * 4 + r];
        inst.set_param_bytes(0, tr, 64);
        const float sc[4] = {4.0F, 0.0F, 0.0F, 0.0F};
        inst.set_param_bytes(1, sc, 16);
        inst.current_tech = 0;
        inst.current_pass = 0;
        inst.in_pass = true;
        D3d9DrawState ds;
        inst.commit(ds);
        // c3 should hold row 3 of M = (-1, -1, 0.5, 1); preshader c10.x = 4.0*2.0 + 3.0 = 11.0; b0 = 1.
        expect(mock.shaders == 1 && ds.vs == 101 &&
                   std::fabs(ds.vs_const.c[12] + 1.0F) < 1e-5F && std::fabs(ds.vs_const.c[14] - 0.5F) < 1e-5F &&
                   std::fabs(ds.vs_const.c[40] - 11.0F) < 1e-5F && ds.vs_const.b[0] == 1,
               "d3d9 effect instance: packs SetMatrixTranspose into c0..c3 and evaluates PRES into c10/b0");
        // CommitChanges packs only what changed since the last commit: an unchanged matrix is not
        // packed again (a register another call wrote keeps its value), a changed preshader
        // input runs the preshader again.
        ds.vs_const.c[12] = 99.0F;
        const float sc2[4] = {5.0F, 0.0F, 0.0F, 0.0F};
        inst.set_param_bytes(1, sc2, 16);
        inst.commit_changes(ds);
        const bool kept = std::fabs(ds.vs_const.c[12] - 99.0F) < 1e-5F;
        const bool pres = std::fabs(ds.vs_const.c[40] - 13.0F) < 1e-5F;  // 5 * 2 + 3
        inst.commit_changes(ds);  // nothing changed: nothing packed
        ds.vs_const.c[40] = 0.0F;
        inst.commit_changes(ds);
        const bool idle = ds.vs_const.c[40] == 0.0F;
        inst.commit(ds);  // BeginPass: everything again
        expect(kept && pres && idle && std::fabs(ds.vs_const.c[12] + 1.0F) < 1e-5F && std::fabs(ds.vs_const.c[40] - 13.0F) < 1e-5F,
               "d3d9 effect instance: CommitChanges packs only changed parameters; BeginPass packs all");
    }

    // 3a. Dirty-range set_matrix_transpose, unchanged-value skip, and D3d9DrawState generation tracking.
    {
        wse::recomp::fx::Effect eff;
        {
            wse::recomp::fx::Parameter p{};
            p.type.cls = wse::recomp::fx::ParamClass::matrix_columns;
            p.type.type = wse::recomp::fx::kFloat;
            p.type.rows = 4;
            p.type.columns = 4;
            p.type.elements = 4;
            p.type.name = "matWorldArray";
            p.value.assign(4U * 64U, 0);
            eff.parameters.push_back(std::move(p));
        }
        {
            wse::recomp::fx::Parameter p{};
            p.type.cls = wse::recomp::fx::ParamClass::vector;
            p.type.type = wse::recomp::fx::kFloat;
            p.type.rows = 1;
            p.type.columns = 4;
            p.type.name = "vTint";
            p.value.assign(16U, 0);
            eff.parameters.push_back(std::move(p));
        }
        std::vector<std::uint8_t> ctab(28 + 40 + 40 + 32, 0);
        auto p32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(ctab.data() + off, &v, 4); };
        auto p16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(ctab.data() + off, &v, 2); };
        p32(0, 28);
        p32(12, 2);
        p32(16, 28);
        // Entry 0: matWorldArray -> c0..c15 (4x4x4 col-major)
        p32(28, 108);
        p16(32, 2);
        p16(34, 0);
        p16(36, 16);
        p32(40, 68);
        // Entry 1: vTint -> c20 (1x4 vector)
        p32(48, 124);
        p16(52, 2);
        p16(54, 20);
        p16(56, 1);
        p32(60, 88);
        // Type 0 (matWorldArray) at 68, Type 1 (vTint) at 88
        p16(68, 3); p16(70, 3); p16(72, 4); p16(74, 4); p16(76, 4);
        p16(88, 1); p16(90, 3); p16(92, 1); p16(94, 4); p16(96, 1);
        std::memcpy(ctab.data() + 108, "matWorldArray", 14);
        std::memcpy(ctab.data() + 124, "vTint", 6);
        std::vector<std::uint32_t> vs = {0xFFFE0200U};
        std::vector<std::uint8_t> cbuf(4 + ctab.size(), 0);
        std::memcpy(cbuf.data(), "CTAB", 4);
        std::memcpy(cbuf.data() + 4, ctab.data(), ctab.size());
        while (cbuf.size() % 4 != 0) cbuf.push_back(0);
        vs.push_back(0xFFFEU | (static_cast<std::uint32_t>(cbuf.size() / 4) << 16));
        for (std::size_t k = 0; k < cbuf.size(); k += 4) {
            std::uint32_t w = 0;
            std::memcpy(&w, cbuf.data() + k, 4);
            vs.push_back(w);
        }
        vs.push_back(0x0000FFFFU);
        std::vector<std::uint8_t> vs_bytes(vs.size() * 4);
        std::memcpy(vs_bytes.data(), vs.data(), vs_bytes.size());
        wse::recomp::fx::Object obj{};
        obj.id = 1;
        obj.data = std::move(vs_bytes);
        eff.objects.push_back(std::move(obj));
        wse::recomp::fx::Technique tech{};
        tech.name = "t_skin";
        wse::recomp::fx::Pass pass{};
        pass.name = "p0";
        wse::recomp::fx::State st_vs{};
        st_vs.operation = 146;
        st_vs.value.resize(4);
        const std::uint32_t obj1 = 1;
        std::memcpy(st_vs.value.data(), &obj1, 4);
        pass.states.push_back(std::move(st_vs));
        tech.passes.push_back(std::move(pass));
        eff.techniques.push_back(std::move(tech));

        MockBackend mock;
        std::uint64_t next_sh = 200;
        D3d9EffectInstance inst;
        inst.init(std::move(eff), mock, next_sh);
        inst.current_tech = 0;
        inst.current_pass = 0;
        inst.in_pass = true;

        D3d9DrawState ds;
        ds.vs_const_gen = 1U;
        ds.ps_const_gen = 1U;
        ds.sampler_gen = 1U;
        ds.pipeline_gen = 1U;
        const float tint[4] = {0.25F, 0.5F, 0.75F, 1.0F};
        inst.set_param_bytes(1, tint, 16);
        inst.commit(ds);
        const std::uint64_t vs_g0 = ds.vs_const_gen;
        const std::uint64_t ps_g0 = ds.ps_const_gen;
        const std::uint64_t pip_g0 = ds.pipeline_gen;
        expect(vs_g0 == 2U && ps_g0 == 1U && pip_g0 == 2U && std::fabs(ds.vs_const.c[20 * 4 + 2] - 0.75F) < 1e-5F,
               "d3d9 effect instance: tracked commit bumps vs_const_gen and pipeline_gen");

        // Regression test (f8f3180): if another effect or raw SetVertexShaderConstantF clobbers a
        // register mid-pass and the caller re-sets a <=64B param with the exact same bytes (e.g.,
        // world-space blood particles re-setting matWorld = Identity or vMaterialColor),
        // CommitChanges must still repack it into draw_state and bump vs_const_gen.
        ds.vs_const.c[20 * 4 + 2] = 0.0F;  // simulated mid-pass external clobber
        inst.set_param_bytes(1, tint, 16);
        inst.commit_changes(ds);
        expect(ds.vs_const_gen == vs_g0 + 1U && std::fabs(ds.vs_const.c[20 * 4 + 2] - 0.75F) < 1e-5F,
               "d3d9 effect instance: re-setting unchanged small param restores clobbered register on CommitChanges");
        const std::uint64_t vs_g1 = ds.vs_const_gen;

        // Interleaved second effect changing ds.vs and clobbering ds.vs_const mid-pass: CommitChanges
        // on the first effect must restore ds.vs AND repack all stage constants even without dirty params.
        ds.vs = 9999U;
        ds.vs_const.c[20 * 4 + 2] = -9.0F;
        inst.commit_changes(ds);
        expect(ds.vs != 9999U && ds.vs_const_gen == vs_g1 + 1U && std::fabs(ds.vs_const.c[20 * 4 + 2] - 0.75F) < 1e-5F,
               "d3d9 effect instance: CommitChanges after external shader swap repacks full stage constants");
        const std::uint64_t vs_g2 = ds.vs_const_gen;

        // Partial update of bone 1 only via set_matrix_transpose at offset 64: bone 0 sentinel stays untouched!
        ds.vs_const.c[0] = 777.0F;
        float bone1[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  3.0F, 4.0F, 5.0F, 1.0F};
        inst.set_matrix_transpose(0, bone1, 1U, 64U);
        inst.commit_changes(ds);
        const bool bone0_untouched = std::fabs(ds.vs_const.c[0] - 777.0F) < 1e-5F;
        // Row 3 of bone1 (3, 4, 5, 1) lands in register c7 = (1*4 + 3) = index 7*4 = 28.
        const bool bone1_packed = std::fabs(ds.vs_const.c[28] - 3.0F) < 1e-5F &&
                                  std::fabs(ds.vs_const.c[29] - 4.0F) < 1e-5F &&
                                  std::fabs(ds.vs_const.c[30] - 5.0F) < 1e-5F;
        expect(bone0_untouched && bone1_packed && ds.vs_const_gen == vs_g2 + 1U && ds.ps_const_gen == ps_g0,
               "d3d9 effect instance: dirty-range set_matrix_transpose packs only touched bone element");

        // Partial update of bones 2 and 3 together via set_matrix_transpose(count=2, offset=128).
        float bones23[32] = {};
        bones23[12] = 11.0F; bones23[15] = 1.0F;
        bones23[16 + 12] = 22.0F; bones23[16 + 15] = 1.0F;
        inst.set_matrix_transpose(0, bones23, 2U, 128U);
        inst.commit_changes(ds);
        expect(std::fabs(ds.vs_const.c[0] - 777.0F) < 1e-5F &&
                   std::fabs(ds.vs_const.c[11 * 4] - 11.0F) < 1e-5F &&
                   std::fabs(ds.vs_const.c[15 * 4] - 22.0F) < 1e-5F &&
                   ds.vs_const_gen == vs_g2 + 2U,
               "d3d9 effect instance: dirty-range set_matrix_transpose array packs elements [2,4)");
    }

    // 3a2. CommitChanges keeps a texture the game set on the device (D3DX re-applies only the
    // texture parameters that changed); BeginPass, a changed parameter, or a replaced shader bind it.
    {
        wse::recomp::fx::Effect eff;
        {
            wse::recomp::fx::Parameter p{};
            p.type.cls = wse::recomp::fx::ParamClass::object;
            p.type.type = wse::recomp::fx::kTexture;
            p.type.name = "tex";
            p.value.assign(4U, 0);
            eff.parameters.push_back(std::move(p));
        }
        {
            wse::recomp::fx::Parameter p{};
            p.type.cls = wse::recomp::fx::ParamClass::object;
            p.type.type = wse::recomp::fx::kSampler2D;
            p.type.name = "S";
            wse::recomp::fx::State st{};
            st.operation = 164;
            st.value.assign(4U, 0);
            p.sampler_states.push_back(std::move(st));
            eff.parameters.push_back(std::move(p));
        }
        wse::recomp::fx::Resource res{};
        res.technique = wse::recomp::fx::kNoTechnique;
        res.pass = 1;
        res.state = 0;
        res.usage = 1;
        res.name = "tex";
        eff.resources.push_back(res);
        // CTAB: one sampler "S" at s9.
        std::vector<std::uint8_t> ctab(28 + 20 + 16 + 4, 0);
        auto p32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(ctab.data() + off, &v, 4); };
        auto p16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(ctab.data() + off, &v, 2); };
        p32(0, 28);
        p32(12, 1);
        p32(16, 28);
        p32(28, 64);
        p16(32, 3);
        p16(34, 9);
        p16(36, 1);
        p32(40, 48);
        p16(48, 4); p16(50, 12); p16(52, 1); p16(54, 1); p16(56, 1);
        ctab[64] = 'S';
        std::vector<std::uint32_t> ps = {0xFFFF0200U};
        std::vector<std::uint8_t> cbuf(4 + ctab.size(), 0);
        std::memcpy(cbuf.data(), "CTAB", 4);
        std::memcpy(cbuf.data() + 4, ctab.data(), ctab.size());
        while (cbuf.size() % 4 != 0) cbuf.push_back(0);
        ps.push_back(0xFFFEU | (static_cast<std::uint32_t>(cbuf.size() / 4) << 16));
        for (std::size_t k = 0; k < cbuf.size(); k += 4) {
            std::uint32_t w = 0;
            std::memcpy(&w, cbuf.data() + k, 4);
            ps.push_back(w);
        }
        ps.push_back(0x0000FFFFU);
        wse::recomp::fx::Object obj{};
        obj.id = 1;
        obj.data.resize(ps.size() * 4);
        std::memcpy(obj.data.data(), ps.data(), obj.data.size());
        eff.objects.push_back(std::move(obj));
        wse::recomp::fx::Technique tech{};
        tech.name = "t";
        wse::recomp::fx::Pass pass{};
        pass.name = "p0";
        wse::recomp::fx::State st_ps{};
        st_ps.operation = 147;
        st_ps.value.resize(4);
        const std::uint32_t obj1 = 1;
        std::memcpy(st_ps.value.data(), &obj1, 4);
        pass.states.push_back(std::move(st_ps));
        tech.passes.push_back(std::move(pass));
        eff.techniques.push_back(std::move(tech));

        MockBackend mock;
        std::uint64_t next_sh = 300;
        D3d9EffectInstance inst;
        inst.init(std::move(eff), mock, next_sh);
        inst.current_tech = 0;
        inst.current_pass = 0;
        inst.in_pass = true;
        D3d9DrawState ds;
        inst.set_texture(0, 0xA1U);
        inst.commit(ds);
        const bool begin_binds = ds.textures[9] == 0xA1U;
        const std::uint64_t kept0 = wse::recomp::g_fx_kept_device_textures.load();
        ds.textures[9] = 0xB2U;  // the game's own SetTexture(9, ...) mid-pass
        inst.commit_changes(ds);
        const bool kept = ds.textures[9] == 0xB2U && wse::recomp::g_fx_kept_device_textures.load() == kept0 + 1U;
        inst.set_texture(0, 0xC3U);
        inst.commit_changes(ds);
        const bool changed_binds = ds.textures[9] == 0xC3U;
        ds.textures[9] = 0xD4U;
        ds.ps = 9999U;  // another effect's pass replaced the shader
        inst.commit_changes(ds);
        const bool swap_binds = ds.textures[9] == 0xC3U;
        expect(begin_binds && kept && changed_binds && swap_binds,
               "d3d9 effect instance: CommitChanges keeps a device texture unless its parameter changed");
    }

    // 3b. D3DX_SKIP_DDS_MIP_LEVELS in the MipFilter argument (WSE2 asks for 7 for an on-demand
    // texture's stand-in): the texture is the file without its top levels, the backend gets that
    // file, and pSrcInfo still describes the file as it is.
    {
        using d3d_test::com;
        using u32_test::call;
        namespace d3s = wse::recomp::shim;
        Runtime rt;
        d3s::D3d9 d3d(rt);
        MockBackend mock;
        d3d.backend = &mock;
        (void)d3d.install();
        GuestStack stack(256 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto put = [](std::vector<std::uint8_t>& b, std::size_t off, std::uint32_t v) { std::memcpy(b.data() + off, &v, 4); };
        auto get = [](const std::vector<std::uint8_t>& b, std::size_t off) {
            std::uint32_t v = 0;
            if (off + 4 <= b.size()) std::memcpy(&v, b.data() + off, 4);
            return v;
        };
        const std::uint64_t d9 = call(rt, s, "d3d9.dll", "Direct3DCreate9", {32});
        alignas(8) std::uint8_t pp[64] = {};
        const std::uint32_t pw = 320, ph = 240;
        std::memcpy(pp, &pw, 4);
        std::memcpy(pp + 4, &ph, 4);
        std::uint64_t dev = 0;
        (void)com(s, d9, comi::kIDirect3D9, "CreateDevice", {0, 1, 0, 0x40, va(pp), va(&dev)});

        // 32x32 DXT1 with 4 levels: 512 + 128 + 32 + 8 bytes, each level filled with 0x10 + level.
        std::vector<std::uint8_t> dds(128 + 680, 0);
        std::memcpy(dds.data(), "DDS ", 4);
        put(dds, 4, 124);
        put(dds, 8, 0x1U | 0x2U | 0x4U | 0x1000U | 0x20000U | 0x80000U);  // CAPS HEIGHT WIDTH PIXELFORMAT MIPMAPCOUNT LINEARSIZE
        put(dds, 12, 32);
        put(dds, 16, 32);
        put(dds, 20, 512);
        put(dds, 28, 4);
        put(dds, 76, 32);
        put(dds, 80, 4);
        put(dds, 84, 0x31545844U);  // DXT1
        put(dds, 108, 0x401008U);
        std::memset(dds.data() + 128, 0x10, 512);
        std::memset(dds.data() + 640, 0x11, 128);
        std::memset(dds.data() + 768, 0x12, 32);
        std::memset(dds.data() + 800, 0x13, 8);

        auto load = [&](std::uint64_t mip_filter, std::uint32_t* info) {
            std::uint64_t tex = 0;
            const std::uint64_t hr = call(rt, s, "d3dx9_43.dll", "D3DXCreateTextureFromFileInMemoryEx",
                                          {dev, va(dds.data()), dds.size(), d3s::kD3dxDefault, d3s::kD3dxDefault, 0xFFFFFFFDU, 0, 0, 1,
                                           d3s::kD3dxDefault, mip_filter, 0, va(info), 0, va(&tex)});
            return hr == 0 ? tex : 0;
        };
        std::uint32_t info[7] = {};
        std::uint32_t desc[8] = {};
        const std::uint64_t t2 = load((2ULL << 26) | 5U, info);  // D3DX_SKIP_DDS_MIP_LEVELS(2, D3DX_FILTER_BOX)
        const bool desc_ok = t2 != 0 && com(s, t2, comi::kIDirect3DTexture9, "GetLevelDesc", {0, va(desc)}) == 0;
        const std::uint64_t levels2 = t2 != 0 ? com(s, t2, comi::kIDirect3DTexture9, "GetLevelCount", {}) : 0;
        const std::vector<std::uint8_t>& up = mock.last_dds;
        expect(desc_ok && info[0] == 32 && info[1] == 32 && info[3] == 4 && levels2 == 2 && desc[6] == 8 && desc[7] == 8 &&
                   up.size() == 128U + 32U + 8U && get(up, 12) == 8 && get(up, 16) == 8 && get(up, 28) == 2 && get(up, 20) == 32 &&
                   up[128] == 0x12 && up[160] == 0x13,
               "d3dx: a skipping MipFilter leaves out the file's top levels (texture, backend file); pSrcInfo describes the file");

        const std::uint64_t t0 = load(d3s::kD3dxDefault, info);
        const std::uint64_t levels0 = t0 != 0 ? com(s, t0, comi::kIDirect3DTexture9, "GetLevelCount", {}) : 0;
        expect(t0 != 0 && levels0 == 4 && mock.last_dds.size() == dds.size(),
               "d3dx: D3DX_DEFAULT as the MipFilter skips nothing, and D3DX_FROM_FILE keeps the file's levels");

        const std::uint64_t t7 = load((7ULL << 26) | 5U, info);  // what WSE2 asks for an on-demand stand-in
        std::uint32_t desc7[8] = {};
        const bool d7 = t7 != 0 && com(s, t7, comi::kIDirect3DTexture9, "GetLevelDesc", {0, va(desc7)}) == 0;
        expect(d7 && com(s, t7, comi::kIDirect3DTexture9, "GetLevelCount", {}) == 1 && desc7[6] == 4 && desc7[7] == 4 &&
                   mock.last_dds.size() == 128U + 8U && get(mock.last_dds, 28) == 1,
               "d3dx: a skip past the end keeps a 4x4 top level of a block-compressed file");
        expect(d3d.shim_ns() > 0U, "d3d9: the time inside the shims is counted");

        // GetRenderTargetData copies the target's texels into the system-memory surface, row by
        // row (WSE2's sky cube probes read their faces back this way).
        std::uint64_t plain = 0;
        const bool made = com(s, dev, comi::kIDirect3DDevice9, "CreateOffscreenPlainSurface",
                              {2, 2, 21, 2, va(&plain), 0}) == 0 && plain != 0;  // A8R8G8B8, SYSTEMMEM
        const bool read = made && com(s, dev, comi::kIDirect3DDevice9, "GetRenderTargetData", {0x1234, plain}) == 0;
        alignas(8) std::uint8_t lr[16] = {};
        const bool locked = made && com(s, plain, comi::kIDirect3DSurface9, "LockRect", {va(lr), 0, 0}) == 0;
        std::uint64_t bits = 0;
        std::int32_t pitch = 0;
        std::memcpy(&pitch, lr, 4);
        std::memcpy(&bits, lr + 8, 8);
        const auto* px = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(bits));
        expect(read && locked && bits != 0 && pitch == 8 && px[0] == 0x10 && px[7] == 0x17 && px[8] == 0x18 && px[15] == 0x1F,
               "d3d9: GetRenderTargetData copies the render target's texels into the surface");

        // MSAA: CheckDeviceMultiSampleType offers what the backend can draw into and resolve (one
        // quality level); a multisampled target reaches the backend with its sample count and
        // GetDesc reports it; an unsupported count fails; StretchRect reaches the backend.
        std::uint32_t q4 = 9, q2 = 9;
        const bool chk = com(s, d9, comi::kIDirect3D9, "CheckDeviceMultiSampleType", {0, 1, 21, 1, 4, va(&q4)}) == 0 && q4 == 1 &&
                         com(s, d9, comi::kIDirect3D9, "CheckDeviceMultiSampleType", {0, 1, 21, 1, 2, va(&q2)}) != 0 && q2 == 0;
        std::uint64_t ms_rt = 0, bad_rt = 0x55, tex = 0, lvl = 0;
        const bool ms_made = com(s, dev, comi::kIDirect3DDevice9, "CreateRenderTarget", {64, 32, 21, 4, 0, 0, va(&ms_rt), 0}) == 0 && ms_rt != 0;
        const bool bad = com(s, dev, comi::kIDirect3DDevice9, "CreateRenderTarget", {64, 32, 21, 2, 0, 0, va(&bad_rt), 0}) != 0 && bad_rt == 0;
        std::uint32_t ms_desc[8] = {};
        const bool desc_ms = ms_made && com(s, ms_rt, comi::kIDirect3DSurface9, "GetDesc", {va(ms_desc)}) == 0 && ms_desc[4] == 4;
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {64, 32, 1, 1U, 21, 0, va(&tex), 0});
        (void)com(s, tex, comi::kIDirect3DTexture9, "GetSurfaceLevel", {0, va(&lvl)});
        alignas(8) std::int32_t drect[4] = {0, 0, 64, 32};
        const bool stretched = lvl != 0 && com(s, dev, comi::kIDirect3DDevice9, "StretchRect", {ms_rt, 0, lvl, va(drect), 0}) == 0 &&
                               !mock.stretches.empty() && mock.stretches.back().src == ms_rt && mock.stretches.back().dst == lvl &&
                               !mock.stretches.back().src_rect && mock.stretches.back().dst_rect && mock.stretches.back().dr.right == 64 &&
                               mock.stretches.back().dr.bottom == 32;
        expect(chk && ms_made && mock.surface_samples[ms_rt] == 4 && bad && desc_ms && stretched,
               "d3d9: MSAA targets are offered, created and resolved through the backend (4x yes, 2x no)");

        // DrawPrimitiveUP / DrawIndexedPrimitiveUP (WSE2's post effect quads: HDR, bloom, FXAA):
        // the game's vertices (and indices) reach the backend in a buffer bound as stream 0 for the
        // draw, and stream 0 (and the indices) are unset afterwards, as D3D9 does.
        {
            const float quad[16] = {-1, 1, 0, 1, 1, 1, 0, 1, 1, -1, 0, 1, -1, -1, 0, 1};
            const std::uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
            const auto draws0 = mock.draws;
            const bool up = com(s, dev, comi::kIDirect3DDevice9, "DrawPrimitiveUP", {5, 2, va(quad), 16}) == 0 &&
                            mock.draws == draws0 + 1;
            const auto vs0 = mock.last_draw.streams[0];
            const bool up_bytes = vs0.buffer != 0U && vs0.stride == 16U && mock.bufs.count(vs0.buffer) != 0U &&
                                  mock.bufs[vs0.buffer].size() >= sizeof(quad) &&
                                  std::memcmp(mock.bufs[vs0.buffer].data(), quad, sizeof(quad)) == 0;
            std::uint64_t vb_after = 1;
            std::uint32_t off_after = 1, stride_after = 1;
            (void)com(s, dev, comi::kIDirect3DDevice9, "GetStreamSource", {0, va(&vb_after), va(&off_after), va(&stride_after)});
            const bool idx_up = com(s, dev, comi::kIDirect3DDevice9, "DrawIndexedPrimitiveUP",
                                    {4, 0, 4, 2, va(idx), 101, va(quad), 16}) == 0 && mock.draws == draws0 + 2;
            const std::uint64_t ib = mock.last_draw.indices;
            const bool idx_bytes = ib != 0U && mock.bufs.count(ib) != 0U && mock.bufs[ib].size() >= sizeof(idx) &&
                                   std::memcmp(mock.bufs[ib].data(), idx, sizeof(idx)) == 0;
            std::uint64_t ib_after = 1;
            (void)com(s, dev, comi::kIDirect3DDevice9, "GetIndices", {va(&ib_after)});
            const bool refused = com(s, dev, comi::kIDirect3DDevice9, "DrawPrimitiveUP", {5, 2, 0, 16}) != 0 &&
                                 com(s, dev, comi::kIDirect3DDevice9, "DrawPrimitiveUP", {4, 0x55555556U, va(quad), 16}) != 0 &&
                                 com(s, dev, comi::kIDirect3DDevice9, "DrawIndexedPrimitiveUP",
                                     {4, 1, 0, 2, va(idx), 101, va(quad), 16}) != 0 &&
                                 mock.draws == draws0 + 2;
            expect(up && up_bytes && vb_after == 0U && idx_up && idx_bytes && ib_after == 0U && refused,
                   "d3d9: DrawPrimitiveUP and DrawIndexedPrimitiveUP draw the game's vertices and indices, then unset them");
        }

        // GenerateMipSubLevels and D3DXFilterTexture dispatch backend->generate_mipmaps for
        // multi-mip 2D/cube textures and skip single-level (levels == 1) textures.
        std::uint64_t rt_multi = 0, rt_single = 0, cube_multi = 0;
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {64, 64, 0, 1U | 0x400U, 21, 0, va(&rt_multi), 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {64, 64, 1, 1U, 21, 0, va(&rt_single), 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateCubeTexture", {32, 0, 1U | 0x400U, 21, 0, va(&cube_multi), 0});
        mock.gen_mips.clear();
        (void)com(s, rt_multi, comi::kIDirect3DTexture9, "GenerateMipSubLevels", {});
        (void)com(s, rt_single, comi::kIDirect3DTexture9, "GenerateMipSubLevels", {});
        (void)com(s, cube_multi, comi::kIDirect3DCubeTexture9, "GenerateMipSubLevels", {});
        (void)call(rt, s, "d3dx9_43.dll", "D3DXFilterTexture", {rt_multi, 0, d3s::kD3dxDefault, d3s::kD3dxDefault});
        (void)call(rt, s, "d3dx9_43.dll", "D3DXFilterTexture", {rt_single, 0, d3s::kD3dxDefault, d3s::kD3dxDefault});
        (void)call(rt, s, "d3dx9_43.dll", "D3DXFilterTexture", {0, 0, d3s::kD3dxDefault, d3s::kD3dxDefault});
        (void)call(rt, s, "d3dx9_43.dll", "D3DXFilterTexture", {plain, 0, d3s::kD3dxDefault, d3s::kD3dxDefault});
        expect(mock.gen_mips.size() == 3U && mock.gen_mips[0] == rt_multi && mock.gen_mips[1] == cube_multi &&
                   mock.gen_mips[2] == rt_multi,
               "d3d9: GenerateMipSubLevels and D3DXFilterTexture forward multi-mip 2D/cube textures to backend->generate_mipmaps");
    }

    // 4. Live shim::D3d9 with attached D3d9Backend + capture -> D3d9CaptureReplayer round-trip.
    {
        using d3d_test::com;
        using u32_test::call;
        namespace d3s = wse::recomp::shim;
        Runtime rt;
        d3s::D3d9 d3d(rt);
        MockBackend live_mock;
        d3d.backend = &live_mock;
        std::vector<cap::Call> captured_calls;
        d3d.on_call = [&](const cap::Call& c) { captured_calls.push_back(c); };
        (void)d3d.install();
        GuestStack stack(256 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };

        const std::uint64_t d9 = call(rt, s, "d3d9.dll", "Direct3DCreate9", {32});
        alignas(8) std::uint8_t pp[64] = {};
        const std::uint32_t w = 320, h = 240, one = 1, d24 = d3s::kD3dFmtD24S8;
        std::memcpy(pp, &w, 4);
        std::memcpy(pp + 4, &h, 4);
        std::memcpy(pp + 44, &one, 4);
        std::memcpy(pp + 48, &d24, 4);
        std::uint64_t dev = 0, vb = 0, decl = 0, vsh = 0, sb = 0, ptr = 0;
        (void)com(s, d9, comi::kIDirect3D9, "CreateDevice", {0, 1, 0, 0x40, va(pp), va(&dev)});
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexBuffer", {32, 0x200, 0, 0, va(&vb), 0});
        (void)com(s, vb, comi::kIDirect3DVertexBuffer9, "Lock", {4, 8, va(&ptr), 0});
        if (ptr != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(ptr)), 0x5A, 8);
        (void)com(s, vb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
        const D3d9VertexElement elems[2] = {{0, 0, 2, 0, 0, 0}, {0xFF, 0, 17, 0, 0, 0}};
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexDeclaration", {va(elems), va(&decl)});
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexShader", {va(vs_bc.data()), va(&vsh)});
        // Record a StateBlock setting ALPHABLENDENABLE = 1 without mutating live state yet.
        (void)com(s, dev, comi::kIDirect3DDevice9, "SetRenderState", {27, 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "BeginStateBlock", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "SetRenderState", {27, 1});
        (void)com(s, dev, comi::kIDirect3DDevice9, "EndStateBlock", {va(&sb)});
        std::uint32_t blend_before = 99;
        (void)com(s, dev, comi::kIDirect3DDevice9, "GetRenderState", {27, va(&blend_before)});
        (void)com(s, sb, comi::kIDirect3DStateBlock9, "Apply", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Clear", {0, 0, 3, 0xFF112233U, 0x3F800000U, 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "DrawPrimitive", {4, 0, 1});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});

        expect(live_mock.inited && live_mock.init_w == 320 && live_mock.init_h == 240 &&
                   live_mock.bufs[vb].size() == 32 && live_mock.bufs[vb][4] == 0x5A &&
                   live_mock.decls == 1 && live_mock.shaders == 1 && blend_before == 0 &&
                   live_mock.clears == 1 && live_mock.draws == 1 && live_mock.last_draw.rs[27] == 1 &&
                   live_mock.presents == 1,
               "shim::D3d9 live backend: forwards device, buffers, stateblocks, clear, draw, present");

        // Replay the exact captured calls through D3d9CaptureReplayer onto a fresh MockBackend.
        MockBackend replay_mock;
        D3d9CaptureReplayer rep(replay_mock);
        std::uint64_t cb_frame = 0;
        rep.want_frame = [](std::uint64_t f) { return f == 1; };
        rep.on_frame = [&](std::uint64_t f, std::uint32_t rw, std::uint32_t rh, const std::vector<std::uint8_t>& rgba) {
            if (rw == 320 && rh == 240 && rgba.size() == 320U * 240U * 4U) cb_frame = f;
        };
        bool rep_ok = true;
        for (const cap::Call& c : captured_calls) {
            if (!rep.run_call(c)) rep_ok = false;
        }
        expect(rep_ok && replay_mock.inited && replay_mock.bufs[vb][4] == 0x5A &&
                   replay_mock.decls == 1 && replay_mock.shaders == 1 && replay_mock.clears == 1 &&
                   replay_mock.draws == 1 && replay_mock.last_draw.rs[27] == 1 && cb_frame == 1,
               "D3d9CaptureReplayer: reproduces live shim stateblock, delta buffer, draw, and frame readback");

        // Released state blocks must not permanently pin textures/buffers they captured.
        std::uint64_t pinned_tex = 0, tex_sb = 0;
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {16, 16, 1, 0, 21, 1, va(&pinned_tex), 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "BeginStateBlock", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "SetTexture", {0, pinned_tex});
        (void)com(s, dev, comi::kIDirect3DDevice9, "EndStateBlock", {va(&tex_sb)});
        (void)com(s, pinned_tex, comi::kIDirect3DTexture9, "Release", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        const bool stayed_pinned =
            std::find(live_mock.destroyed_textures.begin(), live_mock.destroyed_textures.end(), pinned_tex) ==
            live_mock.destroyed_textures.end();
        (void)com(s, tex_sb, comi::kIDirect3DStateBlock9, "Release", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        const bool swept_after_sb_release =
            std::find(live_mock.destroyed_textures.begin(), live_mock.destroyed_textures.end(), pinned_tex) !=
            live_mock.destroyed_textures.end();
        expect(pinned_tex != 0 && tex_sb != 0 && stayed_pinned && swept_after_sb_release,
               "shim::D3d9: released state block unpins captured textures for sweep_released()");

        // Released objects are freed at the next Present, but not while the device has them bound.
        std::uint64_t tex = 0, lvl = 0;
        (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {64, 64, 1, 0, d3s::kD3dFmtA8R8G8B8, 1, va(&tex), 0});
        (void)com(s, tex, comi::kIDirect3DTexture9, "GetSurfaceLevel", {0, va(&lvl)});
        (void)com(s, dev, comi::kIDirect3DDevice9, "SetTexture", {0, tex});
        const std::uint64_t freed0 = d3d.freed();
        const auto vb_left = com(s, vb, comi::kIDirect3DVertexBuffer9, "Release", {});
        (void)com(s, tex, comi::kIDirect3DTexture9, "Release", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        const bool vb_freed = d3d.freed() == freed0 + 1 && live_mock.bufs.count(vb) == 0;
        (void)com(s, dev, comi::kIDirect3DDevice9, "SetTexture", {0, 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        const bool tex_kept_for_level = d3d.freed() == freed0 + 1;  // the game still holds its level surface
        (void)com(s, lvl, comi::kIDirect3DSurface9, "Release", {});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        expect(vb_left == 0 && vb_freed && tex_kept_for_level && d3d.freed() == freed0 + 2,
               "shim::D3d9: frees released buffers and textures at Present once nothing holds them");

        // A reload with no Present between: once kSweepReleasedAt released objects wait on the
        // presenting thread they are freed right away, not at the next Present.
        {
            std::vector<std::uint64_t> many(decltype(d3d)::kSweepReleasedAt + 4U, 0U);
            for (std::uint64_t& t : many) {
                (void)com(s, dev, comi::kIDirect3DDevice9, "CreateTexture", {8, 8, 1, 0, d3s::kD3dFmtA8R8G8B8, 1, va(&t), 0});
            }
            const std::uint64_t base = d3d.freed();
            for (const std::uint64_t t : many) (void)com(s, t, comi::kIDirect3DTexture9, "Release", {});
            const bool early = d3d.freed() == base + decltype(d3d)::kSweepReleasedAt;
            (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
            expect(early && d3d.freed() == base + many.size(),
                   "shim::D3d9: frees released textures in bulk during a reload, before the next Present");
        }

        // Direct-map dynamic buffer Lock/Unlock: skips shim CPU copy + update_buffer when
        // !on_call and dynamic (including READONLY live reads); falls back for static or on_call.
        {
            struct DirectMock final : MockBackend {
                int lock_calls = 0, unlock_calls = 0, update_calls = 0;
                void update_buffer(std::uint64_t id, std::uint32_t off, std::span<const std::uint8_t> b,
                                   std::uint32_t fl) override {
                    ++update_calls;
                    MockBackend::update_buffer(id, off, b, fl);
                }
                void* lock_buffer(std::uint64_t id, std::uint32_t off, std::uint32_t, std::uint32_t) override {
                    ++lock_calls;
                    auto it = bufs.find(id);
                    return (it != bufs.end() && off < it->second.size()) ? (it->second.data() + off) : nullptr;
                }
                void unlock_buffer(std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t) override {
                    ++unlock_calls;
                }
                int read_calls = 0;
                bool read_buffer(std::uint64_t id, std::vector<std::uint8_t>& out) override {
                    ++read_calls;
                    const auto it = bufs.find(id);
                    if (it == bufs.end()) return false;
                    out = it->second;
                    return true;
                }
                [[nodiscard]] bool can_read_buffers() const noexcept override { return true; }
            };
            DirectMock dm;
            d3d.backend = &dm;
            d3d.on_call = nullptr;
            std::uint64_t dvb = 0, svb = 0, p = 0;
            (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexBuffer", {64, 0x200, 0, 0, va(&dvb), 0});
            (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexBuffer", {64, 0, 0, 0, va(&svb), 0});
            const auto u0 = d3d.unlock_totals();
            // 1. Dynamic whole-buffer DISCARD lock -> direct-mapped, zero update_buffer bytes.
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 0, va(&p), 0x2000});
            if (p != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), 0xAB, 16);
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const auto u1 = d3d.unlock_totals();
            const bool direct_ok = dm.lock_calls == 1 && dm.unlock_calls == 1 && dm.update_calls == 0 &&
                                   dm.bufs[dvb][0] == 0xAB && dm.bufs[dvb][16] == 0x00 &&
                                   u1.direct == u0.direct + 1 && u1.bytes == u0.bytes &&
                                   u1.whole == u0.whole + 1 && u1.discard == u0.discard + 1;
            // 2. Dynamic READONLY reads live direct-mapped bytes and never calls update_buffer;
            //    a stray second Unlock is a no-op; static VB bypasses lock_buffer.
            p = 0;
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 8, va(&p), 0x10});
            const std::uint8_t ro_byte = p != 0 ? *reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p)) : 0U;
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});  // stray unmatched Unlock: must not wipe buffer
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 8, va(&p), 0});
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const bool fallback_ok = ro_byte == 0xAB && dm.bufs[dvb][0] == 0xAB &&
                                     dm.lock_calls == 2 && dm.unlock_calls == 2 && dm.update_calls == 1;
            // 3. With on_call capture enabled, dynamic VB falls back so capture sees bytes. The CPU
            //    copy is first refreshed from the GPU copy (one READONLY map), so the fallback sends
            //    the direct-mapped 0xAB bytes back rather than stale zeros.
            d3d.on_call = [](const cap::Call&) {};
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 16, va(&p), 0x2000});
            (void)com(s, dvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const bool cap_ok = dm.lock_calls == 3 && dm.update_calls == 2 && dm.bufs[dvb][0] == 0xAB;
            d3d.on_call = nullptr;
            // 4. Nested CPU-path Locks keep both ranges and send them once, on the last Unlock.
            std::uint64_t p1 = 0, p2 = 0;
            const int upd_before = dm.update_calls;
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 8, va(&p1), 0});
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Lock", {32, 8, va(&p2), 0});
            if (p1 != 0) *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p1)) = 0x11;
            if (p2 != 0) *reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(p2)) = 0x22;
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const bool nested_waits = dm.update_calls == upd_before;
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const bool nested_ok = nested_waits && dm.update_calls == upd_before + 1 &&
                                   dm.bufs[svb][0] == 0x11 && dm.bufs[svb][32] == 0x22;
            // 5. A static buffer not locked for 300 frames loses the shim's copy; the next Lock reads
            //    its bytes back from the backend, so the game sees what it wrote. Dynamic ones stay.
            const std::uint64_t vb_before = d3d.cpu_memory_bytes().buffers;
            for (int f = 0; f < 400; ++f) (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
            const std::uint64_t vb_after = d3d.cpu_memory_bytes().buffers;
            p = 0;
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 0, va(&p), 0x10});
            const auto* back = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p));
            const bool refill_ok = p != 0 && back[0] == 0x11 && back[32] == 0x22 && dm.read_calls == 1 &&
                                   d3d.buffer_refills() == 1 && d3d.buffer_refill_failures() == 0;
            (void)com(s, svb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            const bool dropped_ok = vb_after + 64U <= vb_before;
            // 6. A static write-only vertex buffer keeps no copy: a partial write Lock holds only its
            //    own bytes until Unlock, the rest stays as it was, and a READONLY Lock reads all back.
            std::uint64_t wvb = 0;
            (void)com(s, dev, comi::kIDirect3DDevice9, "CreateVertexBuffer", {4096, 0x8, 0, 0, va(&wvb), 0});
            const std::uint64_t wo_before = d3d.cpu_memory_bytes().buffers;
            const int wo_reads = dm.read_calls;
            auto wo_write = [&](std::uint64_t off, std::uint64_t n, int v) {
                p = 0;
                (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Lock", {off, n, va(&p), 0});
                if (p != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), v, n);
                const bool small = p != 0 && d3d.cpu_memory_bytes().buffers < wo_before + 1024U;
                (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
                return small && d3d.cpu_memory_bytes().buffers == wo_before;
            };
            bool range_ok = wo_write(0, 64, 0x31);
            range_ok = wo_write(4032, 64, 0x32) && range_ok;
            range_ok = range_ok && dm.read_calls == wo_reads && dm.bufs[wvb][0] == 0x31 && dm.bufs[wvb][63] == 0x31 &&
                       dm.bufs[wvb][64] == 0 && dm.bufs[wvb][4031] == 0 && dm.bufs[wvb][4032] == 0x32 &&
                       dm.bufs[wvb][4095] == 0x32;
            p = 0;
            (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Lock", {0, 0, va(&p), 0x10});
            const auto* all = reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(p));
            range_ok = range_ok && p != 0 && dm.read_calls == wo_reads + 1 && all[63] == 0x31 && all[64] == 0 && all[4095] == 0x32;
            (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            // With a full copy present again, a partial Lock goes through it and keeps it right.
            p = 0;
            (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Lock", {64, 64, va(&p), 0});
            range_ok = range_ok && p == static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(all)) + 64U;
            if (p != 0) std::memset(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p)), 0x33, 64);
            (void)com(s, wvb, comi::kIDirect3DVertexBuffer9, "Unlock", {});
            range_ok = range_ok && dm.bufs[wvb][64] == 0x33 && dm.bufs[wvb][63] == 0x31 && all[64] == 0x33;
            expect(range_ok, "shim::D3d9: a static write-only vertex buffer Lock holds only the locked bytes");
            d3d.backend = &live_mock;
            expect(dropped_ok && refill_ok, "shim::D3d9: frees cold static buffer copies and reads them back on Lock");
            expect(direct_ok && fallback_ok && cap_ok,
                   "shim::D3d9: direct-maps dynamic locks, preserves READONLY/stray Unlock, falls back for static/capture");
            expect(nested_ok, "shim::D3d9: nested buffer Locks send both ranges once, on the last Unlock");
        }
    }
}

std::vector<std::uint8_t> make_test_wav_pcm16(std::uint32_t sample_rate, std::size_t frames, float freq_hz) {
    const std::uint32_t data_bytes = static_cast<std::uint32_t>(frames * 2U);
    std::vector<std::uint8_t> out(44U + data_bytes, 0U);
    auto put16 = [&](std::size_t off, std::uint16_t v) { std::memcpy(out.data() + off, &v, 2U); };
    auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(out.data() + off, &v, 4U); };
    std::memcpy(out.data() + 0U, "RIFF", 4U);
    put32(4U, 36U + data_bytes);
    std::memcpy(out.data() + 8U, "WAVEfmt ", 8U);
    put32(16U, 16U);
    put16(20U, 1U);
    put16(22U, 1U);
    put32(24U, sample_rate);
    put32(28U, sample_rate * 2U);
    put16(32U, 2U);
    put16(34U, 16U);
    std::memcpy(out.data() + 36U, "data", 4U);
    put32(40U, data_bytes);
    constexpr float kTwoPi = 6.28318530717958647692F;
    for (std::size_t i = 0U; i < frames; ++i) {
        const float s = 0.65F * std::sin(kTwoPi * freq_hz * static_cast<float>(i) / static_cast<float>(sample_rate));
        const auto q = static_cast<std::int16_t>(std::lround(s * 32767.0F));
        std::memcpy(out.data() + 44U + i * 2U, &q, 2U);
    }
    return out;
}

namespace fmod_test {

constexpr std::uint64_t kEndCallbackVa = 0x140021000ULL;
wse::recomp::Runtime* rt = nullptr;

// The game's channel callback: *(int*)userdata = -1.
void end_callback(wse::recomp::CpuState* s) {
    std::uint64_t user = 0;
    (void)u32_test::call(*rt, *s, "fmodex64.dll", "?getUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAPEAX@Z",
                         {wse::recomp::win64_arg(*s, 0), reinterpret_cast<std::uintptr_t>(&user)});
    if (user != 0) *reinterpret_cast<std::int32_t*>(static_cast<std::uintptr_t>(user)) = -1;
    rt_test::guest_ret(s);
}

}  // namespace fmod_test

void test_r6_fmod_audio_and_haptics() {
    using namespace wse::recomp;
    using namespace wse::recomp::shim;
    Runtime rt;
    FmodSteam fmod(rt);
    const std::vector<std::uint8_t> hit_wav = make_test_wav_pcm16(48000U, 4800U, 440.0F);
    const std::vector<std::uint8_t> music_wav = make_test_wav_pcm16(48000U, 9600U, 220.0F);
    fmod.read_file = [&](const std::string& path, std::vector<std::uint8_t>& out) -> bool {
        if (path.find("shield_hit") != std::string::npos) {
            out = hit_wav;
            return true;
        }
        if (path.find("town_neutral") != std::string::npos) {
            out = music_wav;
            return true;
        }
        return false;
    };

    wse::platform::CaptureAudioDevice dev;
    expect(dev.open(wse::platform::AudioDeviceSpec{48000U, 2U}), "R6 FMOD: open CaptureAudioDevice");
    fmod.set_audio_device(&dev, false);

    std::vector<CombatHapticPulse> pulses;
    fmod.on_haptic = [&](const CombatHapticPulse& p) { pulses.push_back(p); };
    fmod.install();

    GuestStack fmod_stack(128 * 1024);
    CpuState fmod_s{};
    fmod_stack.prepare(fmod_s);
    rt.attach(fmod_s);
    auto call = [&](const char* name, std::initializer_list<std::uint64_t> args) -> std::uint64_t {
        return u32_test::call(rt, fmod_s, "fmodex64.dll", name, args);
    };

    std::uint64_t sys = 0, snd_3d = 0, snd_stream = 0, ch_3d = 0, ch_stream = 0;
    expect(call("FMOD_System_Create", {reinterpret_cast<std::uintptr_t>(&sys)}) == 0U && sys != 0U,
           "R6 FMOD: System_Create");
    expect(call("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {sys, 64U, 0U, 0U}) == 0U, "R6 FMOD: init");

    // Listener at origin facing +Z, up +Y => FMOD LH right = up x forward = (+1, 0, 0).
    float lpos[3] = {0.0F, 0.0F, 0.0F};
    float lfwd[3] = {0.0F, 0.0F, 1.0F};
    float lup[3] = {0.0F, 1.0F, 0.0F};
    expect(call("?set3DListenerAttributes@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEBUFMOD_VECTOR@@000@Z",
                {sys, 0U, reinterpret_cast<std::uintptr_t>(lpos), 0U,
                 reinterpret_cast<std::uintptr_t>(lfwd), reinterpret_cast<std::uintptr_t>(lup)}) == 0U,
           "R6 FMOD: set3DListenerAttributes");

    const char* hit_path = "Sounds/shield_hit_wood.wav";
    const char* mus_path = "Music/town_neutral.wav";
    expect(call("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                {sys, reinterpret_cast<std::uintptr_t>(hit_path), kFmod3D | kFmodLoopOff, 0U,
                 reinterpret_cast<std::uintptr_t>(&snd_3d)}) == 0U && snd_3d != 0U,
           "R6 FMOD: createSound 3D");
    expect(call("?createStream@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                {sys, reinterpret_cast<std::uintptr_t>(mus_path), kFmod2D | kFmodLoopNormal, 0U,
                 reinterpret_cast<std::uintptr_t>(&snd_stream)}) == 0U && snd_stream != 0U,
           "R6 FMOD: createStream 2D looping");

    std::uint32_t len_ms = 0U;
    expect(call("?getLength@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z",
                {snd_3d, reinterpret_cast<std::uintptr_t>(&len_ms), kFmodTimeUnitMs}) == 0U &&
               len_ms == 100U,
           "R6 FMOD: Sound::getLength reports real 100 ms WAV duration");

    // Start 3D sound paused, place it to the right (+1.5 m), unpause => triggers haptic + right-panned mix.
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_3d, 1U,
                 reinterpret_cast<std::uintptr_t>(&ch_3d)}) == 0U && ch_3d != 0U,
           "R6 FMOD: playSound paused");
    float spos[3] = {1.5F, 0.0F, 0.0F};
    expect(call("?set3DAttributes@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@0@Z",
                {ch_3d, reinterpret_cast<std::uintptr_t>(spos), 0U}) == 0U,
           "R6 FMOD: set3DAttributes");
    expect(pulses.empty(), "R6 Haptics: does not fire while channel is still paused");
    expect(call("?setPaused@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z", {ch_3d, 0U}) == 0U, "R6 FMOD: unpause");
    expect(pulses.size() == 1U && pulses[0].kind == CombatHapticKind::shield_block && pulses[0].amplitude > 0U,
           "R6 Haptics: nearby shield_hit fires shield_block pulse on unpause");

    std::uint8_t playing = 0U;
    expect(call("?isPlaying@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEA_N@Z",
                {ch_3d, reinterpret_cast<std::uintptr_t>(&playing)}) == 0U && playing == 1U,
           "R6 FMOD: isPlaying is true");

    expect(fmod.pump_once(1024U, 512U) == 1024U, "R6 FMOD: pump_once mixes 1024 stereo frames");
    expect(dev.rms_right() > dev.rms_left() * 2.0 && dev.rms_right() > 0.05,
           "R6 FMOD: 3D source at +X pans cleanly to right speaker");

    // Start 2D looping stream music (non-combat => no haptic) and verify background pause silences output.
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_stream, 0U,
                 reinterpret_cast<std::uintptr_t>(&ch_stream)}) == 0U,
           "R6 FMOD: playSound 2D stream");
    expect(pulses.size() == 1U, "R6 Haptics: music stream does not fire combat haptic");

    fmod.set_app_paused(true);
    expect(dev.paused() && fmod.pump_once(2048U, 512U) == 0U, "R6 FMOD: background pause halts device & pump");
    fmod.set_app_paused(false);
    dev.clear();
    expect(!dev.paused() && fmod.pump_once(1024U, 512U) == 1024U && dev.rms_left() > 0.05,
           "R6 FMOD: resume restores streaming music cleanly");

    // Route change (headphones, Bluetooth): the output closes; the next pump reopens it through
    // on_device_recover WITHOUT the mixer lock held, so the game thread's FMOD calls (here
    // active_channel_count from another thread) do not wait for the reopen.
    {
        const wse::platform::AudioDeviceSpec spec = dev.spec();
        dev.close();
        std::atomic<bool> lock_free_during_recover{false};
        fmod.set_device_recover([&]() -> bool {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread([&fmod, done] {
                (void)fmod.active_channel_count();
                done->store(true);
            }).detach();
            for (int i = 0; i < 200 && !done->load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            lock_free_during_recover.store(done->load());
            return dev.open(spec);
        });
        expect(fmod.pump_once(1024U, 512U) == 1024U && dev.is_open() && fmod.device_recoveries() == 1U,
               "R6 FMOD: a closed output is reopened and filled by the next pump");
        expect(lock_free_during_recover.load(), "R6 FMOD: the reopen runs without the mixer lock");
        fmod.set_device_recover(nullptr);
    }
    // The time a reopen takes is no late mixer: the queue (the delay of every sound) stays as it was.
    {
        FmodSteam own(rt);
        wse::platform::CaptureAudioDevice out;
        std::atomic<bool> reopened{false};
        const wse::platform::AudioDeviceSpec spec{48000U, 2U};
        (void)out.open(spec);
        own.set_device_recover([&]() -> bool {
            std::this_thread::sleep_for(std::chrono::milliseconds(160));
            reopened.store(true);
            return out.open(spec);
        });
        own.set_audio_device(&out, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        out.close();
        for (int i = 0; i < 200 && !reopened.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        own.set_audio_device(nullptr, false);
        expect(reopened.load() && out.queued_frames() >= 4096U && out.queued_frames() < 8192U,
               "R6 FMOD: a slow reopen does not lengthen the sound queue");
    }

    expect(call("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {ch_3d}) == 0U, "R6 FMOD: stop channel");
    expect(call("?update@System@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {sys}) == 0U, "R6 FMOD: System::update");

    // Issue #14: WSE2 initializes FMOD with FMOD_INIT_3D_RIGHTHANDED (0x2) and Warband Z-up
    // coordinates (forward = +Y, up = +Z => right = forward x up = +X).
    expect(call("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z",
                {sys, 32U, kFmodInit3DRightHanded, 0U}) == 0U,
           "R6 FMOD issue14: System::init with FMOD_INIT_3D_RIGHTHANDED");
    float rh_fwd[3] = {0.0F, 1.0F, 0.0F};
    float rh_up[3] = {0.0F, 0.0F, 1.0F};
    expect(call("?set3DListenerAttributes@System@FMOD@@QEAA?AW4FMOD_RESULT@@HPEBUFMOD_VECTOR@@000@Z",
                {sys, 0U, reinterpret_cast<std::uintptr_t>(lpos), 0U,
                 reinterpret_cast<std::uintptr_t>(rh_fwd), reinterpret_cast<std::uintptr_t>(rh_up)}) == 0U,
           "R6 FMOD issue14: set3DListenerAttributes in right-handed Z-up frame");
    std::uint64_t ch_rh = 0U;
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_3d, 0U,
                 reinterpret_cast<std::uintptr_t>(&ch_rh)}) == 0U && ch_rh != 0U,
           "R6 FMOD issue14: playSound 3D right-handed");
    float rh_right_pos[3] = {1.5F, 0.0F, 0.0F};
    expect(call("?set3DAttributes@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@0@Z",
                {ch_rh, reinterpret_cast<std::uintptr_t>(rh_right_pos), 0U}) == 0U,
           "R6 FMOD issue14: set3DAttributes right (+X)");
    dev.clear();
    expect(fmod.pump_once(1024U, 512U) == 1024U, "R6 FMOD issue14: pump right-handed +X");
    expect(dev.rms_right() > dev.rms_left() * 2.0 && dev.rms_right() > 0.05,
           "R6 FMOD issue14: right-handed source on listener right (+X) pans to right speaker");
    float rh_left_pos[3] = {-1.5F, 0.0F, 0.0F};
    expect(call("?set3DAttributes@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEBUFMOD_VECTOR@@0@Z",
                {ch_rh, reinterpret_cast<std::uintptr_t>(rh_left_pos), 0U}) == 0U,
           "R6 FMOD issue14: set3DAttributes left (-X)");
    dev.clear();
    expect(fmod.pump_once(1024U, 512U) == 1024U, "R6 FMOD issue14: pump right-handed -X");
    expect(dev.rms_left() > dev.rms_right() * 2.0 && dev.rms_left() > 0.05,
           "R6 FMOD issue14: right-handed source on listener left (-X) pans to left speaker");
    expect(call("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {ch_rh}) == 0U, "R6 FMOD issue14: stop ch_rh");

    // C2: Missing sound file returns FMOD_ERR_FILE_NOTFOUND (23) so module->root fallback proceeds.
    const std::string missing_path = "Modules\\Native\\Sounds\\does_not_exist.ogg";
    std::uint64_t snd_missing = 0xDEADU;
    expect(call("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                {sys, reinterpret_cast<std::uintptr_t>(missing_path.c_str()), kFmod2D, 0U,
                 reinterpret_cast<std::uintptr_t>(&snd_missing)}) == kFmodErrFileNotFound && snd_missing == 0U,
           "R6 FMOD C2: missing file returns FMOD_ERR_FILE_NOTFOUND and zeroes out handle");

    // C3: Fixed channel pool (0..maxchannels-1), voice-cap eviction, and stale handle invalidation.
    expect(call("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {sys, 2U, 0U, 0U}) == 0U,
           "R6 FMOD C3: System::init with maxchannels=2");
    std::uint64_t c0 = 0, c1 = 0, c2 = 0;
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_stream, 0U,
                 reinterpret_cast<std::uintptr_t>(&c0)}) == 0U && c0 != 0U, "R6 FMOD C3: play slot 0");
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_stream, 0U,
                 reinterpret_cast<std::uintptr_t>(&c1)}) == 0U && c1 != 0U, "R6 FMOD C3: play slot 1");
    expect(call("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                {sys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd_stream, 0U,
                 reinterpret_cast<std::uintptr_t>(&c2)}) == 0U && c2 != 0U, "R6 FMOD C3: 3rd sound evicts oldest");
    std::int32_t idx2 = -1;
    expect(call("?getIndex@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z",
                {c2, reinterpret_cast<std::uintptr_t>(&idx2)}) == 0U && idx2 >= 0 && idx2 < 2,
           "R6 FMOD C3: Channel::getIndex stays within 0..maxchannels-1");
    std::uint8_t stale_playing = 1U;
    expect(call("?isPlaying@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEA_N@Z",
                {c0, reinterpret_cast<std::uintptr_t>(&stale_playing)}) == kFmodErrInvalidHandle,
           "R6 FMOD C3: evicted channel handle returns FMOD_ERR_INVALID_HANDLE");

    // Issue 18: a sound that ended, or was cut off, tells its owner before its channel goes to another
    // sound. An owner that kept the number moved that sound to itself, or stopped it.
    {
        Runtime crt;
        FmodSteam cfmod(crt);
        cfmod.read_file = [&](const std::string&, std::vector<std::uint8_t>& out) -> bool {
            out = hit_wav;
            return true;
        };
        cfmod.install();
        const FnRow rows[] = {{fmod_test::kEndCallbackVa, &fmod_test::end_callback}};
        crt.add_table(rows, 1);
        GuestStack cstack(128 * 1024);
        CpuState cs{};
        cstack.prepare(cs);
        crt.attach(cs);
        fmod_test::rt = &crt;
        const auto ccall = [&](const char* name, std::initializer_list<std::uint64_t> args) {
            return u32_test::call(crt, cs, "fmodex64.dll", name, args);
        };
        std::uint64_t csys = 0, snd = 0;
        (void)ccall("FMOD_System_Create", {reinterpret_cast<std::uintptr_t>(&csys)});
        (void)ccall("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {csys, 1U, 0U, 0U});
        (void)ccall("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                    {csys, reinterpret_cast<std::uintptr_t>("Sounds/hit.wav"), kFmod2D | kFmodLoopOff, 0U,
                     reinterpret_cast<std::uintptr_t>(&snd)});
        const auto play = [&](std::int32_t* owner) {
            std::uint64_t ch = 0;
            (void)ccall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                        {csys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd, 1U,
                         reinterpret_cast<std::uintptr_t>(&ch)});
            (void)ccall("?getIndex@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z", {ch, reinterpret_cast<std::uintptr_t>(owner)});
            (void)ccall("?setUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAX@Z", {ch, reinterpret_cast<std::uintptr_t>(owner)});
            (void)ccall("?setCallback@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@P6A?AW43@PEAUFMOD_CHANNEL@@W4FMOD_CHANNEL_CALLBACKTYPE@@PEAX2@Z@Z",
                        {ch, fmod_test::kEndCallbackVa});
            (void)ccall("?setPaused@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z", {ch, 0U});
        };
        std::int32_t first = -1, second = -1, third = -1;
        play(&first);
        std::vector<float> out;
        cfmod.mix_frames(4096U, out);
        cfmod.mix_frames(4096U, out);  // the 4,800 frame sound has ended
        const bool had = first == 0;
        play(&second);
        expect(had && first == -1 && second == 0, "FMOD: a sound that ended lets go of its channel before the next one gets it");
        play(&third);
        expect(second == -1 && third == 0, "FMOD: a sound cut off for another lets go of its channel");
        play(&third);
        expect(third == 0, "FMOD: an owner whose own sound was cut off for its next one has the new number");
        fmod_test::rt = nullptr;
    }

    // Issue 18: on the phone's own speaker the mix leaves out deep bass, and only that.
    {
        const auto level = [](float hz, bool speaker) {
            const std::vector<std::uint8_t> wav = make_test_wav_pcm16(48000U, 48000U, hz);
            Runtime brt;
            FmodSteam bfmod(brt);
            bfmod.read_file = [&](const std::string&, std::vector<std::uint8_t>& out) -> bool {
                out = wav;
                return true;
            };
            bfmod.install();
            GuestStack bstack(128 * 1024);
            CpuState bs{};
            bstack.prepare(bs);
            brt.attach(bs);
            const auto bcall = [&](const char* name, std::initializer_list<std::uint64_t> args) {
                (void)u32_test::call(brt, bs, "fmodex64.dll", name, args);
            };
            std::uint64_t bsys = 0, snd = 0, ch = 0;
            bcall("FMOD_System_Create", {reinterpret_cast<std::uintptr_t>(&bsys)});
            bcall("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {bsys, 16U, 0U, 0U});
            bcall("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                  {bsys, reinterpret_cast<std::uintptr_t>("Sounds/hit.wav"), kFmod2D | kFmodLoopOff, 0U,
                   reinterpret_cast<std::uintptr_t>(&snd)});
            bcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                  {bsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd, 0U,
                   reinterpret_cast<std::uintptr_t>(&ch)});
            FmodSteam::phone_speaker().store(speaker, std::memory_order_relaxed);
            std::vector<float> out;
            float peak = 0.0F;
            for (int block = 0; block < 80; ++block) {
                bfmod.mix_frames(512U, out);
                for (const float v : out) peak = block >= 40 ? std::max(peak, std::fabs(v)) : 0.0F;  // settled
            }
            FmodSteam::phone_speaker().store(false, std::memory_order_relaxed);
            return peak;
        };
        const float bass = level(35.0F, false), bass_cut = level(35.0F, true);
        const float tone = level(440.0F, false), tone_cut = level(440.0F, true);
        expect(bass > 0.1F && bass_cut < bass * 0.15F && tone > 0.1F && std::fabs(tone_cut - tone) < tone * 0.02F,
               "phone speaker: 35 Hz is cut, 440 Hz stays, and other outputs keep both");
    }

    // Issue 18: the game starts a looping stream (the rain) again and again before it learns the
    // first one's channel. Only the newest copy for the same game variable may keep playing.
    {
        const std::vector<std::uint8_t> rain = make_test_wav_pcm16(48000U, 9600U, 220.0F);
        Runtime rrt;
        FmodSteam rfmod(rrt);
        rfmod.read_file = [&](const std::string&, std::vector<std::uint8_t>& out) -> bool {
            out = rain;
            return true;
        };
        wse::platform::CaptureAudioDevice rdev;
        expect(rdev.open(wse::platform::AudioDeviceSpec{48000U, 2U}), "rain FMOD: open device");
        rfmod.set_audio_device(&rdev, false);
        rfmod.install();
        GuestStack rstack(128 * 1024);
        CpuState rs{};
        rstack.prepare(rs);
        rrt.attach(rs);
        auto rcall = [&](const char* name, std::initializer_list<std::uint64_t> args) -> std::uint64_t {
            return u32_test::call(rrt, rs, "fmodex64.dll", name, args);
        };
        std::uint64_t rsys = 0;
        (void)rcall("FMOD_System_Create", {reinterpret_cast<std::uintptr_t>(&rsys)});
        (void)rcall("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {rsys, 16U, 0U, 0U});
        std::int32_t rain_var = -1, other_var = -1;
        auto start = [&](std::int32_t* var) {
            std::uint64_t snd = 0, ch = 0;
            (void)rcall("?createStream@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                        {rsys, reinterpret_cast<std::uintptr_t>("Sounds/rain_1.wav"), 0x080100C0U, 0U,
                         reinterpret_cast<std::uintptr_t>(&snd)});
            (void)rcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                        {rsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), snd, 1U,
                         reinterpret_cast<std::uintptr_t>(&ch)});
            (void)rcall("?setMode@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@I@Z", {ch, kFmodLoopNormal | kFmod2D});
            (void)rcall("?setUserData@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEAX@Z",
                        {ch, reinterpret_cast<std::uintptr_t>(var)});
            (void)rcall("?setPaused@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@_N@Z", {ch, 0U});
            return ch;
        };
        auto playing_now = [&] {
            std::int32_t n = 0;
            (void)rcall("?getChannelsPlaying@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEAH@Z",
                        {rsys, reinterpret_cast<std::uintptr_t>(&n)});
            return n;
        };
        const std::int64_t live0 = FmodSteam::sound_bytes_live().load(std::memory_order_relaxed);
        std::uint64_t last = 0;
        for (int i = 0; i < 40; ++i) last = start(&rain_var);
        std::uint8_t newest_playing = 0;
        (void)rcall("?isPlaying@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@PEA_N@Z",
                    {last, reinterpret_cast<std::uintptr_t>(&newest_playing)});
        expect(playing_now() == 1 && newest_playing == 1U, "rain FMOD: 40 starts leave only the newest copy playing");
        expect(FmodSteam::sound_bytes_live().load(std::memory_order_relaxed) - live0 ==
                   static_cast<std::int64_t>(rain.size()),
               "rain FMOD: the replaced copies hold no file bytes");
        (void)start(&other_var);
        expect(playing_now() == 2, "rain FMOD: the same file for another game variable plays on");
        // `play_sound` in scripts: an older copy, whose number a script may have kept, plays on.
        rfmod.superseded_within = std::chrono::milliseconds(-1);
        const std::uint64_t later = start(&rain_var);
        expect(playing_now() == 3, "rain FMOD: a copy started long before plays on");
        (void)rcall("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {later});
        // The report's sound mix line: three copies in step, each at 71% per side (mono, centred), add
        // up past full scale. The stopped copy never played a block, so it leaves no fade-out.
        std::int32_t third_var = -1;
        (void)start(&third_var);
        (void)FmodSteam::take_mix_stats();
        (void)rfmod.pump_once(1024U, 512U);
        const FmodSteam::MixStats mix = FmodSteam::take_mix_stats();
        expect(mix.frames == 1024U && mix.peak > 1.2F && mix.peak < 1.5F && mix.over > 0U && mix.squashed > mix.over &&
                   mix.bad == 0U && mix.max_playing == 3U && mix.max_audible == 3U && mix.refused == 0U,
               "FMOD mix stats: an overloaded mix is measured before the soft clipper");
        expect(mix.loudest == "rain_1.wav x3 vol=2.12 speed=100%", "FMOD mix stats: the loudest moment names its sounds");
        expect(FmodSteam::take_mix_stats().frames == 0U, "FMOD mix stats: taking them starts a new count");
    }

    // Lazy file-backed sound loading: unplayed file-backed WAV/stream sounds hold zero RAM after
    // createSound/createStream while reporting exact lengths, and produce bit-identical PCM mix
    // output compared to FMOD_OPENMEMORY eager loading.
    {
        const std::vector<std::uint8_t> tone = make_test_wav_pcm16(48000U, 2400U, 330.0F);
        int tone_reads = 0;
        bool slow_next_read = false;
        std::string slow_logged_name;
        std::uint64_t slow_logged_ns = 0U;
        std::size_t slow_logged_bytes = 0U;
        int slow_log_count = 0;
        Runtime lrt;
        FmodSteam lfmod(lrt);
        lfmod.read_file = [&](const std::string& path, std::vector<std::uint8_t>& out) -> bool {
            if (path == "Sounds/lazy_tone.wav" || path == "Music/lazy_stream.wav" || path == "Sounds/slow_tone.wav") {
                ++tone_reads;
                if (slow_next_read && path == "Sounds/slow_tone.wav") {
                    std::this_thread::sleep_for(std::chrono::milliseconds(6));
                }
                out = tone;
                return true;
            }
            return false;
        };
        lfmod.on_slow_read = [&](const std::string& name, std::uint64_t read_ns, std::size_t bytes) {
            ++slow_log_count;
            slow_logged_name = name;
            slow_logged_ns = read_ns;
            slow_logged_bytes = bytes;
        };
        wse::platform::CaptureAudioDevice ldev;
        expect(ldev.open(wse::platform::AudioDeviceSpec{48000U, 2U}), "lazy FMOD: open CaptureAudioDevice");
        lfmod.set_audio_device(&ldev, false);
        lfmod.install();

        GuestStack lstack(128 * 1024);
        CpuState ls{};
        lstack.prepare(ls);
        lrt.attach(ls);
        auto lcall = [&](const char* name, std::initializer_list<std::uint64_t> args) -> std::uint64_t {
            return u32_test::call(lrt, ls, "fmodex64.dll", name, args);
        };
        std::uint64_t lsys = 0;
        expect(lcall("FMOD_System_Create", {reinterpret_cast<std::uintptr_t>(&lsys)}) == 0U, "lazy FMOD: create");
        expect(lcall("?init@System@FMOD@@QEAA?AW4FMOD_RESULT@@HIPEAX@Z", {lsys, 8U, 0U, 0U}) == 0U, "lazy FMOD: init");

        const std::int64_t bytes_before = FmodSteam::sound_bytes_live().load(std::memory_order_relaxed);
        std::uint64_t s_wav = 0, s_str = 0;
        const char* p_wav = "Sounds/lazy_tone.wav";
        const char* p_str = "Music/lazy_stream.wav";
        expect(lcall("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                     {lsys, reinterpret_cast<std::uintptr_t>(p_wav), kFmod2D | kFmodLoopOff, 0U,
                      reinterpret_cast<std::uintptr_t>(&s_wav)}) == 0U && s_wav != 0U,
               "lazy FMOD: createSound WAV");
        expect(lcall("?createStream@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                     {lsys, reinterpret_cast<std::uintptr_t>(p_str), kFmod2D | kFmodLoopOff, 0U,
                      reinterpret_cast<std::uintptr_t>(&s_str)}) == 0U && s_str != 0U,
               "lazy FMOD: createStream WAV");
        auto& lstats = FmodSteam::load_stats();
        const std::uint64_t reads_before_play = lstats.play_reads.load(std::memory_order_relaxed);
        const std::int64_t bytes_after_create = FmodSteam::sound_bytes_live().load(std::memory_order_relaxed);
        expect(bytes_after_create == bytes_before,
               "lazy FMOD: unplayed file-backed WAV and stream hold 0 bytes in sound_bytes_live");

        std::uint32_t w_ms = 0U, w_pcm = 0U, st_pcm = 0U;
        expect(lcall("?getLength@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z",
                     {s_wav, reinterpret_cast<std::uintptr_t>(&w_ms), kFmodTimeUnitMs}) == 0U && w_ms == 50U,
               "lazy FMOD: getLength ms exact before first play");
        expect(lcall("?getLength@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z",
                     {s_wav, reinterpret_cast<std::uintptr_t>(&w_pcm), kFmodTimeUnitPcm}) == 0U && w_pcm == 2400U,
               "lazy FMOD: getLength pcm exact before first play");
        expect(lcall("?getLength@Sound@FMOD@@QEAA?AW4FMOD_RESULT@@PEAII@Z",
                     {s_str, reinterpret_cast<std::uintptr_t>(&st_pcm), kFmodTimeUnitPcm}) == 0U && st_pcm == 2400U,
               "lazy FMOD: stream getLength pcm exact before first play");

        // Compare lazy file-backed WAV mix bit-for-bit against FMOD_OPENMEMORY eager copy whose
        // guest buffer is wiped immediately after createSound.
        std::vector<std::uint8_t> mem_copy = tone;
        struct {
            std::uint32_t cbsize;
            std::uint32_t length;
        } exinfo{sizeof(exinfo), static_cast<std::uint32_t>(mem_copy.size())};
        std::uint64_t s_mem = 0;
        expect(lcall("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                     {lsys, reinterpret_cast<std::uintptr_t>(mem_copy.data()), kFmod2D | kFmodLoopOff | kFmodOpenMemory,
                      reinterpret_cast<std::uintptr_t>(&exinfo), reinterpret_cast<std::uintptr_t>(&s_mem)}) == 0U &&
                   s_mem != 0U,
               "lazy FMOD: FMOD_OPENMEMORY createSound");
        std::fill(mem_copy.begin(), mem_copy.end(), 0U);

        std::uint64_t ch_mem = 0, ch_lazy = 0, ch_str = 0;
        expect(lcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                     {lsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), s_mem, 0U,
                      reinterpret_cast<std::uintptr_t>(&ch_mem)}) == 0U,
               "lazy FMOD: play memory sound");
        expect(lfmod.pump_once(1024U, 512U) == 1024U, "lazy FMOD: pump memory sound");
        const std::vector<float> ref_mix = ldev.captured_samples();
        expect(lcall("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {ch_mem}) == 0U, "lazy FMOD: stop memory");
        ldev.clear();
        // A sound cut short fades out over the next 256 frames, then there is silence.
        expect(lfmod.pump_once(1024U, 512U) == 1024U, "lazy FMOD: pump after stop");
        const std::vector<float> fade = ldev.captured_samples();
        const auto loudest_in = [&fade](std::size_t from, std::size_t to) {
            float top = 0.0F;
            for (std::size_t i = from * 2U; i < std::min(to * 2U, fade.size()); ++i) top = std::max(top, std::fabs(fade[i]));
            return top;
        };
        expect(fade.size() == 2048U && loudest_in(0U, 128U) > 0.05F && loudest_in(248U, 256U) < 0.03F &&
                   loudest_in(256U, 1024U) == 0.0F,
               "FMOD stop: the sound fades out instead of being cut");
        ldev.clear();

        expect(lcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                     {lsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), s_wav, 0U,
                      reinterpret_cast<std::uintptr_t>(&ch_lazy)}) == 0U,
               "lazy FMOD: play lazy WAV");
        expect(lfmod.pump_once(1024U, 512U) == 1024U, "lazy FMOD: pump lazy WAV");
        const std::vector<float> lazy_mix = ldev.captured_samples();
        expect(lazy_mix == ref_mix && !ref_mix.empty() && ldev.rms_left() > 0.05,
               "lazy FMOD: lazy WAV mix is bit-identical to eager FMOD_OPENMEMORY mix");
        expect(lcall("?stop@Channel@FMOD@@QEAA?AW4FMOD_RESULT@@XZ", {ch_lazy}) == 0U, "lazy FMOD: stop lazy WAV");
        ldev.clear();

        expect(lcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                     {lsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), s_str, 0U,
                      reinterpret_cast<std::uintptr_t>(&ch_str)}) == 0U,
               "lazy FMOD: play lazy stream");
        expect(lfmod.pump_once(1024U, 512U) == 1024U && ldev.rms_left() > 0.05,
               "lazy FMOD: lazy stream loads on first play and mixes audio");
        expect(tone_reads == 4, "lazy FMOD: 2 header probes + 2 first-play reloads");
        expect(lstats.play_reads.load(std::memory_order_relaxed) == reads_before_play + 2U,
               "lazy FMOD: first-play read counter tracks lazy reloads");
        expect(slow_log_count == 0, "lazy FMOD: fast first-play reads do not trigger slow-read log");

        // Slow first-play read (> 5 ms) updates play_read_max_ns and triggers on_slow_read callback.
        std::uint64_t s_slow = 0, ch_slow = 0;
        const char* p_slow = "Sounds/slow_tone.wav";
        expect(lcall("?createSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@PEBDIPEAUFMOD_CREATESOUNDEXINFO@@PEAPEAVSound@2@@Z",
                     {lsys, reinterpret_cast<std::uintptr_t>(p_slow), kFmod2D | kFmodLoopOff, 0U,
                      reinterpret_cast<std::uintptr_t>(&s_slow)}) == 0U && s_slow != 0U,
               "lazy FMOD: createSound slow WAV");
        slow_next_read = true;
        lstats.play_read_max_ns.store(0U, std::memory_order_relaxed);
        expect(lcall("?playSound@System@FMOD@@QEAA?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PEAVSound@2@_NPEAPEAVChannel@2@@Z",
                     {lsys, static_cast<std::uint64_t>(static_cast<std::int64_t>(-1)), s_slow, 0U,
                      reinterpret_cast<std::uintptr_t>(&ch_slow)}) == 0U,
               "lazy FMOD: play slow WAV");
        expect(slow_log_count == 1 && slow_logged_name == "Sounds/slow_tone.wav" &&
                   slow_logged_bytes == tone.size() && slow_logged_ns >= FmodSteam::kSlowReadLogNs &&
                   lstats.play_read_max_ns.load(std::memory_order_relaxed) >= FmodSteam::kSlowReadLogNs &&
                   lstats.play_reads.load(std::memory_order_relaxed) == reads_before_play + 3U,
               "lazy FMOD: slow first-play read (>5 ms) is counted and reported via on_slow_read");
    }

    // H7: Unpositioned 3D sound does NOT trigger haptics until set3DAttributes supplies position,
    // and man_grunt / distant man_hit do not false-fire "when you are hit".
    CombatHapticsClassifier hc(CombatHapticsSettings{true, true, false, 60, 3.8F, 0U});
    expect(hc.evaluate("man_grunt_1.ogg", true, 0.2F, 1.0F, 100U).kind == CombatHapticKind::none,
           "R6 Haptics H7: man_grunt is not classified as player_hit");
    expect(hc.evaluate("man_hit_1.ogg", true, 1.8F, 1.0F, 200U).kind == CombatHapticKind::none,
           "R6 Haptics H7: enemy man_hit at 1.8m does not fire when_hit-only");
    expect(hc.evaluate("man_hit_1.ogg", true, 0.4F, 1.0F, 300U).kind == CombatHapticKind::player_hit,
           "R6 Haptics H7: close man_hit at 0.4m fires player_hit");
}

void test_r6_input_shims_and_adaptive_touch() {
    using namespace wse::recomp;
    using namespace wse::recomp::shim;
    Runtime rt;
    RecompInputHub hub;
    hub.set_screen_size(2412, 1080);

    User32 u32(rt, DisplayConfig{2412, 1080});
    u32.input_hub = &hub;
    hub.set_window_msg_sink([&](std::uint32_t msg, std::uint64_t wp, std::uint64_t lp) {
        (void)u32.post_to_main(msg, wp, lp);
    });
    u32.install();

    D3d9 d3d(rt);
    d3d.input_hub = &hub;
    d3d.install();

    SystemDlls sys(rt);
    sys.input_hub = &hub;
    sys.install();

    // 1. DirectInput 8 keyboard & mouse devices
    const FnRow u32_rows[] = {{u32_test::kProcVa, &u32_test::wndproc}};
    rt.add_table(u32_rows, 1);
    GuestStack com_stack(128 * 1024);
    CpuState com_s{};
    com_stack.prepare(com_s);
    rt.attach(com_s);
    alignas(16) static std::uint8_t r6_teb[0x2000]{};
    com_s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(r6_teb));
    namespace ci = wse::recomp::com;

    auto call_imp = [&](const char* dll, const char* name, std::initializer_list<std::uint64_t> args) -> std::uint64_t {
        return u32_test::call(rt, com_s, dll, name, args);
    };

    std::uint64_t di = 0, kbd = 0, mouse = 0;
    expect(call_imp("DINPUT8.dll", "DirectInput8Create",
                    {0U, 0x0800U, reinterpret_cast<std::uintptr_t>(ci::kIDirectInput8A.iid),
                     reinterpret_cast<std::uintptr_t>(&di), 0U}) == 0U && di != 0U,
           "R6 DInput: DirectInput8Create");
    const std::uint32_t guid_kbd[4] = {0x6F1D2B61U, 0U, 0U, 0U};
    const std::uint32_t guid_mouse[4] = {0x6F1D2B60U, 0U, 0U, 0U};
    expect(d3d_test::com(com_s, di, ci::kIDirectInput8A, "CreateDevice",
                         {reinterpret_cast<std::uintptr_t>(guid_kbd), reinterpret_cast<std::uintptr_t>(&kbd), 0U}) == 0U && kbd != 0U,
           "R6 DInput: CreateDevice keyboard");
    expect(d3d_test::com(com_s, di, ci::kIDirectInput8A, "CreateDevice",
                         {reinterpret_cast<std::uintptr_t>(guid_mouse), reinterpret_cast<std::uintptr_t>(&mouse), 0U}) == 0U && mouse != 0U,
           "R6 DInput: CreateDevice mouse");

    hub.inject_key(dik::kW, true);
    hub.inject_mouse_delta(14, -9);
    hub.inject_mouse_button(0, true);

    std::uint8_t kstate[256]{};
    expect(d3d_test::com(com_s, kbd, ci::kIDirectInputDevice8A, "GetDeviceState",
                         {256U, reinterpret_cast<std::uintptr_t>(kstate)}) == 0U && kstate[dik::kW] == 0x80U,
           "R6 DInput: keyboard GetDeviceState reads DIK_W");

    std::uint8_t dod[24 * 4]{};
    std::uint32_t dod_n = 4U;
    expect(d3d_test::com(com_s, kbd, ci::kIDirectInputDevice8A, "GetDeviceData",
                         {24U, reinterpret_cast<std::uintptr_t>(dod), reinterpret_cast<std::uintptr_t>(&dod_n), 0U}) == 0U &&
               dod_n == 1U,
           "R6 DInput: keyboard GetDeviceData returns 1 buffered event");

    std::uint8_t mstate[20]{};
    expect(d3d_test::com(com_s, mouse, ci::kIDirectInputDevice8A, "GetDeviceState",
                         {20U, reinterpret_cast<std::uintptr_t>(mstate)}) == 0U, "R6 DInput: mouse GetDeviceState");
    std::int32_t lx = 0, ly = 0;
    std::memcpy(&lx, mstate + 0U, 4U);
    std::memcpy(&ly, mstate + 4U, 4U);
    expect(lx == 14 && ly == -9 && mstate[12] == 0x80U, "R6 DInput: mouse deltas and LMB match");

    // 2. XInput 1.3 + overlay auto-hide on gamepad
    std::uint8_t xstate[16]{};
    expect(call_imp("XINPUT1_3.dll", "#2", {0U, reinterpret_cast<std::uintptr_t>(xstate)}) == kErrorDeviceNotConnected,
           "R6 XInput: disconnected before pad connects");
    XInputPadState pad{};
    pad.connected = true;
    pad.buttons = 0x1000U;  // A
    pad.left_trigger = 200U;
    pad.thumb_lx = 16000;
    hub.update_gamepad(0U, pad);
    expect(call_imp("XINPUT1_3.dll", "#2", {0U, reinterpret_cast<std::uintptr_t>(xstate)}) == 0U,
           "R6 XInput: connected returns ERROR_SUCCESS");
    std::uint16_t xb = 0U;
    std::int16_t xlx = 0;
    std::memcpy(&xb, xstate + 4U, 2U);
    std::memcpy(&xlx, xstate + 8U, 2U);
    // The hub turns the pad into keys and mouse, so the game's own controller keys see it at rest.
    expect(xb == 0U && xstate[6] == 0U && xlx == 0, "R6 XInput: translated pad reads as connected and at rest");

    wse::platform::GeometryFrame ov_frame;
    // Controller mode draws no touch buttons: at most the controller cursor (4 triangles).
    expect(!hub.build_overlay_geometry(ov_frame, 2412U, 1080U) || ov_frame.vertices.size() <= 12U,
           "R6 Touch UX: gamepad activity auto-hides touch overlay");

    // 3. Touch brings overlay back + two-phase menu tap + WM_CHAR injection
    hub.on_show_cursor(true);
    hub.on_touch_event(1, 0, 1200.0F, 540.0F);
    expect(hub.build_overlay_geometry(ov_frame, 2412U, 1080U) && !ov_frame.vertices.empty(),
           "R6 Touch UX: touch restores procedural overlay geometry");
    std::int32_t pt[2]{};
    expect(call_imp("USER32.dll", "GetCursorPos", {reinterpret_cast<std::uintptr_t>(pt)}) == 1U &&
               pt[0] == 1200 && pt[1] == 540,
           "R6 Touch UX: first phase moves GetCursorPos to tapped coordinates");

    // Create a window and test WM_CHAR delivery from soft keyboard.
    const std::u16string wcls = u"WseR6Test";
    alignas(8) std::uint8_t wc[80]{};
    const std::uint32_t wc_sz = 80U;
    std::memcpy(wc, &wc_sz, 4U);
    std::memcpy(wc + 8U, &u32_test::kProcVa, 8U);
    const auto cls_ptr = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(wcls.c_str()));
    std::memcpy(wc + 64U, &cls_ptr, 8U);
    (void)call_imp("USER32.dll", "RegisterClassExW", {reinterpret_cast<std::uintptr_t>(wc)});
    const std::uint64_t hwnd = call_imp("USER32.dll", "CreateWindowExW", {0U, cls_ptr, 0U, 0U, 0U, 0U, 800U, 600U, 0U, 0U, 0U, 0U});
    expect(hwnd != 0U, "R6 USER32: window created for WM_CHAR test");

    hub.inject_text_utf8("Hi");
    std::uint8_t msg_buf[48]{};
    expect(call_imp("USER32.dll", "PeekMessageW", {reinterpret_cast<std::uintptr_t>(msg_buf), hwnd, 0U, 0U, kPmRemove}) == 1U,
           "R6 USER32: PeekMessageW pops injected WM_CHAR 'H'");
    std::uint32_t msg_id = 0U;
    std::uint64_t msg_wp = 0U;
    std::memcpy(&msg_id, msg_buf + 8U, 4U);
    std::memcpy(&msg_wp, msg_buf + 16U, 8U);
    expect(msg_id == kWmChar && msg_wp == static_cast<std::uint64_t>('H'), "R6 USER32: WM_CHAR carries 'H'");

    // 4. Adaptive within-battle context gating & multi-variant `use` icon
    hub.on_show_cursor(false);
    expect(hub.current_scene() == TouchScene::battle, "R6 Scene: ShowCursor(FALSE) switches to Battle");
    BattleContextFlags bctx{};
    bctx.known_mask = BattleContextFlags::kDismount | BattleContextFlags::kCrouchAllowed | BattleContextFlags::kMultiplayer;
    bctx.value_mask = BattleContextFlags::kDismount;  // riding + stopped => dismount variant, crouch off, mp off
    hub.set_battle_context(bctx);
    const auto vis = hub.visible_buttons_snapshot();
    bool saw_dismount_use = false;
    bool saw_crouch = false;
    for (const auto& b : vis) {
        if (b.id == "use" && b.icon == wse::platform::TouchIconId::horse_dismount) saw_dismount_use = true;
        if (b.id == "crouch") saw_crouch = true;
    }
    expect(saw_dismount_use && !saw_crouch, "R6 Battle UX: Use switches to Dismount icon and hides disabled Crouch");

    // 5. Context-aware Cheats menu: hidden when off, shown in every area when cheats are on
    hub.set_cheats_enabled(false);
    auto has_id = [](const std::vector<TouchButtonSpec>& v, std::string_view id) {
        for (const auto& b : v) {
            if (b.id == id) return true;
        }
        return false;
    };
    expect(!has_id(hub.visible_buttons_snapshot(), "cheat_menu"), "R6 Cheats: hidden when cheats are off");
    hub.set_cheats_enabled(true, true);
    expect(has_id(hub.visible_buttons_snapshot(), "cheat_heal") &&
               has_id(hub.visible_buttons_snapshot(), "cheat_ko_all") &&
               !has_id(hub.visible_buttons_snapshot(), "cheat_gold"),
           "R6 Cheats: Battle shows Heal/KO All and hides Trade-only Gold cheat");
    hub.set_inferred_scene(TouchScene::trade);
    expect(has_id(hub.visible_buttons_snapshot(), "cheat_gold") &&
               has_id(hub.visible_buttons_snapshot(), "cheat_console_t") &&
               !has_id(hub.visible_buttons_snapshot(), "cheat_heal"),
           "R6 Cheats: Trade shows +1000 Gold & Console and hides Battle-only cheats");
    hub.set_inferred_scene(TouchScene::campaign_map);
    expect(has_id(hub.visible_buttons_snapshot(), "cheat_teleport") &&
               has_id(hub.visible_buttons_snapshot(), "cheat_reveal_map"),
           "R6 Cheats: Campaign Map shows Teleport & Reveal Map");

    // 6. Regression checks from independent review (M3, M4, H4, H5, H6, H9):
    // M3: GetDeviceData rejects invalid cbObjectData < 16 with E_INVALIDARG.
    std::uint32_t bad_n = 4U;
    expect(d3d_test::com(com_s, kbd, ci::kIDirectInputDevice8A, "GetDeviceData",
                         {8U, reinterpret_cast<std::uintptr_t>(dod), reinterpret_cast<std::uintptr_t>(&bad_n), 0U}) ==
               0x80070057U,
           "R6 DInput M3: GetDeviceData rejects cbObjectData < 16");

    // M4: XInputEnable(FALSE) returns ERROR_SUCCESS with neutral zeroed state (not ERROR_DEVICE_NOT_CONNECTED).
    call_imp("XINPUT1_3.dll", "#5", {0U});
    std::memset(xstate, 0xFF, sizeof(xstate));
    expect(call_imp("XINPUT1_3.dll", "#2", {0U, reinterpret_cast<std::uintptr_t>(xstate)}) == 0U,
           "R6 XInput M4: XInputEnable(FALSE) still returns ERROR_SUCCESS for connected pad");
    std::uint16_t neutral_b = 0xFFFFU;
    std::memcpy(&neutral_b, xstate + 4U, 2U);
    expect(neutral_b == 0U && xstate[6] == 0U, "R6 XInput M4: XInputEnable(FALSE) returns neutral buttons/triggers");
    call_imp("XINPUT1_3.dll", "#5", {1U});

    // H4: Dialog vertical drag scrolls without firing an accidental LMB click.
    hub.set_inferred_scene(TouchScene::dialog);
    hub.on_touch_event(10, 0, 1200.0F, 500.0F);
    hub.tick_frame();
    std::memset(mstate, 0, sizeof(mstate));
    (void)d3d_test::com(com_s, mouse, ci::kIDirectInputDevice8A, "GetDeviceState",
                        {20U, reinterpret_cast<std::uintptr_t>(mstate)});
    expect(mstate[12] == 0U, "R6 Touch UX H4: Dialog touch-down defers LMB until lift");
    hub.on_touch_event(10, 2, 1200.0F, 580.0F);
    hub.on_touch_event(10, 1, 1200.0F, 580.0F);
    hub.tick_frame();
    (void)d3d_test::com(com_s, mouse, ci::kIDirectInputDevice8A, "GetDeviceState",
                        {20U, reinterpret_cast<std::uintptr_t>(mstate)});
    expect(mstate[12] == 0U, "R6 Touch UX H4: Dialog list scroll suppresses accidental click on lift");

    // H6: Sub-pixel gyro aiming accumulates fractional deltas instead of rounding to 0 at 200 Hz.
    auto gcfg = hub.config();
    gcfg.gyro_enabled = true;
    gcfg.aim_hold = false;
    hub.set_config(gcfg);
    hub.on_show_cursor(false);
    // Tap Zoom button to activate zoom_active_.
    for (const auto& b : hub.visible_buttons_snapshot()) {
        if (b.id == "zoom") {
            hub.on_touch_event(20, 0, b.nx * 2412.0F, b.ny * 1080.0F);
            hub.on_touch_event(20, 1, b.nx * 2412.0F, b.ny * 1080.0F);
            break;
        }
    }
    // Drain prior mouse deltas, then feed 20 small 5 ms gyro samples (each < 1 px individually).
    (void)d3d_test::com(com_s, mouse, ci::kIDirectInputDevice8A, "GetDeviceState",
                        {20U, reinterpret_cast<std::uintptr_t>(mstate)});
    for (int i = 0; i < 20; ++i) {
        hub.on_gyro_sample(0.35F, 0.0F, 0.005F, false);
    }
    (void)d3d_test::com(com_s, mouse, ci::kIDirectInputDevice8A, "GetDeviceState",
                        {20U, reinterpret_cast<std::uintptr_t>(mstate)});
    std::int32_t gdx = 0;
    std::memcpy(&gdx, mstate + 0U, 4U);
    expect(gdx != 0, "R6 Gyro H6: sub-pixel 200 Hz gyro samples accumulate non-zero yaw delta");

    // H5: release_all clears held movement & modifiers cleanly.
    hub.release_all();
    (void)d3d_test::com(com_s, kbd, ci::kIDirectInputDevice8A, "GetDeviceState",
                        {256U, reinterpret_cast<std::uintptr_t>(kstate)});
    expect(kstate[dik::kLShift] == 0U && kstate[dik::kLCtrl] == 0U,
           "R6 Touch UX H5: release_all clears latched/held modifier keys");

    // 7. Decluttered minimal battle HUD + radial orders/weapon flick + forgiving 2-frame tap:
    {
        RecompInputHub mhub;
        mhub.set_screen_size(2412, 1080);
        mhub.set_surface_size(2412, 1080);
        mhub.on_show_cursor(false);
        const auto battle_vis = mhub.visible_buttons_snapshot();
        expect(battle_vis.size() <= 11U,
               "R6 Minimal Battle HUD: default battle screen stays uncluttered (<= 11 buttons)");

        // The "Mods" toggle follows detection, which the app always runs: hidden with no mod
        // buttons, shown with one.
        {
            RecompInputHub dhub;
            dhub.set_screen_size(2412, 1080);
            dhub.set_surface_size(2412, 1080);
            dhub.on_show_cursor(false);
            auto has_mod_menu = [&dhub] {
                for (const auto& b : dhub.visible_buttons_snapshot()) {
                    if (b.id == "mod_menu") return true;
                }
                return false;
            };
            dhub.apply_detected_mod_controls(wse::platform::DetectedModControls{});
            expect(!has_mod_menu(), "R6 Minimal Battle HUD: no detected mod buttons, no Mods toggle");
            wse::platform::DetectedModControls one;
            wse::platform::DetectedModButton whistle;
            whistle.id = "mod_whistle";
            whistle.label = "Whistle";
            whistle.dik_code = dik::kV;
            one.buttons.push_back(whistle);
            dhub.apply_detected_mod_controls(one);
            expect(has_mod_menu(), "R6 Minimal Battle HUD: one detected mod button shows the Mods toggle");
            // The controls editor closed without a saved layout, or its Reset.
            const std::string with_mod = dhub.export_layout_json();
            dhub.reset_layout_to_defaults();
            expect(has_mod_menu() && dhub.export_layout_json() == with_mod && with_mod.find("\"mod_whistle\"") != std::string::npos,
                   "Mod buttons: a reset layout keeps the mod's own buttons");
            expect(dhub.import_layout_json(R"({"buttons":{"mod_whistle":[0.5,0.5,0.1,1]}})") && dhub.export_layout_json() != with_mod,
                   "Mod buttons: a layout moves one");
            dhub.reset_layout_to_defaults();
            dhub.apply_detected_mod_controls(one);
            expect(dhub.export_layout_json() == with_mod, "Mod buttons: a reset forgets the old layout");
        }

        // Buttons the player adds in the controls editor, with a key of their choice (issue 19).
        {
            RecompInputHub uk;
            uk.set_screen_size(2412, 1080);
            uk.set_surface_size(2412, 1080);
            uk.on_show_cursor(false);
            const std::size_t before = uk.visible_buttons_snapshot().size();
            const std::string layout =
                R"({"version":2,"buttons":{"user_key_1":[0.5,0.3,0.1,1],"user_key_2":[0.6,0.3,0.1,1],)"
                R"("user_key_3":[0.4,0.3,0.1,1]},"meta":{"attack":{"label":"a \"user_key_9\": b"},)"
                R"("user_key_1":{"label":"Troops","icon":"star","dik":14,"scene":"battle"},)"
                R"("user_key_2":{"label":"Combo","icon":"star","dik":48,"scene":"battle","ctrl":1},)"
                R"("user_key_3":{"label":"Map","icon":"star","dik":50,"scene":"campaign_map"},)"
                R"("user_key_4":{"label":"No key"}}})";
            expect(uk.import_layout_json(layout), "User touch buttons: layout imports");
            auto find = [&uk](std::string_view id) {
                for (const auto& b : uk.visible_buttons_snapshot()) {
                    if (b.id == id) return b;
                }
                return TouchButtonSpec{};
            };
            expect(uk.visible_buttons_snapshot().size() == before + 2U,
                   "User touch buttons: only the battle ones show in battle, and one without a key is skipped");
            expect(find("user_key_1").label == "Troops" && find("user_key_1").dik_code == dik::kBackspace,
                   "User touch buttons: name and key come from the layout");
            std::uint8_t ks[256]{};
            uk.on_touch_event(5, 0, 0.5F * 2412.0F, 0.3F * 1080.0F);
            uk.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect(ks[dik::kBackspace] == 0x80U, "User touch buttons: a press holds Backspace");
            uk.on_touch_event(5, 1, 0.5F * 2412.0F, 0.3F * 1080.0F);
            uk.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect(ks[dik::kBackspace] == 0U, "User touch buttons: lifting the finger releases it");
            uk.on_touch_event(6, 0, 0.6F * 2412.0F, 0.3F * 1080.0F);
            uk.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect(ks[48] == 0x80U && ks[dik::kLCtrl] == 0x80U, "User touch buttons: Ctrl combination");
            // A layout that no longer lists the held button releases its keys.
            const std::string saved = uk.export_layout_json();
            uk.import_layout_json(R"({"version":2,"buttons":{},"meta":{}})");
            uk.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect(ks[48] == 0U && ks[dik::kLCtrl] == 0U && uk.visible_buttons_snapshot().size() == before,
                   "User touch buttons: removing a held button releases its keys");
            uk.on_touch_event(6, 1, 0.6F * 2412.0F, 0.3F * 1080.0F);
            uk.import_layout_json(saved);
            expect(uk.export_layout_json() == saved && find("user_key_2").need_ctrl,
                   "User touch buttons: the in-game layout editor keeps them");
            uk.apply_detected_mod_controls(wse::platform::DetectedModControls{});
            expect(find("user_key_1").dik_code == dik::kBackspace,
                   "User touch buttons: still there after mod detection");

            // Backspace opens the troop overview: the game shows the cursor over the battle.
            const auto cursor_inside = [&uk] {
                int cx = 0;
                int cy = 0;
                uk.get_cursor_pos(cx, cy, false);
                return cx > 2412 / 50 && cx < 2412 - 2412 / 50 && cy > 1080 / 50 && cy < 1080 - 1080 / 50;
            };
            const auto ticks = [&uk](int n) {
                for (int i = 0; i < n; ++i) uk.tick_frame();
            };
            uk.set_inferred_scene(TouchScene::campaign_map);
            uk.set_inferred_scene(TouchScene::battle);
            uk.on_show_cursor(false);
            uk.set_inferred_scene(TouchScene::battle);
            uk.on_show_cursor(true);
            ticks(2);
            uk.set_inferred_scene(TouchScene::battle);
            ticks(10);
            expect(cursor_inside(), "Battle screen: opening it leaves the cursor off the edges, so the camera stays");
            uk.on_touch_event(7, 0, 3.0F, 1077.0F);
            ticks(4);
            uk.on_touch_event(7, 1, 3.0F, 1077.0F);
            ticks(12);
            expect(cursor_inside(), "Battle screen: a tap in the corner does not leave the cursor there");
            expect(find("user_key_1").dik_code == dik::kBackspace && find("attack").id.empty(),
                   "Battle screen: the player's own battle buttons stay, the others hide");
            uk.on_touch_event(8, 0, 0.5F * 2412.0F, 0.3F * 1080.0F);
            uk.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect(ks[dik::kBackspace] == 0x80U, "Battle screen: Backspace can be pressed again to close it");
            uk.on_touch_event(8, 1, 0.5F * 2412.0F, 0.3F * 1080.0F);
            uk.set_inferred_scene(TouchScene::screens);
            ticks(10);
            expect(!cursor_inside() && find("user_key_1").id.empty(),
                   "Battle screen: a real menu still parks the cursor outside and hides battle buttons");
            uk.on_show_cursor(false);
            expect(find("attack").id == "attack", "Battle screen: the battle buttons come back");

            // Issue 23: the screen loses a thumb pushed past the stick for a moment.
            {
                RecompInputHub st;
                st.set_screen_size(2338, 1080);
                st.set_surface_size(2338, 1080);
                st.on_show_cursor(false);
                st.set_inferred_scene(TouchScene::battle);
                st.tick_frame();
                const float sx = 316.0F;
                const float sy = 778.0F;
                const auto walking = [&st](int& look) {
                    std::uint8_t k[256]{};
                    std::int32_t m[5]{};
                    st.tick_frame();
                    st.fill_dinput_keyboard_state(k, sizeof(k));
                    st.fill_dinput_mouse_state(m, sizeof(m));
                    look = m[1];
                    return k[dik::kW] != 0U;
                };
                int look = 0;
                st.on_touch_event(1, 0, sx, sy);
                st.on_touch_event(1, 2, sx, sy - 220.0F);
                expect(walking(look) && look == 0, "Stick: pushed past its circle it still walks");
                st.on_touch_event(1, 1, sx, sy - 220.0F);
                expect(!walking(look), "Stick: letting go stops at once");
                st.on_touch_event(1, 0, sx + 5.0F, sy - 225.0F);
                st.on_touch_event(1, 2, sx + 5.0F, sy - 290.0F);
                expect(walking(look) && look == 0, "Stick: a thumb the screen lost for a moment keeps walking, the camera stays");
                st.on_touch_event(2, 0, 1700.0F, 500.0F);
                st.on_touch_event(2, 2, 1700.0F, 440.0F);
                expect(walking(look) && look < 0, "Stick: the other thumb still turns the camera");
                st.on_touch_event(2, 1, 1700.0F, 440.0F);
                st.on_touch_event(1, 1, sx, sy - 290.0F);
                st.on_touch_event(3, 0, sx + 300.0F, sy - 290.0F);
                st.on_touch_event(3, 2, sx + 300.0F, sy - 350.0F);
                expect(!walking(look) && look < 0, "Stick: a new touch further away is still a camera touch");
                st.on_touch_event(3, 1, sx + 300.0F, sy - 350.0F);
                st.on_touch_event(1, 0, sx, sy);
                st.on_touch_event(1, 2, sx, sy - 220.0F);
                st.on_touch_event(1, 1, sx, sy - 220.0F);
                (void)walking(look);
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                st.on_touch_event(1, 0, sx, sy - 220.0F);
                st.on_touch_event(1, 2, sx, sy - 280.0F);
                expect(!walking(look) && look < 0, "Stick: a touch there later on is a camera touch again");
                st.on_touch_event(1, 1, sx, sy - 280.0F);

                // A button just above the place still takes a quick tap; a thumb that was over it stays the stick.
                expect(st.import_layout_json(R"({"version":2,"buttons":{"user_key_1":[0.135165,0.46,0.06,1]},)"
                                             R"("meta":{"user_key_1":{"label":"Troops","icon":"star","dik":14,"scene":"battle"}}})"),
                       "Stick: layout with a button nearby");
                const float by = 0.46F * 1080.0F;
                const auto held = [&st](std::uint8_t key) {
                    std::uint8_t k[256]{};
                    st.fill_dinput_keyboard_state(k, sizeof(k));
                    return k[key] != 0U;
                };
                st.on_touch_event(1, 0, sx, sy);
                st.on_touch_event(1, 2, sx, by + 90.0F);
                st.on_touch_event(1, 1, sx, by + 90.0F);
                st.on_touch_event(2, 0, sx, by);
                expect(held(dik::kBackspace) && !held(dik::kW), "Stick: a quick tap on a button nearby presses the button");
                st.on_touch_event(2, 1, sx, by);
                st.on_touch_event(1, 0, sx, sy);
                st.on_touch_event(1, 2, sx, by + 10.0F);
                st.on_touch_event(1, 1, sx, by + 10.0F);
                st.on_touch_event(1, 0, sx, by);
                expect(held(dik::kW) && !held(dik::kBackspace), "Stick: a lost thumb that was over a button keeps walking");
                st.on_touch_event(1, 1, sx, by);
                st.release_all();
                st.on_touch_event(1, 0, sx, by + 90.0F);
                expect(!held(dik::kW), "Stick: nothing to come back to after a release of everything");
            }

            uk.reset_layout_to_defaults();
            expect(uk.visible_buttons_snapshot().size() == before, "User touch buttons: reset removes them");
        }

        // Orders button: hold & flick up -> Charge! macro (F1 then F3).
        for (const auto& b : battle_vis) {
            if (b.id == "orders") {
                const float ox = b.nx * 2412.0F;
                const float oy = b.ny * 1080.0F;
                mhub.on_touch_event(31, 0, ox, oy);
                mhub.on_touch_event(31, 2, ox, oy - 70.0F);
                mhub.on_touch_event(31, 1, ox, oy - 70.0F);
                break;
            }
        }
        std::uint8_t mk[256]{};
        mhub.tick_frame();
        mhub.fill_dinput_keyboard_state(mk, sizeof(mk));
        expect(mk[dik::kF1] == 0x80U, "R6 Radial Orders: flick-up starts F1 macro step");
        mhub.tick_frame();
        mhub.tick_frame();
        mhub.tick_frame();
        mhub.tick_frame();
        mhub.fill_dinput_keyboard_state(mk, sizeof(mk));
        expect(mk[dik::kF3] == 0x80U, "R6 Radial Orders: flick-up follows with F3 (Charge!)");

        // Orders button: a quick tap opens the sub-pad, and it stays open while the game goes on
        // telling every frame that the battle is on top; Back and leaving the battle close it.
        {
            const auto tap_on = [&](const char* id) {
                for (const auto& b : mhub.visible_buttons_snapshot()) {
                    if (b.id != id) continue;
                    mhub.on_touch_event(32, 0, b.nx * 2412.0F, b.ny * 1080.0F);
                    mhub.on_touch_event(32, 1, b.nx * 2412.0F, b.ny * 1080.0F);
                    return true;
                }
                return false;
            };
            const bool tapped = tap_on("orders");
            for (int i = 0; i < 3; ++i) {
                mhub.set_inferred_scene(TouchScene::battle);
                mhub.on_show_cursor(false);
                mhub.tick_frame();
            }
            expect(tapped && mhub.current_scene() == TouchScene::orders, "Orders: a quick tap opens the sub-pad and it stays");
            const bool back = tap_on("orders_back");
            mhub.set_inferred_scene(TouchScene::battle);
            expect(back && mhub.current_scene() == TouchScene::battle, "Orders: Back returns to the battle buttons");
            (void)tap_on("orders");
            mhub.set_inferred_scene(TouchScene::campaign_map);
            expect(mhub.current_scene() == TouchScene::campaign_map, "Orders: leaving the battle closes the sub-pad");
            mhub.set_inferred_scene(TouchScene::battle);
            expect(mhub.current_scene() == TouchScene::battle, "Orders: the next battle starts with the battle buttons");
        }

        // A tap shorter than a frame: the game reads the keys once a frame, so the press has to
        // last until that read, wherever in the frame the finger came and went.
        {
            std::uint8_t tk[256]{}, tm[20]{};
            const auto read = [&] {
                mhub.fill_dinput_keyboard_state(tk, sizeof(tk));
                mhub.fill_dinput_mouse_state(tm, sizeof(tm));
            };
            const auto quick_tap = [&](const char* id) {
                for (const auto& b : mhub.visible_buttons_snapshot()) {
                    if (b.id != id) continue;
                    mhub.on_touch_event(33, 0, b.nx * 2412.0F, b.ny * 1080.0F);
                    mhub.on_touch_event(33, 1, b.nx * 2412.0F, b.ny * 1080.0F);
                    return true;
                }
                return false;
            };
            read();
            bool tapped = quick_tap("jump") && quick_tap("attack");
            mhub.tick_frame();  // the frame ends before the game reads again
            read();
            expect(tapped && tk[dik::kSpace] == 0x80U && tm[12] == 0x80U, "Quick tap: Jump and Attack reach the game's next read");
            mhub.tick_frame();
            read();
            expect(tk[dik::kSpace] == 0U && tm[12] == 0U, "Quick tap: both go up once the game has read them");
            mhub.inject_key(dik::kTab, true, 0U, false);
            mhub.inject_key(dik::kTab, false, 0U, false);
            for (int i = 0; i < 5; ++i) mhub.tick_frame();
            read();
            expect(tk[dik::kTab] == 0U, "Quick tap: a key nobody reads goes up after a few frames");
            // A chord keeps its Ctrl until the game has read the key, whichever goes up first.
            for (const bool ctrl_first : {false, true}) {
                mhub.inject_key(dik::kLCtrl, true, 0U, false);
                read();
                mhub.inject_key(dik::kTab, true, 0U, false);
                mhub.inject_key(ctrl_first ? dik::kLCtrl : dik::kTab, false, 0U, false);
                mhub.inject_key(ctrl_first ? dik::kTab : dik::kLCtrl, false, 0U, false);
                mhub.tick_frame();
                read();
                expect(tk[dik::kTab] == 0x80U && tk[dik::kLCtrl] == 0x80U, "Quick tap: Ctrl+key is read as one");
                mhub.tick_frame();
                read();
                expect(tk[dik::kTab] == 0U && tk[dik::kLCtrl] == 0U, "Quick tap: Ctrl+key goes up once read");
            }
            mhub.inject_key(dik::kLAlt, true, 0U, false);
            mhub.inject_key(dik::kLAlt, false, 0U, false);
            for (int i = 0; i < 5; ++i) mhub.tick_frame();
            read();
            expect(tk[dik::kLAlt] == 0U, "Quick tap: a modifier nobody reads goes up after a few frames");
            mhub.inject_key(dik::kLAlt, true, 0U, false);
            tapped = quick_tap("jump");
            mhub.release_all();
            read();
            expect(tk[dik::kLAlt] == 0U, "Quick tap: a release of everything lets the modifiers go too");
            read();
            expect(tapped && tk[dik::kSpace] == 0U, "Quick tap: a release of everything does not wait");
        }

        // Dialog tap with realistic 22 px finger wobble still clicks at start coords & holds 2 frames.
        mhub.set_inferred_scene(TouchScene::dialog);
        mhub.on_show_cursor(true);
        mhub.on_touch_event(41, 0, 900.0F, 400.0F);
        mhub.on_touch_event(41, 2, 916.0F, 415.0F);  // ~22 px wobble (< 34 px slop)
        mhub.on_touch_event(41, 1, 916.0F, 415.0F);
        int cx = 0, cy = 0;
        mhub.get_cursor_pos(cx, cy);
        expect(cx == 900 && cy == 400, "R6 Tap Reliability: small jitter stays anchored to touch-down coords");
        std::uint8_t ms[20]{};
        mhub.tick_frame();  // hover -> LMB down (hold 2 frames)
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        expect(ms[12] == 0x80U, "R6 Tap Reliability: deferred dialog tap presses LMB on frame 1");
        mhub.tick_frame();  // hold frame 2
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        expect(ms[12] == 0x80U, "R6 Tap Reliability: quick tap holds LMB across frame 2");
        mhub.tick_frame();  // release frame 3
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        expect(ms[12] == 0x00U, "R6 Tap Reliability: releases LMB cleanly on frame 3");
        mhub.get_cursor_pos(cx, cy);
        const bool still_over = cx == 900 && cy == 400;
        mhub.tick_frame();
        mhub.tick_frame();
        mhub.get_cursor_pos(cx, cy);
        expect(still_over && cx == -1 && cy == 1080,
               "Menu tap: the cursor leaves the window a few frames after the click (no lingering highlight)");

        // Conversations: the relation box over the character stays up while the cursor is on the
        // left above the middle (`mbConversationWindow::frameMove`: x < 0.289, y > 0.39, with y
        // up from the bottom and 0.75 at the top). No way of tapping may leave the cursor there.
        {
            RecompInputHub chub;
            chub.set_screen_size(1920, 1080);
            const auto cursor = [&chub] {
                int x = 0, y = 0;
                chub.get_cursor_pos(x, y);
                return std::pair<int, int>{x, y};
            };
            const auto on_face = [&cursor] {
                const auto [x, y] = cursor();
                return static_cast<float>(x) / 1920.0F < 0.289F &&
                       (1.0F - static_cast<float>(y) / 1080.0F) * 0.75F > 0.39F;
            };
            const auto pressed = [&chub] {
                std::uint8_t st[20]{};
                chub.fill_dinput_mouse_state(st, sizeof(st));
                return st[12] == 0x80U;
            };
            const auto frames = [&](int n) {
                int clicks = 0;
                bool was = pressed();
                for (int i = 0; i < n; ++i) {
                    chub.tick_frame();
                    const bool is = pressed();
                    if (is && !was) ++clicks;
                    was = is;
                }
                return clicks;
            };
            // A tap on the map's left side opened the conversation.
            chub.on_show_cursor(true);
            chub.set_inferred_scene(TouchScene::campaign_map);
            chub.on_touch_event(1, 0, 300.0F, 200.0F);
            chub.on_touch_event(1, 1, 300.0F, 200.0F);
            (void)frames(6);
            const bool left_there = on_face();
            chub.set_inferred_scene(TouchScene::dialog);
            (void)frames(6);
            expect(left_there && !on_face(), "Conversation: a map tap does not leave the relation box open");
            // One tap on the face, then the finger is gone.
            chub.on_touch_event(1, 0, 300.0F, 200.0F);
            const bool over = on_face();
            chub.on_touch_event(1, 1, 300.0F, 200.0F);
            const int one = frames(8);
            expect(over && one == 1 && !on_face(), "Conversation: the relation box closes after a tap on the character");
            // Two fast taps that overlap: at least one click arrives, and the cursor leaves.
            chub.on_touch_event(1, 0, 300.0F, 200.0F);
            chub.on_touch_event(2, 0, 1500.0F, 1000.0F);
            chub.on_touch_event(1, 1, 300.0F, 200.0F);
            const int first = frames(8);
            chub.on_touch_event(2, 1, 1500.0F, 1000.0F);
            const int second = frames(8);
            expect(first == 1 && second == 1 && !on_face() && !pressed(),
                   "Conversation: overlapping fast taps still click and close the relation box");
            // A cancelled touch clicks nothing and takes the cursor away; a real pinch clicks nothing.
            chub.on_touch_event(1, 0, 300.0F, 200.0F);
            const bool over_again = on_face();
            chub.on_touch_event(1, 3, 300.0F, 200.0F);
            expect(over_again && frames(8) == 0 && !on_face(),
                   "Conversation: a cancelled touch clicks nothing and closes the relation box");
            chub.on_touch_event(1, 0, 300.0F, 200.0F);
            chub.on_touch_event(2, 0, 500.0F, 400.0F);
            chub.on_touch_event(1, 2, 200.0F, 100.0F);
            chub.on_touch_event(2, 2, 600.0F, 500.0F);
            chub.on_touch_event(1, 1, 200.0F, 100.0F);
            chub.on_touch_event(2, 1, 600.0F, 500.0F);
            expect(frames(8) == 0 && !on_face(), "Conversation: a pinch clicks nothing and closes the relation box");
            // The thumb rests while the other finger pinches; then both fingers move a little.
            chub.on_touch_event(1, 0, 400.0F, 800.0F);
            chub.on_touch_event(2, 0, 700.0F, 500.0F);
            chub.on_touch_event(2, 2, 870.0F, 330.0F);
            chub.on_touch_event(2, 1, 870.0F, 330.0F);
            chub.on_touch_event(1, 1, 400.0F, 800.0F);
            const int thumb = frames(8);
            chub.on_touch_event(1, 0, 400.0F, 800.0F);
            chub.on_touch_event(2, 0, 700.0F, 500.0F);
            chub.on_touch_event(1, 2, 376.0F, 824.0F);
            chub.on_touch_event(2, 2, 724.0F, 476.0F);
            chub.on_touch_event(1, 1, 376.0F, 824.0F);
            chub.on_touch_event(2, 1, 724.0F, 476.0F);
            expect(thumb == 0 && frames(8) == 0, "Conversation: a short pinch clicks nothing");

            // Inventory: a picked up item is drawn at the cursor, so the cursor stays on screen
            // until the item is put down.
            RecompInputHub ihub;
            ihub.set_screen_size(1920, 1080);
            ihub.on_show_cursor(true);
            ihub.set_inferred_scene(TouchScene::trade);
            const auto at = [&ihub](int wx, int wy) {
                int x = 0, y = 0;
                ihub.get_cursor_pos(x, y);
                return std::abs(x - wx) <= 1 && std::abs(y - wy) <= 1;  // rounding
            };
            const auto tap = [&ihub](float x, float y, bool held_after) {
                ihub.on_touch_event(1, 0, x, y);
                ihub.on_touch_event(1, 1, x, y);
                ihub.tick_frame();
                ihub.set_item_held(held_after);  // the game acts on the press
                for (int i = 0; i < 10; ++i) ihub.tick_frame();
            };
            tap(700.0F, 500.0F, true);
            const bool shown = at(700, 500);
            tap(900.0F, 600.0F, true);  // that slot did not take it
            const bool still_shown = at(900, 600);
            tap(1200.0F, 640.0F, false);
            expect(shown && still_shown && at(-1, 1080),
                   "Inventory: the cursor stays with a picked up item and leaves once it is put down");
            ihub.on_touch_event(1, 0, 700.0F, 500.0F);
            ihub.tick_frame();
            ihub.set_item_held(true);
            ihub.on_touch_event(1, 2, 1000.0F, 640.0F);
            for (int i = 0; i < 10; ++i) ihub.tick_frame();
            const bool follows = at(1000, 640);
            ihub.on_touch_event(1, 1, 1000.0F, 640.0F);
            for (int i = 0; i < 10; ++i) ihub.tick_frame();
            const bool waits = at(1000, 640);
            ihub.set_item_held(false);
            for (int i = 0; i < 10; ++i) ihub.tick_frame();
            expect(follows && waits && at(-1, 1080), "Inventory: a dragged item follows the finger and stays where it lifts");
        }

        // An up/down drag in a list scrolls by the finger's distance as it moves (120 per 36 px),
        // not in whole 120 notches, and clicks nothing.
        mhub.on_touch_event(42, 0, 1200.0F, 500.0F);
        mhub.tick_frame();
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        mhub.on_touch_event(42, 2, 1200.0F, 580.0F);
        mhub.on_touch_event(42, 1, 1200.0F, 580.0F);
        mhub.tick_frame();
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        std::int32_t drag_lz = 0;
        std::memcpy(&drag_lz, ms + 8U, 4U);
        expect(ms[12] == 0U && drag_lz >= 260 && drag_lz <= 270,
               "Menu scroll: an 80 px drag scrolls by ~267 wheel units at once, not whole 120 notches");

        // A sideways drag on a menu screen is a mouse drag from where the finger landed (the
        // character designer's sliders): pressed, follows the finger, released on lift; no scrolling.
        mhub.set_inferred_scene(TouchScene::screens);
        for (int i = 0; i < 4; ++i) mhub.tick_frame();
        mhub.on_touch_event(43, 0, 600.0F, 500.0F);
        mhub.tick_frame();
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        const bool slider_up_first = ms[12] == 0U;
        mhub.on_touch_event(43, 2, 700.0F, 505.0F);
        mhub.tick_frame();
        mhub.on_touch_event(43, 2, 760.0F, 505.0F);
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        std::int32_t slider_lz = 0;
        std::memcpy(&slider_lz, ms + 8U, 4U);
        const bool slider_held = ms[12] == 0x80U && slider_lz == 0;
        mhub.get_cursor_pos(cx, cy);
        const bool follows = cx > 700;
        mhub.on_touch_event(43, 1, 760.0F, 505.0F);
        for (int i = 0; i < 3; ++i) mhub.tick_frame();
        mhub.fill_dinput_mouse_state(ms, sizeof(ms));
        expect(slider_up_first && slider_held && follows && ms[12] == 0U,
               "Menu slider: a sideways drag holds LMB from touch-down to lift and the cursor follows the finger");

        // 8. UI & Input Upgrades (contextual use/mount/dismount, aimable shield/zoom, map double-tap RMB,
        //    ESC/TAB/trade Ctrl/removed dialog buttons, gesture mode, gamepad translator, v2 layout+theme JSON):
        {
            RecompInputHub uhub;
            uhub.set_screen_size(2412, 1080);
            uhub.set_surface_size(2412, 1080);
            uhub.on_show_cursor(false);

            auto find_btn = [](const std::vector<TouchButtonSpec>& v, std::string_view id) -> const TouchButtonSpec* {
                for (const auto& b : v) {
                    if (b.id == id) return &b;
                }
                return nullptr;
            };

            // (a) `use` shows while the use-object state is unknown (so a failed read never blocks
            // mounting or doors) and hides once the game reports nothing to use; ESC and holdable TAB exist!
            auto bvis = uhub.visible_buttons_snapshot();
            expect(find_btn(bvis, "use") != nullptr, "UI: use shown while interact state is unknown");
            BattleContextFlags none_ctx{};
            none_ctx.known_mask = BattleContextFlags::kInteract | BattleContextFlags::kMount |
                                  BattleContextFlags::kDismount | BattleContextFlags::kRiding |
                                  BattleContextFlags::kCrouchAllowed | BattleContextFlags::kMultiplayer;
            none_ctx.value_mask = BattleContextFlags::kOnFoot | BattleContextFlags::kArmed |
                                  BattleContextFlags::kHasWeapons | BattleContextFlags::kHasShield |
                                  BattleContextFlags::kHasTroops | BattleContextFlags::kPartyMovable;
            uhub.set_battle_context(none_ctx);
            bvis = uhub.visible_buttons_snapshot();
            expect(find_btn(bvis, "use") == nullptr, "UI: interact/mount/dismount hidden when unavailable");
            expect(find_btn(bvis, "game_esc") != nullptr && find_btn(bvis, "battle_tab") != nullptr,
                   "UI: Battle has Esc menu button and holdable Tab map button");
            // Issue 17: nothing to use, but the player's agent could not be read: Use must stay.
            BattleContextFlags unread_ctx = none_ctx;
            unread_ctx.known_mask &= ~(BattleContextFlags::kDismount | BattleContextFlags::kRiding);
            uhub.set_battle_context(unread_ctx);
            bvis = uhub.visible_buttons_snapshot();
            expect(find_btn(bvis, "use") != nullptr, "issue17: use shown while riding is unknown");

            // When riding, `kick` and `crouch` hide; when stopped on horse, `use` shows dismount icon.
            BattleContextFlags ride_ctx{};
            ride_ctx.known_mask = BattleContextFlags::kInteract | BattleContextFlags::kMount |
                                  BattleContextFlags::kDismount | BattleContextFlags::kOnFoot |
                                  BattleContextFlags::kRiding | BattleContextFlags::kCrouchAllowed;
            ride_ctx.value_mask = BattleContextFlags::kRiding | BattleContextFlags::kDismount |
                                  BattleContextFlags::kCrouchAllowed;
            uhub.set_battle_context(ride_ctx);
            bvis = uhub.visible_buttons_snapshot();
            const auto* use_b = find_btn(bvis, "use");
            expect(use_b != nullptr && use_b->icon == wse::platform::TouchIconId::horse_dismount,
                   "UI: Use appears with Dismount icon when dismount is available");
            expect(find_btn(bvis, "crouch") == nullptr && find_btn(bvis, "kick") == nullptr,
                   "UI: Crouch and Kick hide while riding horseback");

            // (b) Holding Shield (`defend`) and holding Zoom (`zoom`) are both aimable via drag!
            const auto* def_b = find_btn(bvis, "defend");
            const auto* zoom_b = find_btn(bvis, "zoom");
            expect(def_b != nullptr && zoom_b != nullptr, "UI: Defend and Zoom buttons visible in battle");
            std::uint8_t mbuf[20]{};
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));  // drain
            if (def_b) {
                const float dx0 = def_b->nx * 2412.0F, dy0 = def_b->ny * 1080.0F;
                uhub.on_touch_event(51, 0, dx0, dy0);
                uhub.on_touch_event(51, 2, dx0 + 40.0F, dy0 - 20.0F);
                uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
                std::int32_t mdx = 0;
                std::memcpy(&mdx, mbuf, 4U);
                expect(mbuf[13] == 0x80U && mdx > 0, "UI: holding Shield (Defend) holds RMB and aims when dragged");
                uhub.on_touch_event(51, 1, dx0 + 40.0F, dy0 - 20.0F);
            }
            if (zoom_b) {
                const float zx0 = zoom_b->nx * 2412.0F, zy0 = zoom_b->ny * 1080.0F;
                uhub.on_touch_event(52, 0, zx0, zy0);
                uhub.on_touch_event(52, 2, zx0 - 35.0F, zy0 + 15.0F);
                uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
                std::int32_t zdx = 0;
                std::memcpy(&zdx, mbuf, 4U);
                expect(zdx < 0, "UI: holding Zoom aims camera smoothly when dragged");
                uhub.on_touch_event(52, 1, zx0 - 35.0F, zy0 + 15.0F);
            }

            // (c) World Map: Esc button present, gesture-mode hides map camera buttons (NOT battle buttons),
            //     and double-tap triggers RMB without conflicting with single-tap LMB!
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_show_cursor(true);
            auto mvis = uhub.visible_buttons_snapshot();
            expect(find_btn(mvis, "game_esc") != nullptr, "UI: World Map has Esc button (no soft-lock)");
            expect(find_btn(mvis, "map_look") != nullptr, "UI: World Map shows camera button by default");

            auto gcfg2 = uhub.config();
            gcfg2.reduce_map_buttons_to_gestures = true;
            uhub.set_config(gcfg2);
            mvis = uhub.visible_buttons_snapshot();
            expect(find_btn(mvis, "map_look") == nullptr && find_btn(mvis, "map_camera") == nullptr,
                   "UI: Map gesture mode hides World Map camera buttons");
            uhub.on_show_cursor(false);
            expect(find_btn(uhub.visible_buttons_snapshot(), "attack") != nullptr &&
                       find_btn(uhub.visible_buttons_snapshot(), "defend") != nullptr,
                   "UI: Map gesture mode NEVER hides battle buttons");

            // Double-tap on World Map -> RMB!
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_show_cursor(true);
            uhub.on_touch_event(60, 0, 1200.0F, 500.0F);
            uhub.on_touch_event(60, 1, 1200.0F, 500.0F);
            uhub.tick_frame();  // LMB down
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x80U && mbuf[13] == 0x00U, "UI: World Map single tap clicks LMB");
            uhub.tick_frame();
            uhub.tick_frame();  // LMB up
            // Rapid second tap at same spot -> RMB!
            uhub.on_touch_event(61, 0, 1205.0F, 504.0F);
            uhub.on_touch_event(61, 1, 1205.0F, 504.0F);
            uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[13] == 0x80U && mbuf[12] == 0x00U, "UI: World Map double-tap clicks RMB");
            uhub.tick_frame();
            uhub.tick_frame();

            // Single-finger drag on World Map pans camera via WASD without firing an accidental LMB click.
            std::uint8_t map_k[256]{};
            uhub.on_touch_event(62, 0, 1200.0F, 500.0F);
            uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x00U, "UI: World Map touch-down defers LMB until lift");
            // Drag down -> camera-forward (W).
            uhub.on_touch_event(62, 2, 1200.0F, 620.0F);
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            expect(map_k[dik::kW] == 0x80U && map_k[dik::kS] == 0x00U &&
                       map_k[dik::kA] == 0x00U && map_k[dik::kD] == 0x00U,
                   "UI: World Map single-finger drag down pans forward (W)");
            // Drag up-left -> camera-back + camera-right (S + D).
            uhub.on_touch_event(62, 2, 1080.0F, 380.0F);
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            expect(map_k[dik::kW] == 0x00U && map_k[dik::kS] == 0x80U &&
                       map_k[dik::kA] == 0x00U && map_k[dik::kD] == 0x80U,
                   "UI: World Map single-finger diagonal drag up-left pans S+D");
            // Lift releases pan keys and suppresses accidental LMB click.
            uhub.on_touch_event(62, 1, 1080.0F, 380.0F);
            uhub.tick_frame();
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(map_k[dik::kW] == 0x00U && map_k[dik::kS] == 0x00U &&
                       map_k[dik::kA] == 0x00U && map_k[dik::kD] == 0x00U && mbuf[12] == 0x00U,
                   "UI: World Map drag lift releases WASD and suppresses LMB click");
            // Physical keyboard W held during map drag stays held after lift.
            uhub.inject_key(dik::kW, true, 0x57U);
            uhub.on_touch_event(63, 0, 1200.0F, 500.0F);
            uhub.on_touch_event(63, 2, 1200.0F, 620.0F);
            uhub.on_touch_event(63, 1, 1200.0F, 620.0F);
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            expect(map_k[dik::kW] == 0x80U,
                   "UI: World Map drag lift preserves concurrently held physical W key");
            uhub.inject_key(dik::kW, false, 0x57U);
            // Cancel and scene exit clear pan keys cleanly.
            // Deferred tap started on World Map must not fire LMB after entering a menu screen.
            uhub.on_touch_event(65, 0, 1200.0F, 500.0F);
            uhub.set_inferred_scene(TouchScene::screens);
            uhub.on_touch_event(65, 1, 1200.0F, 500.0F);
            uhub.tick_frame();
            uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x00U,
                   "UI: Deferred World Map tap is cancelled across transition to menu screen");
            // In-flight hover_then_down tap queued on World Map is cancelled on scene transition.
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_touch_event(66, 0, 1200.0F, 500.0F);
            uhub.on_touch_event(66, 1, 1200.0F, 500.0F);
            uhub.set_inferred_scene(TouchScene::screens);
            uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x00U,
                   "UI: In-flight World Map tap does not bleed into newly opened menu screen");
            // Interactive 3D-backed menu / presentation (mbTacticalWindow on top while ShowCursor(TRUE),
            // e.g. Viking Conquest settlement menu or Backspace battle map) must stay in cursor-tap mode
            // instead of switching to battle controls until the game hides the cursor.
            uhub.on_show_cursor(true);
            uhub.set_inferred_scene(TouchScene::battle);
            expect(uhub.current_scene() == TouchScene::screens,
                   "UI: Tactical window with visible cursor stays in screens tap mode");
            uhub.on_show_cursor(false);
            uhub.set_inferred_scene(TouchScene::battle);
            expect(uhub.current_scene() == TouchScene::battle,
                   "UI: Tactical window with hidden cursor switches to battle mode");
            uhub.on_show_cursor(true);
            uhub.set_inferred_scene(TouchScene::battle);
            expect(uhub.current_scene() == TouchScene::screens,
                   "UI: Showing cursor during tactical scene returns to screens tap mode");
            // Manual tap-only escape hatch forces screens mode even when cursor is hidden, and
            // restores battle mode cleanly when toggled back off.
            uhub.on_show_cursor(false);
            uhub.set_inferred_scene(TouchScene::battle);
            uhub.set_force_cursor_mode(true);
            expect(uhub.current_scene() == TouchScene::screens && uhub.force_cursor_mode(),
                   "UI: Force cursor mode hides battle controls even with hidden cursor");
            uhub.set_inferred_scene(TouchScene::battle);
            uhub.on_show_cursor(false);
            expect(uhub.current_scene() == TouchScene::screens,
                   "UI: Force cursor mode holds across subsequent tactical frames");
            uhub.on_touch_event(68, 0, 640.0F, 360.0F);
            uhub.on_touch_event(68, 1, 640.0F, 360.0F);
            uhub.tick_frame();
            std::memset(mbuf, 0, sizeof(mbuf));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x80U,
                   "UI: Tap in force cursor mode still fires LMB click even with hidden cursor");
            uhub.tick_frame();
            uhub.tick_frame();
            uhub.set_force_cursor_mode(false);
            expect(uhub.current_scene() == TouchScene::battle && !uhub.force_cursor_mode(),
                   "UI: Disabling force cursor mode restores tactical battle controls");
            // Turning force cursor mode off on a 3D cursor-visible menu (after campaign_map)
            // must stay in screens tap mode without a 1-frame jump back to campaign_map.
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_show_cursor(true);
            uhub.set_inferred_scene(TouchScene::battle);
            uhub.set_force_cursor_mode(true);
            uhub.set_force_cursor_mode(false);
            expect(uhub.current_scene() == TouchScene::screens,
                   "UI: Disabling force cursor mode on cursor-visible tactical menu stays in screens");
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_touch_event(64, 0, 1200.0F, 500.0F);
            uhub.on_touch_event(64, 2, 1200.0F, 620.0F);
            uhub.on_touch_event(64, 3, 1200.0F, 620.0F);
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            expect(map_k[dik::kW] == 0x00U,
                   "UI: World Map drag cancel releases pan keys");
            uhub.on_touch_event(65, 0, 1200.0F, 500.0F);
            uhub.on_touch_event(65, 2, 1200.0F, 620.0F);
            uhub.set_inferred_scene(TouchScene::screens);
            uhub.fill_dinput_keyboard_state(map_k, sizeof(map_k));
            expect(map_k[dik::kW] == 0x00U,
                   "UI: Leaving World Map mid-drag releases pan keys");
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_touch_event(65, 1, 1200.0F, 620.0F);

            // (d) Dialog has no broken arrow/select buttons; Trade has configurable Ctrl button + double-tap Ctrl+Click when None!
            uhub.set_inferred_scene(TouchScene::dialog);
            auto dvis = uhub.visible_buttons_snapshot();
            expect(find_btn(dvis, "dialog_up") == nullptr && find_btn(dvis, "dialog_select") == nullptr,
                   "UI: Removed non-working dialog buttons");
            uhub.set_inferred_scene(TouchScene::trade);
            auto tvis = uhub.visible_buttons_snapshot();
            expect(find_btn(tvis, "trade_take_all") == nullptr && find_btn(tvis, "trade_ctrl") != nullptr,
                   "UI: Trade replaces broken Take/Give buttons with configurable Ctrl button");
            gcfg2.trade_ctrl_mode = 2U;  // None -> press-and-hold item (>=450ms) sends Ctrl+Click cleanly
            uhub.set_config(gcfg2);
            expect(find_btn(uhub.visible_buttons_snapshot(), "trade_ctrl") == nullptr,
                   "UI: Trade Ctrl button hidden when set to None");
            // Quick tap in mode 2 sends normal LMB click (no Ctrl) without premature pickup.
            uhub.on_touch_event(70, 0, 900.0F, 400.0F);
            uhub.on_touch_event(70, 1, 900.0F, 400.0F);
            uhub.tick_frame();
            std::uint8_t tk[256]{};
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(tk[dik::kLCtrl] == 0x00U && mbuf[12] == 0x80U,
                   "UI: Trade quick tap sends normal LMB click in mode 2");
            uhub.tick_frame(); uhub.tick_frame(); uhub.tick_frame();
            // Holding an item >=450ms in mode 2 fires Ctrl+Click cleanly without first picking up item.
            uhub.on_touch_event(71, 0, 902.0F, 402.0F);
            std::this_thread::sleep_for(std::chrono::milliseconds(470));
            uhub.tick_frame();  // detects >=450ms hold and queues Ctrl+Click
            uhub.tick_frame();  // asserts Ctrl + LMB
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(tk[dik::kLCtrl] == 0x80U && mbuf[12] == 0x80U,
                   "UI: Trade hold-item sends Ctrl+Click when Ctrl button is hidden");
            uhub.on_touch_event(71, 1, 902.0F, 402.0F);
            uhub.tick_frame(); uhub.tick_frame(); uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(mbuf[12] == 0x00U, "UI: Trade hold-item lift sends no second click");
            // Dragging an item in mode 2 presses LMB (no Ctrl) and holds it until the finger lifts.
            uhub.on_touch_event(72, 0, 900.0F, 400.0F);
            uhub.on_touch_event(72, 2, 1100.0F, 420.0F);
            uhub.tick_frame();
            uhub.tick_frame();
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            const bool drag_held = tk[dik::kLCtrl] == 0x00U && mbuf[12] == 0x80U;
            uhub.on_touch_event(72, 1, 1100.0F, 420.0F);
            uhub.tick_frame(); uhub.tick_frame(); uhub.tick_frame();
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(drag_held && mbuf[12] == 0x00U, "UI: Trade mode 2 drag picks the item up and drops it on lift");

            // (e) Full native controller (gamepad) translator in Battle & World Map, including LB zoom release
            //     and automatic release when switching back to touch:
            uhub.on_show_cursor(false);
            XInputPadState gp{};
            gp.connected = true;
            gp.buttons = 0x0080U;  // R3 zoom
            gp.right_trigger = 200U;
            gp.thumb_ly = 28000;
            gp.thumb_rx = 24000;
            uhub.update_gamepad(0U, gp);
            uhub.tick_frame();
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            std::int32_t gmdx = 0;
            std::memcpy(&gmdx, mbuf, 4U);
            expect(tk[dik::kW] == 0x80U && tk[dik::kLShift] == 0x80U && mbuf[12] == 0x80U && gmdx > 0,
                   "Gamepad: Battle translates LStick->W, R3->Zoom Shift, RT->LMB Attack, RStick->Camera");
            gp.buttons = 0U;  // Release R3 zoom -> Shift must release cleanly (not stick!)
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kLShift] == 0x00U,
                   "Gamepad: releasing R3 zoom clears DIK_LSHIFT cleanly");
            // Default battle buttons: Y use (F), B weapon mode (X), never the game's B = drop weapon (G).
            gp = XInputPadState{};
            gp.connected = true;
            gp.buttons = 0x8000U | 0x2000U;  // Y + B
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kF] == 0x80U && tk[dik::kX] == 0x80U && tk[dik::kG] == 0x00U && tk[dik::kE] == 0x00U,
                   "Gamepad: Y uses (F) and B toggles weapon mode (X)");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kF] == 0x00U && tk[dik::kX] == 0x00U, "Gamepad: releasing Y and B releases F and X");
            // LB holds the orders wheel: drawn in controller mode, right stick picks, release gives it.
            wse::platform::GeometryFrame pad_frame;
            gp.buttons = 0x0100U;
            uhub.update_gamepad(0U, gp);
            gp.thumb_ry = 30000;  // stick up: the top wedge (Charge)
            uhub.update_gamepad(0U, gp);
            uhub.tick_frame();
            expect(uhub.build_overlay_geometry(pad_frame, 2412U, 1080U) && !pad_frame.vertices.empty(),
                   "Gamepad: held LB draws the orders wheel in controller mode");
            gp.buttons = 0U;
            gp.thumb_ry = 0;
            uhub.update_gamepad(0U, gp);
            expect(!uhub.build_overlay_geometry(pad_frame, 2412U, 1080U),
                   "Gamepad: letting go of LB closes the orders wheel");
            // Remapped bindings: jump on B; unknown names are skipped.
            const PadBindings rb = parse_pad_bindings("jump=B;weapon_mode=NONE;swap_sticks=1;bogus=A");
            expect(rb.button[static_cast<std::size_t>(PadAction::jump)] == pad_btn::kB &&
                       rb.button[static_cast<std::size_t>(PadAction::weapon_mode)] == 0U &&
                       rb.button[static_cast<std::size_t>(PadAction::attack)] == pad_btn::kRt && rb.swap_sticks,
                   "Gamepad: bindings parse over the defaults");
            uhub.set_gamepad_bindings(rb);
            gp.buttons = 0x2000U;  // B
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kSpace] == 0x80U && tk[dik::kX] == 0x00U, "Gamepad: remapped B jumps");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            // 2-button combos (e.g. UP+X for a mod hotkey & UP+B for crouch) suppress single-button
            // actions sharing those buttons, even if the modifier is released before the second button.
            const PadBindings cb = parse_pad_bindings(
                "crouch=UP+B;custom=mod_spells:48:0:UP+X;custom=mod_brace:48:1:DOWN+Y");
            expect(cb.button[static_cast<std::size_t>(PadAction::crouch)] == (pad_btn::kUp | pad_btn::kB) &&
                       cb.custom_binds.size() == 2U &&
                       cb.custom_binds[0].chord == (pad_btn::kUp | pad_btn::kX) &&
                       cb.custom_binds[0].dik_code == dik::kB &&
                       cb.custom_binds[1].need_ctrl,
                   "Gamepad: parses 2-button combos and custom mod keybinds");
            uhub.set_gamepad_bindings(cb);
            gp.buttons = pad_btn::kUp | pad_btn::kX;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kB] == 0x80U && tk[dik::kE] == 0x00U && tk[dik::kF1] == 0x00U,
                   "Gamepad: UP+X combo fires mod key B while suppressing single-button Kick (E) and F1");
            // Release UP while X is still held: X must stay suppressed until X is also released!
            gp.buttons = pad_btn::kX;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kB] == 0x00U && tk[dik::kE] == 0x00U,
                   "Gamepad: releasing combo modifier early does not misfire single-button X");
            // Release X, then press X alone: single-button Kick (E) works again.
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            gp.buttons = pad_btn::kX;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kE] == 0x80U && tk[dik::kB] == 0x00U,
                   "Gamepad: single-button X fires normally after combo buttons are released");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            // Built-in combo action (crouch = UP+B -> DIK_Z) and Ctrl+mod combo (DOWN+Y -> Ctrl+B).
            gp.buttons = pad_btn::kUp | pad_btn::kB;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kZ] == 0x80U && tk[dik::kX] == 0x00U,
                   "Gamepad: UP+B fires Crouch (Z) without firing Weapon Mode (X)");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            gp.buttons = pad_btn::kDown | pad_btn::kY;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kB] == 0x80U && tk[dik::kLCtrl] == 0x80U && tk[dik::kF] == 0x00U,
                   "Gamepad: DOWN+Y fires Ctrl+B mod combo without firing Use (F)");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            uhub.set_gamepad_bindings(default_pad_bindings());
            // World map: D-pad down opens the inventory (I).
            uhub.set_inferred_scene(TouchScene::campaign_map);
            uhub.on_show_cursor(true);
            gp.buttons = 0x0002U;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kI] == 0x80U, "Gamepad: world map D-pad down opens the inventory");
            gp.buttons = 0U;
            uhub.update_gamepad(0U, gp);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            expect(tk[dik::kI] == 0x00U, "Gamepad: world map releases I");
            // Menus: the controller cursor is drawn (Warband's cursor is a hardware cursor).
            uhub.set_inferred_scene(TouchScene::main_menu);
            gp.thumb_lx = 30000;
            uhub.update_gamepad(0U, gp);
            uhub.tick_frame();
            expect(uhub.build_overlay_geometry(pad_frame, 2412U, 1080U) && !pad_frame.vertices.empty(),
                   "Gamepad: menus draw the controller cursor");
            // Mouse mode draws the software cursor arrow in menus (replacing Android's hidden pointer)
            // and draws nothing while the cursor is hidden in battle.
            uhub.on_show_cursor(true);
            uhub.inject_mouse_move_abs(1200, 540);
            expect(uhub.active_input_mode() == ActiveInputMode::keyboard_mouse &&
                       uhub.build_overlay_geometry(pad_frame, 2412U, 1080U) && !pad_frame.vertices.empty() &&
                       pad_frame.vertices.size() <= 12U,
                   "Mouse: menus draw the software cursor arrow without touch buttons");
            uhub.on_show_cursor(false);
            expect(!uhub.build_overlay_geometry(pad_frame, 2412U, 1080U),
                   "Mouse: hidden cursor draws no overlay");
            uhub.on_show_cursor(true);
            uhub.update_gamepad(0U, gp);
            gp.thumb_lx = 0;
            uhub.update_gamepad(0U, gp);
            uhub.on_show_cursor(false);
            // Switching back to touch releases held gamepad state (W & LMB) cleanly.
            uhub.on_touch_event(79, 0, 10.0F, 10.0F);
            uhub.on_touch_event(79, 1, 10.0F, 10.0F);
            uhub.fill_dinput_keyboard_state(tk, sizeof(tk));
            uhub.fill_dinput_mouse_state(mbuf, sizeof(mbuf));
            expect(tk[dik::kW] == 0x00U && mbuf[12] == 0x00U,
                   "Gamepad: switching to touch releases held gamepad movement and triggers");

            // (f) v2 Layout & Theme JSON round-trip (labels, icons, custom_icon, theme colors) + mod_* survival:
            const std::string custom_json =
                "{\"version\":2,\"buttons\":{\"attack\":[0.85,0.65,0.18,1],\"mod_bash\":[0.42,0.52,0.11,1]},"
                "\"meta\":{\"attack\":{\"label\":\"Slash}\",\"icon\":\"warcry\",\"custom_icon\":1,\"fill\":\"#112233\",\"rim\":\"#AABBCC\"},"
                "\"mod_bash\":{\"label\":\"Bash!\",\"icon\":\"war_horn\",\"custom_icon\":0}},"
                "\"theme\":{\"fill\":\"#101826\",\"rim\":\"#6EA4D8\",\"active_rim\":\"#66C2FF\"}}";
            expect(uhub.import_layout_json(custom_json), "Layout v2: imports custom label, icon, custom_icon & theme");
            wse::platform::DetectedModControls late_mod{};
            wse::platform::DetectedModButton bash_btn{};
            bash_btn.id = "mod_bash";
            bash_btn.label = "Shield Bash";
            bash_btn.dik_code = dik::kB;
            bash_btn.icon = wse::platform::TouchIconId::shield_bash;
            late_mod.buttons.push_back(bash_btn);
            uhub.apply_detected_mod_controls(late_mod);
            const std::string exported = uhub.export_layout_json();
            expect(exported.find("\"Slash}\"") != std::string::npos &&
                       exported.find("\"Bash!\"") != std::string::npos &&
                       exported.find("\"custom_icon\":1") != std::string::npos &&
                       exported.find("#101826") != std::string::npos,
                   "Layout v2: exports custom label, custom_icon, theme colors & preserves mod_* customizations");
            uhub.on_touch_event(80, 0, 10.0F, 10.0F);
            uhub.on_touch_event(80, 1, 10.0F, 10.0F);
            const auto custom_circles = uhub.visible_custom_icon_buttons(1920U, 1080U);
            expect(custom_circles.size() == 1U && custom_circles[0].id == "attack",
                   "Layout v2: visible_custom_icon_buttons reports external-image button circle");
        }
    }
}

void test_cpu_topology_classify() {
    using wse::recomp::cpu::classify;
    using wse::recomp::cpu::Topology;
    using V = std::vector<unsigned>;
    {  // two clusters (OPPO Reno 11): 6 x 2.0 GHz, 2 x 2.6 GHz
        Topology t;
        classify(t, {{0, 2000000}, {1, 2000000}, {2, 2000000}, {3, 2000000}, {4, 2000000}, {5, 2000000},
                     {6, 2600000}, {7, 2600000}});
        expect(t.fast == V{6, 7} && t.slow == V{0, 1, 2, 3, 4, 5}, "cpu: two clusters split as before");
    }
    {  // three clusters (Snapdragon 8 Gen 1): 4 x 1.8, 3 x 2.5, 1 x 3.0 GHz
        Topology t;
        classify(t, {{0, 1800000}, {1, 1800000}, {2, 1800000}, {3, 1800000}, {4, 2500000}, {5, 2500000},
                     {6, 2500000}, {7, 3000000}});
        expect(t.fast == V{7, 4, 5, 6} && t.slow == V{0, 1, 2, 3},
               "cpu: big cores of a three-cluster chip count as fast, prime core first");
        expect(t.max_fast_mhz == 3000U && t.max_slow_mhz == 1800U, "cpu: three-cluster clocks");
    }
    {  // all alike
        Topology t;
        classify(t, {{0, 2000000}, {1, 2100000}});
        expect(t.fast == V{1, 0} && t.slow.empty(), "cpu: cores within 10% are all fast");
    }
    {  // two big clusters (Snapdragon 8 Elite): 6 x 3.53, 2 x 4.32 GHz
        Topology t;
        classify(t, {{0, 3532800}, {1, 3532800}, {2, 3532800}, {3, 3532800}, {4, 3532800}, {5, 3532800},
                     {6, 4320000}, {7, 4320000}});
        expect(t.fast.size() == 8U && t.fast[0] == 6U && t.fast[1] == 7U && t.slow.empty(),
               "cpu: two big clusters are all fast, the faster first");
    }
    {  // Snapdragon 7 Gen 1: 4 x 1.8, 3 x 2.4, 1 x 2.4 GHz
        Topology t;
        classify(t, {{0, 1800000}, {1, 1800000}, {2, 1800000}, {3, 1800000}, {4, 2400000}, {5, 2400000},
                     {6, 2400000}, {7, 2400000}});
        expect(t.fast == V{4, 5, 6, 7} && t.slow == V{0, 1, 2, 3}, "cpu: 75% little cores stay slow");
    }
    {  // Exynos 1380: 4 x 2.0 GHz little (capacity ~40%) + 4 x 2.4 GHz big: clocks look alike
        Topology t;
        classify(t, {{0, 2000000}, {1, 2000000}, {2, 2000000}, {3, 2000000}, {4, 2400000}, {5, 2400000},
                     {6, 2400000}, {7, 2400000}},
                 40);
        expect(t.fast == V{4, 5, 6, 7} && t.slow == V{0, 1, 2, 3},
               "cpu: little cores clocked near the big ones stay slow by capacity");
    }
}

void test_r6_mod_controls_detector_and_icons() {
    using namespace wse::platform;

    // 0. Buttons follow the keys the module's code checks, with or without a keybind file.
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/NoBind/module.ini", "can_crouch = 1\n");
        vfs.write_text("Modules/NoBind/mission_templates.txt", "mst_lead_charge 71 1 48 71 1 49\n");
        vfs.write_text("Modules/NoBind/strings.txt", "str_cast_spell Cast_Spell\nstr_blessing Divine_Blessing\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/NoBind", "NoBind");
        bool has_spells = false, has_blessings = false;
        for (const auto& b : det.buttons) {
            if (b.id == "mod_spells" && b.dik_code == 0x30U) has_spells = true;
            if (b.id == "mod_blessings" && b.dik_code == 0x31U) has_blessings = true;
        }
        expect(has_spells && has_blessings,
               "R6 ModDetect: mission-template key checks enable mod buttons without controls.dat");
    }
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/NoKeys/strings.txt", "str_cast_spell Cast_Spell\nstr_shield_bash Shield_Bash\n");
        vfs.write_text("Modules/NoKeys/controls.dat", "Quests=16\nSpell=48\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/NoKeys", "NoKeys");
        expect(det.buttons.empty(),
               "R6 ModDetect: keys bound only to ordinary actions (no script check) add no mod buttons");
    }

    // 1. Phantasy Calradia detection with controls.dat binding B (48) & N (49) only:
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/Phantasy/module.ini", "can_crouch = 1\n");
        vfs.write_text("Modules/Phantasy/mission_templates.txt", "mst_lead_charge 71 1 48 71 1 49\n");
        vfs.write_text("Modules/Phantasy/strings.txt", "str_cast_spell Cast_Spell\nstr_blessing Divine_Blessing\n");
        vfs.write_text("Modules/Phantasy/controls.dat", "Custom1[0]=48\nCustom2[0]=49\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/Phantasy", "Phantasy Calradia");
        expect(det.crouch_supported, "R6 ModDetect: can_crouch=1 enables Crouch");
        bool has_spells = false, has_blessings = false;
        for (const auto& b : det.buttons) {
            if (b.id == "mod_spells" && b.dik_code == 0x30U && b.icon == TouchIconId::spell_spark) has_spells = true;
            if (b.id == "mod_blessings" && b.dik_code == 0x31U && b.icon == TouchIconId::sun_blessing) has_blessings = true;
        }
        expect(has_spells && has_blessings, "R6 ModDetect: Phantasy Calradia activates Spells (B) & Blessings (N) when bound in controls.dat");
    }

    // 2. Warsword / Vasnar / 108 Heroes / VC / PBOD + binary controls.dat + Custom slot emission:
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/Omni/module.ini", "use_advanced_formation = 1\n");
        vfs.write_text("Modules/Omni/strings.txt",
                       "warsword focus_willpower drink_potion vasnar necromancy 108_heroes hero_skill "
                       "whistle_for_horse spear_bracing shield_bash warcry\n");
        // Bind B(48), N(49), M(50), V(47), H(35), Q(16), T(20), K(37), plus Custom1=J(36)
        vfs.write_text("Modules/Omni/mission_templates.txt",
                       "mst_omni 71 1 48 71 1 49 71 1 50 71 1 47 71 1 35 71 1 16 71 1 20 71 1 37\n");
        vfs.write_text("Modules/Omni/module_controls.ini", "Custom1[0]=36\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/Omni", "OmniMod");
        bool has_custom1 = false;
        for (const auto& b : det.buttons) {
            if (b.id == "mod_custom_1" && b.dik_code == 36U) has_custom1 = true;
        }
        expect(det.advanced_formations && det.buttons.size() >= 6U && has_custom1,
               "R6 ModDetect: detects bound Warsword/Vasnar/VC/PBOD hotkeys + Custom1 slot");
    }

    // 2b. Vanilla Native with `prsnt_battle` does NOT false-trigger mod_tactical_map (M2)
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/Native/mission_templates.txt", "mst_lead_charge 71 1 15 71 1 14\n");
        vfs.write_text("Modules/Native/presentations.txt", "prsnt_battle 0 0\n");
        vfs.write_text("Modules/Native/controls.dat", "Map=14\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/Native", "Native");
        expect(det.buttons.empty(), "R6 ModDetect M2: vanilla Native stays clean with zero mod false positives");
    }

    // 2c. Unrecognized mod checking a battle hotkey (V = 47) in mission_templates.txt is auto-detected
    // and serialized to JSON cleanly for controller keybind setup.
    {
        MemoryVfs vfs;
        vfs.write_text("Modules/Shinobi/module.ini", "can_crouch = 1\n");
        vfs.write_text("Modules/Shinobi/mission_templates.txt", "mst_battle 71 1 47\n");
        const DetectedModControls det = detect_mod_controls(vfs, "Modules/Shinobi", "Age of Shinobi");
        const std::string det_json = detected_mod_controls_to_json(det);
        expect(det.crouch_supported && det.buttons.size() == 1U &&
                   det.buttons[0].id == "mod_key_v" && det.buttons[0].dik_code == 47U &&
                   det_json.find("\"mod_key_v\"") != std::string::npos &&
                   det_json.find("\"crouch\":true") != std::string::npos,
               "R6 ModDetect: generic battle hotkey V and JSON export work for unrecognized mods");
    }

    {
        // The use state's place, read from updateUse's code: the bytes of 1.1.5.6
        // (`mov qword ptr [rdx+0x3f0], -1`) and 1.1.5.8 (`mov qword ptr [rdi+0x400], -1`).
        const std::uint8_t v1156[] = {0x90, 0x48, 0xC7, 0x82, 0xF0, 0x03, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x90};
        const std::uint8_t v1158[] = {0x48, 0xC7, 0x87, 0x00, 0x04, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
        const std::uint8_t v1159[] = {0x90, 0x49, 0xC7, 0x84, 0x24, 0x00, 0x04, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
        const std::uint8_t twice[] = {0x48, 0xC7, 0x87, 0x00, 0x04, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
                                      0x48, 0xC7, 0x87, 0x10, 0x04, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
        expect(wse::recomp::shim::use_state_offset_from_code(v1156, sizeof(v1156), 1U) == 0x3F0U &&
                   wse::recomp::shim::use_state_offset_from_code(v1158, sizeof(v1158), 1U) == 0x400U &&
                   wse::recomp::shim::use_state_offset_from_code(v1159, sizeof(v1159), 1U) == 0x400U &&
                   wse::recomp::shim::use_state_offset_from_code(v1159, sizeof(v1159) - 1U, 1U) == 1U &&
                   wse::recomp::shim::use_state_offset_from_code(twice, sizeof(twice), 1U) == 1U &&
                   wse::recomp::shim::use_state_offset_from_code(nullptr, 0U, 7U) == 7U,
               "R6 Use: the use state's place is read from updateUse's code (1.1.5.6 +0x3F0, 1.1.5.8 and 1.1.5.9 +0x400)");
    }

    // 3. Every simplistic procedural vector icon & stroke label emits finite, in-bounds geometry
    GeometryFrame frame;
    for (int i = 1; i < static_cast<int>(TouchIconId::count_); ++i) {
        const auto ic = static_cast<TouchIconId>(i);
        expect(touch_icon_from_name(touch_icon_name(ic)) == ic, "R6 Icons: touch_icon_from_name round-trips every icon");
        frame.vertices.clear();
        frame.indices.clear();
        emit_touch_icon(frame, 0U, ic, 100.0F, 100.0F, 24.0F, 1.0F, 1.0F, 1.0F, 1.0F);
        bool ok = !frame.vertices.empty() && !frame.indices.empty() && (frame.indices.size() % 3U == 0U);
        for (const auto idx : frame.indices) {
            if (idx < 0 || static_cast<std::size_t>(idx) >= frame.vertices.size()) ok = false;
        }
        for (const auto& v : frame.vertices) {
            if (!std::isfinite(v.x) || !std::isfinite(v.y)) ok = false;
        }
        if (!ok) {
            expect(false, "R6 Icons: procedural icon produced invalid geometry");
            break;
        }
    }
    frame.vertices.clear();
    frame.indices.clear();
    emit_touch_label(frame, 0U, "CHARGE 123", 100.0F, 100.0F, 10.0F, 1.0F, 1.0F, 1.0F, 1.0F);
    expect(!frame.vertices.empty() && !frame.indices.empty() && (frame.indices.size() % 3U == 0U),
           "R6 Icons: emit_touch_label produces valid vector stroke label geometry");
    expect(static_cast<int>(TouchIconId::count_) >= 60, "R6 Icons: full core + mod + extra icon catalog present");

    // 4. Feathered (anti-aliased) shapes: the outer loop has alpha 0, the core keeps the shape's
    // alpha, and the halfway contour between them sits on the old hard edge (same visual size).
    {
        const float h = 0.5F * kTouchFeatherPx;
        auto close_to = [](float a, float b) { return std::fabs(a - b) < 1e-3F; };
        GeometryFrame f;
        FeatherPen pen{f, 0U, 1.0F, 0.5F, 0.25F, 0.8F};
        pen.disc(100.0F, 50.0F, 40.0F);
        const int n = touch_circle_segments(40.0F);
        bool disc_ok = f.vertices.size() == static_cast<std::size_t>(2 * n) &&
                       f.indices.size() == static_cast<std::size_t>(9 * n - 6);
        float core_r = 0.0F;
        float outer_r = 0.0F;
        for (std::size_t i = 0U; i < f.vertices.size() && disc_ok; ++i) {
            const auto& v = f.vertices[i];
            const float d = std::hypot(v.x - 100.0F, v.y - 50.0F);
            const bool outer = i >= static_cast<std::size_t>(n);
            disc_ok = outer ? (v.a == 0.0F && close_to(d, 40.0F + h)) : (close_to(v.a, 0.8F) && close_to(d, 40.0F - h));
            (outer ? outer_r : core_r) = d;
        }
        expect(disc_ok && close_to(0.5F * (core_r + outer_r), 40.0F),
               "R6 AA: feathered disc has an alpha-0 outer loop and keeps its radius");

        f.vertices.clear();
        f.indices.clear();
        pen.stroke(10.0F, 20.0F, 50.0F, 20.0F, 4.0F);
        float cy0 = 1e9F, cy1 = -1e9F, oy0 = 1e9F, oy1 = -1e9F, ox0 = 1e9F, ox1 = -1e9F;
        bool line_ok = f.vertices.size() == 8U && f.indices.size() == 30U;
        for (std::size_t i = 0U; i < f.vertices.size(); ++i) {
            const auto& v = f.vertices[i];
            if (i < 4U) {
                line_ok = line_ok && close_to(v.a, 0.8F);
                cy0 = std::min(cy0, v.y);
                cy1 = std::max(cy1, v.y);
            } else {
                line_ok = line_ok && v.a == 0.0F;
                oy0 = std::min(oy0, v.y);
                oy1 = std::max(oy1, v.y);
                ox0 = std::min(ox0, v.x);
                ox1 = std::max(ox1, v.x);
            }
        }
        expect(line_ok && close_to(0.5F * (cy0 + oy0), 18.0F) && close_to(0.5F * (cy1 + oy1), 22.0F) &&
                   close_to(ox0, 10.0F - h) && close_to(ox1, 50.0F + h),
               "R6 AA: feathered stroke keeps its width and has feathered ends");

        f.vertices.clear();
        f.indices.clear();
        const float tri_xy[6] = {0.0F, 0.0F, 30.0F, 0.0F, 0.0F, 30.0F};
        pen.convex(tri_xy, 3);
        bool tri_ok = f.vertices.size() == 6U && f.indices.size() == 21U && close_to(f.vertices[0].a, 0.8F) &&
                      f.vertices[3].a == 0.0F && close_to(0.5F * (f.vertices[1].x + f.vertices[4].x), 30.0F) &&
                      f.vertices[1].x < 30.0F && f.vertices[4].x > 30.0F;
        expect(tri_ok, "R6 AA: feathered triangle straddles its edge with an alpha-0 outer loop");

        expect(touch_circle_segments(2.0F) == 8 && touch_circle_segments(90.0F) > 40 &&
                   touch_circle_segments(500.0F) == 64,
               "R6 AA: circle segment count follows the on-screen radius");

        bool icons_feathered = true;
        for (int i = 1; i < static_cast<int>(TouchIconId::count_); ++i) {
            f.vertices.clear();
            f.indices.clear();
            emit_touch_icon(f, 0U, static_cast<TouchIconId>(i), 100.0F, 100.0F, 24.0F, 1.0F, 1.0F, 1.0F, 1.0F);
            std::size_t zero = 0U;
            for (const auto& v : f.vertices) zero += (v.a == 0.0F) ? 1U : 0U;
            icons_feathered = icons_feathered && zero * 2U >= f.vertices.size() && zero < f.vertices.size();
        }
        expect(icons_feathered, "R6 AA: every icon is drawn with feathered edges");
    }
}

void test_r7_scripted_input_and_d3d9_hooks() {
    using namespace wse::recomp;
    using namespace wse::recomp::shim;

    // 1. ScriptedInputPlayer parsing, window waits, dump_frame tags, and stop.
    {
        ScriptedInputPlayer bad;
        std::string bad_err;
        expect(!bad.load_text("key_tap UNKNOWN_KEY_NAME\n", &bad_err) && !bad_err.empty(),
               "R7 ScriptedInput: invalid key name fails with error");

        ScriptedInputPlayer timeout_p;
        expect(timeout_p.load_text("wait_window 6 2\n") && !timeout_p.empty(),
               "R7 ScriptedInput: parses wait_window timeout");
        RecompInputHub hub;
        std::string log_line;
        bool stop_now = false;
        for (int i = 0; i < 5 && !stop_now; ++i) {
            timeout_p.step_frame(hub, 4, log_line, stop_now);
        }
        expect(stop_now && timeout_p.timed_out() && timeout_p.timed_out_window() == 6,
               "R7 ScriptedInput: wait_window times out when window slot differs");

        ScriptedInputPlayer p;
        std::string err;
        const bool loaded = p.load_text(
            "# R7 test route\n"
            "wait_window 4 10\n"
            "move 100 200\n"
            "click 150 250\n"
            "drag 10 20 50 60 4\n"
            "key_tap K 1\n"
            "text Hero\\n\n"
            "mouse_delta 3 -2 2\n"
            "wheel 120\n"
            "dump_frame menu\n"
            "log ok\n"
            "stop\n",
            &err);
        expect(loaded && err.empty() && p.step_count() == 11U,
               "R7 ScriptedInput: parses full route script");

        std::vector<std::uint32_t> seen_msgs;
        hub.set_window_msg_sink([&](std::uint32_t msg, std::uint64_t, std::uint64_t) {
            seen_msgs.push_back(msg);
        });
        std::string saw_log;
        std::string saw_dump;
        stop_now = false;
        for (int f = 0; f < 40 && !stop_now; ++f) {
            p.step_frame(hub, 4, log_line, stop_now);
            if (!log_line.empty()) saw_log += log_line;
            if (p.has_pending_dump()) saw_dump = p.take_pending_dump_tag();
        }
        expect(stop_now && !p.timed_out() && saw_dump == "menu" && saw_log == "ok" && !seen_msgs.empty(),
               "R7 ScriptedInput: executes clicks, keys, text, dump_frame, log, and stop");
    }

    // 2. D3d9 R7 Present readback + on_after_present hooks preserve legacy on_present.
    {
        struct R7MockBackend final : D3d9Backend {
            D3d9DriverReport rep{};
            std::uint32_t w = 16U, h = 12U;
            std::size_t no_rb = 0U, with_rb = 0U;
            bool init(std::uint32_t iw, std::uint32_t ih, std::uint32_t, std::uint32_t, std::string*) override {
                w = iw;
                h = ih;
                rep.ok = true;
                return true;
            }
            bool reset(std::uint32_t iw, std::uint32_t ih, std::uint32_t, std::uint32_t, std::string*) override {
                w = iw;
                h = ih;
                return true;
            }
            const D3d9DriverReport& report() const noexcept override { return rep; }
            void create_buffer(std::uint64_t, bool, std::uint32_t, bool, std::uint32_t) override {}
            void update_buffer(std::uint64_t, std::uint32_t, std::span<const std::uint8_t>, std::uint32_t) override {}
            void destroy_buffer(std::uint64_t) override {}
            void create_texture(std::uint64_t, int, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override {}
            void upload_texture_level(std::uint64_t, std::uint32_t, std::uint32_t, std::span<const std::uint8_t>, std::uint32_t) override {}
            void upload_texture_dds(std::uint64_t, std::span<const std::uint8_t>) override {}
            void destroy_texture(std::uint64_t) override {}
            void create_surface(std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint64_t, std::uint32_t, std::uint32_t, std::uint32_t) override {}
            void destroy_surface(std::uint64_t) override {}
            void create_vertex_decl(std::uint64_t, std::span<const D3d9VertexElement>) override {}
            void destroy_vertex_decl(std::uint64_t) override {}
            void create_shader(std::uint64_t, bool, std::span<const std::uint8_t>) override {}
            void destroy_shader(std::uint64_t) override {}
            void clear(const D3d9DrawState&, std::uint32_t, std::uint32_t, float, std::uint32_t, std::span<const D3d9Rect>) override {}
            void draw_indexed(const D3d9DrawState&, std::uint32_t, std::int32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override {}
            void draw_primitive(const D3d9DrawState&, std::uint32_t, std::uint32_t, std::uint32_t) override {}
            bool present(std::vector<std::uint8_t>* out, std::uint32_t* ow, std::uint32_t* oh) override {
                if (out == nullptr) {
                    ++no_rb;
                    return true;
                }
                ++with_rb;
                if (ow != nullptr) *ow = w;
                if (oh != nullptr) *oh = h;
                out->assign(static_cast<std::size_t>(w) * h * 4U, 0xABU);
                return true;
            }
        };

        namespace comi = wse::recomp::com;
        using d3d_test::com;
        using u32_test::call;
        Runtime rt;
        D3d9 d3d(rt);
        R7MockBackend mock;
        d3d.backend = &mock;
        std::vector<std::uint64_t> rb_frames, after_frames, legacy_frames;
        std::size_t rb_bytes = 0U;
        std::uint8_t rb_first = 0U;
        d3d.should_readback = [](std::uint64_t frame) { return frame == 2U; };
        d3d.on_present_rgba = [&](std::uint64_t frame, std::span<const std::uint8_t> rgba,
                                  std::uint32_t rw, std::uint32_t rh) {
            rb_frames.push_back(frame);
            if (rw == 16U && rh == 12U && !rgba.empty()) {
                rb_bytes = rgba.size();
                rb_first = rgba[0];
            }
        };
        d3d.on_after_present = [&](std::uint64_t frames) { after_frames.push_back(frames); };
        d3d.on_present = [&](std::uint64_t frames) { legacy_frames.push_back(frames); };
        (void)d3d.install();

        GuestStack stack(256 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        const std::uint64_t d9 = call(rt, s, "d3d9.dll", "Direct3DCreate9", {32});
        alignas(8) std::uint8_t pp[64] = {};
        const std::uint32_t w = 16U, h = 12U, one = 1U, d24 = kD3dFmtD24S8;
        std::memcpy(pp, &w, 4);
        std::memcpy(pp + 4, &h, 4);
        std::memcpy(pp + 44, &one, 4);
        std::memcpy(pp + 48, &d24, 4);
        std::uint64_t dev = 0U;
        (void)com(s, d9, comi::kIDirect3D9, "CreateDevice", {0, 1, 0, 0x40, va(pp), va(&dev)});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});
        (void)com(s, dev, comi::kIDirect3DDevice9, "Present", {0, 0, 0, 0});

        expect(mock.no_rb == 1U && mock.with_rb == 1U &&
                   rb_frames.size() == 1U && rb_frames[0] == 2U &&
                   rb_bytes == 16U * 12U * 4U && rb_first == 0xABU &&
                   after_frames.size() == 2U && after_frames[0] == 1U && after_frames[1] == 2U &&
                   legacy_frames.size() == 2U && legacy_frames[0] == 1U && legacy_frames[1] == 2U,
               "R7 D3d9 hooks: selective should_readback, on_present_rgba, on_after_present, and on_present all fire in order");
    }

    // 3. User32 GetCursorPos/SetCursorPos offset by main window origin when coupled to InputHub.
    {
        Runtime rt;
        const FnRow rows[] = {{u32_test::kProcVa, &u32_test::wndproc}};
        rt.add_table(rows, 1);
        RecompInputHub hub;
        hub.set_screen_size(1280, 720);
        hub.set_surface_size(1280, 720);
        User32 u32(rt, DisplayConfig{1280, 720});
        u32.input_hub = &hub;
        (void)u32.install();

        GuestStack stack(256 * 1024);
        CpuState s{};
        stack.prepare(s);
        rt.attach(s);
        alignas(16) static std::uint8_t cur_teb[0x2000]{};
        s.teb = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(cur_teb));
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto U = [&](const char* name, std::initializer_list<std::uint64_t> args) {
            return u32_test::call(rt, s, "USER32.dll", name, args);
        };

        alignas(8) std::uint8_t wc[80] = {};
        const std::uint32_t wc_size = 80;
        std::memcpy(wc, &wc_size, 4);
        std::memcpy(wc + 8, &u32_test::kProcVa, 8);
        const std::uint64_t cname = va(u"R7CursorWin");
        std::memcpy(wc + 64, &cname, 8);
        (void)U("RegisterClassExW", {va(wc)});
        const std::uint64_t hwnd = U("CreateWindowExW", {
            0, va(u"R7CursorWin"), va(u"WSE2"), 0x10CF0000U,
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(128)),
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(-24)),
            1024, 768, 0, 0, 0, 0});
        expect(hwnd != 0, "R7 Cursor: offset window created");

        hub.inject_mouse_move_abs(185, 290);
        std::int32_t pt[2] = {};
        expect(U("GetCursorPos", {va(pt)}) == 1 && pt[0] == 313 && pt[1] == 266,
               "R7 Cursor: GetCursorPos adds window origin (128, -24)");
        expect(U("ScreenToClient", {hwnd, va(pt)}) == 1 && pt[0] == 185 && pt[1] == 290,
               "R7 Cursor: GetCursorPos + ScreenToClient recovers exact client (185, 290)");

        std::int32_t c2s[2] = {640, 10};
        expect(U("ClientToScreen", {hwnd, va(c2s)}) == 1 && c2s[0] == 768 && c2s[1] == -14 &&
                   U("SetCursorPos", {static_cast<std::uint64_t>(static_cast<std::uint32_t>(c2s[0])),
                                      static_cast<std::uint64_t>(static_cast<std::uint32_t>(c2s[1]))}) == 1,
               "R7 Cursor: SetCursorPos accepts negative Y screen origin without clamping");
        int hx = 0, hy = 0;
        hub.get_cursor_pos(hx, hy);
        expect(hx == 640 && hy == 10,
               "R7 Cursor: SetCursorPos round-trips back to exact client (640, 10)");
    }
}

void test_r8_wave_features() {
    namespace sh = wse::recomp::shim;
    namespace tb = wse::recomp::teb;
    namespace kn = wse::recomp::kernel;
    using thr_test::call;

    // 1. Runtime O(1) hash lookup + cross-batch external call patching.
    {
        Runtime rt;
        const FnRow rows[] = {
            {0x140100000ULL, &rt_test::leaf},
            {0x140100040ULL, &rt_test::caller},
        };
        rt.add_table(rows, 2);
        expect(rt.find(0x140100000ULL) == &rt_test::leaf &&
                   rt.find(0x140100040ULL) == &rt_test::caller &&
                   rt.find(0x140100080ULL) == nullptr,
               "R8 Runtime: O(1) hash table finds registered functions and rejects missing VAs");

        GuestFn sentinel = [](CpuState*) {};
        GuestFn slots[3] = {sentinel, sentinel, sentinel};
        const std::uint64_t vas[3] = {0x140100000ULL, 0x140999999ULL, 0x140100040ULL};
        const std::size_t patched = rt.patch_external_calls(slots, vas, 3);
        expect(patched == 2 && slots[0] == &rt_test::leaf && slots[1] == sentinel &&
                   slots[2] == &rt_test::caller,
               "R8 Runtime: patch_external_calls patches resolved VAs and preserves unresolved stubs");
    }

    // 2. Atomic savegame writes + 3-version rolling backups + on_save_written callback.
    {
        wse::platform::MemoryVfs install_vfs;
        wse::platform::MemoryVfs user_vfs;
        std::vector<std::uint8_t> img(0x1000, 0);
        img[0x3C] = 0x80;
        PeImage pe;
        pe.image_base = 0x150000000ULL;
        pe.size_of_image = static_cast<std::uint32_t>(img.size());
        Runtime rt;
        std::vector<PeImport> imps;
        const char* fnames[] = {"CreateFileA", "WriteFile", "CloseHandle", "CreateDirectoryA", "FlushFileBuffers", "FindFirstFileA", "FindClose",
                                "CreateFileW", "ReadFile", "MultiByteToWideChar"};
        for (std::size_t i = 0; i < std::size(fnames); ++i) {
            imps.push_back({thr_test::slot(fnames[i]), "KERNEL32.dll", fnames[i], 0});
        }
        rt.name_imports(imps);
        tb::Process proc(rt, pe, img.data());
        kn::Kernel kern(rt);
        sh::FilesConfig fcfg;
        fcfg.install = &install_vfs;
        fcfg.user = &user_vfs;
        sh::Files files(rt, kern, fcfg);
        std::vector<std::string> saved_events;
        files.on_save_written = [&](const std::string& rel) { saved_events.push_back(rel); };
        sh::Memory mem(rt);
        sh::Strings str(rt, mem);
        (void)str.install();
        std::string err;
        expect(proc.init(&err) && kern.install() > 0 && files.install() > 0,
               "R8 Saves: files shim initializes");

        GuestStack stack(64 * 1024);
        CpuState s;
        stack.prepare(s);
        rt.attach(s);
        tb::GuestThread& t = proc.create_thread(0, 0);
        tb::Process::attach(s, t);
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };

        const char* sav_path = "C:\\Users\\Player\\Documents\\Mount&Blade Warband WSE2\\Native\\Savegames\\sg00.sav";
        (void)wse::platform::make_parent_dirs(user_vfs, "Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav");
        for (int ver = 1; ver <= 4; ++ver) {
            const std::uint64_t h = call(s, "CreateFileA", {va(sav_path), sh::kGenericWrite, 0, 0, sh::kCreateAlways, 0, 0});
            const std::string body = "WRDR_VERSION_" + std::to_string(ver);
            alignas(8) std::uint32_t written = 0;
            (void)call(s, "WriteFile", {h, va(body.data()), body.size(), va(&written), 0});
            (void)call(s, "CloseHandle", {h});
        }

        auto read_str = [&](const char* rel) {
            std::vector<std::uint8_t> out;
            if (!user_vfs.read_file(rel, out)) return std::string();
            return std::string(reinterpret_cast<const char*>(out.data()), out.size());
        };
        const std::string cur = read_str("Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav");
        const std::string b1 = read_str("Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav.bak1");
        const std::string b2 = read_str("Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav.bak2");
        const std::string b3 = read_str("Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav.bak3");
        expect(cur == "WRDR_VERSION_4" && b1 == "WRDR_VERSION_3" && b2 == "WRDR_VERSION_2" &&
                   b3 == "WRDR_VERSION_1" && saved_events.size() == 4,
               "R8 Saves: atomic write rotates .bak1/.bak2/.bak3 with exact non-empty payloads and fires callback");

        // Exported characters keep the player's real name on disk, whatever the game language
        // (issue 25); the game finds them again, also one put there by hand.
        for (const std::uint32_t cp : {1252U, 1251U}) {
            sh::set_active_ansi_code_page(cp);
            const std::string hero = cp == 1252U ? "\xD0\x98\xD0\xB2\xD0\xB0\xD0\xBD" : "\xD0\x9C\xD0\xB0\xD1\x8F";
            const std::string rel = "Documents/Mount&Blade Warband WSE2/Characters/" + hero + ".txt";
            const std::string path = "C:\\Users\\Player\\Documents\\Mount&Blade Warband WSE2\\Characters\\" + hero + ".txt";
            (void)wse::platform::make_parent_dirs(user_vfs, rel);
            alignas(8) std::uint8_t fd[320];
            // As the game's CRT opens a file: the path made wide with CP_ACP, then CreateFileW.
            const auto crt_open = [&](const std::string& p, std::uint64_t access, std::uint64_t how) {
                alignas(8) std::uint16_t wide[260];
                (void)call(s, "MultiByteToWideChar", {0, 1, va(p.c_str()), ~std::uint64_t{0}, va(wide), 260});
                return call(s, "CreateFileW", {va(wide), access, 3, 0, how, 0x80, 0});
            };
            const bool before = call(s, "FindFirstFileA", {va(path.c_str()), va(fd)}) != sh::kInvalidHandleValue;
            const std::uint64_t h = crt_open(path, sh::kGenericWrite, sh::kCreateAlways);
            alignas(8) std::uint32_t written = 0;
            (void)call(s, "WriteFile", {h, va("name"), 4, va(&written), 0});
            (void)call(s, "CloseHandle", {h});
            const std::uint64_t found = call(s, "FindFirstFileA", {va(path.c_str()), va(fd)});
            expect(!before && read_str(rel.c_str()) == "name" && found != sh::kInvalidHandleValue,
                   "R8 Characters: an exported character keeps its real name and is found again");
            (void)call(s, "FindClose", {found});
            char body[8]{};
            alignas(8) std::uint32_t got = 0;
            const std::uint64_t in = crt_open(path, sh::kGenericRead, sh::kOpenExisting);
            (void)call(s, "ReadFile", {in, va(body), 8, va(&got), 0});
            (void)call(s, "CloseHandle", {in});
            expect(got == 4 && std::string(body, 4) == "name", "R8 Characters: the import opens the file the check found");
            const std::string all = "C:\\Users\\Player\\Documents\\Mount&Blade Warband WSE2\\Characters\\\xD0\x98*.txt";
            const std::uint64_t listed = call(s, "FindFirstFileA", {va(all.c_str()), va(fd)});
            expect((listed != sh::kInvalidHandleValue) == (cp == 1251U),
                   "R8 Characters: a listing still leaves out names the code page cannot hold");
            if (listed != sh::kInvalidHandleValue) (void)call(s, "FindClose", {listed});
            const std::string other = "C:\\Users\\Player\\Documents\\Mount&Blade Warband WSE2\\" + hero + ".txt";
            const std::uint64_t o = crt_open(other, sh::kGenericWrite, sh::kCreateAlways);
            (void)call(s, "CloseHandle", {o});
            std::uint64_t size = 0;
            expect(!user_vfs.file_size("Documents/Mount&Blade Warband WSE2/" + hero + ".txt", size),
                   "R8 Characters: files outside the character folder keep the code page's name");
        }
        sh::set_active_ansi_code_page(1252);

        // A save that cannot be written (a folder is in the way of its temporary file).
        static int failures = 0;
        failures = 0;
        sh::Files::on_save_failed.store([] { ++failures; });
        const char* slot = "Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav";
        const std::string tmp = std::string(slot) + ".wse_tmp";
        const auto save = [&](const char* body, bool flush, bool unblock) {
            const std::uint64_t h = call(s, "CreateFileA", {va(sav_path), sh::kGenericWrite, 0, 0, sh::kCreateAlways, 0, 0});
            alignas(8) std::uint32_t written = 0;
            (void)call(s, "WriteFile", {h, va(body), std::strlen(body), va(&written), 0});
            const std::uint64_t flushed = flush ? call(s, "FlushFileBuffers", {h}) : 1;
            if (unblock) (void)user_vfs.remove_dir(tmp);
            (void)call(s, "CloseHandle", {h});
            return flushed;
        };
        expect(user_vfs.make_dir(tmp), "R8 Saves: block the temporary file");
        (void)save("LOST", false, false);
        expect(failures == 1 && read_str(slot) == "WRDR_VERSION_4" && saved_events.size() == 4,
               "R8 Saves: a failed save is reported and the old save stays");
        expect(save("LATE", true, true) == 0 && failures == 2 && read_str(slot) == "LATE" && saved_events.size() == 5,
               "R8 Saves: a failed flush says so, and closing the file writes it again");
        expect(save("GOOD", true, false) == 1 && failures == 2 && read_str(slot) == "GOOD", "R8 Saves: a good save reports nothing");
        sh::Files::on_save_failed.store(nullptr);

        // Another thread looks at the open files all the time: a save is still on disk once
        // CloseHandle has returned (the game may quit right after), not when that thread lets go.
        {
            std::atomic<bool> stop{false};
            std::thread looker([&] {
                while (!stop.load()) (void)files.open_summary();
            });
            int late = 0;
            for (int i = 0; i < 400; ++i) {
                const std::string body = "RACE_" + std::to_string(i);
                (void)save(body.c_str(), false, false);
                if (saved_events.size() != 7U + static_cast<std::size_t>(i)) ++late;
            }
            stop.store(true);
            looker.join();
            expect(late == 0 && read_str(slot) == "RACE_399", "R8 Saves: closing a save writes it, whoever else looks at it");
        }
    }

    // 3. Deterministic SessionLog record & replay (clocks, RNG, frame marks, inputs).
    {
        const std::string path = "wse_r8_session_test.bin";
        sh::SessionLog rec;
        expect(rec.start_record(path), "R8 Replay: start_record creates binary log");
        (void)rec.on_qpc(123456789LL);
        (void)rec.on_tick32(4242U);
        (void)rec.on_tick64(9988776655ULL);
        (void)rec.on_time_get_time(7777U);
        std::uint8_t rng_in[4] = {0xDE, 0xAD, 0xBE, 0xEF};
        rec.on_rtl_random(rng_in, sizeof(rng_in));
        sh::SessionInputEvent ev{};
        ev.tag = sh::SessionEventTag::input_key;
        ev.a = 0x11;
        ev.b = 1;
        ev.fx = 0.5F;
        rec.record_input(ev);
        rec.record_frame_mark(1ULL);
        rec.stop();

        sh::SessionLog rep;
        expect(rep.start_replay(path), "R8 Replay: start_replay loads WSE2RPL1 binary log");
        const std::int64_t qpc = rep.on_qpc(0LL);
        const std::uint32_t t32 = rep.on_tick32(0U);
        const std::uint64_t t64 = rep.on_tick64(0ULL);
        const std::uint32_t tgt = rep.on_time_get_time(0U);
        std::uint8_t rng_out[4] = {};
        rep.on_rtl_random(rng_out, sizeof(rng_out));
        expect(qpc == 123456789LL && t32 == 4242U && t64 == 9988776655ULL && tgt == 7777U &&
                   std::memcmp(rng_in, rng_out, sizeof(rng_in)) == 0,
               "R8 Replay: clocks and RtlGenRandom replay byte-identically");
        const auto drained = rep.pop_replay_inputs_for_frame(1ULL);
        expect(drained.size() == 1 && drained[0].tag == sh::SessionEventTag::input_key &&
                   drained[0].a == 0x11 && drained[0].b == 1,
               "R8 Replay: per-frame input stream drains up to frame mark");
        rep.stop();
        std::remove(path.c_str());

        // Also verify live RecompInputHub injections record into SessionLog::shared().
        const std::string hub_path = "wse_r8_hub_session_test.bin";
        sh::RecompInputHub rec_hub;
        expect(sh::SessionLog::shared().start_record(hub_path),
               "R8 Replay: shared SessionLog starts recording for input hub");
        rec_hub.inject_key(0x1E, true);
        rec_hub.inject_mouse_button(0, true);
        sh::SessionLog::shared().record_frame_mark(1ULL);
        sh::SessionLog::shared().stop();
        expect(sh::SessionLog::shared().start_replay(hub_path),
               "R8 Replay: shared SessionLog loads hub-recorded session");
        const auto hub_drained = sh::SessionLog::shared().pop_replay_inputs_for_frame(1ULL);
        sh::SessionLog::shared().stop();
        std::remove(hub_path.c_str());
        expect(hub_drained.size() == 2 && hub_drained[0].tag == sh::SessionEventTag::input_key &&
                   hub_drained[0].a == 0x1E && hub_drained[1].tag == sh::SessionEventTag::input_mouse_btn &&
                   hub_drained[1].a == 0 && hub_drained[1].b == 1,
               "R8 Replay: RecompInputHub injections are recorded into SessionLog::shared()");
    }

    // 4. Touch Layout Editor (edit mode drag clamped to safe area + JSON round-trip + reset).
    {
        sh::RecompInputHub hub;
        hub.set_screen_size(1000, 500);
        hub.set_surface_size(1000, 500);
        hub.set_safe_area(wse::platform::SafeAreaInsets{0.08F, 0.05F, 0.08F, 0.05F});
        hub.set_inferred_scene(sh::TouchScene::battle);
        hub.on_show_cursor(false);

        auto parse_attack = [](const std::string& json, float& nx, float& ny) -> bool {
            const std::size_t p = json.find("\"attack\":[");
            if (p == std::string::npos) return false;
            return std::sscanf(json.c_str() + p + 10, "%f,%f", &nx, &ny) == 2;
        };

        const std::string initial_json = hub.export_layout_json();
        float init_nx = -1.0F, init_ny = -1.0F;
        expect(parse_attack(initial_json, init_nx, init_ny) && init_nx > 0.0F,
               "R8 TouchEditor: export_layout_json includes battle buttons");

        hub.set_edit_mode(true);
        expect(hub.edit_mode(), "R8 TouchEditor: set_edit_mode toggles edit mode");
        const float ax = 0.08F * 1000.0F + init_nx * (1000.0F * (1.0F - 0.16F));
        const float ay = 0.05F * 500.0F + init_ny * (500.0F * (1.0F - 0.10F));
        hub.on_touch_event(1, 0, ax, ay);          // DOWN on attack
        hub.on_touch_event(1, 2, 995.0F, 10.0F);   // MOVE past right/top safe insets
        hub.on_touch_event(1, 1, 995.0F, 10.0F);   // UP
        hub.set_edit_mode(false);

        const std::string moved_json = hub.export_layout_json();
        float moved_nx = 0.0F, moved_ny = 0.0F;
        expect(moved_json != initial_json && parse_attack(moved_json, moved_nx, moved_ny) &&
                   moved_nx >= 0.96F && moved_nx <= 0.971F && moved_ny >= 0.039F && moved_ny <= 0.05F,
               "R8 TouchEditor: dragging in edit mode updates layout and clamps inside safe area");

        hub.reset_layout_to_defaults();
        expect(hub.export_layout_json() == initial_json,
               "R8 TouchEditor: reset_layout_to_defaults restores initial layout");

        expect(hub.import_layout_json(moved_json) && hub.export_layout_json() == moved_json,
               "R8 TouchEditor: import_layout_json restores exported custom layout");
    }
}

void test_native_keyboard_and_non_widescreen() {
    namespace sh = wse::recomp::shim;

    // 1. Native PC keyboard: Win32 lParam encoding, repeat handling, non-duplicating inject_char,
    //    and release_all clearing every held physical key + posting WM_KEYUP.
    {
        sh::RecompInputHub hub;
        struct WmMsg {
            std::uint32_t msg;
            std::uint64_t wp;
            std::uint64_t lp;
        };
        std::vector<WmMsg> msgs;
        hub.set_window_msg_sink([&](std::uint32_t m, std::uint64_t wp, std::uint64_t lp) {
            msgs.push_back({m, wp, lp});
        });

        // Initial press of Left Arrow (extended DIK 0xCB, VK_LEFT 0x25).
        hub.inject_key(sh::dik::kLeft, true, 0x25U);
        // Key repeat of Left Arrow: DirectInput stays deduplicated (1 event), USER32 gets repeat WM_KEYDOWN.
        hub.inject_key(sh::dik::kLeft, true, 0x25U);
        std::array<std::uint8_t, 256> ks{};
        hub.fill_dinput_keyboard_state(ks.data(), ks.size());
        std::uint8_t ev_buf[24 * 8]{};
        const std::uint32_t di_events = hub.read_dinput_events(false, 24U, ev_buf, 8U, false);
        expect(ks[sh::dik::kLeft] == 0x80U && di_events == 1U,
               "Keyboard: DirectInput holds key without duplicate buffered edges on key repeat");
        expect(msgs.size() == 2U && msgs[0].msg == 0x0100U && msgs[0].wp == 0x25U &&
                   ((msgs[0].lp >> 16U) & 0x7FU) == (sh::dik::kLeft & 0x7FU) &&
                   ((msgs[0].lp >> 24U) & 1U) == 1U && ((msgs[0].lp >> 30U) & 1U) == 0U &&
                   msgs[1].msg == 0x0100U && ((msgs[1].lp >> 30U) & 1U) == 1U,
               "Keyboard: WM_KEYDOWN carries scan code, extended bit, and previous-down repeat bit");

        // Physical Backspace: inject_key + inject_char(0x08) must emit 1 WM_KEYDOWN + 1 WM_CHAR (no premature WM_KEYUP).
        msgs.clear();
        hub.inject_key(sh::dik::kBackspace, true, 0x08U);
        hub.inject_char(0x08U, sh::dik::kBackspace);
        expect(msgs.size() == 2U && msgs[0].msg == 0x0100U && msgs[0].wp == 0x08U &&
                   msgs[1].msg == 0x0102U && msgs[1].wp == 0x08U,
               "Keyboard: physical Backspace sends WM_KEYDOWN + WM_CHAR without duplicate key events");

        // Hold W + RShift + RCtrl, then call release_all(): every physical key must release cleanly.
        msgs.clear();
        hub.inject_key(sh::dik::kW, true, 'W');
        hub.inject_key(sh::dik::kRShift, true, 0x10U);
        hub.inject_key(sh::dik::kRCtrl, true, 0x11U);
        msgs.clear();
        hub.release_all();
        hub.fill_dinput_keyboard_state(ks.data(), ks.size());
        bool any_still_down = false;
        for (std::size_t k = 1U; k < ks.size(); ++k) {
            if (ks[k] != 0U) any_still_down = true;
        }
        bool saw_w_up = false;
        for (const auto& m : msgs) {
            if (m.msg == 0x0101U && m.wp == 'W' && ((m.lp >> 31U) & 1U) == 1U) saw_w_up = true;
        }
        expect(!any_still_down && saw_w_up,
               "Keyboard: release_all clears all held physical DirectInput keys and posts WM_KEYUP");

        // Shared VK (LShift + RShift both VK_SHIFT=0x10) and middle mouse button must release cleanly on release_all().
        hub.inject_key(sh::dik::kLShift, true, 0x10U);
        hub.inject_key(sh::dik::kRShift, true, 0x10U);
        hub.inject_key(sh::dik::kRShift, false, 0x10U);
        hub.inject_mouse_button(2, true);
        msgs.clear();
        hub.release_all();
        hub.fill_dinput_keyboard_state(ks.data(), ks.size());
        std::array<std::uint8_t, 20> ms{};
        hub.fill_dinput_mouse_state(ms.data(), ms.size());
        bool saw_lshift_up = false;
        bool saw_mbutton_up = false;
        for (const auto& m : msgs) {
            if (m.msg == 0x0101U && m.wp == 0x10U && ((m.lp >> 16U) & 0x7FU) == sh::dik::kLShift) {
                saw_lshift_up = true;
            }
            if (m.msg == 0x0208U) saw_mbutton_up = true;
        }
        expect(ks[sh::dik::kLShift] == 0U && ms[14] == 0U && saw_lshift_up && saw_mbutton_up,
               "Keyboard & Mouse: shared-VK LShift and middle mouse button release cleanly on release_all");
    }

    // 2. Non-widescreen & tablet aspect ratios: 4:3, 3:2, 16:10, 16:9, 20:9.
    {
        const int cases[][2] = {
            {1440, 1080},  // 4:3 tablet
            {1620, 1080},  // 3:2 tablet
            {1728, 1080},  // 16:10 tablet
            {1920, 1080},  // 16:9 display
            {2412, 1080},  // 20:9 phone
        };
        for (const auto& c : cases) {
            const int w = c[0];
            const int h = c[1];
            sh::RecompInputHub hub;
            hub.set_screen_size(w, h);
            hub.set_surface_size(w, h);

            // Check Campaign Map adjacent buttons never overlap (previously stop_rest & fast_travel overlapped on 4:3).
            hub.set_inferred_scene(sh::TouchScene::campaign_map);
            hub.on_show_cursor(true);
            // Mark stop_rest, fast_travel, map_camera, map_look as custom_icon in JSON to query exact rendered circles.
            const std::string custom_json =
                "{\"version\":2,\"meta\":{"
                "\"stop_rest\":{\"label\":\"Rest\",\"icon\":\"rest\",\"custom_icon\":1},"
                "\"fast_travel\":{\"label\":\"Fast\",\"icon\":\"fast_travel\",\"custom_icon\":1},"
                "\"map_camera\":{\"label\":\"Follow\",\"icon\":\"map_follow\",\"custom_icon\":1},"
                "\"map_look\":{\"label\":\"Look\",\"icon\":\"map_look\",\"custom_icon\":1},"
                "\"attack\":{\"label\":\"Attack\",\"icon\":\"sword\",\"custom_icon\":1},"
                "\"defend\":{\"label\":\"Defend\",\"icon\":\"shield\",\"custom_icon\":1},"
                "\"switch_weapon\":{\"label\":\"Weapon\",\"icon\":\"weapon\",\"custom_icon\":1}"
                "}}";
            expect(hub.import_layout_json(custom_json), "Non-widescreen: import custom_icon metadata");
            const auto map_pos = hub.visible_custom_icon_buttons(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
            auto find_pos = [](const std::vector<sh::CustomIconButtonPos>& v, std::string_view id) -> const sh::CustomIconButtonPos* {
                for (const auto& it : v) {
                    if (it.id == id) return &it;
                }
                return nullptr;
            };
            const auto* rest = find_pos(map_pos, "stop_rest");
            const auto* fast = find_pos(map_pos, "fast_travel");
            const auto* cam = find_pos(map_pos, "map_camera");
            const auto* look = find_pos(map_pos, "map_look");
            expect(rest != nullptr && fast != nullptr && cam != nullptr && look != nullptr,
                   "Non-widescreen: campaign map buttons visible");
            if (rest != nullptr && fast != nullptr && cam != nullptr && look != nullptr) {
                const float d_left = std::hypot(fast->cx - rest->cx, fast->cy - rest->cy);
                const float d_right = std::hypot(look->cx - cam->cx, look->cy - cam->cy);
                expect(d_left > rest->radius + fast->radius && d_right > cam->radius + look->radius,
                       "Non-widescreen: campaign map adjacent buttons do not overlap");
            }

            // Battle cluster non-overlap check.
            hub.set_inferred_scene(sh::TouchScene::battle);
            hub.on_show_cursor(false);
            const auto bat_pos = hub.visible_custom_icon_buttons(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
            const auto* atk = find_pos(bat_pos, "attack");
            const auto* def = find_pos(bat_pos, "defend");
            const auto* swp = find_pos(bat_pos, "switch_weapon");
            expect(atk != nullptr && def != nullptr && swp != nullptr, "Non-widescreen: battle buttons visible");
            if (atk != nullptr && def != nullptr && swp != nullptr) {
                const float d_ad = std::hypot(atk->cx - def->cx, atk->cy - def->cy);
                const float d_ds = std::hypot(def->cx - swp->cx, def->cy - swp->cy);
                expect(d_ad > atk->radius + def->radius && d_ds > def->radius + swp->radius,
                       "Non-widescreen: battle attack/defend/weapon buttons do not overlap");
            }

            // Letterbox check: 16:9 backbuffer (1280x720) inside a 4:3 viewport (1440x1080) stays inside [135..945] Y.
            if (w == 1440 && h == 1080) {
                hub.set_screen_size(1280, 720);
                hub.set_surface_size(1440, 1080);
                const auto lb_pos = hub.visible_custom_icon_buttons(1440U, 1080U);
                const auto* lb_atk = find_pos(lb_pos, "attack");
                expect(lb_atk != nullptr && lb_atk->cy >= 135.0F && lb_atk->cy <= 945.0F,
                       "Non-widescreen: custom icon positions map inside 16:9 letterbox on 4:3 tablet");
            }
        }
    }
}

}  // namespace

namespace wse::selftest {

int run_recomp_suite(const char* fixture_path) {
    (void)fixture_path;
    g_failures = 0;
    test_decoder_operands();
    test_interpreter_flags();
    test_function_decode_and_run();
    test_pe_reader();
    test_pdb_reader();
    test_r0_vectors();
    test_decode_alu_forms();
    test_decode_group1();
    test_decode_modrm_sib();
    test_decode_moves();
    test_decode_extensions();
    test_decode_lea();
    test_decode_stack_ret_nop();
    test_decode_branches();
    test_decode_test_insns();
    test_decode_inc_dec();
    test_decode_rejections();
    test_interp_flags_exhaustive();
    test_eval_cond_exhaustive();
    test_register_and_memory_writes();
    test_runtime_dispatch();
    test_r2_rig();
    test_import_bridge();
    test_thread_environment();
    test_threads_and_sync();
    test_threadpool();
    test_time_crt_sysinfo();
    test_strings_memory();
    test_files();
    test_modules();
    test_advapi();
    test_user32();
    test_net_system();
    test_d3dx_math();
    test_d3d9();
    test_fmod_steam();
    test_r4_shim_edge_cases();
    test_host_stack();
    test_game_screen_scene();
    test_fx_effects();
    test_d3d9_capture();
    test_d3d9_backend_and_preshader();
    test_unwinder();
    test_r6_fmod_audio_and_haptics();
    test_r6_input_shims_and_adaptive_touch();
    test_r6_mod_controls_detector_and_icons();
    test_cpu_topology_classify();
    test_r7_scripted_input_and_d3d9_hooks();
    test_r8_wave_features();
    test_native_keyboard_and_non_widescreen();
    // R9 Wave 4 & 5: shader active-constant tracking, texture cache LRU pruning, on_missing_library,
    // and Runtime::current_thread_state().
    {
        // ps_2_0: mov r0, c5; mov oC0, r0; end -> max_c_reg == 6, !uses_rel_c, !uses_int_c, !uses_bool_c
        const std::vector<std::uint8_t> ps_bytes = {
            0x00, 0x02, 0xFF, 0xFF,
            0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x0F, 0x80, 0x05, 0x00, 0xE4, 0xA0,
            0x01, 0x00, 0x00, 0x02, 0x00, 0x08, 0x0F, 0x80, 0x00, 0x00, 0xE4, 0x80,
            0xFF, 0xFF, 0x00, 0x00,
        };
        d3d9sh::Shader sh;
        const bool sh_ok = d3d9sh::translate(ps_bytes, sh);
        expect(sh_ok && sh.error.empty() && sh.max_c_reg == 6U && !sh.uses_rel_c && !sh.uses_int_c && !sh.uses_bool_c,
               "R9 Wave 4: d3d9sh::Shader tracks max_c_reg");

        // ps_2_0: cmp r0, -c5.x, c1, c2; mov oC0, r0 -> the condition is a constant: wse_cmp_spec slot 0,
        // with the runtime select kept for draws the backend cannot decide.
        const std::vector<std::uint32_t> cmp_ps = {0xFFFF0200U, 0x04000058U, 0x800F0000U, 0xA1000005U, 0xA0E40001U,
                                                   0xA0E40002U, 0x02000001U, 0x800F0800U, 0x80E40000U, 0x0000FFFFU};
        d3d9sh::Shader cmp_sh;
        const bool cs_ok = d3d9sh::translate(std::span<const std::uint32_t>(cmp_ps), cmp_sh);
        expect(cs_ok && cmp_sh.cmp_count == 1U && cmp_sh.cmp_conds[0].reg == 5U && cmp_sh.cmp_conds[0].comp == 0U &&
                   cmp_sh.cmp_conds[0].neg && cmp_sh.glsl.find("layout(constant_id = 2) const uint wse_cmp_spec = 0u;") != std::string::npos &&
                   cmp_sh.glsl.find("((wse_cmp_spec & 256u) != 0u) ? (u.c[1]) : (u.c[2])") != std::string::npos &&
                   cmp_sh.glsl.find("greaterThanEqual((-(u.c[5]).xxxx), vec4(0.0))") != std::string::npos,
               "d3d9sh: cmp on a constant becomes a wse_cmp_spec select");

        // vs_2_0: expp r0, c0.x; logp r1, c0.y; lit r2, c1 (older mods' shaders).
        const std::vector<std::uint32_t> old_vs = {0xFFFE0200U, 0x0200004EU, 0x800F0000U, 0xA0000000U, 0x0200004FU,
                                                   0x800F0001U, 0xA0550000U, 0x02000010U, 0x800F0002U, 0xA0E40001U,
                                                   0x02000001U, 0xC00F0000U, 0x80E40002U, 0x0000FFFFU};
        d3d9sh::Shader old_sh;
        const bool old_ok = d3d9sh::translate(std::span<const std::uint32_t>(old_vs), old_sh);
        expect(old_ok && old_sh.glsl.find("exp2(") != std::string::npos && old_sh.glsl.find("log2(") != std::string::npos &&
                   old_sh.glsl.find("pow((u.c[1]).y, clamp((u.c[1]).w, ") != std::string::npos,
               "d3d9sh: expp, logp and lit translate");

        // ps_2_x: if b3; mov oC0, c1; endif -> a wse_bool_mask specialization, no u.b[] read.
        const std::vector<std::uint32_t> if_ps = {0xFFFF0201U, 0x01000028U, 0xE0E40803U, 0x02000001U, 0x800F0800U,
                                                  0xA0E40001U, 0x0000002BU, 0x0000FFFFU};
        d3d9sh::Shader bs;
        const bool bs_ok = d3d9sh::translate(std::span<const std::uint32_t>(if_ps), bs);
        expect(bs_ok && bs.bool_regs == 8U && !bs.uses_bool_c && bs.glsl.find("u.b[") == std::string::npos &&
                   bs.glsl.find("if (((wse_bool_mask & 8u) != 0u)) {") != std::string::npos,
               "d3d9sh: if b# reads the wse_bool_mask specialization constant");

        // ps_2_0: dcl t0; dcl_2d s0; texldp r0, t0, s0; mov oC0, r0 with s0 a shadow map -> sampler2DShadow,
        // the depth test result in every component.
        const std::vector<std::uint32_t> shadow_ps = {0xFFFF0200U, 0x0200001FU, 0x80000000U, 0xB00F0000U, 0x0200001FU,
                                                      0x90000000U, 0xA00F0800U, 0x03010042U, 0x800F0000U, 0xB0E40000U,
                                                      0xA0E40800U, 0x02000001U, 0x800F0800U, 0x80E40000U, 0x0000FFFFU};
        d3d9sh::Shader plain, shadow;
        const bool pl_ok = d3d9sh::translate(std::span<const std::uint32_t>(shadow_ps), plain);
        const bool sd_ok = d3d9sh::translate(std::span<const std::uint32_t>(shadow_ps), shadow, 1U);
        expect(pl_ok && sd_ok && plain.glsl.find("uniform sampler2D s0;") != std::string::npos &&
                   plain.glsl.find("textureProj(s0, (t0))") != std::string::npos &&
                   shadow.glsl.find("uniform sampler2DShadow s0;") != std::string::npos &&
                   shadow.glsl.find("vec4(textureProj(s0, (t0)))") != std::string::npos,
               "d3d9sh: a shadow-map sampler samples as sampler2DShadow");

        namespace fs = std::filesystem;
        const fs::path lru_dir = fs::temp_directory_path() / "wse_r9_lru_test";
        std::error_code ec;
        fs::remove_all(lru_dir, ec);
        fs::create_directories(lru_dir, ec);
        for (int i = 0; i < 4; ++i) {
            std::ofstream(lru_dir / ("tex_" + std::to_string(i) + ".etc2"), std::ios::binary)
                << std::string(1024, 'x');
        }
        // Under the cap nothing is removed and the measured size comes back (the Vulkan device
        // keeps it as its running total, so it does not walk the directory on every write).
        const auto under = wse::asset::prune_texture_cache_lru(lru_dir, 8192U);
        expect(under.removed_files == 0U && under.remaining_bytes == 4096U,
               "R9: prune_texture_cache_lru under the cap keeps every file and reports the size");
        const auto pr = wse::asset::prune_texture_cache_lru(lru_dir, 2048U);
        expect(pr.removed_files >= 2U && pr.remaining_bytes <= 2048U,
               "R9 Wave 4: prune_texture_cache_lru evicts oldest entries");
        fs::remove_all(lru_dir, ec);

        // PGO recording adds a session to the profile already on disk.
        {
            PgoProfile base;
            base.hits[0x140001000ULL] = 900;
            base.hits[0x140002000ULL] = 100;
            base.total_samples = 1000;
            PgoProfile session;
            session.hits[0x140002000ULL] = 50;
            session.hits[0x140003000ULL] = 25;
            session.hits[0] = 7;  // never a function: ignored
            session.total_samples = 82;
            merge_pgo_profile(base, session);
            expect(base.hits.size() == 3U && base.hits[0x140001000ULL] == 900U && base.hits[0x140002000ULL] == 150U &&
                       base.hits[0x140003000ULL] == 25U && base.total_samples == 1075U,
                   "R9: merge_pgo_profile accumulates a session onto the saved profile");
        }

        Runtime rt;
        shim::Modules mods(rt);
        (void)mods.install();
        std::string missing_seen;
        mods.on_missing_library = [&](const std::string& req, const std::string& canon) {
            missing_seen = req + "|" + canon;
        };
        GuestStack st_mem;
        CpuState cs;
        st_mem.prepare(cs);
        rt.attach(cs);
        expect(Runtime::current_thread_state() == nullptr, "R9 Wave 5: tls_state null outside run");
        const std::uint64_t name_va = reinterpret_cast<std::uintptr_t>("thirdparty_mod.dll");
        cs.gpr[1] = name_va;
        const auto* load_shim = rt.named_shim("KERNEL32.dll", "LoadLibraryA");
        expect(load_shim != nullptr, "R9 Wave 5: LoadLibraryA shim present");
        if (load_shim != nullptr) (*load_shim)(cs);
        expect(missing_seen == "thirdparty_mod.dll|thirdparty_mod.dll",
               "R9 Wave 5: on_missing_library fires for unbundled DLL");
    }
    {
        GuestStack gs(64 * 1024);
        expect(gs.data() != nullptr && gs.usable_size() >= 64 * 1024 + 64,
               "GuestStack: allocates guarded usable range");
        std::memset(gs.data(), 0xA5, 64 * 1024);
        bool ok = true;
        for (std::size_t i = 0; i < 64 * 1024; ++i) {
            if (gs.data()[i] != 0xA5) {
                ok = false;
                break;
            }
        }
        CpuState gs_cpu;
        gs.prepare(gs_cpu);
        const std::uint64_t rsp = gs_cpu.gpr[static_cast<int>(Reg::rsp)];
        std::uint64_t ret_word = 0;
        std::memcpy(&ret_word, reinterpret_cast<const void*>(rsp), 8);
        expect(ok && (rsp % 16) == 8 && ret_word == GuestStack::kReturnSentinel,
               "GuestStack: whole usable range is writable and prepare sets aligned sentinel");
    }
    // Presenting-thread Win32 wait telemetry (`wait_stats.h`) & Linux `/proc` parsers.
    {
        namespace ws = wse::recomp::wait_stats;
        ws::reset_current_thread();
        const ws::Snapshot s0 = ws::current_thread_snapshot();
        double tot0 = -1.0;
        expect(ws::format_top_waits(s0, s0, 1.0, tot0) == "none" && tot0 == 0.0,
               "wait_stats: empty delta formats as none");

        // Synthetic snapshot ordering: verify top-3 descending by elapsed time + divisor averaging.
        ws::Snapshot prev{}, cur{};
        cur[static_cast<std::size_t>(ws::Kind::ReadFile)] = {1'000'000ULL, 10U};
        cur[static_cast<std::size_t>(ws::Kind::Sleep)] = {20'000'000ULL, 4U};
        cur[static_cast<std::size_t>(ws::Kind::WaitForSingleObject)] = {50'000'000ULL, 2U};
        cur[static_cast<std::size_t>(ws::Kind::EnterCriticalSection)] = {5'000'000ULL, 8U};
        double tot_ms = 0.0;
        const std::string top3 = ws::format_top_waits(prev, cur, 2.0, tot_ms);
        expect(top3.find("WaitForSingleObject(") == 0U &&
                   top3.find("Sleep(") != std::string::npos &&
                   top3.find("EnterCriticalSection(") != std::string::npos &&
                   top3.find("ReadFile(") == std::string::npos &&
                   tot_ms > 0.0,
               "wait_stats: format_top_waits picks top 3 by duration in descending order");

        // Live ScopedWait on current thread accumulates into thread-local table (isolated from worker thread).
        const ws::Snapshot before = ws::current_thread_snapshot();
        {
            const ws::ScopedWait w(ws::Kind::Sleep);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::thread worker([] {
            const ws::ScopedWait w(ws::Kind::ReadFile);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        worker.join();
        const ws::Snapshot after = ws::current_thread_snapshot();
        expect(after[static_cast<std::size_t>(ws::Kind::Sleep)].calls ==
                       before[static_cast<std::size_t>(ws::Kind::Sleep)].calls + 1U &&
                   after[static_cast<std::size_t>(ws::Kind::Sleep)].ticks >
                       before[static_cast<std::size_t>(ws::Kind::Sleep)].ticks &&
                   after[static_cast<std::size_t>(ws::Kind::ReadFile)].calls ==
                       before[static_cast<std::size_t>(ws::Kind::ReadFile)].calls,
               "wait_stats: ScopedWait tracks calling thread only");

        // `/proc/self/task/<tid>/stat` minflt (10) and majflt (12), even with parens/spaces in comm.
        std::uint64_t minf = 0, majf = 0;
        const char* sample_stat =
            "12345 (Render (main) 1) R 1 2 3 0 -1 4194304 98765 111 432 22 100 50 0 0 20 0 1 0 999\n";
        expect(ws::parse_proc_stat_faults(sample_stat, minf, majf) && minf == 98765U && majf == 432U,
               "wait_stats: parse_proc_stat_faults extracts minflt and majflt past nested comm parens");
        expect(!ws::parse_proc_stat_faults("12345 (short) R 1 2 3\n", minf, majf),
               "wait_stats: parse_proc_stat_faults rejects truncated stat line");

        // `/proc/self/task/<tid>/status` voluntary / nonvoluntary context switches.
        std::uint64_t vcs = 0, nvcs = 0;
        const char* sample_status =
            "Name:\tRenderThread\n"
            "State:\tR (running)\n"
            "voluntary_ctxt_switches:\t123456\n"
            "nonvoluntary_ctxt_switches:\t7890\n";
        expect(ws::parse_proc_status_ctxt_switches(sample_status, vcs, nvcs) && vcs == 123456U && nvcs == 7890U,
               "wait_stats: parse_proc_status_ctxt_switches extracts voluntary and nonvoluntary counts");
        expect(!ws::parse_proc_status_ctxt_switches("voluntary_ctxt_switches:\t5\n", vcs, nvcs),
               "wait_stats: parse_proc_status_ctxt_switches rejects missing nonvoluntary line");

        // FrameWaits top-K retention (keeps top 8 longest waits, tracks total_recorded).
        ws::clear_frame_waits();
        for (std::uint64_t i = 1; i <= 10; ++i) {
            ws::WaitDetail wd{};
            wd.handle = 0x100 + i * 4;
            wd.wait_ns = i * 1'000'000ULL;
            ws::record_wait_detail(wd);
        }
        const ws::FrameWaits topk = ws::take_frame_waits();
        std::uint64_t min_kept = ~std::uint64_t{0};
        for (std::size_t i = 0; i < topk.count; ++i) {
            min_kept = std::min(min_kept, topk.items[i].wait_ns);
        }
        expect(topk.count == ws::kMaxFrameWaits && topk.total_recorded == 10U && min_kept == 3'000'000ULL,
               "wait_stats: FrameWaits keeps the 8 longest waits and counts total_recorded");

        // Unsampled CPU/affinity formatting prints `?` instead of misleading `0.0` / `0x0`.
        {
            ws::WaitDetail unsampled{};
            unsampled.handle = 0x148;
            unsampled.wait_ns = 12'000'000ULL;
            unsampled.obj_kind = 1;
            unsampled.has_sig = true;
            unsampled.sig_work_wall_ns = 15'000'000ULL;
            unsampled.sig_work_cpu_ok = false;
            unsampled.sig_work_from_wake = true;
            unsampled.sig_cpu = -1;
            unsampled.sig_nice_ok = false;
            unsampled.sig_aff_ok = false;
            const std::string fmt_u = ws::format_wait_detail(unsampled);
            expect(fmt_u.find("sig_work=?/15.0ms(wake)") != std::string::npos &&
                       fmt_u.find("sig_cpu=?") != std::string::npos &&
                       fmt_u.find("sig_nice=?") != std::string::npos &&
                       fmt_u.find("sig_aff=?") != std::string::npos,
                   "wait_stats: unsampled signaller CPU/nice/affinity format as ?");
        }

        // End-to-end WaitForSingleObject attribution: creator, signaller thread/start/priority, work time, and timeout.
        {
            namespace tb = wse::recomp::teb;
            namespace kn = wse::recomp::kernel;
            namespace th = wse::recomp::threads;
            constexpr std::uint64_t kWorkerStart = 0x1404d46acULL;
            struct WorkerArgs {
                std::uint64_t ev = 0;
                std::uint64_t go_exit = 0;
                std::atomic<bool> ready_for_ev{false};
            } wargs;
            std::vector<std::uint8_t> img(0x1000, 0);
            img[0x3C] = 0x80;
            PeImage pe;
            pe.image_base = 0x140000000ULL;
            pe.size_of_image = static_cast<std::uint32_t>(img.size());
            Runtime rt;
            std::vector<PeImport> named;
            for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
                named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
            }
            rt.name_imports(named);
            auto worker_entry = [](CpuState* s) {
                auto* a = reinterpret_cast<WorkerArgs*>(static_cast<std::uintptr_t>(s->gpr[1]));
                (void)thr_test::call(*s, "SetThreadPriority", {tb::kCurrentThread, static_cast<std::uint64_t>(std::int64_t{-1})});
                while (!a->ready_for_ev.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                (void)thr_test::call(*s, "SetEvent", {a->ev});
                (void)thr_test::call(*s, "WaitForSingleObject", {a->go_exit, 5000});
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                s->gpr[0] = 0;
                std::uint64_t ret = 0;
                std::memcpy(&ret, reinterpret_cast<const void*>(s->gpr[4]), 8);
                s->gpr[4] += 8;
                s->rip = ret;
            };
            const FnRow rows[] = {{kWorkerStart, worker_entry}};
            rt.add_table(rows, std::size(rows));
            std::string err;
            tb::Process proc(rt, pe, img.data());
            kn::Kernel kern(rt);
            th::Threads thr(rt, proc, kern);
            expect(proc.init(&err) && kern.install() >= 10 && thr.install() >= 5,
                   "wait_stats: kernel/threads shims bind for attribution test");
            GuestStack stack(256 * 1024);
            CpuState s;
            stack.prepare(s);
            rt.attach(s);
            tb::GuestThread& main_thread = proc.create_thread(0, 0);
            tb::Process::attach(s, main_thread);

            wargs.ev = thr_test::call(s, "CreateEventW", {0, 0, 0, 0});
            wargs.go_exit = thr_test::call(s, "CreateEventW", {0, 0, 0, 0});
            ws::clear_frame_waits();
            const std::uint64_t hthr = thr_test::call(
                s, "CreateThread", {0, 0, kWorkerStart, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&wargs)), 0, 0});
            wargs.ready_for_ev.store(true, std::memory_order_release);
            const std::uint64_t wr_ev = thr_test::call(s, "WaitForSingleObject", {wargs.ev, 5000});
            const ws::FrameWaits fw_ev = ws::take_frame_waits();
            const ws::WaitDetail d_ev = fw_ev.count > 0U ? fw_ev.items[0] : ws::WaitDetail{};
            auto tag_fn = [](int c) -> char { return c >= 6 ? 'F' : 'S'; };
            const std::string fmt_ev = ws::format_wait_detail(d_ev, tag_fn);
            expect(wr_ev == kn::kWaitObject0 && fw_ev.count == 1U && d_ev.handle == wargs.ev &&
                       d_ev.obj_kind == static_cast<std::uint8_t>(kn::Kind::event) && !d_ev.manual_reset &&
                       d_ev.blocked && d_ev.wait_rip == 0x140031000ULL && d_ev.create_rip == 0x140031000ULL &&
                       d_ev.has_sig && d_ev.sig_new && d_ev.sig_start == kWorkerStart &&
                       std::string(d_ev.sig_name) == "g1404d46ac" && d_ev.sig_rip == 0x140031000ULL &&
                       d_ev.sig_win_prio == -1 && d_ev.sig_work_wall_ns > 0U &&
                       fmt_ev.find("kind=event(auto)") != std::string::npos &&
                       fmt_ev.find("sig=g1404d46ac(") != std::string::npos &&
                       fmt_ev.find("sig_winprio=-1") != std::string::npos,
                   "wait_stats: WaitForSingleObject captures event creator, signaller start/name/priority, and work time");

            // Waiting on the worker thread handle captures kind=thread(start=...) and exiting thread metadata.
            (void)thr_test::call(s, "SetEvent", {wargs.go_exit});
            const std::uint64_t wr_thr = thr_test::call(s, "WaitForSingleObject", {hthr, 5000});
            const ws::FrameWaits fw_thr = ws::take_frame_waits();
            const ws::WaitDetail d_thr = fw_thr.count > 0U ? fw_thr.items[0] : ws::WaitDetail{};
            const std::string fmt_thr = ws::format_wait_detail(d_thr, tag_fn);
            expect(wr_thr == kn::kWaitObject0 && fw_thr.count == 1U &&
                       d_thr.obj_kind == static_cast<std::uint8_t>(kn::Kind::thread) &&
                       d_thr.target_thread_start == kWorkerStart && d_thr.has_sig &&
                       d_thr.sig_start == kWorkerStart && d_thr.sig_win_prio == -1 &&
                       fmt_thr.find("kind=thread(start=0x1404d46ac)") != std::string::npos,
                   "wait_stats: WaitForSingleObject on thread handle captures target start and exiting thread metadata");

            // Timeout leaves has_sig=false and formats res=TIMEOUT sig=none.
            const std::uint64_t wr_to = thr_test::call(s, "WaitForSingleObject", {wargs.ev, 15});
            const ws::FrameWaits fw_to = ws::take_frame_waits();
            const ws::WaitDetail d_to = fw_to.count > 0U ? fw_to.items[0] : ws::WaitDetail{};
            const std::string fmt_to = ws::format_wait_detail(d_to);
            expect(wr_to == kn::kWaitTimeout && fw_to.count == 1U && !d_to.has_sig &&
                       fmt_to.find("res=TIMEOUT") != std::string::npos &&
                       fmt_to.find("sig=none") != std::string::npos,
                   "wait_stats: timed-out WaitForSingleObject records TIMEOUT with sig=none");

            (void)thr_test::call(s, "CloseHandle", {hthr});
            (void)thr_test::call(s, "CloseHandle", {wargs.go_exit});
            (void)thr_test::call(s, "CloseHandle", {wargs.ev});
            thr.join_all();
        }
    }
    // crt_native: host memcpy/memmove/memset/floorf/ceilf return like the x86 functions.
    {
        namespace cn = wse::recomp::crt_native;
        alignas(16) std::uint64_t stack[4] = {0, 0, 0, 0};
        auto call = [&](GuestFn fn, CpuState& st) {
            stack[1] = 0x140001234ULL;  // return VA on top of the guest stack
            st.gpr[4] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&stack[1]));
            fn(&st);
            return st.rip == 0x140001234ULL &&
                   st.gpr[4] == static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&stack[2]));
        };
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        char buf[32] = "abcdefghijklmnopqrstuvwxyz";
        CpuState st{};
        st.gpr[1] = va(buf + 2);
        st.gpr[2] = va(buf);
        st.gpr[8] = 10;
        expect(call(&cn::memmove_fn, st) && st.gpr[0] == va(buf + 2) &&
                   std::memcmp(buf, "ababcdefghijmnop", 16) == 0,
               "crt_native: memmove copies overlapping bytes, returns dst and pops the return VA");
        st = CpuState{};
        st.gpr[1] = va(buf);
        st.gpr[2] = 0x17A;  // only the low byte is the fill value
        st.gpr[8] = 3;
        expect(call(&cn::memset_fn, st) && st.gpr[0] == va(buf) && buf[0] == 'z' && buf[2] == 'z' && buf[3] == 'b',
               "crt_native: memset fills with the low byte of edx and returns dst");
        auto round_f = [&](GuestFn fn, float in) {
            CpuState fs{};
            std::memset(fs.xmm[0], 0x55, 16);
            std::memcpy(fs.xmm[0], &in, 4);
            const bool ok = call(fn, fs);
            float out = 0;
            std::memcpy(&out, fs.xmm[0], 4);
            return ok ? out : 12345.0f;
        };
        expect(round_f(&cn::floorf_fn, -1.5f) == -2.0f && round_f(&cn::floorf_fn, 2.75f) == 2.0f &&
                   round_f(&cn::ceilf_fn, -1.5f) == -1.0f && round_f(&cn::ceilf_fn, 2.25f) == 3.0f &&
                   std::isnan(round_f(&cn::floorf_fn, std::nanf(""))),
               "crt_native: floorf/ceilf round xmm0's low float and return");
        const float inf = std::numeric_limits<float>::infinity();
        expect(std::signbit(round_f(&cn::floorf_fn, -0.0f)) && std::signbit(round_f(&cn::ceilf_fn, -0.5f)) &&
                   round_f(&cn::ceilf_fn, -0.5f) == 0.0f && round_f(&cn::floorf_fn, -inf) == -inf &&
                   round_f(&cn::ceilf_fn, inf) == inf && std::isnan(round_f(&cn::ceilf_fn, std::nanf(""))),
               "crt_native: floorf/ceilf keep -0.0 and infinities");
        char back[32] = "abcdefghijklmnop";
        st = CpuState{};
        st.gpr[1] = va(back);
        st.gpr[2] = va(back + 2);
        st.gpr[8] = 10;
        expect(call(&cn::memmove_fn, st) && st.gpr[0] == va(back) && std::memcmp(back, "cdefghijklklmnop", 16) == 0,
               "crt_native: memmove copies a backward overlap");
        st = CpuState{};
        st.gpr[8] = 0;  // n == 0 with null pointers touches nothing
        expect(call(&cn::memmove_fn, st) && st.gpr[0] == 0, "crt_native: memmove of 0 bytes returns dst");
    }
    // game_native: the native game function tests (game_native_test.cpp, their own file).
    g_failures += wse_run_game_native_tests();
    g_failures += wse_run_game_native_opt_tests();
    // script_fast_path: the host script operations against a synthetic game (heap memory laid out
    // like v1.1.5.6's: globals, g_basicGame, a mission with agents, a game with a party table).
    // The equivalence with the real handlers is the phone's shadow mode; this checks the reading
    // of the statement, the operations, the epilogue and every fall-back.
    {
        namespace sf = wse::recomp::script_fast;
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto put32 = [](std::uint64_t a, std::int32_t v) { std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 4); };
        auto put64 = [](std::uint64_t a, std::uint64_t v) { std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a)), &v, 8); };
        auto get64 = [](std::uint64_t a) { std::int64_t v; std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 8); return v; };
        auto get32 = [](std::uint64_t a) { std::int32_t v; std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(a)), 4); return v; };

        std::vector<std::uint64_t> globals_mem(0x2000 / 8, 0);         // the globals block
        std::vector<std::uint64_t> basic_mem((0x670 + 128 * 64) / 8, 0);  // g_basicGame
        std::vector<std::int32_t> override_tbl((0xA0 + 4 * 3000) / 4, -2);
        std::vector<std::uint64_t> mission_mem(0xA000 / 8, 0);
        std::vector<std::uint8_t> agents(16U * 0x9620U, 0);
        std::vector<std::uint64_t> game_mem(0x14000 / 8, 0);
        std::vector<std::uint8_t> parties(16U * 0x5810U, 0);
        std::vector<std::int64_t> gvars = {10, 20, 30};
        std::vector<std::int64_t> agent_slots(16, 0);
        agent_slots[7] = 444;
        std::vector<std::int64_t> party_slots(64, 0);
        party_slots[3] = 55;
        std::array<float, 16> identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
        std::array<std::uint8_t, 64> entity_frame{};
        for (std::size_t i = 0; i < entity_frame.size(); ++i) entity_frame[i] = static_cast<std::uint8_t>(i + 1);
        std::vector<std::uint8_t> entity(0x60 + 64, 0);
        std::memcpy(entity.data() + 0x60, entity_frame.data(), 64);

        sf::ScriptFastPath fp;
        const std::uint64_t g = va(globals_mem.data());
        fp.layout.skip_statement = g + 0x10;
        fp.layout.script_error = g + 0x20;
        fp.layout.game = g + 0x30;
        fp.layout.mission = g + 0x38;
        fp.layout.identity_rows = va(identity.data());
        fp.layout.basic_game = va(basic_mem.data());
        fp.layout.op_override_table = va(override_tbl.data());
        put64(fp.layout.globals_vec(), va(gvars.data()));
        put64(fp.layout.globals_vec() + 8, va(gvars.data() + gvars.size()));

        // Mission: 8 agents; agent 3 alive, human, team 9 (clamped to 7), slot 7 = 444, no entity,
        // origin (1.5, 2.5, 3.5); agent 4 has an entity; agent 5 is a free slot. Teams 2 and 5 are
        // enemies.
        const std::uint64_t m = va(mission_mem.data());
        const std::uint64_t agent_chunks[1] = {va(agents.data())};
        put64(g + 0x38, m);
        put32(m + 0xC, 8);
        put64(m + 0x28, va(agent_chunks));
        put32(m + 0x98DC + 4 * (2 * 16 + 5), -1);
        auto agent_at = [&](int id) { return va(agents.data()) + static_cast<std::uint64_t>(id) * 0x9620U; };
        for (int id : {3, 4}) {
            const std::uint64_t a = agent_at(id);
            put32(a + 8, 1);
            put32(a + 0x30, 1);
            put32(a + 0x28, 0);
            put32(a + 0x9F8, 9);
            put64(a + 0xF8, va(agent_slots.data()));
            put64(a + 0x100, va(agent_slots.data() + agent_slots.size()));
            const float origin[4] = {1.5f, 2.5f, 3.5f, 0.0f};
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(a + 0x3C)), origin, 16);
        }
        put64(agent_at(4) + 0xAB0, va(entity.data()));

        // Game: parties 5 (direct slot) and 0x2717 + 3 (found by probing) at raw indexes 2 and 17.
        const std::uint64_t gm = va(game_mem.data());
        const std::uint64_t hv = gm + 0x4F8;
        const std::uint64_t party_chunks[2] = {va(parties.data()), va(parties.data())};
        put64(g + 0x30, gm);
        put32(hv + 0x138F0, 0x2717 + 10);
        put64(hv + 0x138D8, va(party_chunks));
        put32(hv + 8 * 5, 5);
        put32(hv + 8 * 5 + 4, 2);
        put32(hv + 8 * 3, 3);  // slot 3 holds id 3: id 0x2717 + 3 probes on
        put32(hv + 8 * (3 + 0x4F), 0x2717 + 3);
        put32(hv + 8 * (3 + 0x4F) + 4, 17);
        for (int raw : {2, 1}) {  // raw 17 is chunk 1, index 1 (the same block)
            const std::uint64_t pa = va(parties.data()) + static_cast<std::uint64_t>(raw) * 0x5810U;
            put32(pa + 8, 1);
            put64(pa + 0x52D0, va(party_slots.data()));
            put64(pa + 0x52D8, va(party_slots.data() + party_slots.size()));
        }

        static int orig_calls = 0;
        static std::uint64_t orig_rax = 0;
        static std::int64_t orig_dest_value = 0;
        static std::uint64_t orig_dest_va = 0;
        orig_calls = 0;
        fp.orig = [](CpuState* st) {
            ++orig_calls;
            if (orig_dest_va != 0) std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(orig_dest_va)), &orig_dest_value, 8);
            wse::recomp::win64_return(*st, orig_rax);
        };
        std::string fast_log;
        fp.log_fn = [&](const std::string& line) { fast_log += line; };
        fp.mode = sf::Mode::native;

        std::int64_t locals[8] = {0, 0, 0, 0, 0, 0, 0, 0};
        alignas(16) std::uint64_t stack[4] = {0, 0, 0, 0};
        struct Out {
            bool returned;
            std::uint64_t rax;
            int orig;
        };
        auto exec = [&](std::uint32_t word, std::vector<std::uint64_t> ops, std::uint64_t r9 = 0) {
            std::vector<std::uint64_t> stmt(1 + ops.size() + 1, 0);
            const std::uint32_t count = static_cast<std::uint32_t>(ops.size());
            stmt[0] = word | (static_cast<std::uint64_t>(count) << 32);
            for (std::size_t i = 0; i < ops.size(); ++i) stmt[1 + i] = ops[i];
            CpuState st{};
            stack[1] = 0x140001234ULL;
            st.gpr[4] = va(&stack[1]);
            st.gpr[1] = va(stmt.data());
            st.gpr[2] = va(locals);
            st.gpr[9] = r9;
            const int before = orig_calls;
            fp.execute(&st);
            return Out{st.rip == 0x140001234ULL && st.gpr[4] == va(&stack[2]), st.gpr[0], orig_calls - before};
        };
        auto res = [&](std::uint32_t word, std::vector<std::uint64_t> ops) {
            const Out o = exec(word, std::move(ops));
            return o.returned && o.orig == 0 ? static_cast<int>(o.rax) : -1;
        };
        constexpr std::uint64_t kReg = 1ULL << 56, kGlobal = 2ULL << 56, kLocal = 17ULL << 56;
        constexpr std::uint32_t kNeg = 0x80000000U, kOrNext = 0x40000000U;
        auto skip = [&] { return get32(fp.layout.skip_statement); };

        put64(fp.layout.registers() + 8 * 4, 7);
        locals[2] = 7;
        put32(fp.layout.script_error, 1);
        expect(res(31, {5, 5}) == 1 && res(31, {5, 6}) == 0 && res(31 | kNeg, {5, 5}) == 0 &&
                   res(31, {kReg | 4, kLocal | 2}) == 1 && res(30, {kReg | 4, 8}) == 0 && res(30, {8, kReg | 4}) == 1 &&
                   res(30, {static_cast<std::uint64_t>(-3), 0}) == 0 && get32(fp.layout.script_error) == 0,
               "script fast path: eq/ge on constants, registers, locals and negatives; clears the script error");
        expect(res(31, {kGlobal | 1, 20}) == 1 && res(31, {kGlobal | 3, 0}) == 1 && res(31, {(5ULL << 56) | 9, 9}) == 1 &&
                   res(31, {5}) == 0 && res(31, {}) == 1,
               "script fast path: global variables (0 outside), other tags as values, missing operands are 0");
        expect(res(31 | kOrNext, {1, 1}) == 1 && skip() == 1, "script fast path: this_or_next true sets g_skipStatement");
        put32(fp.layout.skip_statement, 0);
        expect(res(31 | kOrNext, {1, 2}) == 1 && skip() == 0, "script fast path: this_or_next false continues, no skip");
        put32(fp.layout.skip_statement, 1);
        orig_rax = 1;
        const Out skipped = exec(31, {1, 2});
        put32(fp.layout.skip_statement, 0);
        override_tbl[(0xA0 + 4 * 31) / 4] = 3;
        const Out claimed = exec(31, {1, 2});
        const Out forced = exec(31, {1, 2}, 1);
        override_tbl[(0xA0 + 4 * 31) / 4] = -2;
        expect(skipped.orig == 1 && claimed.orig == 1 && forced.orig == 0 && forced.rax == 0 && exec(34, {1}).orig == 1,
               "script fast path: skipping, a Lua override (unless r9b), and other opcodes go to the game");

        expect(res(541, {5, 3, 55}) == 1 && res(541, {5, 4, 55}) == 0 && res(541, {0x2717 + 3, 3, 55}) == 1 &&
                   res(541, {5, 0x100000, 0}) == 0 && res(541, {5, 999, 0}) == 1 && exec(541, {6, 3, 55}).orig == 1 &&
                   exec(541, {0x2717 + 20, 3, 55}).orig == 1,
               "script fast path: party_slot_eq finds parties directly and by probing; bad parties go to the game");
        expect(res(545, {3, 7, 444}) == 1 && res(545, {3, static_cast<std::uint64_t>(-1), 0}) == 0 &&
                   res(1702, {3}) == 1 && res(1704, {3}) == 1 && exec(1702, {5}).orig == 1 && exec(1702, {8}).orig == 1 &&
                   res(1788, {2, 5}) == 1 && res(1788, {5, 2}) == 0 && res(1788, {9, 0}) == 1,
               "script fast path: agent_slot_eq, agent_is_alive/human, teams_are_enemies (true outside 0-7)");
        Out o = exec(525, {kReg | 6, 3, 7});
        const bool got_slot = o.orig == 0 && o.rax == 1 && get64(fp.layout.registers() + 8 * 6) == 444;
        o = exec(1770, {kLocal | 5, 3});
        const bool got_team = o.orig == 0 && locals[5] == 7;
        expect(got_slot && got_team && exec(525, {kReg | 6, 3, 0x100000}).orig == 1 && exec(525, {kGlobal | 3, 3, 7}).orig == 1 &&
                   exec(1770, {kReg | 6, 5}).orig == 1,
               "script fast path: agent_get_slot/agent_get_team write registers and locals; bad slots, globals, free agents go to the game");

        // Troops (2, slots at +0xA08), factions (3, relation vectors at +0xA0), party factions
        // (+0x11C) and positions (+0xA8): parties 5 (raw 2) and 0x2717 + 3 (raw 17, index 1).
        {
            std::vector<std::uint8_t> troops(2U * 0xA28U, 0);
            std::vector<std::int64_t> troop_slots(8, 0);
            troop_slots[2] = 77;
            put64(va(troops.data()) + 0xA28 + 0xA08, va(troop_slots.data()));
            put64(va(troops.data()) + 0xA28 + 0xA10, va(troop_slots.data() + troop_slots.size()));
            put64(gm + 0x13E30, va(troops.data()));
            put32(gm + 0x13E38, 2);
            std::vector<std::uint8_t> factions(3U * 0x5C0U, 0);
            std::array<float, 3> rel1 = {0.0f, 0.5f, -0.125f};  // faction 1 towards 0, 1, 2
            put64(va(factions.data()) + 0x5C0 + 0xA0, va(rel1.data()));
            put64(va(factions.data()) + 0x5C0 + 0xA8, va(rel1.data() + 2));  // only two entries
            put64(gm + 0x13E70, va(factions.data()));
            put32(gm + 0x13E78, 3);
            const std::uint64_t pa5 = va(parties.data()) + 2U * 0x5810U;
            const std::uint64_t pa17 = va(parties.data()) + 1U * 0x5810U;
            put32(pa5 + 0x11C, -4);
            const float at5[4] = {3.0f, 4.0f, 0.0f, 0.0f};
            const float at17[4] = {0.0f, 0.0f, 12.0f, 0.0f};
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pa5 + 0xA8)), at5, 16);
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pa17 + 0xA8)), at17, 16);
            Out t = exec(520, {kReg | 6, 1, 2});
            const bool troop_slot = t.orig == 0 && get64(fp.layout.registers() + 8 * 6) == 77;
            t = exec(521, {kLocal | 5, 5, 3});
            const bool party_slot = t.orig == 0 && locals[5] == 55;
            t = exec(2204, {kLocal | 5, 5});
            const bool fac = t.orig == 0 && locals[5] == -4;
            t = exec(2190, {kReg | 6, 1, 1});
            const bool rel = t.orig == 0 && get64(fp.layout.registers() + 8 * 6) == 50;
            t = exec(2281, {kLocal | 5, 5, 0x2717 + 3});
            const bool dist = t.orig == 0 && locals[5] == 13;  // sqrt(9 + 16 + 144)
            expect(troop_slot && party_slot && fac && rel && dist,
                   "script fast path: troop/party_get_slot, store_faction_of_party, store_relation, party distance");
            expect(exec(520, {kReg | 6, 2, 2}).orig == 1 && exec(520, {kReg | 6, 1, 0x100000}).orig == 1 &&
                       exec(521, {kReg | 6, 6, 3}).orig == 1 && exec(2204, {kGlobal | 3, 5}).orig == 1 &&
                       exec(2190, {kReg | 6, 3, 1}).orig == 1 && exec(2190, {kReg | 6, 1, 2}).orig == 1 &&
                       exec(2281, {kReg | 6, 5, 6}).orig == 1,
                   "script fast path: bad troops, slots, parties, factions, short relation vectors go to the game");
            std::int64_t r = 0;
            expect(sf::ScriptFastPath::round_like_game_for_test(0.5f, r) && r == 0 &&
                       sf::ScriptFastPath::round_like_game_for_test(1.5f, r) && r == 1 &&
                       sf::ScriptFastPath::round_like_game_for_test(-0.5f, r) && r == -1 &&
                       sf::ScriptFastPath::round_like_game_for_test(2.51f, r) && r == 3 &&
                       sf::ScriptFastPath::round_like_game_for_test(-12.5f, r) && r == -13 &&
                       !sf::ScriptFastPath::round_like_game_for_test(3.0e9f, r),
                   "script fast path: rglRound rounds halves down and leaves out-of-range values to the game");
            put64(gm + 0x13E30, 0);
            put32(gm + 0x13E38, 0);
            put64(gm + 0x13E70, 0);
            put32(gm + 0x13E78, 0);
        }

        auto pos = [&](int i) { return fp.layout.positions() + 64ULL * static_cast<unsigned>(i); };
        o = exec(1710, {1, 3});
        std::array<std::uint8_t, 64> want{};
        std::memcpy(want.data(), identity.data(), 48);
        std::memcpy(want.data() + 48, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(agent_at(3) + 0x3C)), 16);
        const bool pos_plain = o.orig == 0 && std::memcmp(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pos(1))), want.data(), 64) == 0;
        o = exec(1710, {2, 4});
        const bool pos_entity = o.orig == 0 && std::memcmp(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pos(2))), entity_frame.data(), 64) == 0;
        expect(pos_plain && pos_entity && exec(1710, {128, 3}).orig == 1,
               "script fast path: agent_get_position copies the entity frame, or identity + the agent's origin");
        const float p3[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const float p4[4] = {3.0f, 4.0f, 0.0f, 0.0f};
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pos(3) + 48)), p3, 16);
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pos(4) + 48)), p4, 16);
        o = exec(710, {kReg | 9, 3, 4});
        const bool dist = o.orig == 0 && get64(fp.layout.registers() + 8 * 9) == 500;
        const float pn[4] = {std::nanf(""), 0.0f, 0.0f, 0.0f};
        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(pos(5) + 48)), pn, 16);
        o = exec(710, {kReg | 9, 3, 5});
        expect(dist && o.orig == 0 && get64(fp.layout.registers() + 8 * 9) == std::numeric_limits<std::int64_t>::min() &&
                   exec(710, {kReg | 9, 3, 200}).orig == 1,
               "script fast path: get_distance_between_positions in cm, NaN as cvttss2si, bad positions to the game");

        // Shadow: the game's result decides; a difference turns that operation off.
        fp.mode = sf::Mode::shadow;
        orig_rax = 1;
        orig_dest_va = 0;
        const Out same = exec(31, {4, 4});
        orig_rax = 0;
        const Out differs = exec(31, {4, 4});
        const Out after = exec(31, {4, 4});
        orig_dest_va = fp.layout.registers() + 8 * 6;
        orig_dest_value = 444;
        orig_rax = 1;
        const Out slot_same = exec(525, {kReg | 6, 3, 7});
        orig_dest_va = 0;
        expect(same.orig == 1 && same.rax == 1 && differs.orig == 1 && differs.rax == 0 && after.orig == 1 &&
                   slot_same.orig == 1 && fp.shadow_checked() == 3 && fp.shadow_differed() == 1 &&
                   fast_log.find("op31 eq differs") != std::string::npos,
               "script fast path: shadow mode keeps the game's result and switches a differing operation off");
        fp.mode = sf::Mode::native;
        expect(exec(31, {4, 4}).orig == 1 && res(30, {4, 4}) == 1,
               "script fast path: an operation switched off stays with the game; the others stay on");

        // Mode::off forwards every statement to the game.
        fp.mode = sf::Mode::off;
        orig_rax = 0;
        const Out off_out = exec(30, {4, 4});
        expect(off_out.orig == 1 && off_out.rax == 0, "script fast path: Mode::off leaves every operation to the game");

        // Shadow mode: destination aliasing an input operand must not poison the input before orig runs.
        fp.mode = sf::Mode::shadow;
        const std::uint64_t reg6_va = fp.layout.registers() + 8 * 6;
        put64(reg6_va, 3);
        orig_rax = 1;
        orig_dest_va = 0;
        const auto saved_orig = fp.orig;
        static std::int64_t s_seen_in_orig = -1;
        static std::uint64_t s_alias_reg_va = 0;
        s_seen_in_orig = -1;
        s_alias_reg_va = reg6_va;
        fp.orig = [](CpuState* st) {
            std::memcpy(&s_seen_in_orig, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(s_alias_reg_va)), 8);
            const std::int64_t out_val = s_seen_in_orig == 3 ? 444 : -1;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s_alias_reg_va)), &out_val, 8);
            win64_return(*st, 1U);
        };
        const Out alias_out = exec(525, {kReg | 6, kReg | 6, 7});
        fp.orig = saved_orig;
        expect(alias_out.rax == 1 && s_seen_in_orig == 3 && get64(reg6_va) == 444 && fp.shadow_differed() == 1,
               "script fast path: shadow mode does not poison an aliased input operand before calling orig");
        // position_set_x keeps the rest of the position, so the game must see it as it was.
        put32(fp.layout.basic_game + 0x1F8, 100);
        s_alias_reg_va = pos(1);
        for (unsigned i = 0; i < 8; ++i) put64(pos(1) + 8 * i, 0x3F8000003F800000ULL + i);
        std::uint8_t pos_before[64];
        std::memcpy(pos_before, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pos(1))), 64);
        const float new_x = 2.5F;
        std::memcpy(pos_before + 48, &new_x, 4);
        fp.orig = [](CpuState* st) {
            const float x = 2.5F;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s_alias_reg_va + 48)), &x, 4);
            win64_return(*st, 1U);
        };
        (void)exec(729, {1, 250});
        fp.orig = saved_orig;
        expect(std::memcmp(pos_before, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(pos(1))), 64) == 0 &&
                   fp.shadow_differed() == 1,
               "script fast path: shadow mode leaves a position the game only changes in part");
    }
    // script_fast_path's world-map operations (script_fast_test.cpp, their own file).
    g_failures += wse_run_script_fast_tests();
    // script_block: the native statement-block executor against the exe (script_block_test.cpp).
    g_failures += wse_run_script_block_tests();
    // script_fast_path's operations against the exe's own (script_exe_test.cpp).
    g_failures += wse_run_script_exe_tests();
    // Runtime::override_function, ScriptTelemetry (trigger_burst + trigger_opcodes), and
    // rglAsyncTaskPool::endBatch host spin-yield replacement.
    {
        // 1. Runtime::override_function updates find(), patch_external_calls(), and clears fast_map_.
        {
            static int orig_hits = 0;
            static int hook_hits = 0;
            orig_hits = 0;
            hook_hits = 0;
            auto orig_fn = [](CpuState*) { ++orig_hits; };
            auto hook_fn = [](CpuState*) { ++hook_hits; };
            int fast_sentinel = 0;
            Runtime rt;
            const FnRow rows[] = {{0x1401c62d0ULL, orig_fn}};
            const FastFnRow frows[] = {{0x1401c62d0ULL, &fast_sentinel}};
            rt.add_table(rows, 1);
            rt.add_fast_table(frows, 1);
            expect(rt.find_fast(0x1401c62d0ULL) == &fast_sentinel,
                   "Runtime::override_function setup: fast_map_ holds entry before override");
            const GuestFn prev = rt.override_function(0x1401c62d0ULL, hook_fn);
            expect(prev == orig_fn && rt.find(0x1401c62d0ULL) == hook_fn &&
                       rt.find_fast(0x1401c62d0ULL) == nullptr &&
                       rt.override_function(0x140999999ULL, hook_fn) == nullptr,
                   "Runtime::override_function replaces entry, clears fast_map_, and returns null for unknown VA");
            GuestFn slots[1] = {nullptr};
            void* fslots[1] = {nullptr};
            const std::uint64_t vas[1] = {0x1401c62d0ULL};
            expect(rt.patch_external_calls(slots, vas, 1) == 1U && slots[0] == hook_fn &&
                       rt.patch_external_fast_calls(fslots, vas, 1) == 0U && fslots[0] == nullptr,
                   "Runtime::override_function routes patch_external_calls to hook and leaves fast slot unpatched");
            CpuState st{};
            slots[0](&st);
            expect(hook_hits == 1 && orig_hits == 0, "Runtime::override_function invokes hook without calling original");
        }

        // 2. ScriptTelemetry: mission template / trigger / interval / phase / block / self-time opcodes.
        {
            namespace sl = wse::recomp::script_layout;
            // Synthetic guest memory layout matching WSE2 x64 structs:
            //   rglString: +0x00 m_cursor (0), +0x08 m_buffer, +0x14 m_strLength
            //   mbMissionTemplate (0x108 B): +0x00 m_id, +0xf0 m_triggers (mbTriggerManager)
            std::vector<std::uint8_t> mission_buf(0x9b00, 0);
            std::vector<std::uint8_t> tpl_buf(wse::recomp::game_build::current().mission_template_size * 2, 0);
            std::vector<std::uint8_t> trigs_buf(sl::kTriggerSize * 2, 0);
            std::vector<std::uint8_t> non_mission_tm(sl::kTriggerMgrSize, 0);
            std::vector<std::uint8_t> standalone_blk(0x60, 0);

            const char* tpl_name = "lead_charge";
            const auto tpl_name_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tpl_name));
            const std::int32_t tpl_name_len = static_cast<std::int32_t>(std::strlen(tpl_name));
            // Template #1 at tpl_buf + kMissionTemplateSize (leave +0x00 m_cursor = 0 to guard against offset bug)
            std::uint8_t* tpl1 = tpl_buf.data() + wse::recomp::game_build::current().mission_template_size;
            std::memcpy(tpl1 + sl::kMissionTemplateIdOff + sl::kRglStringLenOff, &tpl_name_len, 4);
            std::memcpy(tpl1 + sl::kMissionTemplateIdOff + sl::kRglStringDataOff, &tpl_name_va, 8);

            const std::int32_t active_tpl = 1;
            std::memcpy(mission_buf.data() + sl::kMissionTemplateNoOff, &active_tpl, 4);
            const std::int32_t num_trigs = 2;
            const auto trigs_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(trigs_buf.data()));
            std::memcpy(tpl1 + sl::kMissionTemplateTriggerMgrOff + sl::kTriggerMgrNumOff, &num_trigs, 4);
            std::memcpy(tpl1 + sl::kMissionTemplateTriggerMgrOff + sl::kTriggerMgrPtrOff, &trigs_va, 8);
            std::memcpy(non_mission_tm.data() + sl::kTriggerMgrNumOff, &num_trigs, 4);
            std::memcpy(non_mission_tm.data() + sl::kTriggerMgrPtrOff, &trigs_va, 8);

            // Trigger #1: interval=0.60f, consequences block at +0x70 with 12 stmts and name "conseq_ai"
            const float iv = 0.60F;
            std::memcpy(trigs_buf.data() + sl::kTriggerSize + sl::kTriggerCheckIntervalOff, &iv, 4);
            const std::int32_t nstmts = 12;
            const char* blk_name = "conseq_ai";
            const auto blk_name_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(blk_name));
            const std::int32_t blk_name_len = static_cast<std::int32_t>(std::strlen(blk_name));
            std::uint8_t* conseq_blk = trigs_buf.data() + sl::kTriggerSize + sl::kTriggerConseqBlockOff;
            std::memcpy(conseq_blk + sl::kBlockNumStmtsOff, &nstmts, 4);
            std::memcpy(conseq_blk + sl::kBlockNameStrOff + sl::kRglStringLenOff, &blk_name_len, 4);
            std::memcpy(conseq_blk + sl::kBlockNameStrOff + sl::kRglStringDataOff, &blk_name_va, 8);

            const std::int32_t standalone_stmts = 4;
            const char* sc_name = "script_ai_tick";
            const auto sc_name_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(sc_name));
            const std::int32_t sc_name_len = static_cast<std::int32_t>(std::strlen(sc_name));
            std::memcpy(standalone_blk.data() + sl::kBlockNumStmtsOff, &standalone_stmts, 4);
            std::memcpy(standalone_blk.data() + sl::kBlockNameStrOff + sl::kRglStringLenOff, &sc_name_len, 4);
            std::memcpy(standalone_blk.data() + sl::kBlockNameStrOff + sl::kRglStringDataOff, &sc_name_va, 8);

            std::uint64_t g_mission_slot = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mission_buf.data()));
            std::uint64_t g_tpls_slot = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tpl_buf.data()));

            static ScriptTelemetry* s_tel = nullptr;
            static std::uint64_t s_conseq_va = 0;
            static std::uint32_t s_stmt_call_script = 1U;                         // op 1 (call_script)
            static std::uint32_t s_stmt_leaf_a = 1700U | 0x40000000U;             // op 1700 with this_or_next flag
            static std::uint32_t s_stmt_leaf_b = 710U | 0x80000000U;              // op 710 with neg flag
            static std::uint64_t s_inner_blk_va = 0;

            ScriptTelemetry tel;
            tel.reset_for_test();
            tel.g_mission_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&g_mission_slot));
            tel.g_mission_templates_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&g_tpls_slot));
            tel.burst_threshold_ms = 0.0;  // trigger immediately without long sleeps
            tel.opcode_trace_cooldown_ns = 60'000'000'000ULL;
            std::vector<std::string> logs;
            tel.log_fn = [&](const std::string& line) { logs.push_back(line); };
            s_tel = &tel;
            s_conseq_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(conseq_blk));
            s_inner_blk_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(standalone_blk.data()));

            tel.orig_stmt_exec = [](CpuState* st) {
                std::uint32_t raw = 0;
                std::memcpy(&raw, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(st->gpr[1])), 4);
                const std::uint32_t op = raw & sl::kStatementOpcodeMask;
                if (op == 1U) {
                    // Nested call_script -> runs inner block -> runs 2 leaf opcodes
                    CpuState inner = *st;
                    inner.gpr[1] = s_inner_blk_va;
                    s_tel->on_block_execute(&inner);
                } else if (op == 1700U) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                }
            };
            tel.orig_block_exec = [](CpuState* st) {
                if (st->gpr[1] == s_conseq_va) {
                    CpuState cs = *st;
                    cs.gpr[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&s_stmt_call_script));
                    s_tel->on_statement_execute(&cs);
                } else {
                    CpuState cs = *st;
                    cs.gpr[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&s_stmt_leaf_a));
                    s_tel->on_statement_execute(&cs);
                    cs.gpr[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&s_stmt_leaf_b));
                    s_tel->on_statement_execute(&cs);
                }
            };
            tel.orig_trigger_mgr = [](CpuState* st) {
                CpuState bs = *st;
                bs.gpr[1] = s_conseq_va;
                s_tel->on_block_execute(&bs);
            };

            CpuState st{};
            st.gpr[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(tpl1 + sl::kMissionTemplateTriggerMgrOff));
            // Run 1: exceeds burst threshold -> logs trigger_burst and arms one-shot opcode trace.
            tel.on_trigger_manager_execute(&st);
            // Run 2: runs armed opcode trace -> logs trigger_opcodes with self-time attribution.
            tel.on_trigger_manager_execute(&st);
            // Run 3: within 60 s cooldown -> logs trigger_burst only, does NOT re-trace opcodes.
            tel.on_trigger_manager_execute(&st);
            // Run 4: non-mission trigger manager (e.g. map/menu triggers) -> template=non_mission.
            st.gpr[1] = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(non_mission_tm.data()));
            tel.on_trigger_manager_execute(&st);
            // Run 5: standalone script call outside trigger manager -> trig=none interval=- phase=script.
            st.gpr[1] = s_inner_blk_va;
            tel.on_block_execute(&st);

            expect(logs.size() == 5U, "ScriptTelemetry: emits burst, opcodes, cooldown burst, non_mission, and standalone lines");
            if (logs.size() == 5U) {
                expect(logs[0].find("trigger_burst: template=lead_charge trig=#1 interval=0.60s phase=conseq block=conseq_ai stmts=12") == 0,
                       "ScriptTelemetry: trigger_burst formats template, trigger index, interval, phase, block, stmts");
                expect(logs[1].find("trigger_opcodes: template=lead_charge trig=#1 interval=0.60s phase=conseq block=conseq_ai stmts=12") == 0 &&
                           logs[1].find("ops=3 ") != std::string::npos &&
                           logs[1].find("top=op1700(") != std::string::npos &&
                           logs[1].find("op1(") != std::string::npos &&
                           logs[1].find("op710(") != std::string::npos,
                       "ScriptTelemetry: trigger_opcodes attributes self-time to op1700, strips flag bits, counts 3 ops");
                expect(logs[2].find("trigger_burst: ") == 0,
                       "ScriptTelemetry: cooldown suppresses back-to-back opcode traces");
                expect(logs[3].find("trigger_burst: template=non_mission trig=#1 interval=0.60s phase=conseq block=conseq_ai") == 0,
                       "ScriptTelemetry: non-mission trigger manager labels template=non_mission");
                expect(logs[4].find("trigger_burst: template=lead_charge trig=none interval=- phase=script block=script_ai_tick stmts=4") == 0,
                       "ScriptTelemetry: standalone script formats trig=none interval=- phase=script");
            }
            tel.reset_for_test();
        }

        // 3. rglAsyncTaskPool::endBatch host replacement + Kernel::try_acquire_now + ReleaseSemaphore notify_one.
        {
            namespace tb = wse::recomp::teb;
            namespace kn = wse::recomp::kernel;
            namespace sl = wse::recomp::script_layout;
            std::vector<std::uint8_t> img(0x1000, 0);
            img[0x3C] = 0x80;
            PeImage pe;
            pe.image_base = 0x140000000ULL;
            pe.size_of_image = static_cast<std::uint32_t>(img.size());
            Runtime rt;
            std::vector<PeImport> named;
            for (std::size_t i = 0; i < std::size(thr_test::kNames); ++i) {
                named.push_back({thr_test::kSlotBase + 8 * i, "KERNEL32.dll", thr_test::kNames[i], 0});
            }
            rt.name_imports(named);
            static std::atomic<int> task_sum{0};
            task_sum.store(0, std::memory_order_relaxed);
            constexpr std::uint64_t kTaskFnVa = 0x140260000ULL;
            auto task_fn = [](CpuState* st) {
                task_sum.fetch_add(static_cast<int>(st->gpr[1]), std::memory_order_relaxed);
                win64_return(*st, 0);
            };
            const FnRow rows[] = {{kTaskFnVa, task_fn}};
            rt.add_table(rows, 1);

            std::string err;
            tb::Process proc(rt, pe, img.data());
            kn::Kernel kern(rt);
            expect(proc.init(&err) && kern.install() >= 10, "endBatch test: kernel shims bind");
            GuestStack stack(256 * 1024);
            CpuState s;
            stack.prepare(s);
            rt.attach(s);
            tb::GuestThread& main_thread = proc.create_thread(0, 0);
            tb::Process::attach(s, main_thread);

            // Seed all Win64 nonvolatile registers (rbx, rbp, rsi, rdi, r12-r15, xmm6-xmm15) to verify preservation.
            const int nv_gprs[] = {3, 5, 6, 7, 12, 13, 14, 15};
            for (int r : nv_gprs) s.gpr[r] = 0xA5A5000000000000ULL | static_cast<std::uint64_t>(r);
            for (int x = 6; x < 16; ++x) {
                const std::uint64_t lo = 0x1111000000000000ULL | static_cast<std::uint64_t>(x);
                const std::uint64_t hi = 0x2222000000000000ULL | static_cast<std::uint64_t>(x);
                std::memcpy(s.xmm[x], &lo, 8);
                std::memcpy(s.xmm[x] + 8, &hi, 8);
            }

            // Create semaphore with count=0, max=16; release 1 twice to test notify_one + try_acquire_now.
            const std::uint64_t sem = thr_test::call(s, "CreateSemaphoreA", {0, 0, 16, 0});
            expect(sem != 0 && !kern.try_acquire_now(s, sem), "Kernel::try_acquire_now returns false on empty semaphore");

            // Queue 4 tasks: 2 available in semaphore for endBatch to steal, 2 already claimed by an async worker.
            std::array<std::uint64_t, 4> args{10, 20, 30, 40};
            std::array<std::uint64_t, 4> fns{kTaskFnVa, kTaskFnVa, kTaskFnVa, kTaskFnVa};
            std::vector<std::uint8_t> pool_mem(0x90, 0);
            const auto pool_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pool_mem.data()));
            const auto args_beg = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(args.data()));
            const auto args_end = args_beg + args.size() * 8ULL;
            const auto fns_beg = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(fns.data()));
            const auto fns_end = fns_beg + fns.size() * 8ULL;
            const std::int32_t total_tasks = 4;
            const std::int32_t next_idx = 2;      // worker already claimed indices 0 and 1
            const std::int32_t completed = 0;     // worker has not finished yet
            const std::uint8_t in_batch = 1;
            std::memcpy(pool_mem.data() + sl::kTaskPoolArgsBeginOff, &args_beg, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolArgsEndOff, &args_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolFnsBeginOff, &fns_beg, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolFnsEndOff, &fns_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolSemHandleOff, &sem, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolTotalOff, &total_tasks, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolNextIdxOff, &next_idx, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolCompletedOff, &completed, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolInBatchOff, &in_batch, 1);

            // Release 2 tokens via ReleaseSemaphore(sem, 1) x 2 (matches addTask).
            expect(thr_test::call(s, "ReleaseSemaphore", {sem, 1, 0}) == 1 &&
                       thr_test::call(s, "ReleaseSemaphore", {sem, 1, 0}) == 1,
                   "ReleaseSemaphore(1) increments semaphore count");

            auto* completed_ptr = reinterpret_cast<std::int32_t*>(pool_mem.data() + sl::kTaskPoolCompletedOff);
            std::thread worker([&]() {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                task_sum.fetch_add(static_cast<int>(args[0] + args[1]), std::memory_order_relaxed);
                (void)detail::atomic_fetch_add_i32(completed_ptr, 2);
            });

            // Push guest return VA onto stack and run host endBatch replacement.
            const std::uint64_t expected_ret = 0x140259999ULL;
            s.gpr[4] -= 8;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &expected_ret, 8);
            run_async_task_pool_end_batch(s, rt, kern, pool_va);
            worker.join();

            bool nv_ok = true;
            for (int r : nv_gprs) {
                if (s.gpr[r] != (0xA5A5000000000000ULL | static_cast<std::uint64_t>(r))) nv_ok = false;
            }
            for (int x = 6; x < 16; ++x) {
                std::uint64_t lo = 0, hi = 0;
                std::memcpy(&lo, s.xmm[x], 8);
                std::memcpy(&hi, s.xmm[x] + 8, 8);
                if (lo != (0x1111000000000000ULL | static_cast<std::uint64_t>(x)) ||
                    hi != (0x2222000000000000ULL | static_cast<std::uint64_t>(x))) {
                    nv_ok = false;
                }
            }
            std::uint8_t after_in_batch = 1;
            std::uint64_t after_fns_end = 0;
            std::uint64_t after_args_end = 0;
            std::memcpy(&after_in_batch, pool_mem.data() + sl::kTaskPoolInBatchOff, 1);
            std::memcpy(&after_fns_end, pool_mem.data() + sl::kTaskPoolFnsEndOff, 8);
            std::memcpy(&after_args_end, pool_mem.data() + sl::kTaskPoolArgsEndOff, 8);
            expect(task_sum.load() == 100 && after_in_batch == 0 && after_fns_end == fns_beg &&
                       after_args_end == args_beg && s.rip == expected_ret && nv_ok && !kern.try_acquire_now(s, sem),
                   "run_async_task_pool_end_batch steals tasks, waits for workers, preserves Win64 NV regs, and resets pool");

            // 1.1.5.9: a batch belongs to one thread. Another thread's endBatch changes nothing; the owner's
            // runs the tasks, empties the lists and gives the batch up.
            {
                const game_build::Build* const was = &game_build::current();
                game_build::set_current(&game_build::kV1159);
                const std::uint32_t me = kernel::Kernel::tid_of(s);
                std::vector<std::uint8_t> owned(0x90, 0);
                const auto owned_va = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(owned.data()));
                std::memcpy(owned.data() + sl::kTaskPoolArgsBeginOff, &args_beg, 8);
                std::memcpy(owned.data() + sl::kTaskPoolArgsEndOff, &args_end, 8);
                std::memcpy(owned.data() + sl::kTaskPoolFnsBeginOff, &fns_beg, 8);
                std::memcpy(owned.data() + sl::kTaskPoolFnsEndOff, &fns_end, 8);
                std::memcpy(owned.data() + sl::kTaskPoolSemHandleOff, &sem, 8);
                std::memcpy(owned.data() + 0x78, &total_tasks, 4);
                std::memcpy(owned.data() + 0x7C, &total_tasks, 4);  // none released yet
                const auto run_as = [&](std::uint32_t owner) {
                    std::memcpy(owned.data() + 0x88, &owner, 4);
                    s.gpr[4] -= 8;
                    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &expected_ret, 8);
                    s.rip = 0;
                    run_async_task_pool_end_batch(s, rt, kern, owned_va);
                    return s.rip == expected_ret;
                };
                const int sum = task_sum.load();
                const bool other = run_as(me + 4);
                std::int32_t unreleased = 0;
                std::memcpy(&unreleased, owned.data() + 0x7C, 4);
                const bool untouched = task_sum.load() == sum && unreleased == 4 && owned[0x88] == static_cast<std::uint8_t>(me + 4);
                const bool mine = run_as(me);
                std::uint64_t end_now = 0;
                std::uint32_t owner_now = 1;
                std::memcpy(&end_now, owned.data() + sl::kTaskPoolFnsEndOff, 8);
                std::memcpy(&owner_now, owned.data() + 0x88, 4);
                expect(me != 0 && other && untouched && mine && task_sum.load() == sum + 100 && end_now == fns_beg && owner_now == 0,
                       "endBatch 1.1.5.9: only the thread that owns the batch ends it");
                game_build::set_current(was);
                task_sum.store(sum);
            }

            // release_semaphore_now (the 1.1.5.8 endBatch's leftover wake-ups) posts and keeps the
            // caller's registers, rsp and rip: ReleaseSemaphore's own Win64 return must not pop.
            {
                const std::uint64_t ret_sentinel = 0x14025BBBBULL;
                s.gpr[4] -= 8;
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &ret_sentinel, 8);
                const std::uint64_t rsp0 = s.gpr[4];
                const std::uint64_t rip0 = s.rip;
                s.gpr[0] = 0x1234;
                kern.release_semaphore_now(s, sem, 1);
                const bool kept = s.gpr[4] == rsp0 && s.rip == rip0 && s.gpr[0] == 0x1234;
                expect(kept && kern.try_acquire_now(s, sem) && !kern.try_acquire_now(s, sem),
                       "release_semaphore_now posts once and keeps rax, rsp and rip");
                s.gpr[4] += 8;
            }

            // Edge case: total_tasks == 0 empty batch returns immediately and clears in_batch.
            const std::int32_t zero_i32 = 0;
            const std::uint8_t one_u8 = 1;
            std::memcpy(pool_mem.data() + sl::kTaskPoolTotalOff, &zero_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolNextIdxOff, &zero_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolCompletedOff, &zero_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolInBatchOff, &one_u8, 1);
            const std::uint64_t ret_empty = 0x14025AAAAULL;
            s.gpr[4] -= 8;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &ret_empty, 8);
            run_async_task_pool_end_batch(s, rt, kern, pool_va);
            std::memcpy(&after_in_batch, pool_mem.data() + sl::kTaskPoolInBatchOff, 1);
            expect(after_in_batch == 0 && s.rip == ret_empty,
                   "run_async_task_pool_end_batch handles total_tasks == 0 cleanly");

            // Edge case: negative idx still counts as completed so the wait loop terminates.
            const std::int32_t neg_idx = -1;
            const std::int32_t one_i32 = 1;
            std::memcpy(pool_mem.data() + sl::kTaskPoolArgsEndOff, &args_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolFnsEndOff, &fns_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolNextIdxOff, &neg_idx, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolTotalOff, &one_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolCompletedOff, &zero_i32, 4);
            (void)thr_test::call(s, "ReleaseSemaphore", {sem, 1, 0});
            const std::uint64_t ret_oob = 0x14025BBBBULL;
            s.gpr[4] -= 8;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &ret_oob, 8);
            run_async_task_pool_end_batch(s, rt, kern, pool_va);
            expect(task_sum.load() == 100 && s.rip == ret_oob,
                   "run_async_task_pool_end_batch counts negative/out-of-bounds task index as completed");

            // Edge case: a null fn_va entry does not stop stealing subsequent tasks in the batch.
            std::array<std::uint64_t, 2> mixed_args = {7, 13};
            std::array<std::uint64_t, 2> mixed_fns = {0ULL, kTaskFnVa};
            const auto mixed_args_beg = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mixed_args.data()));
            const auto mixed_args_end = mixed_args_beg + mixed_args.size() * 8ULL;
            const auto mixed_fns_beg = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mixed_fns.data()));
            const auto mixed_fns_end = mixed_fns_beg + mixed_fns.size() * 8ULL;
            const std::int32_t two_i32 = 2;
            std::memcpy(pool_mem.data() + sl::kTaskPoolArgsBeginOff, &mixed_args_beg, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolArgsEndOff, &mixed_args_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolFnsBeginOff, &mixed_fns_beg, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolFnsEndOff, &mixed_fns_end, 8);
            std::memcpy(pool_mem.data() + sl::kTaskPoolNextIdxOff, &zero_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolTotalOff, &two_i32, 4);
            std::memcpy(pool_mem.data() + sl::kTaskPoolCompletedOff, &zero_i32, 4);
            (void)thr_test::call(s, "ReleaseSemaphore", {sem, 1, 0});
            (void)thr_test::call(s, "ReleaseSemaphore", {sem, 1, 0});
            const std::uint64_t ret_null = 0x14025CCCCULL;
            s.gpr[4] -= 8;
            std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(s.gpr[4])), &ret_null, 8);
            run_async_task_pool_end_batch(s, rt, kern, pool_va);
            expect(task_sum.load() == 113 && s.rip == ret_null,
                   "run_async_task_pool_end_batch continues stealing remaining tasks after a null fn_va");

            (void)thr_test::call(s, "CloseHandle", {sem});
        }
        // Per-batch translation memory budget (`wse/recomp/batch_budget.h`): verify that no
        // batch (including a synthetic `exe_hot_8` giant resumable function with 4,154 calls and
        // 64 candidate inline leaves, or an even larger 8,000-call batch) can ever exceed the
        // 1.5 GiB per-thread memory ceiling, while normal hot batches keep full -O3 + leaves.
        {
            using namespace wse::recomp;

            // 1. Reproduces the 7e5c7d1 `exe_hot_8` OOM scenario (mbStatement::execute: 4,154 calls,
            //    giant resumable, requested -O3, 64 small leaf candidates with high call-site counts).
            BatchBudgetInput hot8;
            hot8.optimized_calls = 4154;
            hot8.max_fn_calls = 4154;
            hot8.has_giant_resumable = true;
            hot8.is_pgo_hot_batch = true;
            hot8.requested_opt = 3;
            for (std::size_t i = 0; i < 64; ++i) {
                LeafCandidate c;
                c.va = 0x140100000ULL + i * 0x20ULL;
                c.pgo_hits = (i < 16) ? (1000ULL - i * 40ULL) : 0ULL;
                c.call_sites_in_batch = (i < 4) ? 60U : 8U;  // first 4 would bloat CFG (>400 insns each)
                c.insn_count = 16U;
                hot8.leaf_candidates.push_back(c);
            }
            const std::uint64_t unbounded_rss =
                estimate_batch_rss_bytes(hot8.optimized_calls, 0, 3, true, 64U * 20U * 16U);
            expect(unbounded_rss > kPerThreadBatchRssBudgetBytes,
                   "batch_budget: unbounded giant resumable -O3 + 64 leaves exceeds 1.5 GiB budget");

            const BatchBudgetPlan p_hot8 = plan_batch_budget(hot8);
            expect(p_hot8.opt_level == 2 && p_hot8.opt_downgraded && p_hot8.leaves_capped,
                   "batch_budget: giant resumable exe_hot_8 downgrades -O3 -> -O2 and caps leaves");
            expect(p_hot8.selected_leaves.size() <= kMaxLeavesGiantBatch && !p_hot8.selected_leaves.empty() &&
                       p_hot8.expanded_insns <= kMaxLeafExpansionGiantInsns,
                   "batch_budget: exe_hot_8 keeps bounded PGO-hot leaves within expansion cap");
            expect(p_hot8.estimated_rss_bytes <= kPerThreadBatchRssBudgetBytes,
                   "batch_budget: exe_hot_8 estimated RSS fits within 1.5 GiB per-thread budget");

            // 2. Normal PGO-hot batch (<= 1,200 calls, non-giant) keeps full -O3 and hot leaves.
            BatchBudgetInput normal_hot;
            normal_hot.optimized_calls = 850;
            normal_hot.max_fn_calls = 180;
            normal_hot.has_giant_resumable = false;
            normal_hot.is_pgo_hot_batch = true;
            normal_hot.requested_opt = 3;
            for (std::size_t i = 0; i < 20; ++i) {
                normal_hot.leaf_candidates.push_back({0x140200000ULL + i * 0x20ULL, 50ULL + i, 4U, 12U});
            }
            const BatchBudgetPlan p_norm = plan_batch_budget(normal_hot);
            expect(p_norm.opt_level == 3 && !p_norm.opt_downgraded && p_norm.selected_leaves.size() == 20 &&
                       p_norm.estimated_rss_bytes <= kPerThreadBatchRssBudgetBytes,
                   "batch_budget: normal hot batch keeps -O3 and leaves under 1.5 GiB budget");

            // 3. Cold giant batch with light (-O0) rglConfig::load (exe_w38 shape: 3,755 light + 301 opt).
            BatchBudgetInput cold_w38;
            cold_w38.optimized_calls = 301;
            cold_w38.light_calls = 3755;
            cold_w38.max_fn_calls = 90;
            cold_w38.has_giant_resumable = false;
            cold_w38.is_pgo_hot_batch = false;
            cold_w38.requested_opt = 2;
            const BatchBudgetPlan p_w38 = plan_batch_budget(cold_w38);
            expect(p_w38.opt_level == 2 && !p_w38.opt_downgraded &&
                       p_w38.estimated_rss_bytes >= 1701ULL * 1024ULL * 1024ULL,
                   "batch_budget: exe_w38 (light rglConfig) estimate covers its measured 1,701 MiB, -O2 kept");
            expect(estimate_batch_rss_bytes(0, 3471, 2, false, 0) >= 1571ULL * 1024ULL * 1024ULL,
                   "batch_budget: exe_w39 estimate covers its measured 1,571 MiB");
            expect(estimate_batch_rss_bytes(1756, 0, 2, false, 0) >= 541ULL * 1024ULL * 1024ULL,
                   "batch_budget: exe_w76 estimate covers its measured 541 MiB");

            // 4. Extreme pathological batch (7,000 optimized calls, giant resumable): steps down to -O1
            //    with 0 leaves so no single batch can ever breach the per-thread RSS ceiling.
            BatchBudgetInput extreme;
            extreme.optimized_calls = 7000;
            extreme.max_fn_calls = 7000;
            extreme.has_giant_resumable = true;
            extreme.is_pgo_hot_batch = true;
            extreme.requested_opt = 3;
            extreme.leaf_candidates.push_back({0x140300000ULL, 9999ULL, 2U, 8U});
            const BatchBudgetPlan p_ext = plan_batch_budget(extreme);
            expect(p_ext.opt_level <= 1 && p_ext.selected_leaves.empty() &&
                       p_ext.estimated_rss_bytes <= kPerThreadBatchRssBudgetBytes,
                   "batch_budget: extreme 7000-call batch steps down to -O1 and stays <= 1.5 GiB");

            // 5. Full synthetic batch-plan sweep: assert EVERY batch stays <= per-thread RSS budget.
            // (exe_w38 cannot fit at any level: it runs alone, see above.)
            const std::vector<BatchBudgetPlan> all_plans = {p_hot8, p_norm, p_ext};
            bool all_under_budget = true;
            for (const BatchBudgetPlan& bp : all_plans) {
                if (bp.estimated_rss_bytes > kPerThreadBatchRssBudgetBytes) all_under_budget = false;
            }
            expect(all_under_budget,
                   "batch_budget: every planned batch satisfies the 1.5 GiB per-thread RSS budget");
        }
    }
    {
        // Issue #12: Relative mouse deltas (captured Bluetooth mouse and touch-look) advance
        // GetCursorPos for cursor-polling deathcams while suppressing WM_MOUSEMOVE in hidden-
        // cursor battle mode to avoid double-feeding WndProc alongside DirectInput deltas.
        using namespace wse::recomp::shim;
        RecompInputHub hub;
        hub.set_screen_size(1920, 1080);
        hub.set_cursor_pos(0, 0);
        hub.on_show_cursor(false);
        hub.set_inferred_scene(TouchScene::battle);
        expect(hub.current_scene() == TouchScene::battle,
               "issue12: setup enters TouchScene::battle");
        int cx = 0, cy = 0;
        hub.get_cursor_pos(cx, cy);
        expect(cx == 960 && cy == 540,
               "issue12: on_show_cursor(false) re-centers cursor to screen center");
        std::uint32_t last_msg = 0U;
        int move_count = 0;
        int last_mx = -1;
        int last_my = -1;
        hub.set_window_msg_sink([&](std::uint32_t msg, std::uint64_t, std::uint64_t lp) {
            if (msg == 0x0200U) {
                last_msg = msg;
                ++move_count;
                last_mx = static_cast<int>(static_cast<std::int16_t>(lp & 0xFFFFULL));
                last_my = static_cast<int>(static_cast<std::int16_t>((lp >> 16) & 0xFFFFULL));
            }
        });

        // Hidden-cursor battle mode: cursor advances for GetCursorPos, no WM_MOUSEMOVE spam.
        hub.inject_mouse_delta(40, -25);
        hub.get_cursor_pos(cx, cy);
        expect(cx == 1000 && cy == 515 && move_count == 0,
               "issue12: hidden-cursor inject_mouse_delta advances cursor without WM_MOUSEMOVE");

        // Touch-look drag in battle also advances GetCursorPos without WM_MOUSEMOVE.
        hub.set_cursor_pos(960, 540);
        hub.on_touch_event(7, 0, 1300.0F, 500.0F);
        hub.on_touch_event(7, 2, 1360.0F, 480.0F);
        hub.on_touch_event(7, 1, 1360.0F, 480.0F);
        hub.get_cursor_pos(cx, cy);
        expect(cx > 960 && cy < 540 && move_count == 0,
               "issue12: hidden-cursor touch-look advances cursor without WM_MOUSEMOVE");

        // Visible cursor (menus/dialogs): relative delta advances cursor and emits WM_MOUSEMOVE.
        hub.on_show_cursor(true);
        hub.set_cursor_pos(960, 540);
        hub.inject_mouse_delta(40, -25);
        hub.get_cursor_pos(cx, cy);
        expect(cx == 1000 && cy == 515,
               "issue12: visible-cursor inject_mouse_delta advances cursor_x_/cursor_y_");
        expect(last_msg == 0x0200U && move_count == 1 && last_mx == 1000 && last_my == 515,
               "issue12: visible-cursor inject_mouse_delta emits WM_MOUSEMOVE");

        // Extreme deltas must clamp cleanly without signed 32-bit overflow.
        hub.inject_mouse_delta(std::numeric_limits<int>::max(), std::numeric_limits<int>::min());
        hub.get_cursor_pos(cx, cy);
        expect(cx == 1919 && cy == 0,
               "issue12: extreme relative deltas clamp without overflow");

        // Clamping at edge and zero delta skip redundant WM_MOUSEMOVE.
        const int before_edge = move_count;
        hub.inject_mouse_delta(50, -50);
        hub.inject_mouse_delta(0, 0);
        hub.get_cursor_pos(cx, cy);
        expect(cx == 1919 && cy == 0 && move_count == before_edge,
               "issue12: clamped and zero deltas skip redundant WM_MOUSEMOVE");

        // Visible cursor must NOT be re-centered by tick_frame().
        hub.tick_frame();
        hub.get_cursor_pos(cx, cy);
        expect(cx == 1919 && cy == 0,
               "issue12: visible cursor is not re-centered on tick_frame");

        // Hidden-cursor spectator mode: tick_frame() springs cursor back to center after
        // GetCursorPos reads it, so repeated right swipes never clamp at screen_w_ - 1.
        hub.on_show_cursor(false);
        hub.set_inferred_scene(TouchScene::battle);
        for (int i = 0; i < 40; ++i) {
            hub.inject_mouse_delta(80, 0);
            hub.get_cursor_pos(cx, cy);
            expect(cx == 1040 && cy == 540,
                   "issue12: repeated right swipes stay centered and never clamp at right edge");
            hub.tick_frame();
        }
        hub.get_cursor_pos(cx, cy);
        expect(cx == 960 && cy == 540,
               "issue12: idle hidden cursor returns to exact screen center");

        // Non-consuming peek (MSG::pt in put_msg) and unread deltas must survive tick_frame().
        hub.inject_mouse_delta(35, -15);
        hub.get_cursor_pos(cx, cy, /*mark_relative_read=*/false);
        expect(cx == 995 && cy == 525,
               "issue12: non-consuming cursor peek reads displaced coords");
        hub.tick_frame();
        hub.get_cursor_pos(cx, cy);
        expect(cx == 995 && cy == 525,
               "issue12: unread relative delta survives non-consuming peek and tick_frame");

        // Orphaned touch pointer (missed ACTION_UP/CANCEL on freeform -> fullscreen transition)
        // must be replaced on the next ACTION_DOWN so drag-to-look still works.
        hub.on_touch_event(0, 0, 260.0F, 800.0F);  // start on left movement stick (no UP!)
        hub.on_touch_event(0, 0, 1400.0F, 500.0F); // fresh DOWN with same pointer_id in look area
        hub.on_touch_event(0, 2, 1480.0F, 500.0F); // drag right
        hub.on_touch_event(0, 1, 1480.0F, 500.0F);
        std::uint8_t dinput_mouse[20]{};
        hub.fill_dinput_mouse_state(dinput_mouse, sizeof(dinput_mouse));
        std::int32_t dmx_after_orphan = 0;
        std::memcpy(&dmx_after_orphan, dinput_mouse, sizeof(dmx_after_orphan));
        expect(dmx_after_orphan > 0,
               "issue12: duplicate pointer_id on DOWN clears orphaned touch so camera look works");
    }
    {
        // Issue #13: When both kInteract and kDismount are known true (e.g., stopped on horseback
        // next to an NPC), the Use button must show hand_use and send plain F without pitching down.
        using namespace wse::recomp::shim;
        RecompInputHub hub;
        hub.set_screen_size(1920, 1080);
        hub.on_show_cursor(false);
        hub.set_inferred_scene(TouchScene::battle);

        BattleContextFlags ctx{};
        ctx.known_mask = BattleContextFlags::kInteract | BattleContextFlags::kDismount |
                         BattleContextFlags::kRiding;
        ctx.value_mask = BattleContextFlags::kInteract | BattleContextFlags::kDismount |
                         BattleContextFlags::kRiding;
        hub.set_battle_context(ctx);
        const auto vis_interact = hub.visible_buttons_snapshot();
        const TouchButtonSpec* use_btn = nullptr;
        for (const auto& b : vis_interact) {
            if (b.id == "use") {
                use_btn = &b;
                break;
            }
        }
        expect(use_btn != nullptr && use_btn->icon == wse::platform::TouchIconId::hand_use,
               "issue13: Use shows hand_use icon when kInteract and kDismount are both active");
        if (use_btn != nullptr) {
            std::uint8_t ms[16]{};
            hub.fill_dinput_mouse_state(ms, sizeof(ms));
            const float ux = use_btn->nx * 1920.0F;
            const float uy = use_btn->ny * 1080.0F;
            hub.on_touch_event(9, 0, ux, uy);
            for (int f = 0; f < 5; ++f) hub.tick_frame();
            hub.on_touch_event(9, 1, ux, uy);
            hub.fill_dinput_mouse_state(ms, sizeof(ms));
            std::int32_t mdy = 0;
            std::memcpy(&mdy, ms + 4U, sizeof(mdy));
            expect(mdy == 0,
                   "issue13: pressing Use while interacting does not pitch camera downward");
        }

        // Riding while moving (kDismount false, kInteract false) must keep Use visible with horse_dismount.
        ctx.value_mask = BattleContextFlags::kRiding;
        hub.set_battle_context(ctx);
        const auto vis_riding = hub.visible_buttons_snapshot();
        use_btn = nullptr;
        for (const auto& b : vis_riding) {
            if (b.id == "use") {
                use_btn = &b;
                break;
            }
        }
        expect(use_btn != nullptr && use_btn->icon == wse::platform::TouchIconId::horse_dismount,
               "issue13: Use stays visible with horse_dismount icon while riding horseback");

        // Dismounting without an interactable keeps horse_dismount icon and does NOT pitch camera down.
        ctx.value_mask = BattleContextFlags::kDismount | BattleContextFlags::kRiding;
        hub.set_battle_context(ctx);
        const auto vis_dismount = hub.visible_buttons_snapshot();
        use_btn = nullptr;
        for (const auto& b : vis_dismount) {
            if (b.id == "use") {
                use_btn = &b;
                break;
            }
        }
        expect(use_btn != nullptr && use_btn->icon == wse::platform::TouchIconId::horse_dismount,
               "issue13: Use keeps horse_dismount icon when dismounting without interactable");
        if (use_btn != nullptr) {
            std::uint8_t ms[16]{};
            std::uint8_t ks[256]{};
            hub.fill_dinput_mouse_state(ms, sizeof(ms));
            const float ux = use_btn->nx * 1920.0F;
            const float uy = use_btn->ny * 1080.0F;
            hub.on_touch_event(10, 0, ux, uy);
            hub.fill_dinput_keyboard_state(ks, sizeof(ks));
            const bool f_down = (ks[dik::kF] & 0x80U) != 0U;
            for (int f = 0; f < 5; ++f) hub.tick_frame();
            hub.on_touch_event(10, 1, ux, uy);
            hub.fill_dinput_keyboard_state(ks, sizeof(ks));
            const bool f_up = (ks[dik::kF] == 0U);
            hub.fill_dinput_mouse_state(ms, sizeof(ms));
            std::int32_t mdy = 0;
            std::memcpy(&mdy, ms + 4U, sizeof(mdy));
            expect(f_down && f_up && mdy == 0,
                   "issue13: pressing Use while dismounting sends plain F without camera pitch");
        }

        // Returning from dialog/menus to battle must drop buffered XY mouse events too.
        hub.on_show_cursor(true);
        hub.set_inferred_scene(TouchScene::dialog);
        hub.inject_mouse_delta(0, 200);
        hub.on_show_cursor(false);
        hub.set_inferred_scene(TouchScene::battle);
        expect(hub.read_dinput_events(true, 20U, nullptr, 0U, true) == 0U,
               "issue13: returning from dialog to battle drops stale buffered mouse axis events");

        // Issue #16: non-ASCII (e.g. Chinese) custom button names preserve full UTF-8 codepoints
        // on JSON import and route to the Android overlay instead of the ASCII-only vector font.
        {
            RecompInputHub hub16;
            hub16.set_screen_size(1920, 1080);
            hub16.on_show_cursor(false);
            hub16.set_inferred_scene(TouchScene::battle);
            const std::string cjk_name = "\xE6\x94\xBB\xE5\x87\xBB\xE6\x8C\x89\xE9\x92\xAE\xE8\x87\xAA\xE5\xAE\x9A\xE4\xB9\x89\xE6\xB5\x8B\xE8\xAF\x95";  // 9 CJK chars (27 bytes > 20)
            const std::string layout_json =
                "{\"version\":2,\"meta\":{\"attack\":{\"label\":\"" + cjk_name + "\"}}}";
            expect(hub16.import_layout_json(layout_json), "issue16: import_layout_json accepts UTF-8 CJK label");
            hub16.update_config([](TouchControlConfig& c) {
                c.show_touch_controls = true;
                c.show_button_labels = true;
            });
            const auto overlay_items = hub16.visible_custom_icon_buttons(1920U, 1080U);
            const CustomIconButtonPos* atk_item = nullptr;
            for (const auto& it : overlay_items) {
                if (it.id == "attack") atk_item = &it;
            }
            expect(atk_item != nullptr && atk_item->label == cjk_name && atk_item->label_h >= 11.0F,
                   "issue16: CJK custom button label preserved intact (27 bytes) and exposed to Android overlay");
            hub16.update_config([](TouchControlConfig& c) { c.show_button_labels = false; });
            const auto hidden_items = hub16.visible_custom_icon_buttons(1920U, 1080U);
            bool found_when_off = false;
            for (const auto& it : hidden_items) {
                if (it.id == "attack") found_when_off = true;
            }
            expect(!found_when_off,
                   "issue16: non-ASCII label-only button omitted from Android overlay when show_button_labels is false");

            // Secondary menu buttons (Orders sub-pad, Cheats, escaped \uXXXX Unicode) across languages.
            const std::string multi_json =
                R"({"meta":{)"
                R"("orders_up":{"label":"\u4e0a\u79fb"},)"
                R"("orders_choose":{"label":"Выбор"},)"
                R"("orders_down":{"label":"الأسفل"},)"
                R"("orders_back":{"label":"戻る\uD83D\uDDE1\uD800\u0000"})"
                R"(}})";
            expect(hub16.import_layout_json(multi_json),
                   "issue16: import_layout_json accepts secondary-menu buttons with \\uXXXX and multilingual UTF-8");
            hub16.update_config([](TouchControlConfig& c) { c.show_button_labels = true; });
            hub16.set_inferred_scene(TouchScene::orders);
            const auto order_items = hub16.visible_custom_icon_buttons(1920U, 1080U);
            auto find_lbl = [&](std::string_view id) -> std::string {
                for (const auto& it : order_items) {
                    if (it.id == id) return it.label;
                }
                return {};
            };
            expect(find_lbl("orders_up") == "上移",
                   "issue16: \\uXXXX escaped Chinese label decodes cleanly on orders_up");
            expect(find_lbl("orders_choose") == "Выбор",
                   "issue16: Cyrillic label preserved on orders_choose");
            expect(find_lbl("orders_down") == "الأسفل",
                   "issue16: Arabic label preserved on orders_down");
            expect(find_lbl("orders_back") == "戻る🗡",
                   "issue16: Japanese label + UTF-16 surrogate pair decoded on orders_back with lone surrogate/NUL dropped");
        }

        // Resetting the layout lets go of what the old buttons held; hiding Map Look turns it off.
        {
            RecompInputHub hub;
            hub.set_screen_size(1920, 1080);
            const auto tap = [&hub](std::string_view id) {
                for (const auto& b : hub.visible_buttons_snapshot()) {
                    if (b.id != id) continue;
                    hub.on_touch_event(3, 0, b.nx * 1920.0F, b.ny * 1080.0F);
                    hub.on_touch_event(3, 1, b.nx * 1920.0F, b.ny * 1080.0F);
                    return true;
                }
                return false;
            };
            const auto latched = [&hub](std::string_view id) {
                for (const auto& b : hub.visible_buttons_snapshot()) {
                    if (b.id == id) return b.latched;
                }
                return false;
            };
            const auto ctrl = [&hub] {
                std::uint8_t keys[256]{};
                hub.fill_dinput_keyboard_state(keys, sizeof(keys));
                return keys[dik::kLCtrl] != 0U;
            };
            hub.update_config([](TouchControlConfig& c) { c.show_touch_controls = true; c.trade_ctrl_mode = 0U; });
            hub.on_show_cursor(true);
            hub.set_inferred_scene(TouchScene::trade);
            expect(tap("trade_ctrl") && ctrl(), "Ctrl button: the first tap holds Ctrl");
            expect(tap("trade_ctrl") && !ctrl(), "Ctrl button: the second tap lets it go (issue 28)");
            hub.set_inferred_scene(TouchScene::party);
            expect(tap("party_stack") && ctrl(), "Stack button: the first tap holds Ctrl");
            expect(tap("party_stack") && !ctrl(), "Stack button: the second tap lets it go (issue 28)");
            hub.set_inferred_scene(TouchScene::trade);
            expect(tap("trade_ctrl") && ctrl(), "reset: the Ctrl button stays down");
            hub.reset_layout_to_defaults();
            expect(!ctrl(), "reset: Ctrl goes up with the old layout");
            hub.set_inferred_scene(TouchScene::campaign_map);
            expect(tap("map_look") && latched("map_look"), "map look: on");
            hub.reset_layout_to_defaults();
            expect(latched("map_look"), "map look: a reset keeps it on, and the button says so");
            hub.update_config([](TouchControlConfig& c) { c.reduce_map_buttons_to_gestures = true; });
            hub.update_config([](TouchControlConfig& c) { c.reduce_map_buttons_to_gestures = false; });
            expect(!latched("map_look"), "map look: hiding its button turns it off");
        }

        // Issue #28: no button leaves Ctrl, Shift or Alt down after its finger lifts, however long it stayed.
        {
            for (const int frames : {0, 1, 6}) {
                RecompInputHub hub;
                hub.set_screen_size(1920, 1080);
                hub.update_config([](TouchControlConfig& c) {
                    c.show_touch_controls = true;
                    c.trade_ctrl_mode = 0U;
                    c.aim_hold = false;
                });
                hub.set_cheats_enabled(true, true);
                std::uint8_t keys[256]{};
                const auto run = [&](int n) {
                    for (int i = 0; i < n; ++i) {
                        hub.tick_frame();
                        hub.fill_dinput_keyboard_state(keys, sizeof(keys));
                    }
                };
                const auto touch = [&hub](std::string_view id, int action) {
                    for (const auto& b : hub.visible_buttons_snapshot()) {
                        if (b.id == id) hub.on_touch_event(3, action, b.nx * 1920.0F, b.ny * 1080.0F);
                    }
                };
                const auto tap = [&](std::string_view id) {
                    touch(id, 0);
                    run(frames);
                    touch(id, 1);
                    run(12);
                };
                const auto scene = [&hub](TouchScene s) {
                    hub.on_show_cursor(s != TouchScene::battle);
                    hub.set_inferred_scene(s);
                };
                const auto held = [&keys] {
                    return keys[dik::kLCtrl] != 0U || keys[dik::kLShift] != 0U || keys[dik::kLAlt] != 0U;
                };
                const auto check = [&](TouchScene s, std::string_view id, bool toggle) {
                    scene(s);
                    if (toggle) {
                        tap(id);
                        expect(held(), ("issue 28: " + std::string(id) + " is on after one tap").c_str());
                    }
                    tap(id);
                    expect(!held(), ("issue 28: " + std::string(id) + " leaves no key down").c_str());
                };
                check(TouchScene::trade, "trade_ctrl", true);
                check(TouchScene::party, "party_stack", true);
                check(TouchScene::party, "party_ten", true);
                check(TouchScene::campaign_map, "cheat_teleport", true);
                check(TouchScene::battle, "zoom", true);
                check(TouchScene::trade, "cheat_gold", false);
                check(TouchScene::battle, "cheat_heal_horse", false);
                check(TouchScene::battle, "cheat_ko_all", false);

                // A button that is on and then goes away lets go, and is off when it comes back.
                scene(TouchScene::trade);
                tap("trade_ctrl");
                hub.update_config([](TouchControlConfig& c) { c.show_touch_controls = false; });
                run(12);
                expect(!held(), "issue 28: hiding the touch controls lets Ctrl go");
                hub.update_config([](TouchControlConfig& c) { c.show_touch_controls = true; });
                tap("trade_ctrl");
                expect(held(), "issue 28: the button works again when it is back");
                hub.import_layout_json(R"({"version":2,"buttons":{"trade_ctrl":[0.9,0.5,0.1,0]}})");
                run(12);
                expect(!held(), "issue 28: a layout without the button lets Ctrl go");
                hub.reset_layout_to_defaults();
                hub.update_config([](TouchControlConfig& c) { c.trade_ctrl_mode = 1U; });
                touch("trade_ctrl", 0);
                run(2);
                expect(held(), "issue 28: a hold button holds Ctrl");
                hub.set_edit_mode(true);
                hub.set_edit_mode(false);
                run(12);
                expect(!held(), "issue 28: editing the layout lets a held button go");
                touch("trade_ctrl", 0);
                run(2);
                hub.update_config([](TouchControlConfig& c) { c.trade_ctrl_mode = 0U; });
                touch("trade_ctrl", 1);
                run(12);
                expect(!held(), "issue 28: changing the button's mode under a finger lets Ctrl go");
            }
        }

        // Issue #23: built-in button and wheel names in the app's language; the layout keeps English.
        {
            RecompInputHub hub;
            hub.set_screen_size(1920, 1080);
            hub.on_show_cursor(false);
            hub.set_inferred_scene(TouchScene::battle);
            hub.update_config([](TouchControlConfig& c) {
                c.show_touch_controls = true;
                c.show_button_labels = true;
            });
            const auto shown = [&hub](std::string_view id) -> std::string {
                for (const auto& it : hub.visible_custom_icon_buttons(1920U, 1080U)) {
                    if (it.id == id) return it.label;
                }
                return {};
            };
            hub.set_built_in_names("attack\tAttack\t攻击\njump\tJump\t跳跃\nbad\nbad\tx\nbad\tx\t\n\tx\ty\n"
                                   "wheel_weapon_1\tKICK\t踢击\nwheel_weapon_3\tSHIELD\t盾牌\nwheel_weapon_next\tNEXT\t下一个");
            expect(shown("attack") == "攻击" && shown("jump") == "跳跃", "names: built-in names show translated");
            expect(shown("defend").empty(), "names: a button without a translation keeps the engine's own letters");
            expect(hub.export_layout_json().find("\"attack\":{\"label\":\"Attack\"") != std::string::npos,
                   "names: the layout keeps the English name");
            expect(hub.import_layout_json(R"({"meta":{"attack":{"label":"Attack"},"jump":{"label":"我的"},"wheel_weapon_3":{"label":"我"}}})"),
                   "names: import");
            expect(shown("attack") == "攻击" && shown("jump") == "我的", "names: a saved layout's English name is translated, a typed one stays");
            hub.update_config([](TouchControlConfig& c) { c.show_button_labels = false; });
            float bx = 0.0F, by = 0.0F;
            for (const auto& b : hub.visible_buttons_snapshot()) {
                if (b.id == "switch_weapon") bx = b.nx * 1920.0F, by = b.ny * 1080.0F;
            }
            hub.on_touch_event(7, 0, bx, by);
            hub.on_touch_event(7, 2, bx, by - 120.0F);
            expect(shown("wheel_weapon_1") == "踢击" && shown("wheel_weapon_next") == "下一个" && shown("wheel_weapon_3") == "我",
                   "names: the open wheel shows translated and typed names while button names are off");
            // On a screen with more pixels than the game draws the names stay on their wedges.
            const auto place = [&hub](std::uint32_t w, std::uint32_t h, std::string_view id) {
                for (const auto& it : hub.visible_custom_icon_buttons(w, h)) {
                    if (it.id == id) return std::pair<float, float>{it.cx, it.cy};
                }
                return std::pair<float, float>{-1.0F, -1.0F};
            };
            const auto fhd = place(1920U, 1080U, "wheel_weapon_1");
            const auto qhd = place(2880U, 1620U, "wheel_weapon_1");
            expect(fhd.first > 0.0F && std::fabs(qhd.first - fhd.first * 1.5F) < 1.0F && std::fabs(qhd.second - fhd.second * 1.5F) < 1.0F,
                   "names: the wheel's names follow the wheel on a 1620p screen");
            hub.on_touch_event(7, 1, bx, by - 120.0F);
            // A controller's wheel shows them too, without the touch buttons' names.
            hub.set_built_in_names("attack\tAttack\t攻击\nwheel_orders_0\tCHARGE\t冲锋");
            hub.update_config([](TouchControlConfig& c) { c.show_button_labels = true; c.gamepad_enabled = true; });
            XInputPadState pad{};
            pad.connected = true;
            hub.update_gamepad(0U, pad);
            pad.buttons = default_pad_bindings().button[static_cast<std::size_t>(PadAction::orders_wheel)];
            hub.update_gamepad(0U, pad);
            expect(shown("wheel_orders_0") == "冲锋" && shown("attack").empty(), "names: a controller's wheel shows them, without the touch buttons");
            hub.update_gamepad(0U, XInputPadState{});
            hub.on_touch_event(8, 0, 960.0F, 300.0F);  // back to touch
            hub.on_touch_event(8, 1, 960.0F, 300.0F);
            const std::string saved = hub.export_layout_json();
            expect(saved.find("\"wheel_weapon_3\":{\"label\":\"我\"}") != std::string::npos && saved.find("wheel_weapon_1") == std::string::npos,
                   "names: saving the layout keeps the player's wheel names and only those");
            hub.reset_layout_to_defaults();
            expect(hub.wheel_label("wheel_weapon_3") == "SHIELD" && hub.wheel_label("wheel_orders_cancel") == "CANCEL", "names: a reset brings the wheel names back");
            expect(hub.import_layout_json(saved) && hub.wheel_label("wheel_weapon_3") == "我", "names: the saved wheel name loads");
            expect(hub.import_layout_json(R"({"meta":{"jump":{"label":"我的"}}})") && hub.wheel_label("wheel_weapon_3") == "SHIELD",
                   "names: a layout without a wheel name has the built-in one");
            hub.set_built_in_names("attack\tAttack\tANGRIFF");
            hub.update_config([](TouchControlConfig& c) { c.show_button_labels = true; });
            expect(shown("attack").empty() && shown("jump") == "我的", "names: a name in plain letters is not left to the overlay");
            const auto drawn = [&hub](std::string_view name) {
                hub.set_built_in_names("attack\tAttack\t" + std::string(name));
                wse::platform::GeometryFrame frame;
                (void)hub.build_overlay_geometry(frame, 1920U, 1080U);
                return frame.vertices.size();
            };
            expect(drawn("ANGRIFF") > drawn("AN") && drawn("AN") > drawn("我"), "names: the engine draws the translated letters");
        }

        // Issue #6: controller free camera panning on the campaign map (hold map_pan / LB + left stick).
        {
            RecompInputHub hub6;
            hub6.set_screen_size(1920, 1080);
            hub6.set_inferred_scene(TouchScene::campaign_map);
            hub6.on_show_cursor(true);
            hub6.set_cursor_pos(960, 540);
            XInputPadState pad{};
            pad.connected = true;
            pad.thumb_lx = 30000;
            pad.thumb_ly = 30000;
            hub6.update_gamepad(0U, pad);
            hub6.tick_frame();
            std::uint8_t ks[256]{};
            hub6.fill_dinput_keyboard_state(ks, sizeof(ks));
            int cx = 0, cy = 0;
            hub6.get_cursor_pos(cx, cy);
            expect((ks[dik::kW] & 0x80U) == 0U && (ks[dik::kD] & 0x80U) == 0U && (cx != 960 || cy != 540),
                   "issue6: left stick moves map cursor without WASD when map_pan (LB) is not held");

            hub6.set_cursor_pos(960, 540);
            pad.buttons = pad_btn::kLb;
            hub6.update_gamepad(0U, pad);
            hub6.tick_frame();
            hub6.fill_dinput_keyboard_state(ks, sizeof(ks));
            hub6.get_cursor_pos(cx, cy);
            expect((ks[dik::kW] & 0x80U) != 0U && (ks[dik::kD] & 0x80U) != 0U && cx == 960 && cy == 540,
                   "issue6: holding map_pan (LB) switches left stick to WASD map camera panning without moving cursor");

            pad.buttons = 0U;
            pad.thumb_lx = 0;
            pad.thumb_ly = 0;
            hub6.update_gamepad(0U, pad);
            hub6.tick_frame();
            hub6.fill_dinput_keyboard_state(ks, sizeof(ks));
            expect((ks[dik::kW] & 0x80U) == 0U && (ks[dik::kD] & 0x80U) == 0U,
                   "issue6: releasing map_pan (LB) clears WASD map pan keys cleanly");
        }
    }
    if (g_failures == 0) {
        std::printf("recomp tests: PASS\n");
        return 0;
    }
    std::printf("recomp tests: FAIL (%d)\n", g_failures);
    return 1;
}

}  // namespace wse::selftest

#ifndef WSE_SELF_TEST_LIBRARY
int main() {
    return wse::selftest::run_recomp_suite(nullptr);
}
#endif
