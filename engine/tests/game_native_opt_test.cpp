// game_native_opt.h and game_native_scene.h against the exe's own x86 bytes, for every build: the exe
// is mapped at its base and its functions run on this CPU (x86-64 Windows or Linux); what they call
// beyond the tested code (allocation, drawing, sound, physics) is replaced by logging stand-ins.
// Without the exe and its PDB (WSE_WARBAND_ROOT; WSE_WARBAND_EXE_1158, WSE_WARBAND_EXE_1159) only the first part runs.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "wse/recomp/game_native_scene.h"
#include "wse/recomp/pdb_reader.h"
#include "wse/recomp/pe_image.h"

#if defined(__x86_64__) && defined(__linux__)
#include <sys/mman.h>
#define WSE_OPT_NATIVE 1
#elif defined(_M_X64) || (defined(_WIN32) && defined(__x86_64__))
extern "C" __declspec(dllimport) void* __stdcall VirtualAlloc(void*, std::size_t, unsigned long, unsigned long);
extern "C" __declspec(dllimport) int __stdcall VirtualFree(void*, std::size_t, unsigned long);
#define WSE_OPT_NATIVE 1
#endif

namespace {

using namespace wse::recomp;
namespace opt = wse::recomp::game_native::opt;
using opt::host;
using opt::ld;
using opt::st;
using u64 = std::uint64_t;

int g_failures = 0;
void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL  %s\n", what.c_str());
}

std::mt19937 rng(20261222);
int pick(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }
float real(float lo, float hi) { return std::uniform_real_distribution<float>(lo, hi)(rng); }
bool chance(int percent) { return pick(1, 100) <= percent; }

// The remembered trigger mask gives what the search gives, also after a change to the list.
void trigger_cache() {
    std::vector<std::uint8_t> list(0x100 * 40);
    alignas(16) u64 stack[8] = {};
    struct {
        std::int32_t n, pad;
        u64 list;
        std::uint8_t own[0x28];  // 1.1.5.9: +0x14 the bits are made, +0x18 the bits
    } manager{0, 0, host(list.data()), {}};
    bool same = true;
    for (int round = 0; round < 400; ++round) {
        manager.n = pick(0, 40);
        for (int i = 0; i < manager.n; ++i) {
            st(host(list.data()) + 0x100U * static_cast<unsigned>(i), chance(60) ? static_cast<float>(-pick(0, 520)) * 0.5F : real(-300.0F, 5.0F));
        }
        if (manager.n > 0 && chance(5)) st(host(list.data()), 0x7FC00000U);
        opt::trigger_changes.fetch_add(1);
        manager.own[4] = 0;  // as the game's own code does when it changes the list
        for (int want = -270; want < 10; ++want) {
            bool got[2];
            for (int k = 0; k < 2; ++k) {
                CpuState s{};
                s.gpr[4] = host(stack);
                s.gpr[1] = host(&manager);
                s.gpr[2] = static_cast<std::uint32_t>(want);
                (k == 0 ? &game_native::has_trigger_fn : &opt::has_trigger_fn_cached)(&s);
                got[k] = (s.gpr[0] & 0xFF) != 0;
            }
            same = same && got[0] == got[1];
        }
    }
    expect(same, "trigger cache: the same answers as the search");
}

#ifdef WSE_OPT_NATIVE

struct Regs {
    u64 rcx, rdx, r8, r9;
    float xmm[4][4];
    u64 stack[8];
};
}  // namespace
extern "C" {
__attribute__((ms_abi)) void wse_opt_call_native(void* regs, std::uint64_t va);
__attribute__((ms_abi, used)) void wse_opt_enter_guest(void* regs, std::uint64_t fn, const std::uint64_t* stack);
void wse_opt_from_native();
}
// call_native: loads the registers and stack arguments, calls, stores rax (in rcx's place) and xmm0.
// from_native: the way back, reached with the host function in r10.
__asm__(
    ".intel_syntax noprefix\n.text\n.globl wse_opt_call_native\nwse_opt_call_native:\n"
    "push rbx\nsub rsp, 0x60\nmov rbx, rcx\nmov r11, rdx\n"
    "movups xmm0, [rbx+0x60]\nmovups [rsp+0x20], xmm0\nmovups xmm0, [rbx+0x70]\nmovups [rsp+0x30], xmm0\n"
    "movups xmm0, [rbx+0x80]\nmovups [rsp+0x40], xmm0\nmovups xmm0, [rbx+0x90]\nmovups [rsp+0x50], xmm0\n"
    "movups xmm0, [rbx+0x20]\nmovups xmm1, [rbx+0x30]\nmovups xmm2, [rbx+0x40]\nmovups xmm3, [rbx+0x50]\n"
    "mov rcx, [rbx]\nmov rdx, [rbx+8]\nmov r8, [rbx+0x10]\nmov r9, [rbx+0x18]\ncall r11\n"
    "mov [rbx], rax\nmovups [rbx+0x20], xmm0\nadd rsp, 0x60\npop rbx\nret\n"
    ".globl wse_opt_from_native\nwse_opt_from_native:\n"
    "sub rsp, 0xA8\nmov [rsp+0x20], rcx\nmov [rsp+0x28], rdx\nmov [rsp+0x30], r8\nmov [rsp+0x38], r9\n"
    "movups [rsp+0x40], xmm0\nmovups [rsp+0x50], xmm1\nmovups [rsp+0x60], xmm2\nmovups [rsp+0x70], xmm3\n"
    "lea r8, [rsp+0xD0]\nmov rdx, r10\nlea rcx, [rsp+0x20]\ncall wse_opt_enter_guest\n"
    "mov rax, [rsp+0x20]\nmovups xmm0, [rsp+0x40]\nadd rsp, 0xA8\nret\n.att_syntax prefix\n");
namespace {

Runtime* g_rt = nullptr;

// The guest thread of every state here; `thread_id_stub` gives the same id.
constexpr std::uint32_t kThreadId = 0x44, kOtherThread = 0x48;
std::uint64_t test_teb() {
    static teb::GuestThread thread;
    alignas(16) static std::uint8_t mem[0x4000] = {};
    thread.id = kThreadId;
    thread.teb = host(mem);
    st(host(mem) + teb::tebo::host_thread, host(&thread));
    return host(mem);
}

// Runs `body` with a guest state on a stack of its own.
template <class Body>
void with_state(const Body& body) {
    alignas(16) std::uint8_t stack[0x8000];
    CpuState s{};
    s.gpr[4] = host(stack + sizeof stack - 0x100);
    st(s.gpr[4], u64{0x1234});
    g_rt->attach(s);
    s.teb = test_teb();
    body(s);
}

// Rows of the runtime's table: the original bytes at `row_va[i]`.
std::vector<u64> row_va;
template <int I>
void row(CpuState* s) {
    Regs r;
    r.rcx = s->gpr[1], r.rdx = s->gpr[2], r.r8 = s->gpr[8], r.r9 = s->gpr[9];
    std::memcpy(r.xmm, s->xmm, sizeof r.xmm);
    std::memcpy(r.stack, reinterpret_cast<const void*>(s->gpr[4] + 0x28), sizeof r.stack);
    wse_opt_call_native(&r, row_va[I]);
    std::memcpy(s->xmm[0], r.xmm[0], 16);
    win64_return(*s, r.rcx);
}
template <int... I>
std::vector<GuestFn> all_rows(std::integer_sequence<int, I...>) {
    return {&row<I>...};
}

struct Game {
    const game_build::Build* build;
    std::vector<PdbPublic> publics;
    std::unordered_map<std::string_view, u64> names;
    std::uint8_t* image = nullptr;
    std::size_t size = 0, islands = 0;
    std::unique_ptr<Runtime> rt;

