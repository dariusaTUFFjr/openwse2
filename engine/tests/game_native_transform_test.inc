    // game_native transform: rglTransform::transformToParent, rglTransform::transformRotationToParent
    // and rglBone::getSkinningTransform (game_native_transform.h). CI: the pairs below (the exe run
    // checks that the x86 code gives them too). Local (x86-64 Linux with the exe): the ORIGINAL bytes,
    // mapped at the image base and run on the CPU on a test stack of random bytes, against the native
    // versions: rax, the inputs, the result, the bone and the whole stack window byte for byte.
    // A separate (not inlined) function: the suite's one big function already strains the
    // compiler's memory.
#if defined(_MSC_VER)
    []() {
#else
    []() __attribute__((noinline)) {
#endif
        namespace gt = wse::recomp::game_native;
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        // A: axes (0.8,-0.6,0) (0.6,0.8,0) (0,0,1), position (12.5,-3.25,0.7); B: a rotation with a
        // position. A2/B2: a signalling NaN in A[0], inf in A[5] (inf * B2[1] = inf * 0).
        static constexpr std::uint32_t kA1[16] = {0x3F4CCCCDU, 0xBF19999AU, 0x00000000U, 0x3DCCCCCDU, 0x3F19999AU, 0x3F4CCCCDU,
                                                  0x00000000U, 0x3E4CCCCDU, 0x00000000U, 0x00000000U, 0x3F800000U, 0x3E99999AU,
                                                  0x41480000U, 0xC0500000U, 0x3F333333U, 0x3ECCCCCDU};
        static constexpr std::uint32_t kB1[16] = {0x3EB851ECU, 0x3EF5C28FU, 0xBF4CCCCDU, 0x41100000U, 0xBF4CCCCDU, 0x3F19999AU,
                                                  0x00000000U, 0x41100000U, 0x3EF5C28FU, 0x3F23D70AU, 0x3F19999AU, 0x41100000U,
                                                  0xBF8CCCCDU, 0x40133333U, 0x3D4CCCCDU, 0x3F800000U};
        static constexpr std::uint32_t kW = 0xDEADBEEFU;  // the uninitialised stack float
        static constexpr std::uint32_t kZero[4] = {0x00000000U, 0x00000000U, 0x00000000U, 0x3F800000U};
        static constexpr std::uint32_t kTtp1[16] = {0x3F1374BDU, 0x3E2C0830U, 0xBF4CCCCDU, kW, 0xBE8F5C2AU, 0x3F75C290U,
                                                    0x00000000U, kW, 0x3F449BA6U, 0x3E656042U, 0x3F19999AU, kW,
                                                    0x41500000U, 0xBF400000U, 0x3F400000U, kW};
        static constexpr std::uint32_t kTtp2[16] = {0x7FC00001U, 0xFFC00000U, 0xBF4CCCCDU, kW, 0x7FC00001U, 0x7F800000U,
                                                    0x00000000U, kW, 0x7FC00001U, 0x7F800000U, 0x3F19999AU, kW,
                                                    0x7FC00001U, 0x7F800000U, 0x3F400000U, kW};
        static constexpr std::uint32_t kGs[12] = {0xBE449BA6U, 0xBF5B22D2U, 0x3EF5C28FU, kW, 0x3F3E76C9U, 0x3E449BA6U,
                                                  0x3F23D70AU, kW, 0xBF23D70BU, 0x3EF5C290U, 0x3F19999AU, kW};
        std::uint32_t a2[16];
        std::uint32_t b2[16];
        std::memcpy(a2, kA1, 64);
        std::memcpy(b2, kB1, 64);
        a2[0] = 0x7F800001U;
        a2[5] = 0x7F800000U;
        b2[1] = 0;
        std::uint32_t trp1[16];
        std::uint32_t trp2[16];
        std::memcpy(trp1, kTtp1, 64);
        std::memcpy(trp2, kTtp2, 64);
        std::memcpy(trp1 + 12, kZero, 16);
        std::memcpy(trp2 + 12, kZero, 16);

        constexpr std::size_t kEntry = 0x308;  // entry rsp (8 mod 16) in a 0x400-byte stack window
        constexpr std::uint64_t kRet = 0x140001234ULL;
        alignas(16) std::uint8_t xmm_in[10][16];
        for (int k = 0; k < 10; ++k) {
            for (int i = 0; i < 16; ++i) xmm_in[k][i] = static_cast<std::uint8_t>(k * 16 + i + 1);
        }
        // Runs a GuestFn (or the core through `core`) with rcx, rdx, r8 and the stack window.
        auto run_native = [&](void (*fn)(CpuState*), std::uint8_t* stk, std::uint64_t rcx, std::uint64_t rdx, std::uint64_t r8,
                              const std::uint8_t (*xmm)[16], std::uint64_t* rax) {
            std::memcpy(stk + kEntry, &kRet, 8);
            CpuState st{};
            st.gpr[1] = rcx;
            st.gpr[2] = rdx;
            st.gpr[8] = r8;
            st.gpr[4] = va(stk) + kEntry;
            for (int k = 0; k < 10; ++k) std::memcpy(st.xmm[6 + k], xmm[k], 16);
            fn(&st);
            *rax = st.gpr[0];
            return st.rip == kRet && st.gpr[4] == va(stk) + kEntry + 8;
        };
        // The CI pairs. The rotation and skinning cores take the address of rglVector4::Zero.
        {
            alignas(16) std::uint8_t stk[0x400];
            alignas(16) std::uint32_t r[16];
            std::uint64_t rax = 0;
            auto ttp = [&](const std::uint32_t* a, const std::uint32_t* b, const std::uint32_t* want) {
                std::memset(stk, 0x5A, sizeof stk);
                std::memcpy(stk + kEntry - 0xAC, &kW, 4);
                std::memset(r, 0x33, sizeof r);
                const bool ok = run_native(&gt::transform_to_parent_fn, stk, va(a), va(r), va(b), xmm_in, &rax);
                return ok && rax == va(r) && std::memcmp(r, want, 64) == 0 && std::memcmp(stk + kEntry + 8, want + 12, 4) == 0 &&
                       std::memcmp(stk + kEntry + 0x18, want + 14, 4) == 0 && std::memcmp(stk + kEntry - 0x18, xmm_in[0], 16) == 0 &&
                       std::memcmp(stk + kEntry - 0xA8, xmm_in[9], 16) == 0;
            };
            expect(ttp(kA1, kB1, kTtp1), "game_native transform: transformToParent gives the x86 bits, home slots and xmm saves");
            expect(ttp(a2, b2, kTtp2), "game_native transform: transformToParent follows the SSE NaN rules (quiet first NaN, inf*0 = 0xFFC00000)");
            auto trp = [&](const std::uint32_t* a, const std::uint32_t* b, const std::uint32_t* want) {
                std::memset(stk, 0x5A, sizeof stk);
                std::memcpy(stk + kEntry - 0xAC, &kW, 4);
                std::memset(r, 0x33, sizeof r);
                CpuState st{};
                for (int k = 0; k < 10; ++k) std::memcpy(st.xmm[6 + k], xmm_in[k], 16);
                gt::transform_rotation_to_parent(&st, va(r), va(a), va(b), va(stk) + kEntry, va(kZero));
                return std::memcmp(r, want, 64) == 0 && std::memcmp(stk + kEntry + 8, want + 8, 4) == 0;
            };
            expect(trp(kA1, kB1, trp1) && trp(a2, b2, trp2),
                   "game_native transform: transformRotationToParent gives the x86 bits and copies rglVector4::Zero");
            alignas(16) std::uint8_t bone[0x110];
            auto gs = [&](std::uint8_t dirty) {
                std::memset(stk, 0x5A, sizeof stk);
                std::memcpy(stk + kEntry - 0x15C, &kW, 4);  // transformRotationToParent's stack float
                std::memset(bone, 0x77, sizeof bone);
                std::memcpy(bone, kB1, 48);
                std::memcpy(bone + 0x80, kA1, 64);
                bone[0x100] = dirty;
                CpuState st{};
                for (int k = 0; k < 10; ++k) std::memcpy(st.xmm[6 + k], xmm_in[k], 16);
                return gt::get_skinning_transform(&st, va(bone), va(stk) + kEntry, va(kZero)) == va(bone) + 0xC0;
            };
            std::uint64_t ret_addr = 0;
            bool ok = gs(1);
            std::memcpy(&ret_addr, stk + kEntry - 0xB0, 8);
            ok = ok && std::memcmp(bone + 0xC0, kGs, 48) == 0 && std::memcmp(bone + 0xF0, kA1 + 12, 16) == 0 && bone[0x100] == 0 &&
                 ret_addr == gt::kGetSkinningTransformVa + gt::kSkinningCallReturnOffset;
            expect(ok, "game_native transform: getSkinningTransform caches the rotated transposed axes and the position");
            std::uint8_t before[0x110];
            ok = gs(0);
            std::memset(before, 0x77, sizeof before);
            std::memcpy(before, kB1, 48);
            std::memcpy(before + 0x80, kA1, 64);
            before[0x100] = 0;
            expect(ok && std::memcmp(bone, before, sizeof bone) == 0,
                   "game_native transform: getSkinningTransform returns the cache untouched when it is clean");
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
            if (skip == nullptr && (fnv(gt::kTransformToParentVa, 845) != 0xFEEE5BBE7D0AAEACULL ||
                                    fnv(gt::kTransformRotationToParentVa, 695) != 0x18CE6DB7A11E4E7CULL ||
                                    fnv(gt::kGetSkinningTransformVa, 351) != 0x1683EBD09331148AULL)) {
                skip = "a different exe build";
            }
            if (skip != nullptr) {
                std::printf("SKIP  game_native transform: %s; the exe comparison did not run\n", skip);
            } else {
                // Calls the x86 code with rcx, rdx, r8, xmm6-xmm15 and rsp from `c` (Win64; the
                // callee keeps rbx and r12).
                struct X86Call {
                    std::uint64_t fn, rcx, rdx, r8, rsp, rax;
                    std::uint8_t xmm[10][16];
                };
                auto run_x86 = [](X86Call* c) {
                    asm volatile(
                        "movq %%rsp, %%r12\n\t"
                        "movups 0x30(%%rbx), %%xmm6\n\t"
                        "movups 0x40(%%rbx), %%xmm7\n\t"
                        "movups 0x50(%%rbx), %%xmm8\n\t"
                        "movups 0x60(%%rbx), %%xmm9\n\t"
                        "movups 0x70(%%rbx), %%xmm10\n\t"
                        "movups 0x80(%%rbx), %%xmm11\n\t"
                        "movups 0x90(%%rbx), %%xmm12\n\t"
                        "movups 0xa0(%%rbx), %%xmm13\n\t"
                        "movups 0xb0(%%rbx), %%xmm14\n\t"
                        "movups 0xc0(%%rbx), %%xmm15\n\t"
                        "movq 0x8(%%rbx), %%rcx\n\t"
                        "movq 0x10(%%rbx), %%rdx\n\t"
                        "movq 0x18(%%rbx), %%r8\n\t"
                        "movq 0x20(%%rbx), %%rsp\n\t"
                        "callq *(%%rbx)\n\t"
                        "movq %%r12, %%rsp\n\t"
                        "movq %%rax, 0x28(%%rbx)\n\t"
                        :
                        : "b"(c)
                        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "xmm0", "xmm1", "xmm2", "xmm3",
                          "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15",
                          "memory", "cc");
                };
                auto x86 = [&](std::uint64_t fn, std::uint8_t* stk, std::uint64_t rcx, std::uint64_t rdx, std::uint64_t r8,
                               const std::uint8_t (*xmm)[16]) {
                    X86Call c{fn, rcx, rdx, r8, va(stk) + kEntry + 8, 0, {}};
                    std::memcpy(c.xmm, xmm, sizeof c.xmm);
                    run_x86(&c);
                    return c.rax;
                };
                auto* zero_slot = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(gt::kRglVector4ZeroVa));
                std::memcpy(zero_slot, kZero, 16);

                // The CI pairs from the x86 code.
                {
                    alignas(16) std::uint8_t stk[0x400];
                    alignas(16) std::uint32_t r[16];
                    auto ttp = [&](std::uint64_t fn, const std::uint32_t* a, const std::uint32_t* b, const std::uint32_t* want) {
                        std::memset(stk, 0x5A, sizeof stk);
                        std::memcpy(stk + kEntry - 0xAC, &kW, 4);
                        std::memset(r, 0x33, sizeof r);
                        return x86(fn, stk, va(a), va(r), va(b), xmm_in) == va(r) && std::memcmp(r, want, 64) == 0;
                    };
                    alignas(16) std::uint8_t bone[0x110];
                    std::memset(stk, 0x5A, sizeof stk);
                    std::memcpy(stk + kEntry - 0x15C, &kW, 4);
                    std::memset(bone, 0x77, sizeof bone);
                    std::memcpy(bone, kB1, 48);
                    std::memcpy(bone + 0x80, kA1, 64);
                    bone[0x100] = 1;
                    const bool gs_ok = x86(gt::kGetSkinningTransformVa, stk, va(bone), 0, 0, xmm_in) == va(bone) + 0xC0 &&
                                       std::memcmp(bone + 0xC0, kGs, 48) == 0 && std::memcmp(bone + 0xF0, kA1 + 12, 16) == 0 &&
                                       bone[0x100] == 0;
                    expect(ttp(gt::kTransformToParentVa, kA1, kB1, kTtp1) && ttp(gt::kTransformToParentVa, a2, b2, kTtp2) &&
                               ttp(gt::kTransformRotationToParentVa, kA1, kB1, trp1) &&
                               ttp(gt::kTransformRotationToParentVa, a2, b2, trp2) && gs_ok,
                           "game_native transform: the exe's x86 code gives the results the CI pairs expect");
                }

                std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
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
                static constexpr std::uint32_t kEdge[] = {
                    0x00000000U, 0x80000000U, 0x3F800000U, 0xBF800000U, 0x00000001U, 0x80000001U, 0x007FFFFFU, 0x7F7FFFFFU,
                    0xFF7FFFFFU, 0x7F800000U, 0xFF800000U, 0x7FC00000U, 0xFFC00000U, 0x7F800001U, 0xFFA00005U, 0x00800000U};
                auto pick_bits = [&]() -> std::uint32_t {
                    float f = 0;
                    switch (next() % 16U) {
                        case 0: return kEdge[next() % (sizeof kEdge / 4)];
                        case 1: return static_cast<std::uint32_t>(next());  // any bits
                        case 2: f = uni(-1.0e6F, 1.0e6F); break;
                        case 3: f = uni(-1.0e-30F, 1.0e-30F); break;
                        case 4: f = uni(-3000.0F, 3000.0F); break;
                        default: f = uni(-1.0F, 1.0F); break;  // axes
                    }
                    std::uint32_t u;
                    std::memcpy(&u, &f, 4);
                    return u;
                };
                auto fill = [&](std::uint8_t* p, std::size_t n) {
                    for (std::size_t i = 0; i < n; ++i) p[i] = static_cast<std::uint8_t>(next());
                };
                alignas(16) std::uint8_t stk_x[0x400];
                alignas(16) std::uint8_t stk_n[0x400];
                alignas(16) std::uint32_t arena_x[96];
                alignas(16) std::uint32_t arena_n[96];
                alignas(16) std::uint8_t bone_x[0x110];
                alignas(16) std::uint8_t bone_n[0x110];
                alignas(16) std::uint8_t xmm[10][16];
                std::size_t compared[3] = {0, 0, 0};
                std::size_t overlapping = 0;
                std::size_t nan_results = 0;
                std::size_t mismatches = 0;
                for (int it = 0; it < 400000; ++it) {
                    const int which = it % 4 == 3 ? 2 : (it % 4 == 2 ? 1 : 0);  // 2 transformToParent : 1 : 1
                    fill(stk_x, sizeof stk_x);
                    std::memcpy(stk_n, stk_x, sizeof stk_x);
                    fill(&xmm[0][0], sizeof xmm);
                    if (next() % 8U == 0) {
                        for (int i = 0; i < 4; ++i) zero_slot[i] = pick_bits();
                    }
                    std::uint64_t rax_x = 0;
                    std::uint64_t rax_n = 0;
                    bool ok = true;
                    if (which < 2) {
                        for (std::uint32_t& v : arena_x) v = pick_bits();
                        std::memcpy(arena_n, arena_x, sizeof arena_x);
                        const std::size_t ia = 16;
                        std::size_t ib = 48;
                        std::size_t ir = 72;
                        switch (next() % 8U) {
                            case 0: ir = ia; break;
                            case 1: ir = ib; break;
                            case 2: ir = static_cast<std::size_t>(next() % 81U); break;  // any overlap with A or B
                            case 3: ib = ia; break;
                            default: break;
                        }
                        overlapping += (ir + 16 > ia && ir < ia + 16) || (ir + 16 > ib && ir < ib + 16) ? 1U : 0U;
                        const std::uint64_t fn = which == 0 ? gt::kTransformToParentVa : gt::kTransformRotationToParentVa;
                        rax_x = x86(fn, stk_x, va(arena_x + ia), va(arena_x + ir), va(arena_x + ib), xmm);
                        ok = run_native(which == 0 ? &gt::transform_to_parent_fn : &gt::transform_rotation_to_parent_fn, stk_n,
                                        va(arena_n + ia), va(arena_n + ir), va(arena_n + ib), xmm, &rax_n);
                        ok = ok && rax_x - va(arena_x) == rax_n - va(arena_n) && std::memcmp(arena_x, arena_n, sizeof arena_x) == 0;
                        for (int j = 0; j < 15; ++j) {
                            if ((arena_x[ir + j] & 0x7FFFFFFFU) > 0x7F800000U && j % 4 != 3) {
                                ++nan_results;
                                break;
                            }
                        }
                    } else {
                        fill(bone_x, sizeof bone_x);
                        for (int i = 0; i < 12; ++i) {
                            const std::uint32_t v = pick_bits();
                            std::memcpy(bone_x + 4 * i, &v, 4);
                        }
                        for (int i = 0; i < 16; ++i) {
                            const std::uint32_t v = pick_bits();
                            std::memcpy(bone_x + 0x80 + 4 * i, &v, 4);
                        }
                        if (next() % 8U == 0) bone_x[0x100] = 0;
                        std::memcpy(bone_n, bone_x, sizeof bone_x);
                        rax_x = x86(gt::kGetSkinningTransformVa, stk_x, va(bone_x), 0, 0, xmm);
                        ok = run_native(&gt::get_skinning_transform_fn, stk_n, va(bone_n), 0, 0, xmm, &rax_n);
                        ok = ok && rax_x - va(bone_x) == rax_n - va(bone_n) && std::memcmp(bone_x, bone_n, sizeof bone_x) == 0;
                    }
                    // The whole stack window except the return address the call pushed.
                    ok = ok && std::memcmp(stk_x, stk_n, kEntry) == 0 &&
                         std::memcmp(stk_x + kEntry + 8, stk_n + kEntry + 8, sizeof stk_x - kEntry - 8) == 0;
                    ++compared[which];
                    if (!ok && ++mismatches <= 5) {
                        std::printf("MISMATCH game_native transform: function %d, iteration %d\n", which, it);
                    }
                }
                std::memset(zero_slot, 0, 16);
                std::printf("game_native transform: %zu transformToParent + %zu transformRotationToParent (%zu with the result "
                            "overlapping an input, %zu with a NaN) + %zu getSkinningTransform inputs compared against the exe's "
                            "x86 bytes, %zu mismatches\n",
                            compared[0], compared[1], overlapping, nan_results, compared[2], mismatches);
                expect(mismatches == 0, "game_native transform: native versions match the exe bit for bit (memory, stack, rax)");
            }
            if (map != MAP_FAILED) munmap(map, img.size_of_image);
        }
#else
        std::printf("SKIP  game_native transform: the exe comparison runs on x86-64 Linux only\n");
#endif
    }();
