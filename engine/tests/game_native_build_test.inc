    // game_build (game_build.h): the builds are told apart by their headers, and the 1.1.5.8 table
    // is checked against that exe. The functions the host versions replace were compared between the
    // two builds instruction by instruction with addresses masked (2026-12-13): the same, apart from
    // hasTrigger and endBatch. So here: the addresses the host code reads are the ones the 1.1.5.8
    // code itself uses, the tables hold the same bytes as in 1.1.5.6, and the 1.1.5.8 hasTrigger
    // (its original bytes on this CPU) gives what `has_trigger_range` gives.
    {
        namespace gb = wse::recomp::game_build;
        namespace gm = wse::recomp::game_native;
        expect(gb::find(0x6AF97C73U, 0x7DB000U) == &gb::kV1156 && gb::find(0x6B1A8927U, 0x7F5000U) == &gb::kV1158 &&
                   gb::find(0x6B1A8927U, 0x7DB000U) == nullptr && gb::find_in_image(nullptr, 0) == nullptr,
               "game_build: a build is found by its TimeDateStamp and SizeOfImage only");
        expect(&gb::current() == &gb::kV1156, "game_build: 1.1.5.6 until startup sets the build");
        expect(gb::kV1156.ret_quad_capsule_to_segment() == 0x14025FA9DULL && gb::kV1156.ret_segment_to_orthonormalize() == 0x14025EBBCULL &&
                   gb::kV1156.ret_orthonormalize_to_normalize1() == 0x1402B6740ULL &&
                   gb::kV1156.ret_orthonormalize_to_normalize2() == 0x1402B67B7ULL,
               "game_build: the 1.1.5.6 return addresses are the ones its collision code pushes");
        expect(gb::kV1156.rgl_perlin == gm::kRglPerlinVa && gb::kV1156.perlin_perm == gm::kPerlinPermVa &&
                   gb::kV1156.perlin_grad == gm::kPerlinGradVa && gb::kV1156.quad_grid_slot == gm::kQuadGridSlotVa &&
                   gb::kV1156.has_trigger == gm::kHasTriggerVa && gb::kV1156.vec4_zero == gm::kRglVector4ZeroVa &&
                   gb::kV1156.get_min_bound == gm::kGetMinBoundVa && gb::kV1156.get_max_bound == gm::kGetMaxBoundVa,
               "game_build: the 1.1.5.6 table matches the constants the 1.1.5.6 comparisons use");

        // has_trigger_range on fixed cases: (id - 0.5, id + 0.5], NaN never, rax walks the array.
        {
            alignas(16) static std::uint8_t trig[4 * 0x100];
            std::memset(trig, 0, sizeof trig);
            const float iv[4] = {2.5F, 3.49F, std::numeric_limits<float>::quiet_NaN(), 7.0F};
            for (int k = 0; k < 4; ++k) std::memcpy(trig + 0x100 * k, &iv[k], 4);
            std::uint8_t mgr[16] = {};
            const std::int32_t n = 4;
            const std::uint64_t base = reinterpret_cast<std::uintptr_t>(trig);
            std::memcpy(mgr, &n, 4);
            std::memcpy(mgr + 8, &base, 8);
            const std::uint64_t m = reinterpret_cast<std::uintptr_t>(mgr);
            expect(gm::has_trigger_range(m, 2, 0) == ((base & ~0xFFULL) | 1U) &&       // 2.5 is in (1.5, 2.5]
                       gm::has_trigger_range(m, 3, 0) == (((base + 0x100) & ~0xFFULL) | 1U) &&  // 3.49
                       gm::has_trigger_range(m, 7, 0) == (((base + 0x300) & ~0xFFULL) | 1U) &&
                       gm::has_trigger_range(m, 4, 0) == ((base + 0x400) & ~0xFFULL),
                   "game_native hasTrigger 1.1.5.8: the range test and the rax it leaves");
            const std::int32_t zero = 0;
            std::memcpy(mgr, &zero, 4);
            expect(gm::has_trigger_range(m, 2, 0x12345678ABULL) == 0x1234567800ULL,
                   "game_native hasTrigger 1.1.5.8: no triggers keeps rax with al = 0");
        }
#if defined(__x86_64__) && defined(__linux__)
        {
            auto load = [](const std::string& path, std::vector<std::uint8_t>& out) {
                std::ifstream in(path, std::ios::binary);
                if (!in) return false;
                out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                return !out.empty();
            };
            std::vector<std::uint8_t> old_file;
            std::vector<std::uint8_t> new_file;
            std::string old_path = "/mnt/c/GOG Games/Mount and Blade - Warband/mb_warband_wse2_x64.exe";
            if (const char* root = std::getenv("WSE_WARBAND_ROOT"); root != nullptr) old_path = std::string(root) + "/mb_warband_wse2_x64.exe";
            const char* new_path = std::getenv("WSE_WARBAND_EXE_1158");
            const bool have_old = load(old_path, old_file) && gb::find_in_image(old_file.data(), old_file.size()) == &gb::kV1156;
            const bool have_new = new_path != nullptr && load(new_path, new_file);
            if (!have_new) {
                std::printf("SKIP  game_build: no 1.1.5.8 exe (WSE_WARBAND_EXE_1158); its checks did not run\n");
            } else {
                expect(gb::find_in_image(new_file.data(), new_file.size()) == &gb::kV1158, "game_build: the 1.1.5.8 exe is found as 1.1.5.8");
                PeImage img;
                std::string err;
                const bool parsed = parse_pe(new_file.data(), new_file.size(), img, &err) && img.image_base == 0x140000000ULL;
                expect(parsed, "game_build: the 1.1.5.8 exe parses");
                void* map = parsed ? mmap(nullptr, img.size_of_image, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
                                   : MAP_FAILED;
                if (map != MAP_FAILED && map_pe_sections(new_file.data(), new_file.size(), img, static_cast<std::uint8_t*>(map))) {
                    auto* const mem = static_cast<std::uint8_t*>(map);
                    const gb::Build& b = gb::kV1158;
                    auto at = [&](std::uint64_t va) { return mem + (va - img.image_base); };
                    auto rd32 = [&](std::uint64_t va) {
                        std::int32_t v;
                        std::memcpy(&v, at(va), 4);
                        return v;
                    };
                    // A call at `ret - 5` that goes to `target`.
                    auto calls = [&](std::uint64_t ret, std::uint64_t target) {
                        return *at(ret - 5) == 0xE8 && ret + static_cast<std::uint64_t>(static_cast<std::int64_t>(rd32(ret - 4))) == target;
                    };
                    expect(calls(b.ret_quad_capsule_to_segment(), b.shortest_segment) &&
                               calls(b.ret_segment_to_orthonormalize(), b.orthonormalize) &&
                               calls(b.ret_orthonormalize_to_normalize1(), b.vec4_normalize) &&
                               calls(b.ret_orthonormalize_to_normalize2(), b.vec4_normalize),
                           "game_build 1.1.5.8: the collision code's inner calls return where the host versions say");
                    // getQuadAtPosition +0x5D: mov r11, [rip + disp32] (4C 8B 1D), the grid slot.
                    const std::uint64_t q = b.get_quad_at_position + 0x5D;
                    expect(at(q)[0] == 0x4C && at(q)[1] == 0x8B && at(q)[2] == 0x1D &&
                               q + 7 + static_cast<std::uint64_t>(static_cast<std::int64_t>(rd32(q + 3))) == b.quad_grid_slot,
                           "game_build 1.1.5.8: getQuadAtPosition reads the grid slot the host version reads");
                    // rglPerlin +0xB1: movzx ecx, byte [rax + r14 + disp32] with r14 = the image base.
                    const std::uint64_t pz = b.rgl_perlin + 0xB1;
                    expect(at(pz)[0] == 0x42 && at(pz)[1] == 0x0F && at(pz)[2] == 0xB6 &&
                               img.image_base + static_cast<std::uint64_t>(rd32(pz + 5)) == b.perlin_perm,
                           "game_build 1.1.5.8: rglPerlin reads the permutation the host version reads");
                    // endBatch (0x14025FF50 in 1.1.5.8) +4: mov edx, [rip + disp32] (8B 15), m_tasksUnreleased.
                    const std::uint64_t eb = 0x14025FF50ULL + 4;
                    expect(at(eb)[0] == 0x8B && at(eb)[1] == 0x15 &&
                               eb + 6 + static_cast<std::uint64_t>(static_cast<std::int64_t>(rd32(eb + 2))) == b.task_pool + b.pool_unreleased_off,
                           "game_build 1.1.5.8: endBatch reads m_tasksUnreleased where the replacement does");
                    // getMinBound / getMaxBound: lea rax, [rcx + 0x38 / 0x48]; ret.
                    static constexpr std::uint8_t kMin[] = {0x48, 0x8D, 0x41, 0x38, 0xC3};
                    static constexpr std::uint8_t kMax[] = {0x48, 0x8D, 0x41, 0x48, 0xC3};
                    expect(std::memcmp(at(b.get_min_bound), kMin, 5) == 0 && std::memcmp(at(b.get_max_bound), kMax, 5) == 0,
                           "game_build 1.1.5.8: getMinBound / getMaxBound are where the table says");
                    // vec4_zero is zero-initialised data (the static initialiser writes zeros).
                    static constexpr std::uint8_t kZero16[16] = {};
                    expect(std::memcmp(at(b.vec4_zero), kZero16, 16) == 0, "game_build 1.1.5.8: rglVector4::Zero is in zeroed data");
                    if (have_old) {
                        PeImage oimg;
                        std::vector<std::uint8_t> omem;
                        if (parse_pe(old_file.data(), old_file.size(), oimg, &err)) {
                            omem.assign(oimg.size_of_image, 0);
                            if (map_pe_sections(old_file.data(), old_file.size(), oimg, omem.data())) {
                                auto oat = [&](std::uint64_t va) { return omem.data() + (va - oimg.image_base); };
                                expect(std::memcmp(at(b.perlin_perm), oat(gb::kV1156.perlin_perm), 256) == 0 &&
                                           std::memcmp(at(b.perlin_grad), oat(gb::kV1156.perlin_grad), 256 * 12) == 0,
                                       "game_build 1.1.5.8: the Perlin tables hold the same bytes as in 1.1.5.6");
                            }
                        }
                    } else {
                        std::printf("SKIP  game_build: no 1.1.5.6 exe; the Perlin table comparison did not run\n");
                    }
                    // The original 1.1.5.8 hasTrigger against has_trigger_range: random intervals near
                    // the ids, NaN, infinities, and large values.
                    static constexpr std::uint8_t kHead1158[] = {0x4C, 0x63, 0x01, 0x66, 0x0F, 0x6E, 0xCA};
                    expect(std::memcmp(at(b.has_trigger), kHead1158, sizeof kHead1158) == 0, "game_build 1.1.5.8: hasTrigger is where the table says");
                    typedef std::uint64_t(__attribute__((ms_abi)) * TriggerFn)(std::uint64_t, std::int32_t);
                    const auto orig = reinterpret_cast<TriggerFn>(at(b.has_trigger));
                    std::mt19937 rng(1158);
                    alignas(16) static std::uint8_t trig[8 * 0x100];
                    std::uint8_t mgr[16] = {};
                    const std::uint64_t tb = reinterpret_cast<std::uintptr_t>(trig);
                    std::memcpy(mgr + 8, &tb, 8);
                    const std::uint64_t m = reinterpret_cast<std::uintptr_t>(mgr);
                    const float specials[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                                              -std::numeric_limits<float>::infinity(), 16777216.0F, 16777217.0F, -0.0F, 0.5F, -0.5F,
                                              2147483648.0F, -2147483648.0F};
                    int bad = 0;
                    for (int round = 0; round < 200000; ++round) {
                        const std::int32_t count = static_cast<std::int32_t>(rng() % 9) - 1;
                        std::memcpy(mgr, &count, 4);
                        const std::int32_t want = (rng() % 8 == 0) ? static_cast<std::int32_t>(rng()) : static_cast<std::int32_t>(rng() % 64) - 8;
                        for (int k = 0; k < 8; ++k) {
                            float v;
                            const unsigned pick = rng() % 10;
                            if (pick == 0) v = specials[rng() % (sizeof specials / sizeof specials[0])];
                            else if (pick == 1) v = static_cast<float>(want) + ((rng() & 1) ? 0.5F : -0.5F);
                            else if (pick == 2) { const std::uint32_t u = rng(); std::memcpy(&v, &u, 4); }
                            else v = static_cast<float>(want) + (static_cast<float>(static_cast<std::int32_t>(rng() % 4001) - 2000) / 1000.0F);
                            std::memcpy(trig + 0x100 * k, &v, 4);
                        }
                        const std::uint64_t got = gm::has_trigger_range(m, want, 0);
                        const std::uint64_t ref = orig(m, want);
                        // With no trigger the x86 code leaves the caller's rax: compare al only.
                        if (count <= 0 ? (got & 0xFFU) != (ref & 0xFFU) : got != ref) ++bad;
                    }
                    expect(bad == 0, "game_native hasTrigger 1.1.5.8: the original bytes and has_trigger_range agree on 200000 inputs");
                }
                if (map != MAP_FAILED) munmap(map, img.size_of_image);
            }
        }
#endif
    }