    u64 find(std::string_view name) const {
        const auto it = names.find(name);
        return it != names.end() ? it->second : 0;
    }
    // Code near the image that runs `fn` on a guest state.
    u64 island(GuestFn fn) {
        std::uint8_t* p = image + size + islands;
        islands += 32;
        const std::uint8_t code[] = {0x49, 0xBA, 0, 0, 0, 0, 0, 0, 0, 0, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
        std::memcpy(p, code, sizeof code);
        const u64 a = static_cast<u64>(reinterpret_cast<std::uintptr_t>(fn)), b = static_cast<u64>(reinterpret_cast<std::uintptr_t>(&wse_opt_from_native));
        std::memcpy(p + 2, &a, 8);
        std::memcpy(p + 12, &b, 8);
        return host(p);
    }
    static void jump(u64 from, u64 to) {
        st<std::uint8_t>(from, 0xE9);
        st(from + 1, static_cast<std::int32_t>(static_cast<std::int64_t>(to - from) - 5));
    }
    void replace(std::string_view name, GuestFn fn) {
        const u64 va = find(name);
        expect(va != 0, "a stand-in's name is in the PDB: " + std::string(name));
        if (va != 0) jump(va, island(fn));
    }
    // The first `n` bytes of `va` (whole instructions, position independent), then the rest of it.
    u64 without_patch(u64 va, std::size_t n) {
        std::uint8_t* p = image + size + islands;
        islands += 32;
        std::memcpy(p, reinterpret_cast<const void*>(va), n);
        jump(host(p) + n, va + n);
        return host(p);
    }
};

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool load(Game& g, const std::string& exe) {
    const std::vector<std::uint8_t> file = read_file(exe), pdb = read_file(exe.substr(0, exe.size() - 3) + "pdb");
    PeImage img;
    std::string err;
    g.build = game_build::find_in_image(file.data(), file.size());
    if (g.build == nullptr || !parse_pe(file.data(), file.size(), img, &err) || !read_pdb_publics(pdb.data(), pdb.size(), g.publics, nullptr, &err)) return false;
    g.size = (img.size_of_image + 0xFFFFU) & ~std::size_t{0xFFFF};
    void* const base = reinterpret_cast<void*>(static_cast<std::uintptr_t>(img.image_base));
#ifdef __linux__
    void* const p = mmap(base, g.size + 0x10000, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#else
    void* const p = VirtualAlloc(base, g.size + 0x10000, 0x3000, 0x40);
#endif
    if (p != base) {
        expect(false, "the exe can be mapped at its base");
        return false;
    }
    g.image = static_cast<std::uint8_t*>(p);
    for (const PeSection& s : img.sections) {
        std::memcpy(g.image + s.virtual_address, file.data() + s.raw_offset, std::min<std::size_t>(s.raw_size, s.virtual_size));
    }
    for (const PdbPublic& pub : g.publics) {
        if (pub.section != 0 && pub.section <= img.sections.size()) g.names.emplace(pub.name, img.image_base + img.sections[pub.section - 1U].virtual_address + pub.offset);
    }
    return true;
}
void unload(Game& g) {
#ifdef __linux__
    munmap(g.image, g.size + 0x10000);
#else
    VirtualFree(g.image, 0, 0x8000);
#endif
}

// ---- the guest's memory in a test: one block that can be saved, compared and put back

alignas(64) std::uint8_t arena[24U << 20];
std::atomic<std::size_t> arena_used{0};
u64 make(std::size_t n) {  // zeroed, its size 64 bytes before it
    const std::size_t at = arena_used.fetch_add(64 + ((n + 63) & ~std::size_t{63}));
    if (at + 128 + n > sizeof arena) std::printf("FAIL  arena full\n"), std::abort();
    std::memset(arena + at, 0, 64 + ((n + 63) & ~std::size_t{63}));
    std::memcpy(arena + at, &n, sizeof n);
    return host(arena + at) + 64;
}
void malloc_stub(CpuState* s) { win64_return(*s, make(s->gpr[1])); }
void free_stub(CpuState* s) {
    if (const u64 p = s->gpr[1]; p != 0) std::memset(reinterpret_cast<void*>(p), 0, ld<std::size_t>(p - 64));
    win64_return(*s, 0);
}

std::vector<std::uint8_t> save() { return {arena, arena + arena_used}; }
void restore(const std::vector<std::uint8_t>& saved) {
    std::memcpy(arena, saved.data(), saved.size());
    arena_used = saved.size();
}
u64 make_list(const std::vector<u64>& items, u64 at) {  // a std::vector of pointers at `at`
    const u64 data = make(items.size() * 8 + 8);
    if (!items.empty()) std::memcpy(reinterpret_cast<void*>(data), items.data(), items.size() * 8);
    st(at, data);
    st(at + 8, data + items.size() * 8);
    st(at + 16, data + items.size() * 8);
    return at;
}
void put(u64 a, std::initializer_list<float> v) {
    for (const float f : v) st(a, f), a += 4;
}
void put_random(u64 a, int n, float lo, float hi) {
    for (int i = 0; i < n; ++i) st(a + 4U * static_cast<unsigned>(i), real(lo, hi));
}

std::vector<std::string> events;
void note(const char* what, std::initializer_list<u64> values) {
    std::string e = what;
    for (const u64 v : values) e += " " + std::to_string(v);
    events.push_back(std::move(e));
}
u64 bits(const CpuState& s, int reg) {
    std::uint32_t u;
    std::memcpy(&u, s.xmm[reg], 4);
    return u;
}

// Calls the original bytes.
u64 native(u64 va, std::initializer_list<u64> args, int reg = 0, float f = 0.0F) {
    Regs r{};
    u64* const to[] = {&r.rcx, &r.rdx, &r.r8, &r.r9};
    std::size_t i = 0;
    for (const u64 a : args) (i < 4 ? *to[i] : r.stack[i - 4]) = a, ++i;
    if (reg != 0) r.xmm[reg][0] = f;
    wse_opt_call_native(&r, va);
    return r.rcx;
}
// Calls what the runtime has for that function: ours when it is replaced.
u64 ours(u64 va, std::initializer_list<u64> args, int reg = 0, float f = 0.0F) {
    u64 rax = 0;
    with_state([&](CpuState& s) {
        const bool ok = opt::call(s, va, args, reg, f, &rax);
        expect(ok, "a call returns");
    });
    return rax;
}

// Runs both on the same memory; true when memory, result (`mask`) and events agree.
bool same_effect(u64 va, std::initializer_list<u64> args, u64 mask, int reg = 0, float f = 0.0F) {
    const auto before = save();
    events.clear();
    const u64 a = native(va, args, reg, f);
    const auto after = save();
    const auto log = events;
    restore(before);
    events.clear();
    const u64 b = ours(va, args, reg, f);
    const bool same = ((a ^ b) & mask) == 0 && log == events && after == save();
    restore(before);
    return same;
}

// ---- physics

void test_capsules(const Game& g) {
    arena_used = 0;
    const u64 capsule = make(0x100), sphere = make(0x100), contacts = make(0x4000), count = make(16);
    const u64 va = g.find(opt::kHooks[2].name);
    int hits = 0, wrong = 0;
    const int rounds = 300000;
    for (int i = 0; i < rounds; ++i) {
        const float span = chance(10) ? 0.0F : real(0.0F, 2.0F);
        put_random(capsule + 0x58, 3, -3, 3);
        for (unsigned k = 0; k < 3; ++k) st(capsule + 0x68 + 4 * k, ld<float>(capsule + 0x58 + 4 * k) + real(-span, span));
        put_random(sphere + 0x68, 3, -3, 3);
        st(capsule + 0x98, real(0, 1.5F));
        st(sphere + 0x78, real(0, 1.5F));
        if (chance(1)) st(sphere + 0x68, 0x7FC00000U);
        st(count, 0);
        (void)native(va, {capsule, sphere, 16, contacts, count});
        const bool hit = ld<std::int32_t>(count) != 0;
        hits += hit ? 1 : 0;
        wrong += hit != opt::capsule_touches_sphere(capsule, sphere) ? 1 : 0;
    }
    expect(wrong == 0 && hits > rounds / 20 && hits < rounds * 19 / 20, "capsule-sphere: " + std::to_string(wrong) + " wrong of " + std::to_string(rounds) + ", contacts " + std::to_string(hits));
}

u64 g_dbvt_row = 0;  // the tree's setAabb, for the native sweep calling the replaced one
void dbvt_entry(CpuState* s) { g_rt->find(g_dbvt_row)(s); }

void test_broadphase(Game& g) {
    arena_used = 0;
    const u64 set = g.find(opt::kHooks[0].name), set_tree = g.find(opt::kHooks[1].name);
    const u64 make_world = g.find("??0?$btAxisSweep3Internal@G@@QEAA@AEBVbtVector3@@0GGGPEAVbtOverlappingPairCache@@_N@Z");
    const u64 create = g.find("?createProxy@?$btAxisSweep3Internal@G@@UEAAPEAUbtBroadphaseProxy@@AEBVbtVector3@@0HPEAXHHPEAVbtDispatcher@@@Z");
    u64 slot = opt::at.vt_dbvt_broadphase;
    while (ld<u64>(slot) != set_tree && slot < opt::at.vt_dbvt_broadphase + 0x80) slot += 8;
    expect(ld<u64>(slot) == set_tree, "broadphase: the tree's setAabb is in its vtable");
    g_dbvt_row = set_tree;
    const u64 thunk = g.island(&dbvt_entry);
    const u64 box = make(64);
    u64 world[2];
    std::vector<u64> body[2];
    std::vector<std::array<float, 6>> where(60);
    for (auto& w : where) w = {real(-40, 40), real(-40, 40), real(-3, 3), real(0.1F, 1), real(0.1F, 1), real(0.1F, 1)};
    const auto put_box = [box](const std::array<float, 6>& w) {
        put(box, {w[0] - w[3], w[1] - w[4], w[2] - w[5], 0.0F});
        put(box + 16, {w[0] + w[3], w[1] + w[4], w[2] + w[5], 0.0F});
    };
    for (int k = 0; k < 2; ++k) {
        world[k] = make(0x200);
        put(box, {-100, -100, -100, 0});
        put(box + 16, {100, 100, 100, 0});
        (void)native(make_world, {world[k], box, box + 16, 0xFFFE, 0xFFFF, 200, 0, 0});
        for (const auto& w : where) {
            put_box(w);
            body[k].push_back(native(create, {world[k], box, box + 16, 0, 0, 1, 1, 0}));
        }
    }
    bool sweep_same = true, tree_holds = true;
    for (int frame = 0; frame < 1500; ++frame) {
        for (std::size_t i = 0; i < where.size(); ++i) {
            auto& w = where[i];
            if (chance(70)) {
                if (chance(1)) w[0] = real(-40, 40), w[1] = real(-40, 40);
                else if (i % 3 != 0) w[0] = std::clamp(w[0] + real(-0.02F, 0.08F), -45.0F, 45.0F), w[1] = std::clamp(w[1] + real(-0.08F, 0.02F), -45.0F, 45.0F);
            }
            put_box(w);
            st(slot, set_tree);
            (void)native(set, {world[0], body[0][i], box, box + 16, 0});
            st(slot, thunk);
            (void)ours(set, {world[1], body[1][i], box, box + 16, 0});
            const u64 a = body[0][i], b = body[1][i], ta = ld<u64>(a + 0x50), tb = ld<u64>(b + 0x50);
            sweep_same = sweep_same && std::memcmp(reinterpret_cast<void*>(a + 0x10), reinterpret_cast<void*>(b + 0x10), 0x40) == 0 &&
                         std::memcmp(reinterpret_cast<void*>(ta + 0x20), reinterpret_cast<void*>(tb + 0x20), 0x20) == 0;
            tree_holds = tree_holds && opt::leaf_holds(ld<u64>(tb + 0x40), box, box + 16);
        }
        if (frame % 100 == 0) {
            for (unsigned axis = 0; axis < 3; ++axis) {  // the sweep's sorted edges
                sweep_same = sweep_same && std::memcmp(reinterpret_cast<void*>(ld<u64>(world[0] + 0x58 + 8 * axis)), reinterpret_cast<void*>(ld<u64>(world[1] + 0x58 + 8 * axis)), 4 * 122) == 0;
            }
        }
    }
    st(slot, set_tree);
    // The tree itself: every node's box holds its children's.
    std::vector<u64> todo{ld<u64>(ld<u64>(world[1] + 0xA0) + 8)};
    std::size_t leaves = 0;
    while (!todo.empty()) {
        const u64 node = todo.back();
        todo.pop_back();
        if (node == 0) continue;
        if (ld<u64>(node + 0x30) == 0) {
            ++leaves;
            continue;
        }
        for (const u64 c : {ld<u64>(node + 0x28), ld<u64>(node + 0x30)}) {
            tree_holds = tree_holds && opt::leaf_holds(node, c, c + 16) && ld<u64>(c + 0x20) == node;
            todo.push_back(c);
        }
    }
    const auto done = [&](int k) { return ld<std::int32_t>(ld<u64>(world[k] + 0xA0) + 0xC8); };
    expect(sweep_same, "broadphase: the sweep and the stored boxes are the original's");
    expect(tree_holds && leaves > 0, "broadphase: every body is inside its leaf and every node (" + std::to_string(leaves) + " leaves)");
    expect(done(1) * 2 < done(0), "broadphase: fewer tree updates");
    std::printf("      broadphase tree updates: %d instead of %d\n", done(1), done(0));
}

// The search of the overlapping pairs: two equal worlds, one through the game's functions and one through
// ours. What the game does to a found pair is its own code in both, with an algorithm and a dispatcher that
// write down who freed what.
std::vector<u64> freed;
void algorithm_gone(CpuState* s) {
    freed.push_back(ld<u64>(s->gpr[1] + 8));
    win64_return(*s, 0);
}
void algorithm_freed(CpuState* s) {
    freed.push_back(~ld<u64>(s->gpr[2] + 8));
    win64_return(*s, 0);
}
void test_pairs(Game& g) {
    arena_used = 0;
    const u64 clean = g.find(opt::kVirtualHooks[0].name), remove = g.find(opt::kVirtualHooks[1].name);
    const u64 make_cache = g.find("??0btHashedOverlappingPairCache@@QEAA@XZ");
    const u64 add = g.find("?addOverlappingPair@btHashedOverlappingPairCache@@UEAAPEAUbtBroadphasePair@@PEAUbtBroadphaseProxy@@0@Z");
    expect(make_cache != 0 && add != 0 && g.rt->find(clean) == opt::kVirtualHooks[0].fn && g.rt->find(remove) == opt::kVirtualHooks[1].fn, "pairs: installed");
    expect(!opt::is_hook(opt::kVirtualHooks[0].name) && !opt::is_hook(opt::kVirtualHooks[1].name), "pairs: prepared games stay as they are");
    if (make_cache == 0 || add == 0) return;
    const u64 algorithm_vt = make(64), dispatcher_vt = make(0x100), dispatcher = make(16);
    st(algorithm_vt, g.island(&algorithm_gone));
    st(dispatcher_vt + 0x70, g.island(&algorithm_freed));
    st(dispatcher, dispatcher_vt);
    constexpr int kBodies = 300;
    std::vector<u64> body;
    for (int i = 0; i < kBodies; ++i) {
        body.push_back(make(0x60));
        st(body.back() + 8, 1), st(body.back() + 0xC, 1), st(body.back() + 0x10, i + 1);  // group, mask, id
    }
    u64 cache[2];
    for (u64& c : cache) c = make(0x100), (void)native(make_cache, {c});
    bool same = true;
    int found = 0, most = 0;
    u64 serial = 0;
    for (int round = 0; round < 3000 && same; ++round) {
        for (int k = pick(0, 12); k > 0; --k) {
            const int a = pick(0, kBodies - 1), b = pick(0, kBodies - 1);
            if (a == b) continue;
            const bool with_algorithm = chance(60);
            ++serial;
            for (const u64 c : cache) {
                const u64 pair = native(add, {c, body[static_cast<std::size_t>(a)], body[static_cast<std::size_t>(b)]});
                if (!with_algorithm || pair == 0 || ld<u64>(pair + 0x10) != 0) continue;
                const u64 algorithm = make(16);
                st(algorithm, algorithm_vt), st(algorithm + 8, serial);
                st(pair + 0x10, algorithm);
            }
        }
        const u64 who = body[static_cast<std::size_t>(pick(0, kBodies - 1))], va = chance(75) ? clean : remove, to = chance(95) ? dispatcher : 0;
        std::vector<u64> log[2];
        freed.clear(), (void)native(va, {cache[0], who, to}), log[0] = freed;
        freed.clear(), (void)ours(va, {cache[1], who, to}), log[1] = freed;
        found += log[0].empty() ? 0 : 1;
        const auto n = ld<std::int32_t>(cache[0] + 0xC);
        most = std::max(most, n);
        same = log[0] == log[1] && n == ld<std::int32_t>(cache[1] + 0xC);
        for (int i = 0; same && i < n; ++i) {
            const u64 at = 0x20U * static_cast<unsigned>(i), p = ld<u64>(cache[0] + 0x18) + at, q = ld<u64>(cache[1] + 0x18) + at;
            const u64 x = ld<u64>(p + 0x10), y = ld<u64>(q + 0x10);
            same = ld<u64>(p) == ld<u64>(q) && ld<u64>(p + 8) == ld<u64>(q + 8) && (x == 0) == (y == 0) && (x == 0 || ld<u64>(x + 8) == ld<u64>(y + 8));
            // and the hash still finds it
            same = same && native(g.find("?findPair@btHashedOverlappingPairCache@@UEAAPEAUbtBroadphasePair@@PEAUbtBroadphaseProxy@@0@Z"), {cache[1], ld<u64>(q), ld<u64>(q + 8)}) == q;
        }
    }
    expect(same, "pairs: the original's pairs, in its order, freed in its order");
    expect(found > 300 && most > 500, "pairs: enough of them (" + std::to_string(found) + " searches, " + std::to_string(most) + " pairs)");
}

// ---- drawing

__attribute__((ms_abi)) bool entry_less(const opt::SortEntry* a, const opt::SortEntry* b) { return a->key != b->key ? a->key < b->key : a->mesh < b->mesh; }
// The frame-rate limit: the two fields must be what the exe's own SetMinFrameTime stores.
void test_frame_limit(const Game& g) {
    const u64 set = g.find("?SetMinFrameTime@CD3DApplication@@QEAAXN@Z");
    const u64 vsync = g.find("?bForceVSync@Graphics@rglConfig@@2_NA");
    expect(set != 0 && vsync != 0 && opt::at.cfg_max_frame_rate != 0 && opt::at.d3d_app != 0, "frame limit: names");
    if (set == 0 || vsync == 0 || opt::at.cfg_max_frame_rate == 0 || opt::at.d3d_app == 0) return;
    const u64 app = opt::at.d3d_app;
    st(vsync, std::uint8_t{0});
    st(opt::at.cfg_max_frame_rate, std::int32_t{75});
    opt::frame_limit_wanted = 0;
    opt::frame_limit_chosen = 0;
    opt::set_min_frame_time(app, 1.0 / 60);
    opt::apply_frame_limit();
    expect(opt::frame_limit() == 60, "frame limit: the limit in force is shown, not only the stored one");
    opt::set_min_frame_time(app, 1.0 / 75);
    opt::apply_frame_limit();
    expect(opt::frame_limit() == 75 && ld<double>(app + 0x2E0) == 1.0 / 75 && ld<std::int32_t>(opt::at.cfg_max_frame_rate) == 75, "frame limit: no request changes nothing");
    bool same = true;
    for (int fps = opt::kMinFrameLimit; fps <= opt::kMaxFrameLimit; ++fps) {
        const u64 theirs = make(0x300);
        Regs r{};
        const double t = 1.0 / fps;
        r.rcx = theirs;
        std::memcpy(r.xmm[1], &t, 8);
        wse_opt_call_native(&r, set);
        opt::request_frame_limit(fps);
        same = same && opt::frame_limit() == fps;
        opt::apply_frame_limit();
        same = same && opt::frame_limit_wanted == 0 && opt::frame_limit() == fps && ld<std::int32_t>(opt::at.cfg_max_frame_rate) == fps;
        same = same && ld<u64>(theirs + 0x2E0) != 0 && ld<u64>(theirs + 0x2E0) == ld<u64>(app + 0x2E0) && ld<u64>(theirs + 0x2E8) == ld<u64>(app + 0x2E8);
    }
    expect(same, "frame limit: 30 to 240 FPS as SetMinFrameTime stores it");
    opt::request_frame_limit(5);
    expect(opt::frame_limit() == opt::kMinFrameLimit, "frame limit: too low a request is raised");
    opt::apply_frame_limit();
    // The loading window sets 0 while it is open and puts the old limit back when it closes.
    opt::set_min_frame_time(app, 0.0);
    opt::apply_frame_limit();
    expect(ld<double>(app + 0x2E0) == 0.0 && opt::frame_limit() == 30, "frame limit: loading stays without a limit");
    opt::set_min_frame_time(app, 1.0 / 75);
    opt::apply_frame_limit();
    expect(ld<double>(app + 0x2E0) == 1.0 / 30 && opt::frame_limit() == 30, "frame limit: the choice comes back after loading");
    // The game's options screen: its limit replaces the choice.
    st(opt::at.cfg_max_frame_rate, std::int32_t{90});
    opt::set_min_frame_time(app, 1.0 / 90);
    opt::apply_frame_limit();
    opt::apply_frame_limit();
    expect(ld<double>(app + 0x2E0) == 1.0 / 90 && opt::frame_limit() == 90, "frame limit: the options screen's limit stays");
}

void test_drawing(const Game& g) {
    const auto& l = opt::layout();
    bool sorted = true;
    for (int i = 0; i < 300 && !l.own_speedups; ++i) {
        arena_used = 0;
        const int n = pick(0, 700);
        const u64 list = make(static_cast<std::size_t>(n) * 16 + 16);
        for (int k = 0; k < n; ++k) {
            st(list + 16U * static_cast<unsigned>(k), chance(50) ? static_cast<std::uint32_t>(rng()) : static_cast<std::uint32_t>(pick(0, 9)));
            st(list + 16U * static_cast<unsigned>(k) + 8, u64{0x7F0000000000} + rng());
        }
        sorted = sorted && same_effect(g.find(opt::kHooks[3].name), {list, list + 16U * static_cast<unsigned>(n), static_cast<u64>(n), static_cast<u64>(reinterpret_cast<std::uintptr_t>(&entry_less))}, 0);
    }
    expect(sorted, "mesh sort: the original's list");

    bool copied = true, matrix = true;
    for (int i = 0; i < 4000; ++i) {
        arena_used = 0;
        const u64 mesh = make(0x400), base = make(0x400), rm = make(0x1240), bones = make(0x1000), lights = make(0x100);
        for (const u64 m : {mesh, base}) {
            for (unsigned k = 0; k < 0x400; k += 4) st(m + k, static_cast<std::uint32_t>(rng()));
            for (const u64 v : {u64{0xD8}, u64{0x158}}) st(m + v, u64{0x100000}), st(m + v + 8, u64{0x100000} + static_cast<unsigned>(pick(0, 60000)));
            st<std::uint8_t>(m + 0x170, m == base || chance(50));
            st<std::uint8_t>(m + 0x171, m == base || chance(50));
        }
        for (const u64 b : {bones, rm}) for (unsigned k = 0; k < 0x1000; k += 4) st(b + k, static_cast<std::uint32_t>(rng()));
        for (unsigned k = 0; k < 0x100; k += 4) st(lights + k, static_cast<std::uint32_t>(rng()));
        st(mesh + 0x60, base);
        const u64 k = l.rm_shift;
        st(mesh + 0x2E0 + 2 * k, chance(50) ? bones : 0);
        st(mesh + 0x2E8 + 2 * k, pick(0, 64));
        st(mesh + 0x2F0 + 2 * k, lights);
        st(mesh + 0x2F8 + 2 * k, pick(0, 4));
        if (!l.own_speedups) copied = copied && same_effect(g.find(opt::kHooks[4].name), {rm, mesh}, 0);

        const u64 ctx = make(0x400), material = make(0x100), out = make(64), rend = make(64);
        put_random(ctx, 0x100, -100, 100);
        st(ctx + l.ctx_list, u64{0});  // no meshes to read ahead
        st(ctx + l.ctx_list + 8, u64{0});
        put_random(rm + 0x58, 20, -100, 100);
        st(rm + 8, material);
        st(material + 0x58, static_cast<std::uint32_t>(rng()));
        st(rm + 0x14 + k, i % 4 < 2 ? 0 : 2);
        matrix = matrix && same_effect(g.find(opt::kHooks[5].name), {rend, ctx, rm, out}, 0);
    }
    expect(copied, "setMesh: the original's copy");
    expect(matrix, "getMeshWorldMatrix: the original's matrix");

    // Reading ahead finds its place in the game's lists: the prepare loop's, over several contexts,
    // and the draw loop's, which leaves entries out.
    if (!l.own_speedups) {
    arena_used = 0;
    std::vector<u64> order;
    for (const unsigned c : {0U, 1U, 4U, 63U}) {
        std::vector<u64> list;
        for (unsigned i = 0; i < 40 + c; ++i) list.push_back(make(0x1240)), st(list.back() + 0x1228, make(0x400));
        make_list(list, opt::at.renderer + l.renderer_lists + c * 0x360);
        order.insert(order.end(), list.begin(), list.end());
    }
    opt::MeshWalk w;
    bool followed = !w.follow_prepare(1);
    for (const u64 rm : order) followed = followed && w.follow_prepare(rm) && w.entry(w.i) == rm;
    expect(followed && !w.follow_prepare(1) && w.follow_prepare(order[0]), "the prepare loop's lists are followed");
    const u64 of = opt::at.renderer + l.renderer_lists;
    bool drawn_in_order = true;
    for (int pass = 0; pass < 3; ++pass) {
        for (std::size_t i = 0; i < 40; i += 1U + static_cast<unsigned>(pass) * 5U) drawn_in_order = drawn_in_order && w.follow_draws(of, order[i]) && w.i == i + 1;
        (void)w.follow_draws(of, 1);  // the end of a pass
    }
    expect(drawn_in_order, "the draw loop's list is followed");
    for (const unsigned c : {0U, 1U, 4U, 63U}) for (const u64 v : {0U, 8U, 16U}) st(opt::at.renderer + l.renderer_lists + c * 0x360 + v, u64{0});
    }

    int drawn = 0, wrong = 0;
    for (int i = 0; i < 20000; ++i) {
        arena_used = 0;
        const u64 bone = make(0x268), ctx = make(0x400), place = make(64);
        put_random(place, 16, -1, 1);
        st(ctx + l.ctx_visibility, chance(50) ? 0x2000U : 0x3U);
        std::vector<u64> metas;
        for (int k = pick(0, 4); k > 0; --k) {
            const u64 mm = make(0x140);
            st(mm + 0xC0, pick(0, 5));
            st(mm + 0xC4, pick(0, 4));
            st(mm + 0x108, chance(50) ? 0x2000U : 0x1U);
            for (unsigned lod = 0; lod < 5; ++lod) make_list(chance(50) ? std::vector<u64>{} : std::vector<u64>{make(64)}, mm + 0x48 + 24 * lod);
            metas.push_back(mm);
        }
        make_list(metas, bone + 0x228);
        const float detail = chance(5) ? std::nanf("") : real(0, 1.2F) * (chance(50) ? 1.0F : 100.0F);
        const auto before = save();
        events.clear();
        (void)native(g.find(opt::kHooks[6].name), {bone, ctx, place}, 3, detail);
        const bool drew = !events.empty();
        const auto after = save();
        restore(before);
        const bool draws = opt::bone_draws(bone, ctx, detail);
        drawn += drew ? 1 : 0;
        if (draws != drew || (!draws && save() != after)) ++wrong;
        restore(before);
        if (!same_effect(g.find(opt::kHooks[6].name), {bone, ctx, place}, 0, 3, detail)) ++wrong;
    }
    expect(wrong == 0 && drawn > 1000 && drawn < 19000, "bones: skipped exactly when nothing is drawn (" + std::to_string(wrong) + " wrong, drawn " + std::to_string(drawn) + ")");

    bool shadow = true;
    for (int i = 0; i < 3000; ++i) {
        arena_used = 0;
        const u64 scene = make(0x200), ent = make(0x320), material = make(0x300), texture = make(0x100), ctx = make(0x400), rider = make(0x320);
        st(ent, scene);
        st(ent + 0x2D8, material);
        st(ent + 0x2E0, ctx);
        st(material + 0x238, texture);
        st<std::uint8_t>(texture + 0x60, 1);
        put_random(ent + 0x20, 32, -20, 20);
        st(ent + 0x178, real(0, 3));
        st(ent + 0x180, real(0.1F, 3));
        st<std::uint8_t>(ent + 0xC9, chance(80));
        st(ent + 0x2EC, pick(-1, 2));
        st(scene + 0x90, chance(80) ? rider : 0);  // what the map stand-ins give
        st(rider + 0x108, chance(80) ? make(0x100) : 0);
        const auto before = save();
        // Whatever was on the original's stack: bytes 1-3 of the camera, its last field and the unused
        // fourth components of the light's direction and the position (with its copy at +0xA4).
        const auto run = [&](bool original) {
            restore(before);
            events.clear();
            if (original) (void)native(g.find(opt::kHooks[7].name), {ent});
            else (void)ours(g.find(opt::kHooks[7].name), {ent});
            for (unsigned k = 1; k < 4; ++k) st<std::uint8_t>(ctx + l.ctx_camera + k, 0);
            for (const unsigned k : {0x120U, 0xA4U, 0xF4U, 0x104U}) st(ctx + l.ctx_camera + k, 0);
            return save();
        };
        const auto a = run(true);
        const auto log = events;
        shadow = shadow && a == run(false) && log == events;
    }
    expect(shadow, "renderPreciseShadow: the original's camera, target and draws");
}

// ---- characters

u64 make_mission(int agents) {
    const u64 stride = opt::layout().agent_stride;
    const u64 m = make(0xB000);
    st(m + 8, agents);
    st(m + 0xC, agents);
    const int chunks = (agents + 15) / 16;
    const u64 table = make(static_cast<std::size_t>(chunks) * 8);
    st(m + 0x28, table);
    for (int i = 0; i < chunks; ++i) st(table + 8U * static_cast<unsigned>(i), make(stride * 16));
    for (int i = 0; i < agents; ++i) {
        const u64 a = opt::slot(m, i);
        st(a + 8, chance(90) ? 1 : 0);
        st(a + 0xC, i);
        st(a + 0x28, chance(30) ? 1 : 0);
        st(a + 0x30, chance(80) ? 1 : pick(0, 4));
        st(a + 0x110, chance(40) ? pick(0, agents - 1) : -1);
        st(a + 0x114, chance(60) ? pick(0, agents - 1) : -1);
        st(a + 0x9F8, chance(90) ? pick(0, 7) : -1);
        put_random(a + 0x3C, 3, -60, 60);
        st(a + 0x90C8, pick(0, 6));
        put_random(a + 0x9510, 3, -1, 1);
        const u64 entity = make(0x320);
        put_random(entity + 0x60, 16, -1, 1);
        st(a + 0xAB0, entity);
        if (chance(20)) {
            st<std::uint8_t>(a + 0x170, 1);
            const int n = pick(0, 4);
            const u64 ids = make(32), values = make(32);
            for (unsigned k = 0; k < 4; ++k) st(ids + 4 * k, pick(0, agents - 1)), st(values + 4 * k, pick(-1, 1));
            st(a + 0x178, ids);
            st(a + 0x180, ids + 4U * static_cast<unsigned>(n));
            st(a + 0x190, values);
            st(a + 0x198, values + 4U * static_cast<unsigned>(n));
        }
    }
    for (unsigned k = 0; k < 16 * 16; ++k) st(m + 0x98DC + 4 * k, pick(-1, 1));
    st(opt::at.mission, m);
    return m;
}

void test_characters(const Game& g) {
    bool relation = true, statuses = true, filter = true, best = true;
    int kept = 0, found = 0;
    for (int round = 0; round < 40; ++round) {
        arena_used = 0;
        const int n = pick(2, 50);
        const u64 m = make_mission(n), distance = make(16);
        st(opt::at.timers + 16, round % 5 == 0 ? ~u64{0} - rng() : u64{rng()} * 1000);
        for (int i = 0; i < 40; ++i) {
            const u64 a = static_cast<u64>(pick(0, n - 1)), b = static_cast<u64>(pick(0, n - 1));
            relation = relation && static_cast<std::uint32_t>(native(g.find(opt::kHooks[8].name), {m, a, b})) == static_cast<std::uint32_t>(ours(g.find(opt::kHooks[8].name), {m, a, b}));
        }
        for (int i = 0; i < 3; ++i) {
            if (i == 1) (void)native(g.find(opt::kHooks[9].name), {m});  // then nothing changes
            statuses = statuses && same_effect(g.find(opt::kHooks[9].name), {m}, 0);
        }
        for (int i = 0; i < 24; ++i) {
            const u64 a = opt::slot(m, pick(0, n - 1));
            u64 flags = 0;
            for (const unsigned f : {1U, 2U, 4U, 0x10U, 0x20U, 0x1000U, 0x2000U}) flags |= chance(15) ? f : 0;
            const float reach = chance(30) ? -1.0F : chance(5) ? std::nanf("") : real(0, 120);
            st(distance, 1.5F);
            const auto other = static_cast<u64>(pick(0, n - 1));
            filter = filter && same_effect(g.find(opt::kHooks[10].name), {a, other, flags, 0, distance}, 0xFF, 3, reach);
            kept += (native(g.find(opt::kHooks[10].name), {a, other, flags, 0, distance}, 3, reach) & 0xFF) != 0 ? 1 : 0;
            best = best && same_effect(g.find(opt::kHooks[11].name), {a, flags}, 0xFFFFFFFF, 2, reach);
            found += static_cast<std::int32_t>(native(g.find(opt::kHooks[11].name), {a, flags}, 2, reach)) >= 0 ? 1 : 0;
        }
    }
    expect(relation, "getAgentRelation: the original's answer");
    expect(statuses, "updateAgentStatuses: the original's counts and time");
    expect(filter && kept > 100, "filterOtherAgent: the original's answer and distance (kept " + std::to_string(kept) + ")");
    expect(best && found > 100, "aiFindBestFilteredAgentNo: the original's choice (found " + std::to_string(found) + ")");

    bool walking = true;
    int quiet = 0;
    for (int i = 0; i < 3000; ++i) {
        arena_used = 0;
        const u64 m = make_mission(1), a = opt::slot(m, 0), skeleton = make(0x200), channels = make(0x200);
        st(ld<u64>(a + 0xAB0) + 0x108, skeleton);
        st(skeleton + opt::layout().skel_channels, channels);
        for (const u64 c : {channels, channels + 0x78}) st(c + 0x20, real(0, 1.1F)), st<std::uint8_t>(c + 0x64, chance(50));
        const u64 anims = make(16), actions = make(96 * 3);
        st(a + 0x8B0, anims);
        st(anims, actions);
        for (unsigned k = 0; k < 3; ++k) {
            const u64 variations = make(72 * 2);
            st(actions + 96 * k + 0x48, variations);
            for (unsigned v = 0; v < 2; ++v) {
                st(variations + 72 * v, chance(70) ? 0x300U : 0U);
                put_random(variations + 72 * v + 4, 4, -0.2F, 1);
            }
        }
        for (const unsigned f : {0x840U, 0x878U}) st(a + f, pick(-1, 2)), st(a + f + 8, pick(-1, 1));
        st(a + 0x93F0, chance(30) ? 1 : 0);
        st(a + 0x89C, std::max(0.0F, ld<float>(channels + 0x98) - real(0, 0.2F)));
        st(a + 0x927C, std::max(0.0F, ld<float>(channels + 0x20) - real(0, 0.2F)));
        const auto before = save();
        const bool skipped = opt::walking_between_marks(a);
        restore(before);
        if (!skipped) continue;
        ++quiet;
        walking = walking && same_effect(g.find(opt::kHooks[12].name), {a}, 0);
    }
    expect(walking && quiet > 1000, "updateWalkingEffects: nothing but the four floats between marks (" + std::to_string(quiet) + ")");
}

// ---- scene

struct Task {
    u64 fn, arg;
};
std::vector<Task> tasks;
void add_task_stub(CpuState* s) {
    tasks.push_back({s->gpr[2], s->gpr[8]});
    win64_return(*s, 0);
}
void end_batch_stub(CpuState* s) {  // on four threads, last task first
    std::atomic<std::size_t> left{tasks.size()};
    const auto work = [&left] {
        for (;;) {
            std::size_t i = left.load();
            while (i > 0 && !left.compare_exchange_weak(i, i - 1)) {
            }
            if (i == 0) return;
            (void)ours(tasks[i - 1].fn, {tasks[i - 1].arg});
        }
    };
    std::vector<std::thread> threads;
    if (tasks.size() > 1) for (int i = 0; i < 3; ++i) threads.emplace_back(work);
    work();
    for (std::thread& t : threads) t.join();
    tasks.clear();
    win64_return(*s, 0);
}
void skeleton_stub(CpuState* s) {  // reads what the task was given
    const u64 k = s->gpr[1];
    const auto& l = opt::layout();
    float sum = ld<float>(k + l.skel_dt);
    for (unsigned i = 0; i < 16; ++i) sum = sum * 0.9F + ld<float>(k + l.skel_transform + 4 * i);
    for (unsigned i = 0; i < 4; ++i) sum = sum * 0.9F + ld<float>(k + l.skel_camera + 4 * i);
    st(k + 0x1F0, sum);
    win64_return(*s, 0);
}
void bounds_stub(CpuState* s) {
    st(s->gpr[1] + 0x130, ld<float>(s->gpr[1] + 0x130) * 0.5F + 1.0F);
    win64_return(*s, 0);
}
void parent_stub(CpuState* s) {
    const u64 e = s->gpr[1];
    if (const auto parent = ld<u64>(e + 0xE8); parent != 0) {
        for (unsigned i = 0; i < 16; ++i) st(e + 0x60 + 4 * i, ld<float>(parent + 0x60 + 4 * i) + opt::xmm(*s, 1));
        note("parent", {e});
    }
    win64_return(*s, 0);
}
void position_stub(CpuState* s) {
    note("position", {s->gpr[1], bits(*s, 1)});
    st(s->gpr[1] + 0xA8, ld<float>(s->gpr[1] + 0x60) + opt::xmm(*s, 1));
    win64_return(*s, 0);
}
void grid_remove_stub(CpuState* s) { note("remove", {s->gpr[1], s->gpr[2]}), win64_return(*s, 0); }
void grid_add_stub(CpuState* s) { note("add", {s->gpr[1], s->gpr[2]}), win64_return(*s, 0); }
void body_type(CpuState* s) { win64_return(*s, ld<std::uint32_t>(s->gpr[1] + 0x20)); }
void body_min(CpuState* s) { win64_return(*s, s->gpr[1] + 0x30); }
void body_max(CpuState* s) { win64_return(*s, s->gpr[1] + 0x40); }
void draw_stub(CpuState* s) { note("draw", {s->gpr[1], s->gpr[2]}), win64_return(*s, 0); }
void entity_render_stub(CpuState* s) { note("entity", {s->gpr[1], s->gpr[2], s->gpr[9] & 0xFF}), win64_return(*s, 0); }
void skeleton_render_stub(CpuState* s) { note("skeleton", {s->gpr[1], s->gpr[2], s->gpr[8], bits(*s, 3)}), win64_return(*s, 0); }
void contains_stub(CpuState* s) { win64_return(*s, ld<std::int32_t>(s->gpr[2]) != 1 ? 1 : 0); }
void map_at_stub(CpuState* s) { win64_return(*s, s->gpr[1]); }
void can_see_stub(CpuState* s) { note("see", {s->gpr[1], s->gpr[2] & 0xFFFFFFFF, s->gpr[8]}), win64_return(*s, s->gpr[2] % 3 != 0 ? 1 : 0); }
void sound_stub(CpuState* s) { note("sound", {}), win64_return(*s, 0); }

std::vector<u64> all_systems;
// The fourth components of a transform's axes and of positions and velocities are never used; the
// original copies them from its stack.
void clear_unused(u64 begin, u64 end) {
    for (u64 w = begin + 0xC; w < end; w += 16) st(w, 0);
}
u64 make_system() {
    const u64 ps = make(0x1C0);
    all_systems.push_back(ps);
    put_random(ps + 0x20, 8, 0, 1);
    put_random(ps + 0x40, 31, 0, 1);
    st(ps + 0x28, chance(50) ? 0.5F : 0.0F);
    st(ps + 0x2C, chance(50) ? 0.5F : 0.0F);
    st(ps + 0x84, real(0.5F, 3));
    st(ps + 0xBC, static_cast<std::uint32_t>(pick(0, 7)) | (chance(50) ? 0x10000U : 0U));
    put_random(ps + 0xC4, 32, -2, 2);
    const int most = pick(1, 200);
    st(ps + 0x168, real(0, 400));
    st(ps + 0x16C, chance(80) ? pick(0, most) : 0);
    st(ps + 0x170, most);
    st(ps + 0x174, real(0, 1));
    st(ps + 0x178, 0);
    st(ps + 0x184, real(0, 1));
    st(ps + 0x188, 0);
    st(ps + 0x19C, real(0, 0.03F));
    const int alive = chance(70) ? pick(0, 30) : 0;
    const u64 data = make(static_cast<std::size_t>(alive) * 0x60 + 0x60);
    put_random(data, alive * 24, 0, 1);
    st(ps + 0x10, data);
    st(ps + 0x18, data + 0x60U * static_cast<unsigned>(alive));
    st(ps + 0x20, data + 0x60U * static_cast<unsigned>(alive));
    return ps;
}
std::vector<u64> some_systems(int percent) {
    std::vector<u64> v;
    while (chance(percent) && v.size() < 3) v.push_back(make_system());
    return v;
}
u64 make_mesh(int percent) {
    const u64 mesh = make(0x400);
    put_random(mesh + 0x1B8, 16, -1, 1);
    make_list(some_systems(percent), mesh + 0x178);
    return mesh;
}

void thread_id_stub(CpuState* s) { win64_return(*s, kThreadId); }

u64 g_body_vtable = 0;
void test_scene(const Game& g) {
    const auto& l = opt::layout();
    const u64 particle = g.find("?frameMove@rglParticleSystem@@QEAAXMAEBVrglTransform@@AEBVrglVector4@@@Z"), move = g.find("?frameMove@rglScene@@QEAAXM@Z");
    std::uint8_t particle_bytes[5];
    std::memcpy(particle_bytes, reinterpret_cast<const void*>(particle), 5);
    const u64 particle_hook = const_cast<Game&>(g).island(&opt::particle_move_fn);
    bool same = true;
    std::string where;
    u64 added = 0, handled = 0, owners = 0;
    const int rounds = 60;
    for (int round = 0; round < rounds && same; ++round) {
        arena_used = 0;
        all_systems.clear();
        const int agents = 20;
        const u64 mission = make_mission(agents);
        for (int i = 0; i < agents; ++i) st(opt::slot(mission, i) + 0x95B0, real(0.5F, 1.5F));
        const u64 objects = make(64);
        st(mission + l.mission_objects, objects);
        st(objects, make(0x220 * 16));
        const u64 scene = make(0x500);
        put_random(scene + 0x480, 4, -50, 50);
        std::vector<u64> all, fresh;
        const int n = round == 0 ? 3 : pick(32, 220);
        for (int i = 0; i < n; ++i) {
            const u64 e = make(0x320);
            st(e + 0x10, chance(40) ? 11 : 12);
            st(e + 0xC, chance(80) ? pick(0, 15) : -1);
            put_random(e + 0x20, 32, -50, 50);
            put_random(e + 0x110, 13, -5, 5);
            st(e + 0x140, real(0, 2));
            for (const unsigned f : {0xC8U, 0xCAU, 0xCBU, 0xCCU, 0xCDU, 0x100U, 0x1B0U, 0x1B1U}) st<std::uint8_t>(e + f, chance(40));
            const auto body = [&] {
                const u64 b = make(0x80);
                st(b, g_body_vtable);
                st(b + 0x14, chance(50) ? 0x20000U : 0x100U);
                st(b + 0x20, pick(1, 4));
                put_random(b + 0x30, 8, -5, 5);
                return b;
            };
            if (chance(60)) st(e + 0xA0, body());
            if (chance(60)) st(e + 0xF0, body());
            if (chance(60)) st(e + 0xF8, make(0x100)), st(ld<u64>(e + 0xF8) + 0xF8, pick(1, 6));
            if (chance(50)) st(e + 0x108, make(0x200)), st<std::uint8_t>(ld<u64>(e + 0x108) + l.skel_frozen, chance(20));
            if (chance(30)) st(e + 0x2D8, make(0x100)), st(ld<u64>(e + 0x2D8) + 0x50, 7);
            if (!all.empty() && chance(20)) st(e + 0xE8, all[static_cast<std::size_t>(pick(0, static_cast<int>(all.size()) - 1))]);
            std::vector<u64> meshes, metas;
            while (chance(30)) meshes.push_back(make_mesh(30));
            make_list(meshes, e + 0x160);
            while (chance(50) && metas.size() < 4) {
                const u64 mm = make(0x140);
                const int lods = pick(0, 4);
                st(mm + 0xC0, lods);
                st(mm + 0xC4, lods > 0 ? pick(0, lods - 1) : 0);
                put_random(mm + 0xC8, 16, -1, 1);
                for (unsigned lod = 0; lod < 5; ++lod) {
                    std::vector<u64> v;
                    while (static_cast<int>(lod) < lods && chance(40) && v.size() < 3) v.push_back(make_mesh(30));
                    make_list(v, mm + 0x48 + 24 * lod);
                }
                metas.push_back(mm);
            }
            make_list(metas, e + 0x148);
            make_list(some_systems(20), e + 0x300);
            (chance(90) ? all : fresh).push_back(e);
        }
        make_list(all, scene + 0xD0);
        make_list(fresh, scene + 0xE8);
        std::vector<u64> systems;
        for (int i = round == 0 ? 5 : pick(0, 40); i > 0; --i) systems.push_back(make_system());
        make_list(systems, scene + 0x1A0);
        const auto seed = static_cast<std::uint32_t>(rng());
        st(l.physics_world, chance(80) ? scene : 0);
        st<std::uint8_t>(opt::at.cfg_particles, chance(90));
        st<std::uint8_t>(opt::at.cfg_forced_particles, 0);
        st<std::uint8_t>(opt::at.cfg_moveable, chance(20));
        st<std::uint8_t>(opt::at.cfg_edit, 0);
        st<std::uint8_t>(opt::at.cfg_threaded, 1);
        st(opt::at.cfg_particle_interval, 0.02F);
        st(opt::at.cfg_particle_degrade, 30.0F);
        st(opt::at.timers, u64{rng()});
        make_list({1, 2, 3}, opt::at.task_pool);
        // 1.1.5.9: in some rounds another thread has a batch open, and keeps it.
        const auto& build = game_build::current();
        const bool foreign = build.pool_owner && round % 4 == 3;
        if (build.pool_owner) st(opt::at.task_pool + build.pool_in_batch_off, foreign ? kOtherThread : 0U);
        const float dt = real(0.005F, 0.05F);
        const auto before = save();
        const auto run = [&](bool original) {
            restore(before);
            events.clear();
            st(l.rand_seed, seed);
            if (original) {
                (void)native(move, {scene}, 1, dt);
            } else {
                Game::jump(particle, particle_hook);
                for (opt::Chunk& c : opt::chunks) c.scene = 0;
                (void)ours(move, {scene}, 1, dt);
                std::memcpy(reinterpret_cast<void*>(particle), particle_bytes, 5);
                handled += opt::chunks[0].scene == scene ? 1 : 0;
                for (const opt::Chunk& c : opt::chunks) if (c.scene == scene) added += c.emissions.size();
            }
            for (const u64 ps : all_systems) {
                clear_unused(ps + 0xC4, ps + 0x104);
                for (u64 p = ld<u64>(ps + 0x10); p + 0x60 <= ld<u64>(ps + 0x20); p += 0x60) clear_unused(p, p + 0x50);
            }
            for (const std::vector<u64>* v : {&all, &fresh}) {
                for (const u64 e : *v) st(e + 0x11C, 0), st(e + 0x12C, 0);  // the original leaves its stack there
            }
            return save();
        };
        const auto a = run(true);
        const auto log = events;
        const auto seed_after = ld<std::uint32_t>(l.rand_seed);
        const auto b = run(false);
        if (build.pool_owner) owners += ld<std::uint32_t>(opt::at.task_pool + build.pool_in_batch_off) == (foreign ? kOtherThread : kThreadId) ? 1 : 0;
        same = log == events && seed_after == ld<std::uint32_t>(l.rand_seed) && a == b;
        if (!same) {
            std::size_t at = 0;
            while (at < std::min(a.size(), b.size()) && a[at] == b[at]) ++at;
            where = " (round " + std::to_string(round) + ", sizes " + std::to_string(a.size()) + " " + std::to_string(b.size()) + ", first difference " + std::to_string(at) +
                    ", events " + (log == events ? "same" : "differ") + ", seed " + (seed_after == ld<std::uint32_t>(l.rand_seed) ? "same" : "differs") + ")";
        }
    }
    expect(same, "scene: the original's memory, order of physics and grid calls, and random sequence" + where);
    expect(!same || !game_build::current().pool_owner || owners == static_cast<u64>(rounds), "scene: our thread's batch, or the other thread's left alone (" + std::to_string(owners) + ")");
    expect(!same || (handled == static_cast<u64>(rounds) - 1 && added > 500), "scene: in batches unless it is small (" + std::to_string(handled) + ", " + std::to_string(added) + " emissions)");
}

// ---- triggers

// 1.1.5.9 remembers the special triggers itself: the same answer and the same bits in the manager.
void test_own_bits(const Game& g) {
    if (!opt::layout().own_speedups) return;
    const u64 has = g.find("?hasTrigger@mbTriggerManager@@QEAA_NH@Z");
    int wrong = 0, yes = 0;
    for (int round = 0; round < 3000; ++round) {
        arena_used = 0;
        const int n = pick(0, 40);
        const u64 manager = make(0x40), list = make(0x100U * 40U);
        st(manager, n);
        st(manager + 8, list);
        put_random(manager + 0x18, 8, 0, 1);  // left from an earlier list
        for (int i = 0; i < n; ++i) {
            const u64 at = list + 0x100U * static_cast<unsigned>(i);
            st(at, chance(70) ? static_cast<float>(-pick(0, 520)) * 0.5F : real(-300.0F, 5.0F));
            if (chance(2)) st(at, 0x7FC00000U);
        }
        for (int k = 0; k < 40; ++k) {
            const int want = k == 0 ? -256 : k == 1 ? -1 : pick(-262, 6);
            if (chance(10)) st<std::uint8_t>(manager + 0x14, 0);
            const auto before = save();
            const bool a = (native(has, {manager, static_cast<std::uint32_t>(want)}) & 0xFF) != 0;
            const auto after = save();
            restore(before);
            bool b = false;
            with_state([&](CpuState& s) {
                s.gpr[1] = manager;
                s.gpr[2] = static_cast<std::uint32_t>(want);
                opt::has_trigger_fn_cached(&s);
                b = (s.gpr[0] & 0xFF) != 0;
            });
            wrong += a != b || after != save() ? 1 : 0;
            yes += a ? 1 : 0;
        }
    }
    expect(wrong == 0 && yes > 5000, "triggers: the game's own bits, " + std::to_string(wrong) + " wrong, " + std::to_string(yes) + " found");
}

// ---- start-up

void text_stub(CpuState* s) { win64_return(*s, s->gpr[2]); }
void nothing_stub(CpuState* s) { win64_return(*s, 0); }
void texture_stub(CpuState* s) {
    note("texture", {s->gpr[2] & 0xFFFFFFFF});
    win64_return(*s, 0);
}

void test_start_step(const Game& g) {
    const u64 step = g.find("?doStep@mbStartingWindow@@QEAA_NXZ");
    for (const int count : {-1, 1, 2, 3, 8, 9, 10, 17, 100}) {
        std::vector<std::string> log[2];
        int frames[2] = {0, 0};
        std::size_t in_last = 0;
        bool same = true;
        std::vector<std::uint8_t> end[2];
        for (const int k : {0, 1}) {
            arena_used = 0;
            const u64 window = make(0x100);
            st(window + 0x88, 4);
            st(window + 0x8C, count < 0 ? -1 : 0);  // -1: the step's first call counts the textures, none here
            st(window + 0x90, std::max(count, 0));
            events.clear();
            while (ld<std::int32_t>(window + 0x88) == 4 && frames[k] < 200) {
                const std::size_t had = events.size();
                same = same && ((k == 0 ? native(step, {window}) : ours(step, {window})) & 0xFF) == 0;
                in_last = events.size() - had;
                ++frames[k];
            }
            log[k] = events;
            end[k] = save();
        }
        const int want = count < 2 ? 1 : (count - 1 + 7) / 8 + 1;
        expect(same && log[0] == log[1] && end[0] == end[1] && frames[0] == std::max(count, 1) && frames[1] == want && in_last == 1,
               "start-up: " + std::to_string(count) + " textures in order, the last alone, in " + std::to_string(frames[1]) + " frames");
    }
}

// ---- saving

// The C runtime below fread and fwrite: the file is bytes from `rng`, a disk that logs.
int file_locks = 0;
void lock_stub(CpuState* s) { ++file_locks, win64_return(*s, 0); }
void errno_stub(CpuState* s) {
    static std::int32_t value;
    win64_return(*s, host(&value));
}
void refill(u64 file, bool reading) {
    const auto size = ld<std::int32_t>(file + 0x24);
    const u64 base = ld<u64>(file + 0x10);
    for (int i = 0; reading && i < size; ++i) st<std::uint8_t>(base + static_cast<unsigned>(i), static_cast<std::uint8_t>(i * 7 + static_cast<int>(events.size())));
    st(file, base);
    st(file + 8, size);
}
void filbuf_stub(CpuState* s) {
    const u64 file = s->gpr[1];
    note("fill", {});
    if (events.size() % 9 == 0) {  // the end of the file
        st(file + 0x18, ld<std::uint32_t>(file + 0x18) | 0x10U);
        st(file + 8, 0);
        return win64_return(*s, 0xFFFFFFFFULL);
    }
    refill(file, true);
    const u64 at = ld<u64>(file);
    st(file, at + 1);
    st(file + 8, ld<std::int32_t>(file + 8) - 1);
    win64_return(*s, ld<std::uint8_t>(at));
}
void flush_stub(CpuState* s) {
    note("flush", {ld<u64>(s->gpr[1]) - ld<u64>(s->gpr[1] + 0x10)});
    st(s->gpr[1], ld<u64>(s->gpr[1] + 0x10));
    st(s->gpr[1] + 8, 0);
    win64_return(*s, 0);
}
void flsbuf_stub(CpuState* s) {
    const u64 file = s->gpr[2], c = s->gpr[1] & 0xFF;
    note("empty", {ld<u64>(file) - ld<u64>(file + 0x10), c});
    refill(file, false);
    st(ld<u64>(file), static_cast<std::uint8_t>(c));
    st(file, ld<u64>(file) + 1);
    st(file + 8, ld<std::int32_t>(file + 8) - 1);
    win64_return(*s, c);
}
void read_stub(CpuState* s) {
    note("read", {s->gpr[8] & 0xFFFFFFFF});
    std::memset(reinterpret_cast<void*>(s->gpr[2]), static_cast<int>(events.size()), s->gpr[8] & 0xFFFFFFFF);
    win64_return(*s, s->gpr[8] & 0xFFFFFFFF);
}
void write_stub(CpuState* s) {
    note("write", {s->gpr[8] & 0xFFFFFFFF, ld<std::uint8_t>(s->gpr[2])});
    win64_return(*s, s->gpr[8] & 0xFFFFFFFF);
}

void test_files(const Game& g) {
    static kernel::HostCs cs;
    for (const bool writing : {false, true}) {
        const u64 fn = g.find(writing ? "fwrite" : "fread");
        bool same = true, right = true, free = true;
        int quick = 0;
        for (int round = 0; round < 4000; ++round) {
            arena_used = 0;
            const u64 file = make(0x60), data = make(256);
            const int size = 1 << pick(3, 7);
            const u64 base = make(static_cast<std::size_t>(size));
            for (unsigned i = 0; i < 256; ++i) st(data + i, static_cast<std::uint8_t>(rng()));
            for (int i = 0; i < size; ++i) st(base + static_cast<unsigned>(i), static_cast<std::uint8_t>(rng()));
            const int left = chance(10) ? pick(-1, 0) : pick(0, size);
            st(file, base + static_cast<unsigned>(size - std::max(left, 0)));
            st(file + 8, left);
            st(file + 0x10, base);
            const std::uint32_t kinds[] = {0U, 0x4U, 0x8U, 0x100U};
            st(file + 0x18, kinds[chance(10) ? 0 : pick(1, 3)] | (writing ? 0x2U : 0x1U) | (chance(5) ? 0x30U : 0U));
            st(file + 0x1C, 5);
            st(file + 0x24, size);
            // The lock: free, another thread's, held under an owner, or not a critical section.
            const int state = chance(80) ? 0 : pick(1, 3);
            st(file + 0x30, state == 3 ? u64{0} : ~u64{0});
            st(file + 0x48, host(&cs));
            struct Request {
                u64 data, size, count, file;
            };
            std::vector<Request> requests;
            for (int i = 0; i < 12; ++i) {
                const u64 at = data + static_cast<unsigned>(pick(0, 15)), of = chance(4) ? 0U : 1ULL << pick(0, 3), n = chance(4) ? 0U : static_cast<unsigned>(chance(80) ? 1 : pick(1, 30));
                requests.push_back({chance(2) ? 0 : at, of, n, chance(2) ? 0 : file});
            }
            if (chance(10)) requests.push_back({data, 1ULL << 63, 2, file});  // more than there is
            const auto before = save();
            std::vector<u64> results[2];
            std::vector<std::string> log[2];
            std::vector<std::uint8_t> end[2];
            for (const int k : {0, 1}) {
                restore(before);
                events.clear();
                std::thread other;
                std::atomic<int> step{0};
                if (k == 1 && state == 1) {
                    other = std::thread([&] {
                        cs.m.lock();
                        step = 1;
                        while (step != 2) std::this_thread::yield();
                        cs.m.unlock();
                    });
                    while (step != 1) std::this_thread::yield();
                }
                cs.owner = state == 2 ? 7U : 0U;
                for (const Request& r : requests) {
                    const auto bytes = r.size * r.count;
                    const bool covered = r.data != 0 && r.file != 0 && bytes != 0 && r.count < 1000 && (ld<std::uint32_t>(file + 0x18) & (writing ? 0x108U : 0x10CU)) != 0 &&
                                         static_cast<std::int64_t>(bytes) <= ld<std::int32_t>(file + 8);
                    file_locks = 0;
                    results[k].push_back(k == 0 ? native(fn, {r.data, r.size, r.count, r.file}) : ours(fn, {r.data, r.size, r.count, r.file}));
                    if (k == 1 && covered && state == 0) ++quick, right = right && file_locks == 0;
                    if (k == 1 && covered && state != 0) right = right && file_locks == 2;
                }
                cs.owner = 0;
                if (other.joinable()) step = 2, other.join();
                log[k] = events;
                end[k] = save();
            }
            same = same && results[0] == results[1] && log[0] == log[1] && end[0] == end[1];
            if (cs.m.try_lock()) cs.m.unlock();
            else free = false;
        }
        const std::string what = writing ? "fwrite" : "fread";
        expect(same, what + ": the original's data, buffer and result");
        expect(right && quick > 10000, what + ": quick exactly when the buffer covers it and the lock is free (" + std::to_string(quick) + " times)");
        expect(free, what + ": gives the lock back");
    }
}

void test_build(const std::string& exe) {
    Game g;
    if (!load(g, exe)) {
        std::printf("SKIP  game_native_opt: no exe with its PDB at %s\n", exe.c_str());
        return;
    }
    std::printf("      game_native_opt against %s\n", g.build->name);
    game_build::set_current(g.build);
    g.rt = std::make_unique<Runtime>();
    g_rt = g.rt.get();
    const auto find = [&g](std::string_view n) { return g.find(n); };
    row_va.clear();
    const bool own = opt::layout().own_speedups;
    for (const opt::Symbol& s : opt::kSymbols) {
        const std::string_view name = own && s.to == &opt::Addr::entity_render ? opt::kEntityRender1159 : s.name;
        expect(find(name) != 0, "in the PDB: " + std::string(name));
        row_va.push_back(find(name));
    }
    for (const opt::Hook& h : opt::kHooks) {
        if (own && h.original == &opt::Originals::sort) continue;  // built into its callers
        expect(find(h.name) != 0, "in the PDB: " + std::string(h.name));
        row_va.push_back(find(h.name));
    }
    for (const opt::Hook& h : opt::kVirtualHooks) {
        expect(find(h.name) != 0, "in the PDB: " + std::string(h.name));
        row_va.push_back(find(h.name));
    }
    for (const char* n : {"?cleanOverlappingPair@btHashedOverlappingPairCache@@UEAAXAEAUbtBroadphasePair@@PEAVbtDispatcher@@@Z",
                          "?removeOverlappingPair@btHashedOverlappingPairCache@@UEAAPEAXPEAUbtBroadphaseProxy@@0PEAVbtDispatcher@@@Z"}) {
        expect(find(n) != 0, "in the PDB: " + std::string(n));
        row_va.push_back(find(n));
    }
    const u64 particle = find("?frameMove@rglParticleSystem@@QEAAXMAEBVrglTransform@@AEBVrglVector4@@@Z");
    const u64 particle_original = g.without_patch(particle, 11);
    const u64 vtable[] = {g.island(&body_type), g.island(&body_min), g.island(&body_max)};
    row_va.insert(row_va.end(), {vtable[0], vtable[1], vtable[2]});
    const u64 has = find("?hasTrigger@mbTriggerManager@@QEAA_NH@Z");
    row_va.push_back(has);
    static const std::vector<GuestFn> fns = all_rows(std::make_integer_sequence<int, 80>{});
    std::vector<FnRow> table;
    for (std::size_t i = 0; i < row_va.size(); ++i) table.push_back({row_va[i], fns[i]});
    g.rt->add_table(table.data(), table.size());
    game_build::own_has_trigger = &thread_id_stub;  // stands for the game's own
    (void)g.rt->override_function(has, &opt::has_trigger_fn_cached);
    expect(opt::install(*g.rt, find) == std::size(opt::kHooks) - (own ? 5U : 0U), "install: every function but those the game has a faster one for");
    expect(has != 0 && g.rt->find(has) != nullptr && (g.rt->find(has) == &thread_id_stub) == own, "install: the game's own hasTrigger only where it is fast by itself");
    game_build::own_has_trigger = nullptr;
    expect((g.rt->find(find(opt::kHooks[4].name)) == &opt::set_mesh_fn) == !own, "install: the game's own mesh copy stays where it is the faster one");
    // The particle function is patched while ours runs: its original starts elsewhere.
    row_va.push_back(particle_original);
    opt::orig.particle_move = fns[row_va.size() - 1];

    g_body_vtable = host(g.image + g.size + 0xF000);
    for (unsigned i = 0; i < 12; ++i) st(g_body_vtable + 8 * i, vtable[0]);
    st(g_body_vtable + 0x48, vtable[1]);
    st(g_body_vtable + 0x50, vtable[2]);

    const std::pair<const char*, GuestFn> stubs[] = {
        {"malloc", &malloc_stub},
        {"free", &free_stub},
        {"??2@YAPEAX_K@Z", &malloc_stub},
        {"??3@YAXPEAX@Z", &free_stub},
        {"?btAlignedAllocInternal@@YAPEAX_KH@Z", &malloc_stub},
        {"?btAlignedFreeInternal@@YAXPEAX@Z", &free_stub},
        {"?render@rglMesh@@QEAAXPEAVrglRenderContext@@AEBVrglTransform@@@Z", &draw_stub},
        {"?render@rglEntity@@QEAAXPEAVrglRenderContext@@AEAVrglSceneReflectionsData@@_N@Z", &entity_render_stub},
        {opt::kEntityRender1159.data(), &entity_render_stub},
        {"?render@rglSkeleton@@QEAAXPEAVrglRenderContext@@AEBVrglTransform@@M@Z", &skeleton_render_stub},
        {"?contains@?$rglMap@HPEAVrglEntity@@@@QEBA_NAEBH@Z", &contains_stub},
        {"??A?$unordered_map@HPEAVrglEntity@@U?$hash@H@std@@U?$equal_to@H@3@V?$allocator@U?$pair@$$CBHPEAVrglEntity@@@std@@@3@@std@@QEAAAEAPEAVrglEntity@@AEBH@Z", &map_at_stub},
        {"?canSeeAgent@mbAgent@@QEAA_NHPEAVrglBodyPart@@@Z", &can_see_stub},
        {"?playSoundAtPosition@mbSoundManager@@QEAAXHAEAVmbSoundChannel@@H@Z", &sound_stub},
        {"?makeSound@mbAgent@@QEAAXHIAEBVrglVector4@@M@Z", &sound_stub},
        {"?playActionSound@mbAgent@@QEAAX_NH@Z", &sound_stub},
        {"?playWaterFootstepSound@mbAgent@@QEAAXM@Z", &sound_stub},
        {"?computeBodyBounds@rglEntity@@QEAAXXZ", &bounds_stub},
        {"?updateCollisionBodyBounds@rglEntity@@QEAAXXZ", &bounds_stub},
        {"?moveWithParent@rglEntity@@QEAAXM@Z", &parent_stub},
        {"?updatePosition@rglEntity@@QEAAXM@Z", &position_stub},
        {"?removeEntity@rglSceneGrid@@QEAAXPEAVrglEntity@@@Z", &grid_remove_stub},
        {"?addEntity@rglSceneGrid@@QEAAXPEAVrglEntity@@@Z", &grid_add_stub},
        {"?addTask@rglAsyncTaskPool@@QEAAXP6AXPEAX@Z0@Z", &add_task_stub},
        {"?endBatch@rglAsyncTaskPool@@QEAAXXZ", &end_batch_stub},
        {"?FrameMoveSkeletonAsync@@YAXPEAVrglSkeleton@@@Z", &skeleton_stub},
        {"?initDeviceObjects@rglResourceManager@@QEAAXH@Z", &texture_stub},
        {"?rglInfo@@YAXPEBDZZ", &nothing_stub},
        {"?getText@mbLanguageManager@@QEAAAEBVrglString@@AEBV2@@Z", &text_stub},
        {"??4rglString@@QEAAAEAV0@AEBV0@@Z", &nothing_stub},
        {"_lock_file", &lock_stub},
        {"_unlock_file", &lock_stub},
        {"_errno", &errno_stub},
        {"_invalid_parameter_noinfo", &nothing_stub},
        {"_fileno", &nothing_stub},
        {"_filbuf", &filbuf_stub},
        {"_flsbuf", &flsbuf_stub},
        {"_flush", &flush_stub},
        {"_read_nolock", &read_stub},
        {"_write", &write_stub}};
    for (const auto& [name, fn] : stubs) {
        if (fn == &entity_render_stub && find(name) == 0) continue;  // the other build's
        g.replace(name, fn);
    }
    // Who owns a batch (1.1.5.9).
    if (const u64 slot = find("__imp_GetCurrentThreadId"); slot != 0) st(slot, g.island(&thread_id_stub));
    const std::pair<const char*, std::function<void()>> parts[] = {
        {"capsules", [&] { test_capsules(g); }}, {"broadphase", [&] { test_broadphase(g); }}, {"pairs", [&] { test_pairs(g); }}, {"limit", [&] { test_frame_limit(g); }}, {"drawing", [&] { test_drawing(g); }},
        {"characters", [&] { test_characters(g); }}, {"scene", [&] { test_scene(g); }},
        {"triggers", [&] { test_own_bits(g); }}, {"start", [&] { test_start_step(g); }}, {"files", [&] { test_files(g); }}};
    const char* only = std::getenv("WSE_OPT_ONLY");
    for (const auto& [name, run] : parts) {
        if (only != nullptr && std::strcmp(only, name) != 0) continue;
        std::printf("      %s\n", name);
        std::fflush(stdout);
        run();
    }
    g_rt = nullptr;
    unload(g);
}
#endif

}  // namespace

#ifdef WSE_OPT_NATIVE
extern "C" __attribute__((ms_abi)) void wse_opt_enter_guest(void* regs, std::uint64_t fn, const std::uint64_t* stack) {
    Regs& r = *static_cast<Regs*>(regs);
    with_state([&](CpuState& s) {
        s.gpr[1] = r.rcx, s.gpr[2] = r.rdx, s.gpr[8] = r.r8, s.gpr[9] = r.r9;
        std::memcpy(s.xmm, r.xmm, sizeof r.xmm);
        std::memcpy(reinterpret_cast<void*>(s.gpr[4] + 0x28), stack, 64);
        reinterpret_cast<GuestFn>(static_cast<std::uintptr_t>(fn))(&s);
        r.rcx = s.gpr[0];
        std::memcpy(r.xmm[0], s.xmm[0], 16);
    });
}
#endif

// Called by recomp_test.cpp's suite; returns the failures.
int wse_run_game_native_opt_tests() {
    const game_build::Build* const was = &game_build::current();
    for (const game_build::Build* b : game_build::kBuilds) {
        game_build::set_current(b);
        trigger_cache();
    }
#ifdef WSE_OPT_NATIVE
    const char* root = std::getenv("WSE_WARBAND_ROOT");
    test_build(std::string(root != nullptr ? root : "/mnt/c/GOG Games/Mount and Blade - Warband") + "/mb_warband_wse2_x64.exe");
    if (const char* p = std::getenv("WSE_WARBAND_EXE_1158"); p != nullptr) {
        test_build(p);
    } else {
        std::printf("SKIP  game_native_opt: 1.1.5.8 (WSE_WARBAND_EXE_1158 is not set)\n");
    }
    if (const char* p = std::getenv("WSE_WARBAND_EXE_1159"); p != nullptr) {
        test_build(p);
    } else {
        std::printf("SKIP  game_native_opt: 1.1.5.9 (WSE_WARBAND_EXE_1159 is not set)\n");
    }
#else
    std::printf("SKIP  game_native_opt: the exe comparison runs on x86-64 only\n");
#endif
    game_build::set_current(was);
    return g_failures;
}
