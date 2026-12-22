    // game_native collide: rglCheckQuadCapsuleIntersection and rglGetShortestSegmentBetweenLines
    // (game_native_collide.h). Each case lives in one arena (a stack of random bytes, the quad, the
    // capsule, the contact records and count, the segment ends and outputs). CI: digests of the
    // arena's data part after the native code on fixed cases (the exe run checks the x86 code gives
    // them too). Local (x86-64 Linux with the exe): the ORIGINAL bytes, mapped at the image base and
    // run on the CPU, then the native code on the same arena: every byte must match (frames,
    // register saves and the stack floats the x86 code reads without writing included).
    {
        namespace gc = wse::recomp::game_native;
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        constexpr std::size_t kArena = 0x1800;
        constexpr std::size_t kEntry = 0x1008;  // rsp at entry (8 mod 16, as after a call)
        constexpr std::size_t kQ = 0x1100;
        constexpr std::size_t kK = 0x1300;
        constexpr std::size_t kP = 0x1500;
        constexpr std::size_t kCnt = 0x1600;
        constexpr std::size_t kIn = 0x1700;   // a, b, c, d (16 bytes each)
        constexpr std::size_t kOut = 0x1780;  // out1, out2
        constexpr std::size_t kData = 0x10C0; // the data part (no stack) starts here
        struct alignas(16) Arena {
            std::uint8_t m[kArena];
        };
        struct Regs {
            bool quad = false;
            std::uint64_t rcx = 0, rdx = 0, r8 = 0, r9 = 0, rbp = 0, rsi = 0, rdi = 0, r13 = 0, r14 = 0, r15 = 0;
            std::uint8_t xmm[10][16] = {};
        };
        std::uint64_t rng = 0;
        auto next = [&]() {
            rng += 0x9E3779B97F4A7C15ULL;
            std::uint64_t z = rng;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31);
        };
        auto uni = [&](float lo, float hi) {
            return lo + (hi - lo) * static_cast<float>(static_cast<double>(next() >> 11) * 0x1.0p-53);
        };
        auto putf = [](std::uint8_t* p, float f) { std::memcpy(p, &f, 4); };
        auto put3 = [&](std::uint8_t* p, const float* v) {
            putf(p, v[0]);
            putf(p + 4, v[1]);
            putf(p + 8, v[2]);
        };
        auto norm = [](float* v) {
            const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (l > 1e-6F) {
                v[0] /= l;
                v[1] /= l;
                v[2] /= l;
            }
        };
        auto cross = [](const float* a, const float* b, float* r) {
            r[0] = a[1] * b[2] - a[2] * b[1];
            r[1] = a[2] * b[0] - a[0] * b[2];
            r[2] = a[0] * b[1] - a[1] * b[0];
        };
        static constexpr std::uint32_t kOdd[] = {0x7FC00000U, 0xFFC00000U, 0x7F800001U, 0x7F800000U, 0xFF800000U,
                                                 0x00000000U, 0x80000000U, 0x00000001U, 0x7F7FFFFFU, 0x3F800000U};
        // A random case into `a`: random bytes everywhere, then the inputs.
        auto make = [&](Arena& a, bool quad) {
            for (std::size_t i = 0; i < kArena; i += 8) {
                const std::uint64_t r = next();
                std::memcpy(a.m + i, &r, 8);
            }
            Regs g;
            g.quad = quad;
            g.rbp = next();
            g.rsi = next();
            g.rdi = next();
            g.r13 = next();
            g.r14 = next();
            g.r15 = next();
            for (auto& x : g.xmm) {
                for (int k = 0; k < 16; k += 8) {
                    const std::uint64_t r = next();
                    std::memcpy(x + k, &r, 8);
                }
            }
            std::uint8_t* const e = a.m + kEntry;
            if (quad) {
                std::uint8_t* const q = a.m + kQ;
                std::uint8_t* const k = a.m + kK;
                float n[3] = {uni(-1, 1), uni(-1, 1), uni(-1, 1)};
                if (next() % 3 == 0) {
                    n[0] = 0;
                    n[1] = 0;
                    n[2] = 1;
                }
                norm(n);
                float rr[3] = {uni(-1, 1), uni(-1, 1), uni(-1, 1)};
                float u[3];
                float v[3];
                cross(n, rr, u);
                norm(u);
                cross(n, u, v);
                const float c[3] = {uni(-50, 50), uni(-50, 50), uni(-50, 50)};
                const float hx = uni(0.5F, 5), hy = uni(0.5F, 5);
                const float sx[4] = {-1, 1, 1, -1};
                const float sy[4] = {-1, -1, 1, 1};
                float vert[4][3];
                for (int i = 0; i < 4; ++i) {
                    for (int d = 0; d < 3; ++d) vert[i][d] = c[d] + sx[i] * hx * u[d] + sy[i] * hy * v[d];
                    put3(q + 0x58 + 16 * i, vert[i]);
                    if (next() % 2 == 0) putf(q + 0x64 + 16 * i, uni(-2, 2));
                }
                std::int32_t cnt = next() % 4 == 0 ? 3 : 4;
                if (next() % 25 == 0) {
                    const std::int32_t odd[6] = {-2, -1, 1, 2, 5, 6};
                    cnt = odd[next() % 6];
                }
                const std::int32_t m = cnt == 3 ? 3 : 4;
                for (int i = 0; i < 4; ++i) {
                    const float* p0 = vert[i];
                    const float* p1 = vert[(i + 1) % m];
                    const float ed[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
                    float in[3];
                    cross(n, ed, in);
                    norm(in);
                    put3(q + 0xE8 + 16 * i, in);
                    putf(q + 0xF4 + 16 * i, next() % 20 == 0 ? 0.0F : 1.0F);
                }
                put3(q + 0xD8, n);
                std::memcpy(q + 0x128, &cnt, 4);
                float p0[3];
                float p1[3];
                const float pa = uni(-1.6F, 1.6F) * hx, pb = uni(-1.6F, 1.6F) * hy, ph = uni(-3, 3);
                for (int d = 0; d < 3; ++d) p0[d] = c[d] + pa * u[d] + pb * v[d] + ph * n[d];
                float dir[3] = {uni(-1, 1), uni(-1, 1), uni(-1, 1)};
                switch (next() % 8) {
                    case 0: dir[0] = dir[1] = dir[2] = 0; break;                              // a sphere
                    case 1: for (int d = 0; d < 3; ++d) dir[d] = u[d] * uni(-1, 1) + v[d] * uni(-1, 1); break;  // parallel to the plane
                    case 2: for (int d = 0; d < 3; ++d) dir[d] = u[d]; break;                 // parallel to two edges
                    case 3: for (int d = 0; d < 3; ++d) dir[d] = n[d]; break;                 // along the normal
                    default: break;
                }
                const float len = uni(0, 4);
                for (int d = 0; d < 3; ++d) p1[d] = p0[d] + dir[d] * len;
                put3(k + 0x58, p0);
                put3(k + 0x68, p1);
                putf(k + 0x98, next() % 10 == 0 ? 0.0F : uni(0, 2));
                if (next() % 20 == 0) {  // an odd value somewhere in what the x86 code reads
                    const std::size_t at[] = {kQ + 0x58, kQ + 0x5C, kQ + 0x64, kQ + 0x6C, kQ + 0xD8, kQ + 0xDC, kQ + 0xE0, kQ + 0xE8,
                                              kQ + 0xF8, kQ + 0xF4, kK + 0x58, kK + 0x60, kK + 0x6C, kK + 0x70, kK + 0x98};
                    const std::size_t where = at[next() % 15];  // one next() per statement: a fixed order
                    std::memcpy(a.m + where, &kOdd[next() % 10], 4);
                }
                const std::int32_t count0 = static_cast<std::int32_t>(next() % 7) - 2;
                std::memcpy(a.m + kCnt, &count0, 4);
                const std::uint64_t cnt_ptr = va(a.m + kCnt);
                std::memcpy(e + 0x28, &cnt_ptr, 8);
                g.rcx = va(q);
                g.rdx = va(k);
                g.r8 = next() & 0xFFFFFFFF00000000ULL;
                g.r8 |= static_cast<std::uint32_t>(static_cast<std::int32_t>(next() % 7) - 1);
                g.r9 = va(a.m + kP);
            } else {
                float p[4][3];
                for (auto& x : p) {
                    for (float& f : x) f = uni(-20, 20);
                }
                switch (next() % 8) {
                    case 0:
                    case 1: {  // parallel (or anti-parallel) segments
                        const float s = uni(-2, 2);
                        for (int d = 0; d < 3; ++d) p[3][d] = p[2][d] + s * (p[1][d] - p[0][d]);
                        if (next() % 3 == 0) {  // on the same line
                            const float t = uni(-1.5F, 1.5F);
                            for (int d = 0; d < 3; ++d) {
                                p[2][d] = p[0][d] + t * (p[1][d] - p[0][d]);
                                p[3][d] = p[2][d] + s * (p[1][d] - p[0][d]);
                            }
                        }
                        break;
                    }
                    case 2: for (int d = 0; d < 3; ++d) p[1][d] = p[0][d]; break;  // a point
                    case 3: for (int d = 0; d < 3; ++d) p[3][d] = p[2][d]; break;
                    case 4:
                        for (auto& x : p) {
                            for (float& f : x) f = static_cast<float>(static_cast<int>(uni(-4, 4)));  // integer lattice
                        }
                        break;
                    default: break;
                }
                for (int i = 0; i < 4; ++i) put3(a.m + kIn + 16 * i, p[i]);
                if (next() % 15 == 0) {
                    const std::size_t where = kIn + 4 * (next() % 15);
                    std::memcpy(a.m + where, &kOdd[next() % 10], 4);
                }
                std::uint64_t o1 = va(a.m + kOut);
                std::uint64_t o2 = va(a.m + kOut + 16);
                switch (next() % 16) {  // outputs over inputs or each other
                    case 0: o1 = va(a.m + kIn + 32); break;
                    case 1: o2 = va(a.m + kIn); break;
                    case 2: o1 = va(a.m + kIn + 16); break;
                    case 3: o2 = o1; break;
                    case 4: o2 = va(a.m + kIn + 48); break;
                    default: break;
                }
                std::memcpy(e + 0x28, &o1, 8);
                std::memcpy(e + 0x30, &o2, 8);
                g.rcx = va(a.m + kIn);
                g.rdx = va(a.m + kIn + 16);
                g.r8 = va(a.m + kIn + 32);
                g.r9 = va(a.m + kIn + 48);
            }
            return g;
        };
        // The native function on `a`; rbx and r12 as the x86 run had them. False when it did not
        // return to [rsp] with rsp + 8.
        auto native = [&](Arena& a, const Regs& g, std::uint64_t rbx, std::uint64_t r12) {
            CpuState st{};
            st.gpr[1] = g.rcx;
            st.gpr[2] = g.rdx;
            st.gpr[8] = g.r8;
            st.gpr[9] = g.r9;
            st.gpr[3] = rbx;
            st.gpr[5] = g.rbp;
            st.gpr[6] = g.rsi;
            st.gpr[7] = g.rdi;
            st.gpr[12] = r12;
            st.gpr[13] = g.r13;
            st.gpr[14] = g.r14;
            st.gpr[15] = g.r15;
            std::memcpy(st.xmm[6], g.xmm, sizeof g.xmm);
            const std::uint64_t e = va(a.m + kEntry);
            st.gpr[4] = e;
            std::uint64_t ret = 0;
            std::memcpy(&ret, a.m + kEntry, 8);
            if (g.quad) {
                gc::quad_capsule_fn(&st);
            } else {
                gc::shortest_segment_fn(&st);
            }
            return st.rip == ret && st.gpr[4] == e + 8;
        };
        auto digest = [&](const Arena& a) {
            std::uint64_t h = 0xCBF29CE484222325ULL;
            for (std::size_t i = kData; i < kArena; ++i) h = (h ^ a.m[i]) * 0x100000001B3ULL;
            return h;
        };
        // Fixed cases: seed kCiSeed, alternating quad and segment; the digests the x86 code gives.
        constexpr std::uint64_t kCiSeed = 0x00C0111DE5EEDULL;
        constexpr int kCiCases = 12;
        static constexpr std::uint64_t kCiDigest[kCiCases] = {
            0x54BE8876663BC3EDULL, 0x83CC2E5EFB5DF90DULL, 0x5B116B85BD7CC3FFULL, 0x790AE21404F989E2ULL,
            0x7CBEC450D702245DULL, 0x43F523C05F79801BULL, 0xE7A8C923C412F5AAULL, 0x6B04ED9FE347792EULL,
            0x0D891B4E85567027ULL, 0x83A19CCB2CCF9579ULL, 0xE2BA6CE9F76D1B52ULL, 0x23DF9D4E3F399B1CULL};
        {
            rng = kCiSeed;
            bool ok = true;
            for (int i = 0; i < kCiCases; ++i) {
                std::vector<Arena> one(1);
                Arena* const a = one.data();
                const Regs g = make(*a, i % 2 == 0);
                const std::uint64_t ret = 0x140001234ULL;
                std::memcpy(a->m + kEntry, &ret, 8);
                ok = native(*a, g, 0x1111111111111111ULL, 0x2222222222222222ULL) && ok;
                if (digest(*a) != kCiDigest[i]) {
                    ok = false;
                    std::printf("FAIL  game_native collide: CI case %d digest 0x%016llXULL\n", i,
                                static_cast<unsigned long long>(digest(*a)));
                }
            }
            expect(ok, "game_native collide: quad/capsule and shortest segment give the digests captured from the exe");
        }
#if defined(__x86_64__) && defined(__linux__)
        {
            std::vector<std::string> paths;
            if (const char* root = std::getenv("WSE_WARBAND_ROOT"); root != nullptr) {
                paths.push_back(std::string(root) + "/mb_warband_wse2_x64.exe");
            }
            paths.push_back("/mnt/c/GOG Games/Mount and Blade - Warband/mb_warband_wse2_x64.exe");
            std::vector<std::uint8_t> exe;
            for (const std::string& path : paths) {
                std::ifstream in(path, std::ios::binary);
                if (in) {
                    exe.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                    break;
                }
            }
            PeImage img;
            std::string err;
            void* map = MAP_FAILED;
            const char* skip = nullptr;
            if (exe.empty()) {
                skip = "the exe is not installed";
            } else if (!parse_pe(exe.data(), exe.size(), img, &err) || img.image_base != 0x140000000ULL) {
                skip = "the exe did not parse";
            } else {
                void* const want = reinterpret_cast<void*>(static_cast<std::uintptr_t>(img.image_base));
                map = mmap(want, img.size_of_image, PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                if (map != want) {
                    if (map != MAP_FAILED) munmap(map, img.size_of_image);
                    map = MAP_FAILED;
                    skip = "the image base is taken";
                } else if (!map_pe_sections(exe.data(), exe.size(), img, static_cast<std::uint8_t*>(map))) {
                    skip = "the sections did not map";
                }
            }
            auto fnv = [](std::uint64_t at, std::size_t n) {
                std::uint64_t h = 0xCBF29CE484222325ULL;
                for (std::size_t i = 0; i < n; ++i) {
                    h = (h ^ reinterpret_cast<const std::uint8_t*>(static_cast<std::uintptr_t>(at))[i]) * 0x100000001B3ULL;
                }
                return h;
            };
            auto rd32 = [](std::uint64_t at) {
                std::uint32_t v;
                std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(at)), 4);
                return v;
            };
            // The functions' bytes and the .rdata constants they read (1e-6, the sign mask, 1,
            // 1e-10, 0.5).
            if (skip == nullptr &&
                (fnv(gc::kShortestSegmentVa, 1687) != 0xBFC023F251DA9412ULL || fnv(gc::kQuadCapsuleVa, 2211) != 0xABD5433AA4240728ULL ||
                 fnv(gc::kOrthonormalizeVa, 283) != 0xC7CD9B7893AD06F3ULL || fnv(gc::kVec4NormalizeVa, 116) != 0x13A7AC52631F8114ULL ||
                 rd32(0x1405771F0ULL) != gc::kParallelEpsBits || rd32(0x1405780C0ULL) != 0x80000000U ||
                 rd32(0x1405776ACULL) != gc::kOneBits || rd32(0x1405771D4ULL) != gc::kNormalizeMinBits ||
                 rd32(0x14057755CULL) != gc::kHalfBits)) {
                skip = "a different exe build";
            }
            if (skip != nullptr) {
                std::printf("SKIP  game_native collide: %s; the exe comparison did not run\n", skip);
            } else {
                // Calls the x86 code with rcx, rdx, r8, r9, rbp, rsi, rdi, r13-r15, xmm6-xmm15 and rsp
                // from `c`; rbx = c and r12 = the host rsp (both kept by a Win64 callee).
                struct X86Call {
                    std::uint64_t fn, rcx, rdx, r8, r9, rsp, rbp, rsi, rdi, r13, r14, r15, host_rsp, pad;
                    std::uint8_t xmm[10][16];
                };
                static_assert(sizeof(X86Call) == 0x110);  // host_rsp at 0x60, xmm at 0x70
                auto run_x86 = [](X86Call* c) {
                    asm volatile(
                        "subq $128, %%rsp\n\t"
                        "pushq %%rbp\n\t"
                        "pushq %%r13\n\t"
                        "pushq %%r14\n\t"
                        "pushq %%r15\n\t"
                        "movq %%rsp, %%r12\n\t"
                        "movq %%rsp, 0x60(%%rbx)\n\t"
                        "movups 0x70(%%rbx), %%xmm6\n\t"
                        "movups 0x80(%%rbx), %%xmm7\n\t"
                        "movups 0x90(%%rbx), %%xmm8\n\t"
                        "movups 0xa0(%%rbx), %%xmm9\n\t"
                        "movups 0xb0(%%rbx), %%xmm10\n\t"
                        "movups 0xc0(%%rbx), %%xmm11\n\t"
                        "movups 0xd0(%%rbx), %%xmm12\n\t"
                        "movups 0xe0(%%rbx), %%xmm13\n\t"
                        "movups 0xf0(%%rbx), %%xmm14\n\t"
                        "movups 0x100(%%rbx), %%xmm15\n\t"
                        "movq 0x8(%%rbx), %%rcx\n\t"
                        "movq 0x10(%%rbx), %%rdx\n\t"
                        "movq 0x18(%%rbx), %%r8\n\t"
                        "movq 0x20(%%rbx), %%r9\n\t"
                        "movq 0x30(%%rbx), %%rbp\n\t"
                        "movq 0x38(%%rbx), %%rsi\n\t"
                        "movq 0x40(%%rbx), %%rdi\n\t"
                        "movq 0x48(%%rbx), %%r13\n\t"
                        "movq 0x50(%%rbx), %%r14\n\t"
                        "movq 0x58(%%rbx), %%r15\n\t"
                        "movq 0x28(%%rbx), %%rsp\n\t"
                        "callq *(%%rbx)\n\t"
                        "movq %%r12, %%rsp\n\t"
                        "popq %%r15\n\t"
                        "popq %%r14\n\t"
                        "popq %%r13\n\t"
                        "popq %%rbp\n\t"
                        "addq $128, %%rsp\n\t"
                        :
                        : "b"(c)
                        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "xmm0", "xmm1", "xmm2", "xmm3",
                          "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
                          "memory", "cc");
                };
                X86Call call{};
                // Runs the x86 function on `a`; returns rbx and r12 as it saw them.
                auto x86 = [&](Arena& a, const Regs& g, std::uint64_t* rbx, std::uint64_t* r12) {
                    call = X86Call{};
                    call.fn = g.quad ? gc::kQuadCapsuleVa : gc::kShortestSegmentVa;
                    call.rcx = g.rcx;
                    call.rdx = g.rdx;
                    call.r8 = g.r8;
                    call.r9 = g.r9;
                    call.rsp = va(a.m + kEntry) + 8;
                    call.rbp = g.rbp;
                    call.rsi = g.rsi;
                    call.rdi = g.rdi;
                    call.r13 = g.r13;
                    call.r14 = g.r14;
                    call.r15 = g.r15;
                    std::memcpy(call.xmm, g.xmm, sizeof g.xmm);
                    run_x86(&call);
                    *rbx = va(&call);
                    *r12 = call.host_rsp;
                };
                std::size_t n_quad = 0;
                std::size_t n_seg = 0;
                std::size_t contacts = 0;
                std::size_t edge_calls = 0;  // quad/capsule cases that called the segment function
                std::size_t parallel = 0;    // segment cases that took the parallel branch
                std::size_t mismatches = 0;
                std::vector<Arena> arenas(3);
                Arena* const a0 = &arenas[0];
                Arena* const ax = &arenas[1];
                Arena* const an = &arenas[2];
                // One case: false on a mismatch. `want` (when set) is the CI digest to check.
                auto compare = [&](int index, bool quad, const std::uint64_t* want) {
                    // Both run in `an` (the inputs hold its addresses): x86 first, kept in `ax`.
                    const Regs g = make(*an, quad);
                    *a0 = *an;
                    std::uint64_t rbx = 0;
                    std::uint64_t r12 = 0;
                    x86(*an, g, &rbx, &r12);
                    *ax = *an;
                    *an = *a0;
                    std::memcpy(an->m + kEntry, ax->m + kEntry, 8);  // the return address the call pushed
                    const bool ret_ok = native(*an, g, rbx, r12);
                    (quad ? n_quad : n_seg) += 1;
                    std::int32_t c0 = 0;
                    std::int32_t c1 = 0;
                    std::memcpy(&c0, a0->m + kCnt, 4);
                    std::memcpy(&c1, ax->m + kCnt, 4);
                    contacts += quad && c1 != c0 ? 1U : 0U;
                    std::uint64_t ret_seg = 0;
                    std::memcpy(&ret_seg, ax->m + kEntry - 0x1F0, 8);
                    edge_calls += quad && ret_seg == gc::kRetQuadCapsuleToSegment ? 1U : 0U;
                    parallel += !quad && std::memcmp(ax->m + kEntry - 0x138 + 0x70, a0->m + kIn, 16) == 0 ? 1U : 0U;
                    bool ok = ret_ok && std::memcmp(ax->m, an->m, kArena) == 0;
                    if (want != nullptr && digest(*ax) != *want) {
                        ok = false;
                        std::printf("MISMATCH game_native collide: CI case %d: the exe gives digest 0x%016llXULL\n", index,
                                    static_cast<unsigned long long>(digest(*ax)));
                    }
                    if (!ok && ++mismatches <= 8) {
                        std::size_t i = 0;
                        while (i < kArena && ax->m[i] == an->m[i]) ++i;
                        std::uint32_t wx = 0;
                        std::uint32_t wn = 0;
                        if (i + 4 <= kArena) {
                            std::memcpy(&wx, ax->m + (i & ~std::size_t{3}), 4);
                            std::memcpy(&wn, an->m + (i & ~std::size_t{3}), 4);
                        }
                        std::printf("MISMATCH game_native collide: %s case %d: ret %d, first byte at entry%+lld: exe %08X native %08X\n",
                                    quad ? "quad/capsule" : "segment", index, ret_ok ? 1 : 0,
                                    static_cast<long long>(i) - static_cast<long long>(kEntry), wx, wn);
                    }
                    return ok;
                };
                rng = kCiSeed;
                bool ci_ok = true;
                for (int i = 0; i < kCiCases; ++i) ci_ok = compare(i, i % 2 == 0, &kCiDigest[i]) && ci_ok;
                expect(ci_ok, "game_native collide: the exe's x86 code gives the CI digests");
                rng = 0x5EED0C011DE00001ULL;
                for (int i = 0; i < 40000; ++i) compare(i, i % 2 == 0, nullptr);
                std::printf("game_native collide: %zu rglCheckQuadCapsuleIntersection (%zu contacts, %zu reached an edge test) + %zu "
                            "rglGetShortestSegmentBetweenLines (%zu parallel) inputs compared with the exe's x86 code, whole arena: "
                            "%zu mismatches\n",
                            n_quad, contacts, edge_calls, n_seg, parallel, mismatches);
                expect(mismatches == 0 && contacts > n_quad / 20 && edge_calls > n_quad / 20 && parallel > n_seg / 20,
                       "game_native collide: native quad/capsule and shortest segment match the exe byte for byte");
            }
            if (map != MAP_FAILED) munmap(map, img.size_of_image);
        }
