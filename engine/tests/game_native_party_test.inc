    // game_native party: mbParty::aiCollectPossibleTargets and rglHashVector<mbParty>::getRawIndex
    // (game_native_party.h) against the exe's own x86 bytes, on random fake worlds: each installed
    // build (1.1.5.6 from the GOG folder or WSE_WARBAND_ROOT, 1.1.5.8 and 1.1.5.9 from WSE_WARBAND_EXE_1158 and _1159) is
    // mapped at its image base; getSkill, isNight and executeMappedScript become jumps to the same
    // fake functions the native version calls; getRawIndex, isValidParty and getDetectability run
    // their original bytes. Compared: every byte of the world, the result array and count, the
    // home slots, the script result global and the fake calls in order.
    {
#if defined(__x86_64__) && defined(__linux__)
        namespace gb = wse::recomp::game_build;
        namespace gn = wse::recomp::game_native;
        struct Fake {
            std::vector<std::int32_t> log;
            bool night = false;
            std::uint64_t result_va = 0;
            std::uint64_t hv = 0;      // the world's hash vector, for the script's changes
            std::uint64_t salt = 0;
            static Fake& st() {
                static Fake f;
                return f;
            }
            static std::uint64_t mix(std::uint64_t h) {
                h ^= h >> 31U;
                h *= 0x9E3779B97F4A7C15ULL;
                return h ^ (h >> 29U);
            }
            static std::int32_t __attribute__((ms_abi)) get_skill(std::uint64_t self, std::int32_t k) {
                st().log.insert(st().log.end(), {1, k});
                std::int32_t v;
                std::memcpy(&v, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(self + 0x10)), 4);
                return v;
            }
            static bool __attribute__((ms_abi)) is_night(std::uint64_t) {
                st().log.push_back(2);
                return st().night;
            }
            // Sets the result global from (a, b, calls so far) and sometimes takes a later party out
            // of the search (its +0x1A8 to 0), so the search must read the world again.
            static bool __attribute__((ms_abi)) exec(std::uint64_t, std::int32_t script, std::int32_t a, std::int32_t b) {
                Fake& f = st();
                f.log.insert(f.log.end(), {3, script, a, b});
                const std::uint64_t h = mix(f.salt ^ (static_cast<std::uint64_t>(static_cast<std::uint32_t>(a)) << 32U) ^
                                            static_cast<std::uint32_t>(b) ^ (f.log.size() << 48U));
                const std::uint64_t res = (h & 7U) != 0 ? 1U : 0U;
                std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(f.result_va)), &res, 8);
                if ((h >> 8U) % 5U == 0) {
                    std::int32_t n;
                    std::memcpy(&n, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(f.hv + 0x138BC)), 4);
                    if (n > 0) {
                        const std::uint64_t p = gn::party_detail::slot_at(f.hv, static_cast<std::int32_t>((h >> 16U) % static_cast<std::uint32_t>(n)));
                        const std::int32_t zero = 0;
                        std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(p + 0x1A8)), &zero, 4);
                    }
                }
                return (h & 1U) != 0;
            }
        };
        struct FakeCalls {
            std::int32_t get_skill(std::uint64_t self, std::int32_t k) { return Fake::get_skill(self, k); }
            bool is_night() { return Fake::is_night(0); }
            void execute_script(std::int32_t s, std::int32_t a, std::int32_t b) { (void)Fake::exec(0, s, a, b); }
            bool stop() const { return false; }
        };
        // Calls `fn` (Win64) with rcx, rdx, r8, r9 and rsp = `rsp`; callee-saved registers survive.
        struct X86Call {
            std::uint64_t fn, rcx, rdx, r8, r9, rsp, rax, host_rsp;
        };
        auto run_x86 = [](X86Call* c) {
            asm volatile(
                "pushq %%rbp\n\t"
                "pushq %%r12\n\t"
                "pushq %%r13\n\t"
                "pushq %%r14\n\t"
                "pushq %%r15\n\t"
                "subq $8, %%rsp\n\t"
                "movq %%rsp, 0x38(%%rbx)\n\t"
                "movq 0x8(%%rbx), %%rcx\n\t"
                "movq 0x10(%%rbx), %%rdx\n\t"
                "movq 0x18(%%rbx), %%r8\n\t"
                "movq 0x20(%%rbx), %%r9\n\t"
                "movq 0x28(%%rbx), %%rsp\n\t"
                "callq *(%%rbx)\n\t"
                "movq %%rax, 0x30(%%rbx)\n\t"
                "movq 0x38(%%rbx), %%rsp\n\t"
                "addq $8, %%rsp\n\t"
                "popq %%r15\n\t"
                "popq %%r14\n\t"
                "popq %%r13\n\t"
                "popq %%r12\n\t"
                "popq %%rbp\n\t"
                :
                : "b"(c)
                : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
                  "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "memory", "cc");
        };
        struct Exe {
            std::string path;
            const gb::Build* want;
        };
        std::vector<Exe> exes;
        exes.push_back({std::getenv("WSE_WARBAND_ROOT") != nullptr ? std::string(std::getenv("WSE_WARBAND_ROOT")) + "/mb_warband_wse2_x64.exe"
                                                                   : std::string("/mnt/c/GOG Games/Mount and Blade - Warband/mb_warband_wse2_x64.exe"),
                        &gb::kV1156});
        if (const char* p = std::getenv("WSE_WARBAND_EXE_1158"); p != nullptr) exes.push_back({p, &gb::kV1158});
        if (const char* p = std::getenv("WSE_WARBAND_EXE_1159"); p != nullptr) exes.push_back({p, &gb::kV1159});
        for (const Exe& e : exes) {
            std::vector<std::uint8_t> exe;
            {
                std::ifstream in(e.path, std::ios::binary);
                if (in) exe.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            }
            PeImage img;
            std::string err;
            void* map = MAP_FAILED;
            const char* skip = nullptr;
            if (exe.empty()) {
                skip = "the exe is not installed";
            } else if (gb::find_in_image(exe.data(), exe.size()) != e.want) {
                skip = "a different exe build";
            } else if (!parse_pe(exe.data(), exe.size(), img, &err) || img.image_base != 0x140000000ULL) {
                skip = "the exe did not parse";
            } else {
                void* const want = reinterpret_cast<void*>(static_cast<std::uintptr_t>(img.image_base));
                map = mmap(want, img.size_of_image, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
                if (map != want) {
                    if (map != MAP_FAILED) munmap(map, img.size_of_image);
                    map = MAP_FAILED;
                    skip = "the image base is taken";
                } else if (!map_pe_sections(exe.data(), exe.size(), img, static_cast<std::uint8_t*>(map))) {
                    skip = "the sections did not map";
                }
            }
            const gb::Build& b = *e.want;
            auto at = [](std::uint64_t va) { return reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(va)); };
            auto rel_target = [&](std::uint64_t fn, std::uint64_t off, std::uint64_t len, std::uint64_t disp_off) {
                std::int32_t d;
                std::memcpy(&d, at(fn + off + disp_off), 4);
                return fn + off + len + static_cast<std::uint64_t>(static_cast<std::int64_t>(d));
            };
            if (skip == nullptr) {
                // The table's addresses are the ones the code itself calls and reads.
                const std::uint64_t f = b.party_ai_collect;
                const std::uint64_t g = b.party_detectability;
                const bool table_ok =
                    at(f)[0] == 0x44 && at(f)[1] == 0x89 && at(f)[2] == 0x4C && rel_target(f, 0x31, 5, 1) == b.party_get_skill &&
                    rel_target(f, 0x55, 5, 1) == b.party_is_night && rel_target(f, 0xF2, 5, 1) == b.party_get_raw_index &&
                    rel_target(f, 0x209, 5, 1) == b.party_is_valid && rel_target(f, 0x2F4, 5, 1) == b.party_detectability &&
                    rel_target(f, 0x318, 5, 1) == b.party_execute_script && rel_target(f, 0x3D, 8, 4) == b.party_k_skill &&
                    rel_target(f, 0x45, 8, 4) == b.party_k_one && rel_target(f, 0x4D, 8, 4) == b.party_k_range &&
                    rel_target(f, 0x5E, 8, 4) == b.party_k_night && rel_target(f, 0x66, 7, 3) == b.party_game_slot &&
                    rel_target(f, 0x30D, 11, 3) == b.party_script_result && rel_target(f, 0x31D, 8, 3) == b.party_script_result &&
                    rel_target(f, 0x325, 7, 3) == b.party_game_slot && rel_target(g, 0x24, 7, 3) == b.party_game_slot &&
                    rel_target(g, 0x9, 8, 4) == b.party_k_one && rel_target(g, 0x88, 8, 4) == b.party_k_det_big &&
                    rel_target(g, 0x97, 8, 4) == b.party_k_det_scale && rel_target(g, 0x9F, 8, 4) == b.party_k_det_add &&
                    rel_target(g, 0xAC, 8, 4) == b.party_k_one && rel_target(b.party_is_valid, 0x1C, 5, 1) == b.party_get_raw_index;
                expect(table_ok, b.name[6] == '6' ? "game_native party 1.1.5.6: the table's addresses are the ones the code uses"
                                                  : "game_native party 1.1.5.8: the table's addresses are the ones the code uses");
                if (!table_ok) skip = "the table does not match";
            }
            if (skip != nullptr) {
                std::printf("SKIP  game_native party %s: %s; the exe comparison did not run\n", b.name, skip);
                if (map != MAP_FAILED) munmap(map, img.size_of_image);
                continue;
            }
            auto stub = [&](std::uint64_t va, const void* target) {
                const std::uint64_t t = reinterpret_cast<std::uintptr_t>(target);
                at(va)[0] = 0x48;
                at(va)[1] = 0xB8;
                std::memcpy(at(va) + 2, &t, 8);
                at(va)[10] = 0xFF;
                at(va)[11] = 0xE0;
            };
            stub(b.party_get_skill, reinterpret_cast<const void*>(&Fake::get_skill));
            stub(b.party_is_night, reinterpret_cast<const void*>(&Fake::is_night));
            stub(b.party_execute_script, reinterpret_cast<const void*>(&Fake::exec));
            Fake::st().result_va = b.party_script_result;

            // The world: one buffer (game object, hash vector pages, attach table, troops, stacks,
            // the result array and count, a stack), so one copy holds it all.
            constexpr std::size_t kGame = 0;                        // 0x14000 bytes
            constexpr std::size_t kSlots = 0x14000;                 // 4 pages of 16 slots
            constexpr std::size_t kSlotBytes = 64 * 0x5810;
            constexpr std::size_t kPageTab = kSlots + kSlotBytes;   // 4 page pointers
            constexpr std::size_t kAttTab = kPageTab + 0x40;        // 2 page pointers
            constexpr std::size_t kAtt = kAttTab + 0x40;            // 32 entries of 0x98
            constexpr std::size_t kTroops = kAtt + 32 * 0x98;       // 8 troops of 0xA28
            constexpr std::size_t kStacks = kTroops + 8 * 0xA28;    // 64 parties x 4 stacks of 0x1C
            constexpr std::size_t kOut = kStacks + 64 * 4 * 0x1C;   // 64 ints
            constexpr std::size_t kCount = kOut + 0x100;
            constexpr std::size_t kStack = kCount + 0x40;           // 0x10000 bytes (the fakes run on it too)
            constexpr std::size_t kEntry = kStack + 0xF808;         // rsp + 8 is 16-aligned before the call
            constexpr std::size_t kWorld = kStack + 0x10000;
            static_assert(kStack % 16 == 0);
            std::vector<std::uint8_t> w0(kWorld), wx(kWorld);
            std::vector<std::uint8_t> world(kWorld + 64);
            std::uint8_t* const m = world.data() + (64 - reinterpret_cast<std::uintptr_t>(world.data()) % 64) % 64;
            const std::uint64_t base = reinterpret_cast<std::uintptr_t>(m);
            auto put32 = [&](std::size_t off, std::uint32_t v) { std::memcpy(m + off, &v, 4); };
            auto put64 = [&](std::size_t off, std::uint64_t v) { std::memcpy(m + off, &v, 8); };
            auto putf = [&](std::size_t off, float v) { std::memcpy(m + off, &v, 4); };
            std::uint64_t rng = b.name[6] == '6' ? 0x5EEDBA77E5000001ULL : 0x5EEDBA77E5000002ULL;
            auto next = [&] {
                rng ^= rng << 13U;
                rng ^= rng >> 7U;
                rng ^= rng << 17U;
                return rng;
            };
            const std::uint64_t hv = base + kGame + 0x4F8;
            Fake::st().hv = hv;
            std::size_t mismatches = 0, accepted = 0, full = 0, cases = 0, raw_bad = 0;
            for (int c = 0; c < 1200; ++c) {
                std::memset(m, 0, kWorld);
                for (std::size_t i = 0; i < 0x2717; ++i) put32(kGame + 0x4F8 + 8 * i, 0x80000000U);  // no id
                const bool crowd = next() % 4 == 0;  // everyone close and eligible: the 32 limit
                const std::int32_t n = static_cast<std::int32_t>(1 + next() % (crowd ? 64 : 40));
                for (int k = 0; k < 4; ++k) put64(kPageTab + 8 * k, base + kSlots + static_cast<std::uint64_t>(k) * 16 * 0x5810);
                for (int k = 0; k < 2; ++k) put64(kAttTab + 8 * k, base + kAtt + static_cast<std::uint64_t>(k) * 16 * 0x98);
                std::vector<std::int32_t> ids(n);
                std::int32_t end = 0;
                for (std::int32_t i = 0; i < n; ++i) {
                    ids[i] = next() % 4 == 0 ? 10007 + 13 * i + 1 : 2 * i + 1;
                    end = std::max(end, ids[i] + 1);
                }
                end += static_cast<std::int32_t>(next() % 3);
                // Ids below 10007 take their own entries first; the others probe for free ones.
                std::vector<std::int32_t> order(n);
                for (std::int32_t i = 0; i < n; ++i) order[i] = i;
                std::stable_partition(order.begin(), order.end(), [&](std::int32_t i) { return ids[i] < 10007; });
                for (const std::int32_t i : order) {
                    const std::int32_t id = ids[i];
                    std::int32_t h = id < 10007 ? id : id % 10007;
                    if (id >= 10007) {
                        std::int32_t key;
                        std::memcpy(&key, m + kGame + 0x4F8 + 8 * h, 4);
                        while (key != static_cast<std::int32_t>(0x80000000U)) {
                            h = (h + 0x4F) % 10007;
                            std::memcpy(&key, m + kGame + 0x4F8 + 8 * h, 4);
                        }
                    }
                    put32(kGame + 0x4F8 + 8 * h, static_cast<std::uint32_t>(id));
                    put32(kGame + 0x4F8 + 8 * h + 4, static_cast<std::uint32_t>(i));
                    const std::size_t p = kSlots + static_cast<std::size_t>(i) * 0x5810;
                    put32(p + 8, next() % 8 != 0 ? 1U : static_cast<std::uint32_t>(next() % 3 * 2));
                    put32(p + 0xC, static_cast<std::uint32_t>(id));
                    put32(p + 0x10, static_cast<std::uint32_t>(static_cast<std::int32_t>(next() % 14) - 1));
                    for (int k = 0; k < 3; ++k) {
                        const float span = crowd ? 4.0F : 40.0F;
                        float v = static_cast<float>(static_cast<std::int32_t>(next() % 4001) - 2000) / 2000.0F * span;
                        if (next() % 200 == 0) v = next() % 2 != 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
                        putf(p + 0xA8 + 4 * k, v);
                    }
                    const std::uint64_t r = next();
                    put32(p + 0x130, crowd || r % 3 != 0 ? (r % 11 == 0 ? 0xFFFFFFFEU : 0xFFFFFFFFU) : static_cast<std::uint32_t>(r % 32));
                    std::uint64_t flags = next() & 0xFFF0000000E0F000ULL;  // not the bits the search tests
                    if (!crowd) {
                        for (const std::uint64_t bit : {0x100ULL, 0x80000ULL, 0x1000000ULL, 0x400ULL}) flags |= next() % 8 == 0 ? bit : 0;
                    }
                    put64(p + 0x158, flags);
                    put64(p + 0x160, base + kStacks + static_cast<std::uint64_t>(i) * 4 * 0x1C);
                    put32(p + 0x178, static_cast<std::uint32_t>(static_cast<std::int32_t>(next() % 6) - 1));
                    for (int k = 0; k < 4; ++k) {
                        put32(kStacks + (static_cast<std::size_t>(i) * 4 + k) * 0x1C, static_cast<std::uint32_t>(next() % 60));
                        put32(kStacks + (static_cast<std::size_t>(i) * 4 + k) * 0x1C + 4, static_cast<std::uint32_t>(next() % 8));
                    }
                    put32(p + 0x1A8, crowd || next() % 5 != 0 ? static_cast<std::uint32_t>(-1 - static_cast<std::int32_t>(next() % 3))
                                                              : static_cast<std::uint32_t>(next() % 3));
                    put32(p + 0x200, !crowd && next() % 10 == 0 ? 8U : static_cast<std::uint32_t>(next() % 8));
                    put32(p + 0x5268, crowd ? 3U : static_cast<std::uint32_t>(next() % 16));
                }
                for (int k = 0; k < 32; ++k) {
                    const std::uint64_t r = next();
                    put32(kAtt + static_cast<std::size_t>(k) * 0x98 + 0x4C,
                          r % 4 == 0 ? static_cast<std::uint32_t>(-1 - static_cast<std::int32_t>(r % 3)) : r % 4 == 1 ? 99999U
                                                                                                         : static_cast<std::uint32_t>(ids[r % n]));
                }
                for (int k = 0; k < 8; ++k) put64(kTroops + static_cast<std::size_t>(k) * 0xA28 + 0x128, (next() % 4 == 0 ? 0x10U : 0U) | (next() % 3 == 0 ? 0x400U : 0U));
                put32(kGame + 0x418, static_cast<std::uint32_t>(ids[next() % n]));
                const float marks[4] = {0.0F, 1.0F, -1.0F, std::numeric_limits<float>::quiet_NaN()};
                putf(kGame + 0x13F78 + b.game_shift, marks[next() % 4]);
                put32(kGame + 0x13F7C + b.game_shift, static_cast<std::uint32_t>(next() % 2));
                put64(kGame + 0x13E30 + b.game_shift, base + kTroops);
                put64(kGame + 0x4E0, base + kAttTab);
                put32(kGame + 0x4F8 + 0x138BC, static_cast<std::uint32_t>(n));
                put64(kGame + 0x4F8 + 0x138D8, base + kPageTab);
                put32(kGame + 0x4F8 + 0x138F0, static_cast<std::uint32_t>(end));
                for (std::size_t k = 0; k < 0x100; k += 4) put32(kOut + k, 0xA5A5A5A5U);
                put32(kCount, 0x77777777U);
                for (std::size_t k = 0; k < 0x10000; k += 8) put64(kStack + k, next());
                const std::int32_t self_raw = static_cast<std::int32_t>(next() % static_cast<std::uint64_t>(n));
                const std::uint64_t self = base + kSlots + static_cast<std::uint64_t>(self_raw) * 0x5810;
                const bool night = next() % 2 != 0;
                const std::uint64_t r9 = next();
                const std::uint64_t salt = next();
                std::memcpy(at(b.party_game_slot), &base, 8);  // the game object is at the world's start
                const std::uint64_t result0 = next();
                std::memcpy(at(b.party_script_result), &result0, 8);
                std::memcpy(w0.data(), m, kWorld);

                Fake::st().log.clear();
                Fake::st().night = night;
                Fake::st().salt = salt;
                X86Call call{b.party_ai_collect, self, base + kOut, base + kCount, r9, base + kEntry + 8, 0, 0};
                run_x86(&call);
                std::memcpy(wx.data(), m, kWorld);
                const std::vector<std::int32_t> log_x = Fake::st().log;
                std::uint64_t result_x;
                std::memcpy(&result_x, at(b.party_script_result), 8);

                std::memcpy(m, w0.data(), kWorld);
                std::memcpy(at(b.party_script_result), &result0, 8);
                Fake::st().log.clear();
                FakeCalls calls;
                gn::ai_collect_possible_targets(calls, b, self, base + kOut, base + kCount, r9, base + kEntry);
                std::uint64_t result_n;
                std::memcpy(&result_n, at(b.party_script_result), 8);
                // The native version writes nothing below the entry rsp: the x86 frame there is dead.
                std::memcpy(m + kStack, wx.data() + kStack, kEntry + 8 - kStack);
                const bool ok = std::memcmp(m, wx.data(), kWorld) == 0 && log_x == Fake::st().log && result_x == result_n;
                ++cases;
                std::int32_t cnt;
                std::memcpy(&cnt, wx.data() + kCount, 4);
                accepted += cnt > 0 ? 1U : 0U;
                full += cnt == 0x20 ? 1U : 0U;
                if (!ok && ++mismatches <= 6) {
                    std::size_t i = 0;
                    while (i < kWorld && m[i] == wx[i]) ++i;
                    std::printf("MISMATCH game_native party %s case %d: first byte %zx (exe %02X native %02X), calls %zu/%zu, result %d\n", b.name, c,
                                i, i < kWorld ? wx[i] : 0, i < kWorld ? m[i] : 0, log_x.size(), Fake::st().log.size(),
                                result_x == result_n ? 1 : 0);
                }
                // getRawIndex on its own: ids in the table and absent ones.
                for (int k = 0; k < 8; ++k) {
                    const std::int32_t id = k < 4 ? ids[next() % n] : static_cast<std::int32_t>(next() % 30000);
                    X86Call rc{b.party_get_raw_index, hv, static_cast<std::uint32_t>(id), 0, 0, base + kEntry + 8, 0, 0};
                    run_x86(&rc);
                    if (rc.rax != static_cast<std::uint32_t>(gn::party_raw_index(hv, id))) ++raw_bad;
                }
            }
            std::printf("game_native party %s: %zu aiCollectPossibleTargets worlds (%zu found targets, %zu hit the 32 limit) compared "
                        "with the exe's x86 code: %zu mismatches; getRawIndex: %zu mismatches\n",
                        b.name, cases, accepted, full, mismatches, raw_bad);
            expect(mismatches == 0 && raw_bad == 0 && accepted > cases / 8 && full > 0,
                   b.name[6] == '6' ? "game_native party 1.1.5.6: native target search and getRawIndex match the exe byte for byte"
                                    : "game_native party 1.1.5.8: native target search and getRawIndex match the exe byte for byte");
            munmap(map, img.size_of_image);
        }
#else
        std::printf("SKIP  game_native party: the exe comparison runs on x86-64 Linux only\n");
#endif
    }
