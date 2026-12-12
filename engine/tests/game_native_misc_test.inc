    // game_native misc: mbTriggerManager::hasTrigger, rglIpo<rglQuaternion>::getKeyForTime and
    // rglCameraFrustum::cullBoundingBox of game_native_misc.h. Included by game_native_test.cpp inside
    // run_all(). CI: fixed cases whose results were captured from the exe run below. Local
    // (x86-64 Linux with the exe): the ORIGINAL bytes, mapped at the image base and run on the CPU,
    // against the native versions on random and edge inputs. An immediately called noinline lambda, so
    // the optimizer does not merge it into the enclosing test function.
    []() __attribute__((noinline)) {
        namespace gm = wse::recomp::game_native;
        auto va = [](const void* p) { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)); };
        auto fb = [](std::uint32_t u) {
            float f;
            std::memcpy(&f, &u, 4);
            return f;
        };
        [[maybe_unused]] auto bf = [](float f) {
            std::uint32_t u;
            std::memcpy(&u, &f, 4);
            return u;
        };
        constexpr std::uint64_t kRet = 0x140001234ULL;
        // A GuestFn called as from guest code: checks the return VA pop and the home slots the x86
        // prologue writes (`homes` = the registers it saves there, by gpr index; -1 = none).
        struct NativeCall {
            std::uint64_t rax = 0;
            std::uint64_t rsp = 0;  // at entry
            bool ok = false;
        };
        auto native_call = [&](GuestFn fn, std::uint64_t rcx, std::uint64_t rdx, std::uint64_t r8, std::uint64_t r9,
                               float xmm3, std::uint64_t rax_in, std::array<int, 3> homes) {
            alignas(16) std::uint64_t gs[6] = {0, kRet, 0x1111, 0x2222, 0x3333, 0x4444};
            CpuState st{};
            st.gpr[0] = rax_in;
            st.gpr[1] = rcx;
            st.gpr[2] = rdx;
            st.gpr[8] = r8;
            st.gpr[9] = r9;
            st.gpr[3] = 0xB0B0B0B0B0B0B003ULL;
            st.gpr[5] = 0xB0B0B0B0B0B0B005ULL;
            st.gpr[6] = 0xB0B0B0B0B0B0B006ULL;
            st.gpr[7] = 0xB0B0B0B0B0B0B007ULL;
            std::memcpy(st.xmm[3], &xmm3, 4);
            st.gpr[4] = va(&gs[1]);
            NativeCall r;
            r.rsp = st.gpr[4];
            fn(&st);
            r.rax = st.gpr[0];
            r.ok = st.rip == kRet && st.gpr[4] == va(&gs[2]) && gs[5] == 0x4444;
            const std::uint64_t untouched[3] = {0x1111, 0x2222, 0x3333};
            for (int k = 0; k < 3; ++k) {
                r.ok = r.ok && gs[2 + k] == (homes[k] < 0 ? untouched[k] : st.gpr[homes[k]]);
            }
            return r;
        };
        const std::array<int, 3> kTriggerHomes = {3, 5, 6};
        const std::array<int, 3> kIpoHomes = {3, 6, 7};
        const std::array<int, 3> kNoHomes = {-1, -1, -1};
        const float nan = std::numeric_limits<float>::quiet_NaN();

        // hasTrigger: trigger tables of 0x100-byte entries, m_checkInterval at +0.
        struct Triggers {
            std::vector<std::uint8_t> mem;
            std::uint64_t self[3] = {};  // int count, pointer, default timer
            void set(const std::vector<float>& xs, std::int32_t count) {
                mem.assign(xs.size() * 0x100U + 0x100U, 0xCD);
                for (std::size_t i = 0; i < xs.size(); ++i) {
                    std::memcpy(mem.data() + i * 0x100U, &xs[i], 4);
                }
                std::memcpy(&self[0], &count, 4);
                const std::uint64_t p = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem.data()));
                std::memcpy(&self[1], &p, 8);
            }
        };
        const std::vector<float> kTriggerTable = {-1.0F, 2.5F, fb(0x40200001U), -0.0F, 0.75F, -2.25F, 1e10F, -19.0F};
        struct TriggerCase {
            std::int32_t want;
            std::uint64_t rax;
        };
        const TriggerCase kTriggerCases[] = {{-1, 0xFFFFFF01ULL}, {2, 1},       {3, 1},          {0, 1},
                                             {1, 1},             {-2, 0xFFFFFF01ULL}, {INT32_MIN, 0x80000001ULL},
                                             {-19, 0xFFFFFF01ULL}, {4, 0xFFFFFF00ULL}, {-3, 0xFFFFFF00ULL}};
        // run(self, want, rax_in) -> rax
        auto trigger_fixed_ok = [&](auto&& run) {
            bool ok = true;
            Triggers tr;
            tr.set(kTriggerTable, static_cast<std::int32_t>(kTriggerTable.size()));
            for (const TriggerCase& c : kTriggerCases) {
                const std::uint64_t got = run(va(tr.self), c.want, 0x5555555555555555ULL);
                if (got != c.rax) {
                    ok = false;
                    std::printf("FAIL  game_native misc: hasTrigger(%d) gave %llx, want %llx\n", c.want,
                                static_cast<unsigned long long>(got), static_cast<unsigned long long>(c.rax));
                }
            }
            tr.set(kTriggerTable, 0);
            ok = ok && run(va(tr.self), 0, 0x123456789ABCDEF7ULL) == 0x123456789ABCDE00ULL;
            tr.set(kTriggerTable, -3);
            ok = ok && run(va(tr.self), 0, 0x123456789ABCDEF7ULL) == 0x123456789ABCDE00ULL;
            tr.set({nan, fb(0xFF800001U)}, 2);  // NaN entries truncate to 0x80000000
            ok = ok && run(va(tr.self), INT32_MIN, 0) == 0x80000001ULL && run(va(tr.self), 0, 0) == 0x80000000ULL;
            return ok;
        };

        // getKeyForTime: key frames (with 4 slack ints on each side) and the rglIpo header.
        struct Ipo {
            std::vector<std::int32_t> mem;
            std::uint64_t self[3] = {};  // +0 unused, +8 frames, +0x10 count
            void set(const std::vector<std::int32_t>& keys, std::int32_t count, std::int32_t slack) {
                mem.assign(keys.size() + 8U, slack);
                std::memcpy(mem.data() + 4, keys.data(), keys.size() * 4U);
                const std::uint64_t p = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(mem.data() + 4));
                std::memcpy(&self[1], &p, 8);
                std::memcpy(&self[2], &count, 4);
            }
        };
        struct IpoCase {
            std::vector<std::int32_t> keys;
            std::int32_t key_in;
            std::uint32_t t;
            std::int32_t key_out;
            std::uint32_t out;
            std::uint64_t rax;
        };
        const IpoCase kIpoCases[] = {
            {{0, 10, 20, 40}, 0, 0x40A00000U, 0, 0x3F000000U, 10},           // 5: the hint holds
            {{0, 10, 20, 40}, 0, 0x41700000U, 1, 0x3F000000U, 10},           // 15: the next key
            {{0, 10, 20, 40}, 2, 0x40A00000U, 0, 0x3F000000U, 10},           // 5 from key 2: the search
            {{0, 10, 20, 40}, -1, 0x42C80000U, 2, 0x3F800000U, 20},          // 100 clamps to 40
            {{0, 10, 20, 40}, 1, 0xC0A00000U, 0, 0x00000000U, 10},           // -5 clamps to 0: the previous key
            {{0, 10, 20, 40}, 1, 0x7FC00001U, 0, 0x7FC00001U, 10},           // a NaN time propagates
            {{0, 10, 20, 40}, 1, 0x7F800001U, 0, 0x7FC00001U, 10},           // a signalling NaN comes out quiet
            {{5, 5, 5, 5}, 0, 0x40A00000U, 2, 0xFFC00000U, 0},               // 0/0: the x86 default NaN
            {{7}, 0, 0x40400000U, 0, 0x00000000U, 2},                        // one key reads the next int (9)
            {{16777217, 16777219}, 5, 0x4B800001U, 0, 0x3F800000U, 2},       // cvtdq2ps rounding
        };
        // run(self, key*, out*, t) -> rax
        auto ipo_fixed_ok = [&](auto&& run) {
            bool ok = true;
            for (const IpoCase& c : kIpoCases) {
                Ipo ipo;
                ipo.set(c.keys, static_cast<std::int32_t>(c.keys.size()), 9);
                std::int32_t key = c.key_in;
                std::uint32_t out = 0xDEADBEEFU;
                const std::uint64_t rax = run(va(ipo.self), va(&key), va(&out), fb(c.t));
                if (key != c.key_out || out != c.out || rax != c.rax) {
                    ok = false;
                    std::printf("FAIL  game_native misc: getKeyForTime(key %d, t %08x) gave key %d out %08x rax %llx\n", c.key_in,
                                c.t, key, out, static_cast<unsigned long long>(rax));
                }
            }
            return ok;
        };

        // cullBoundingBox: a frustum (int count + 8 planes of 32 bytes), a box, a transform, a scale.
        struct Cull {
            alignas(16) float fr[1 + 8 * 8] = {};
            alignas(16) float box[16] = {};
            alignas(16) float xf[16] = {};
            alignas(16) float scale[4] = {};
            void count(std::int32_t n) { std::memcpy(&fr[0], &n, 4); }
            void plane(int i, float px, float py, float pz, float nx, float ny, float nz) {
                float* p = &fr[1 + 8 * i];
                p[0] = px;
                p[1] = py;
                p[2] = pz;
                p[4] = nx;
                p[5] = ny;
                p[6] = nz;
            }
            void unit_box(float sc) {
                const float b[13] = {-1, -1, -1, 0, 1, 1, 1, 0, 0, 0, 0, 0, 1.7320508F};
                std::memcpy(box, b, sizeof b);
                const float x[16] = {sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, 1};
                std::memcpy(xf, x, sizeof x);
                scale[0] = scale[1] = scale[2] = sc;
            }
        };
        // run(cull) -> rax, rsp_low_byte_masked: rax for the no-plane case is the entry rsp.
        enum : int { kNoPlane = -1 };
        struct CullCase {
            float sc;
            std::int32_t n;
            float pz[2];
            std::int32_t want;  // kNoPlane, or 0x100 + plane index (rejected / plane address), or 0/1 / 2 (past the planes)
        };
        const CullCase kCullCases[] = {
            {1, 0, {0, 0}, kNoPlane},
            {1, 1, {-10, 0}, 2},       // in front of the plane: true, rax past it
            {1, 1, {10, 0}, 0x100},    // behind: rejected
            {1, 1, {1.5F, 0}, 0},      // through the sphere, every corner behind: false
            {1, 1, {1, 0}, 1},         // a corner on the plane counts: true
            {1, 2, {-10, 1.5F}, 0},    // the second plane fails on the corners
            {1, 2, {1, 10}, 0x101},    // the second plane rejects before the corners
            {2, 1, {1.5F, 0}, 0},      // corners divided by the scale: false (true without it)
            {2, 1, {3, 0}, 0},
        };
        auto cull_fixed_ok = [&](auto&& run) {
            bool ok = true;
            for (const CullCase& c : kCullCases) {
                Cull k;
                k.unit_box(c.sc);
                k.count(c.n);
                for (int i = 0; i < c.n; ++i) {
                    k.plane(i, 0, 0, c.pz[i], 0, 0, 1);
                }
                std::uint64_t rsp = 0;
                const std::uint64_t rax = run(k, &rsp);
                std::uint64_t want = 0;
                if (c.want == kNoPlane) {
                    want = (rsp & ~0xFFULL) | 1U;
                } else if (c.want >= 0x100) {
                    want = (va(k.fr) + 0x1CU + 32U * static_cast<std::uint64_t>(c.want - 0x100)) & ~0xFFULL;
                } else if (c.want == 2) {
                    want = ((va(k.fr) + 0x1CU + 32U * static_cast<std::uint64_t>(c.n)) & ~0xFFULL) | 1U;
                } else {
                    want = static_cast<std::uint64_t>(c.want);
                }
                if (rax != want) {
                    ok = false;
                    std::printf("FAIL  game_native misc: cullBoundingBox(scale %g, %d planes, z %g %g) gave %llx, want %llx\n",
                                static_cast<double>(c.sc), c.n, static_cast<double>(c.pz[0]), static_cast<double>(c.pz[1]),
                                static_cast<unsigned long long>(rax), static_cast<unsigned long long>(want));
                }
            }
            return ok;
        };

        {
            bool calls_ok = true;
            const bool t_ok = trigger_fixed_ok([&](std::uint64_t self, std::int32_t want, std::uint64_t rax_in) {
                const NativeCall r = native_call(&gm::has_trigger_fn, self, static_cast<std::uint32_t>(want), 0, 0, 0, rax_in,
                                                 kTriggerHomes);
                calls_ok = calls_ok && r.ok;
                return r.rax;
            });
            const bool i_ok = ipo_fixed_ok([&](std::uint64_t self, std::uint64_t key, std::uint64_t out, float t) {
                const NativeCall r = native_call(&gm::ipo_get_key_for_time_fn, self, key, out, 0, t, 0, kIpoHomes);
                calls_ok = calls_ok && r.ok;
                return r.rax;
            });
            const bool c_ok = cull_fixed_ok([&](Cull& k, std::uint64_t* rsp) {
                const NativeCall r = native_call(&gm::cull_bounding_box_fn, va(k.fr), va(k.box), va(k.xf), va(k.scale), 0,
                                                 0, kNoHomes);
                calls_ok = calls_ok && r.ok;
                *rsp = r.rsp;
                return r.rax;
            });
            expect(t_ok && i_ok && c_ok && calls_ok,
                   "game_native misc: hasTrigger/getKeyForTime/cullBoundingBox give the results captured from the exe");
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
                    if (map != MAP_FAILED) {
                        munmap(map, img.size_of_image);
                    }
                    map = MAP_FAILED;
                    skip = "the image base is taken";
                } else if (!map_pe_sections(exe.data(), exe.size(), img, static_cast<std::uint8_t*>(map))) {
                    skip = "the sections did not map";
                }
            }
            auto at = [](std::uint64_t a) { return reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(a)); };
            constexpr std::uint64_t kFloorfNanPath = 0x1404D8D46ULL;  // floorf: the NaN branch that calls the CRT error handler
            constexpr std::uint64_t kHalf = 0x14057755CULL;           // 0.5f, hasTrigger's rounding threshold
            constexpr std::uint64_t kOne = 0x1405776ACULL;            // 1.0f, cullBoundingBox's least radius scale
            constexpr std::uint64_t kNegZero = 0x140577D98ULL;        // -0.0f, cullBoundingBox's corner threshold
            constexpr std::uint64_t kSignMask = 0x1405780C0ULL;       // the sign mask cullBoundingBox negates r with
            if (skip == nullptr) {
                static constexpr std::uint8_t kTriggerHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
                static constexpr std::uint8_t kIpoHead[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
                static constexpr std::uint8_t kCullHead[] = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56};
                static constexpr std::uint8_t kNanPath[] = {0xC7, 0x44, 0x24, 0x40, 0x01, 0x00, 0x00, 0x00};
                const std::uint32_t consts[4] = {0x3F000000U, 0x3F800000U, 0x80000000U, 0x80000000U};
                if (std::memcmp(at(gm::kHasTriggerVa), kTriggerHead, sizeof kTriggerHead) != 0 ||
                    std::memcmp(at(gm::kIpoQuatGetKeyForTimeVa), kIpoHead, sizeof kIpoHead) != 0 ||
                    std::memcmp(at(gm::kCullBoundingBoxVa), kCullHead, sizeof kCullHead) != 0 ||
                    std::memcmp(at(kFloorfNanPath), kNanPath, sizeof kNanPath) != 0 || std::memcmp(at(kHalf), &consts[0], 4) != 0 ||
                    std::memcmp(at(kOne), &consts[1], 4) != 0 || std::memcmp(at(kNegZero), &consts[2], 4) != 0 ||
                    std::memcmp(at(kSignMask), &consts[3], 4) != 0) {
                    skip = "a different exe build";
                }
            }
            if (skip != nullptr) {
                std::printf("SKIP  game_native misc: %s; the exe comparison did not run\n", skip);
            } else {
                // floorf's NaN path calls the CRT error handler (errno, Windows TLS): jump to its plain
                // return of the NaN instead. hasTrigger only truncates that NaN to 0x80000000 and
                // compares x - NaN, so any NaN gives the same result.
                at(kFloorfNanPath)[0] = 0xEB;
                at(kFloorfNanPath)[1] = 0x41;
                typedef std::uint64_t(__attribute__((ms_abi)) * TriggerFn)(std::uint64_t, std::int32_t);
                typedef std::uint64_t(__attribute__((ms_abi)) * IpoFn)(std::uint64_t, std::uint64_t, std::uint64_t, float);
                typedef std::uint64_t(__attribute__((ms_abi)) * CullFn)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
                const auto orig_trigger = reinterpret_cast<TriggerFn>(at(gm::kHasTriggerVa));
                const auto orig_ipo = reinterpret_cast<IpoFn>(at(gm::kIpoQuatGetKeyForTimeVa));
                const auto orig_cull = reinterpret_cast<CullFn>(at(gm::kCullBoundingBoxVa));
                expect(trigger_fixed_ok([&](std::uint64_t self, std::int32_t want, std::uint64_t rax_in) {
                           const std::uint64_t r = orig_trigger(self, want);
                           // With no trigger rax keeps its incoming bits: give the expected ones.
                           std::int32_t n = 0;
                           std::memcpy(&n, at(self), 4);
                           return n <= 0 ? (rax_in & ~0xFFULL) | (r & 0xFFU) : r;
                       }) && ipo_fixed_ok([&](std::uint64_t self, std::uint64_t key, std::uint64_t out, float t) {
                           return orig_ipo(self, key, out, t);
                       }) && cull_fixed_ok([&](Cull& k, std::uint64_t* rsp) {
                           const std::uint64_t r = orig_cull(va(k.fr), va(k.box), va(k.xf), va(k.scale));
                           *rsp = r;  // with no plane rax is the entry rsp
                           return r;
                       }),
                       "game_native misc: the exe's x86 code gives the results the CI pairs expect");

                std::uint64_t rng = 0x2545F4914F6CDD1DULL;
                auto next = [&] {
                    rng ^= rng << 13;
                    rng ^= rng >> 7;
                    rng ^= rng << 17;
                    return rng;
                };
                auto unif = [&](float lo, float hi) { return lo + (hi - lo) * static_cast<float>(next() >> 40) / 16777216.0F; };
                auto quarter = [&](float lo, float hi) { return std::floor(unif(lo, hi) * 4.0F) / 4.0F; };
                static constexpr std::uint32_t kEdge[] = {
                    0x00000000U, 0x80000000U, 0x3F800000U, 0xBF800000U, 0x00000001U, 0x80000001U, 0x007FFFFFU, 0x7F7FFFFFU,
                    0xFF7FFFFFU, 0x7F800000U, 0xFF800000U, 0x7FC00000U, 0xFFC00000U, 0x7F800001U, 0xFFA00005U, 0x4F000000U,
                    0xCF000000U, 0x4EFFFFFFU, 0xCF000001U, 0x3F7FFFFFU, 0xBF7FFFFFU, 0x4B000000U, 0xCB000000U, 0x4B7FFFFFU,
                    0x4B800000U, 0x3F000000U, 0x3F000001U, 0x3EFFFFFFU, 0xBF000000U, 0xBF000001U, 0xBEFFFFFFU};
                auto edge = [&] { return fb(kEdge[next() % (sizeof kEdge / 4)]); };

                // hasTrigger.
                std::size_t n_trigger = 0;
                std::size_t trigger_found = 0;
                std::size_t trigger_bad = 0;
                for (int trial = 0; trial < 60000; ++trial) {
                    const std::size_t len = next() % 9;
                    std::vector<float> xs(len);
                    for (float& x : xs) {
                        const float k = static_cast<float>(static_cast<std::int32_t>(next() % 201) - 100);
                        switch (next() % 8) {
                            case 0: x = edge(); break;
                            case 1: x = fb(static_cast<std::uint32_t>(next())); break;
                            case 2: x = k + 0.5F; break;
                            case 3: x = k + (next() % 2 == 0 ? fb(0x3F000001U) : fb(0x3EFFFFFFU)); break;
                            case 4: x = k; break;
                            case 5: x = unif(-3e9F, 3e9F); break;
                            default: x = k + unif(0, 1); break;
                        }
                    }
                    std::int32_t count = static_cast<std::int32_t>(len);
                    if (next() % 20 == 0) {
                        count = -static_cast<std::int32_t>(next() % 3);
                    }
                    Triggers tr;
                    tr.set(xs, count);
                    std::int32_t want = 0;
                    switch (next() % 4) {
                        case 0: want = static_cast<std::int32_t>(next() % 21) - 10; break;
                        case 1: want = next() % 2 == 0 ? INT32_MIN : INT32_MIN + 1; break;
                        default:  // the value of one entry
                            if (len > 0) {
                                const float x = xs[next() % len];
                                const float fl = std::floor(x);
                                want = gm::misc_detail::cvttss2si(fl) + ((x - fl) > 0.5F ? 1 : 0);
                            }
                            break;
                    }
                    const std::vector<std::uint8_t> mem0 = tr.mem;
                    const std::uint64_t self0[3] = {tr.self[0], tr.self[1], tr.self[2]};
                    const std::uint64_t exe_rax = orig_trigger(va(tr.self), want);
                    // With no trigger rax keeps its incoming bits: the native call gets the exe's.
                    const NativeCall r =
                        native_call(&gm::has_trigger_fn, va(tr.self), static_cast<std::uint32_t>(want), 0, 0, 0, exe_rax, kTriggerHomes);
                    ++n_trigger;
                    trigger_found += (exe_rax & 0xFFU) != 0 ? 1U : 0U;
                    if (!r.ok || r.rax != exe_rax || tr.mem != mem0 || std::memcmp(self0, tr.self, sizeof self0) != 0) {
                        if (++trigger_bad <= 5) {
                            std::printf("MISMATCH game_native misc: hasTrigger(count %d, want %d) exe %llx native %llx\n", count, want,
                                        static_cast<unsigned long long>(exe_rax), static_cast<unsigned long long>(r.rax));
                        }
                    }
                }

                // getKeyForTime.
                std::size_t n_ipo = 0;
                std::size_t ipo_bad = 0;
                for (int trial = 0; trial < 100000; ++trial) {
                    const std::size_t len = next() % 12 == 0 ? next() % 3 : 1 + next() % 24;
                    std::vector<std::int32_t> keys(len);
                    std::int32_t v = static_cast<std::int32_t>(next() % 200) - 100;
                    std::int32_t big = 16777216;
                    const int style = static_cast<int>(next() % 6);
                    for (std::int32_t& k : keys) {
                        switch (style) {
                            case 0: k = static_cast<std::int32_t>(next()); break;  // unsorted
                            case 1: v += static_cast<std::int32_t>(next() % 3); k = v; break;  // duplicates
                            case 2: big += static_cast<std::int32_t>(next() % 4); k = big; break;  // float rounding
                            default: v += 1 + static_cast<std::int32_t>(next() % 40); k = v; break;
                        }
                    }
                    Ipo ipo;
                    ipo.set(keys, static_cast<std::int32_t>(len), static_cast<std::int32_t>(next() % 1000) - 500);
                    std::int32_t key0 = 0;
                    switch (next() % 6) {
                        case 0: key0 = static_cast<std::int32_t>(next() % 5) - 2; break;
                        case 1: key0 = static_cast<std::int32_t>(len) - 2 + static_cast<std::int32_t>(next() % 4); break;
                        case 2: key0 = next() % 2 == 0 ? INT32_MIN : INT32_MAX; break;
                        default: key0 = len > 0 ? static_cast<std::int32_t>(next() % len) : 0; break;
                    }
                    const float lo = len > 0 ? static_cast<float>(keys.front()) : 0.0F;
                    const float hi = len > 0 ? static_cast<float>(keys.back()) : 1.0F;
                    float t = 0;
                    switch (next() % 6) {
                        case 0: t = edge(); break;
                        case 1: t = len > 0 ? static_cast<float>(keys[next() % len]) : 0.0F; break;
                        case 2: t = quarter(lo - 5, hi + 5); break;
                        case 3: t = fb(static_cast<std::uint32_t>(next())); break;
                        default: t = unif(lo - 2, hi + 2); break;
                    }
                    const std::vector<std::int32_t> mem0 = ipo.mem;
                    std::int32_t key_exe = key0;
                    std::int32_t key_nat = key0;
                    std::uint32_t out_exe = 0xDEADBEEFU;
                    std::uint32_t out_nat = 0xDEADBEEFU;
                    const std::uint64_t exe_rax = orig_ipo(va(ipo.self), va(&key_exe), va(&out_exe), t);
                    const NativeCall r = native_call(&gm::ipo_get_key_for_time_fn, va(ipo.self), va(&key_nat), va(&out_nat), 0, t, 0, kIpoHomes);
                    ++n_ipo;
                    if (!r.ok || r.rax != exe_rax || key_exe != key_nat || out_exe != out_nat || ipo.mem != mem0) {
                        if (++ipo_bad <= 5) {
                            std::printf("MISMATCH game_native misc: getKeyForTime(n %zu, key %d, t %08x) exe key %d out %08x rax %llx, "
                                        "native key %d out %08x rax %llx\n",
                                        len, key0, bf(t), key_exe, out_exe, static_cast<unsigned long long>(exe_rax), key_nat, out_nat,
                                        static_cast<unsigned long long>(r.rax));
                        }
                    }
                }

                // cullBoundingBox. Categories by the native rax: no plane, rejected, in front of all,
                // false on the corners, true on the corners.
                std::size_t n_cull = 0;
                std::size_t cull_bad = 0;
                std::size_t cat[5] = {};
                std::size_t touch_true = 0;
                std::size_t touch_n = 0;
                auto unit = [&](float* n3) {
                    for (;;) {
                        const float a = unif(-1, 1);
                        const float b = unif(-1, 1);
                        const float c = unif(-1, 1);
                        const float l = std::sqrt(a * a + b * b + c * c);
                        if (l > 0.1F && l <= 1.0F) {
                            n3[0] = a / l;
                            n3[1] = b / l;
                            n3[2] = c / l;
                            return;
                        }
                    }
                };
                for (int trial = 0; trial < 120000; ++trial) {
                    Cull k;
                    const bool lattice = next() % 3 == 0;
                    auto val = [&](float lo, float hi) { return lattice ? quarter(lo, hi) : unif(lo, hi); };
                    for (int a = 0; a < 3; ++a) {
                        const float m0 = val(-10, 10);
                        k.box[a] = m0;
                        k.box[4 + a] = m0 + val(0, 6);
                        k.box[8 + a] = (k.box[a] + k.box[4 + a]) * 0.5F;
                    }
                    const float half_diag = 0.5F * std::sqrt((k.box[4] - k.box[0]) * (k.box[4] - k.box[0]) +
                                                             (k.box[5] - k.box[1]) * (k.box[5] - k.box[1]) +
                                                             (k.box[6] - k.box[2]) * (k.box[6] - k.box[2]));
                    k.box[12] = half_diag;
                    // A rotation (random unit axes, not orthogonal on purpose half the time) times a scale.
                    for (int a = 0; a < 3; ++a) {
                        k.scale[a] = next() % 4 == 0 ? 1.0F : val(0.25F, 4);
                    }
                    for (int row = 0; row < 3; ++row) {
                        float u[3];
                        if (lattice) {
                            u[0] = u[1] = u[2] = 0;
                            u[row] = next() % 2 == 0 ? 1.0F : -1.0F;
                        } else {
                            unit(u);
                        }
                        for (int c = 0; c < 3; ++c) {
                            k.xf[4 * row + c] = u[c] * k.scale[row];
                        }
                        k.xf[4 * row + 3] = 0;
                    }
                    for (int c = 0; c < 3; ++c) {
                        k.xf[12 + c] = val(-20, 20);
                    }
                    k.xf[15] = 1;
                    switch (next() % 16) {  // edge values
                        case 0: k.scale[next() % 3] = edge(); break;
                        case 1: k.box[12] = edge(); break;
                        case 2: k.box[next() % 12] = edge(); break;
                        case 3: k.xf[next() % 16] = edge(); break;
                        case 4: k.scale[next() % 3] = 0.0F; break;
                        case 5: k.box[12] = 0.0F; break;
                        default: break;
                    }
                    // The native center and corners, for planes through them (the exact ties).
                    const float* s = k.xf;
                    const float c0 = k.box[8];
                    const float c1 = k.box[9];
                    const float c2 = k.box[10];
                    float w[3];
                    for (int a = 0; a < 3; ++a) {
                        w[a] = (c2 * s[8 + a] + (c0 * s[a] + c1 * s[4 + a])) + s[12 + a];
                    }
                    float q[8][3];
                    for (int c = 0; c < 8; ++c) {
                        const float x = k.box[(c & 1) != 0 ? 4 : 0];
                        const float y = k.box[(c & 2) != 0 ? 5 : 1];
                        const float z = k.box[(c & 4) != 0 ? 6 : 2];
                        for (int a = 0; a < 3; ++a) {
                            q[c][a] = ((s[a] / k.scale[0] * x + s[4 + a] / k.scale[1] * y) + s[8 + a] / k.scale[2] * z) + s[12 + a];
                        }
                    }
                    const std::int32_t n = next() % 25 == 0 ? -static_cast<std::int32_t>(next() % 2) : 1 + static_cast<std::int32_t>(next() % 6);
                    k.count(n);
                    const int mode = static_cast<int>(next() % 4);
                    bool touch = false;
                    for (int i = 0; i < (n > 0 ? n : 0); ++i) {
                        float nv[3];
                        unit(nv);
                        if (lattice && next() % 2 == 0) {
                            nv[0] = nv[1] = nv[2] = 0;
                            nv[next() % 3] = next() % 2 == 0 ? 1.0F : -1.0F;
                        }
                        float p[3];
                        if (mode == 0 && i == 0) {  // through the corner furthest along n: e = 0 exactly
                            int best = 0;
                            float best_e = -std::numeric_limits<float>::infinity();
                            for (int c = 0; c < 8; ++c) {
                                const float e = q[c][0] * nv[0] + q[c][1] * nv[1] + q[c][2] * nv[2];
                                if (e > best_e) {
                                    best_e = e;
                                    best = c;
                                }
                            }
                            p[0] = q[best][0];
                            p[1] = q[best][1];
                            p[2] = q[best][2];
                            touch = true;
                        } else if (mode == 1 && i == 0) {  // through the center: d = 0
                            p[0] = w[0];
                            p[1] = w[1];
                            p[2] = w[2];
                            if (next() % 2 == 0) {
                                k.box[12] = 0.0F;
                            }
                        } else {  // near the box: a random offset from the center along n
                            const float off = val(-1.5F, 1.5F) * (half_diag > 0 ? half_diag : 1.0F);
                            for (int a = 0; a < 3; ++a) {
                                p[a] = w[a] + nv[a] * off;
                            }
                        }
                        if (mode == 0 && i > 0) {  // the other planes well in front
                            for (int a = 0; a < 3; ++a) {
                                p[a] = w[a] - nv[a] * 1e4F;
                            }
                        }
                        k.plane(i, p[0], p[1], p[2], nv[0], nv[1], nv[2]);
                    }
                    Cull before = k;
                    const std::uint64_t exe_rax = orig_cull(va(k.fr), va(k.box), va(k.xf), va(k.scale));
                    const NativeCall r = native_call(&gm::cull_bounding_box_fn, va(k.fr), va(k.box), va(k.xf), va(k.scale), 0, 0, kNoHomes);
                    ++n_cull;
                    bool same = r.ok && std::memcmp(before.fr, k.fr, sizeof k.fr) == 0 && std::memcmp(before.box, k.box, sizeof k.box) == 0 &&
                                std::memcmp(before.xf, k.xf, sizeof k.xf) == 0 && std::memcmp(before.scale, k.scale, sizeof k.scale) == 0;
                    if (n <= 0) {  // rax is the entry rsp: the low byte, and the native rsp
                        same = same && (exe_rax & 0xFFU) == 1U && r.rax == ((r.rsp & ~0xFFULL) | 1U);
                        ++cat[0];
                    } else {
                        same = same && r.rax == exe_rax;
                        const std::uint64_t fr = va(k.fr);
                        if ((r.rax & 0xFFU) == 0 && r.rax >= (fr & ~0xFFULL) && r.rax != 0) {
                            ++cat[1];
                        } else if (r.rax > 1) {
                            ++cat[2];
                        } else {
                            ++cat[3 + static_cast<int>(r.rax)];
                        }
                    }
                    if (touch) {
                        ++touch_n;
                        touch_true += exe_rax == 1 ? 1U : 0U;
                    }
                    if (!same) {
                        if (++cull_bad <= 5) {
                            std::printf("MISMATCH game_native misc: cullBoundingBox(trial %d, %d planes) exe %llx native %llx\n", trial, n,
                                        static_cast<unsigned long long>(exe_rax), static_cast<unsigned long long>(r.rax));
                        }
                    }
                }
                std::printf("game_native misc: %zu hasTrigger (%zu true) + %zu getKeyForTime + %zu cullBoundingBox inputs compared "
                            "with the exe's x86 code: %zu + %zu + %zu mismatches\n",
                            n_trigger, trigger_found, n_ipo, n_cull, trigger_bad, ipo_bad, cull_bad);
                std::printf("game_native misc: cullBoundingBox no plane %zu, rejected %zu, in front %zu, corners false %zu, corners true "
                            "%zu; planes through a corner %zu (%zu true)\n",
                            cat[0], cat[1], cat[2], cat[3], cat[4], touch_n, touch_true);
                expect(trigger_bad == 0 && ipo_bad == 0 && cull_bad == 0,
                       "game_native misc: native hasTrigger/getKeyForTime/cullBoundingBox match the exe bit for bit");
                expect(trigger_found > n_trigger / 5 && cat[1] > 1000 && cat[2] > 1000 && cat[3] > 1000 && cat[4] > 1000,
                       "game_native misc: the random inputs reach every exit of the three functions");
            }
            if (map != MAP_FAILED) {
                munmap(map, img.size_of_image);
            }
        }
#else
        std::printf("SKIP  game_native misc: the exe comparison runs on x86-64 Linux only\n");
#endif
    }();