#else
        std::printf("SKIP  game_native collide: the exe comparison runs on x86-64 Linux only\n");
#endif
    }

    // The capsule/capsule early exit: wherever it skips, the full calculation finds no contact
    // either; it is off for every other caller of the segment function.
    {
        namespace gc = wse::recomp::game_native;
        const auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        std::uint64_t rng = 0xCA95011DULL;
        const auto uni = [&](float lo, float hi) {
            rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
            return lo + (hi - lo) * static_cast<float>(static_cast<double>(rng >> 11) * 0x1.0p-53);
        };
        alignas(16) std::uint8_t cap[2][0xA0] = {};
        alignas(16) std::uint8_t stack[0x400] = {};
        alignas(16) float out[2][4] = {};
        const std::uint64_t e = va(stack) + 0x308;
        const std::uint64_t o1 = va(out[0]), o2 = va(out[1]);
        std::memcpy(stack + 0x308 + 0x28, &o1, 8);
        std::memcpy(stack + 0x308 + 0x30, &o2, 8);
        const auto run = [&](std::uint64_t ret) {
            std::memcpy(stack + 0x308, &ret, 8);
            wse::recomp::CpuState st{};
            st.gpr[4] = e;
            st.gpr[1] = va(cap[0] + 0x58);
            st.gpr[2] = va(cap[0] + 0x68);
            st.gpr[8] = va(cap[1] + 0x58);
            st.gpr[9] = va(cap[1] + 0x68);
            gc::shortest_segment_fn(&st);
            const float d[3] = {out[0][0] - out[1][0], out[0][1] - out[1][1], out[0][2] - out[1][2]};
            return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        };
        const std::uint64_t from_capsules = wse::recomp::game_build::current().ret_capsules_to_segment();
        int skipped = 0, wrong = 0, near_same = 0, near_n = 0;
        for (int i = 0; i < 200000; ++i) {
            const float at = i % 5 == 0 ? 4000.0F : 0.0F;
            float reach = 0.0F, u[3] = {};
            for (int k = 0; k < 2; ++k) {
                const float r = uni(0.05F, 0.6F), len = uni(0.0F, 1.0F) < 0.1F ? 0.0F : uni(0.0F, 2.5F);
                reach += r;
                std::memcpy(cap[k] + 0x98, &r, 4);
                for (int c = 0; c < 3; ++c) {
                    if (k == 0 || i % 3 != 0) u[c] = uni(-1.0F, 1.0F);  // every third pair is parallel
                    const float p = at + uni(-1.8F, 1.8F), q = p + u[c] * len;
                    std::memcpy(cap[k] + 0x58 + 4 * c, &p, 4);
                    std::memcpy(cap[k] + 0x68 + 4 * c, &q, 4);
                }
            }
            const float full = run(0x1234);
            const float fast = run(from_capsules);
            if (fast > 1e8F) {
                ++skipped;
                if (full <= reach) ++wrong;
            } else {
                ++near_n;
                near_same += std::memcmp(&fast, &full, 4) == 0 ? 1 : 0;
            }
        }
        expect(wrong == 0 && skipped > 40000 && near_n > 40000 && near_same == near_n,
               "game_native collide: the capsule early exit skips only pairs without a contact");
    }
