// Which WSE2 x64 exe is running, and the addresses and layouts that differ between the builds the
// host code knows. The host versions of game functions (game_native_*.h), the task-pool endBatch
// replacement (script_telemetry.h) and the script fast path read data at fixed addresses or
// offsets; those are only right for the builds listed here. An exe that is not listed runs every
// game function translated (see `r4_startup.cpp`), so a later WSE2 update still plays, only slower.
//
// A build is told apart by its PE header (TimeDateStamp and SizeOfImage). The values come from
// each build's own PDB and disassembly (2026-12-13):
//   1.1.5.6: TimeDateStamp 0x6AF97C73, SizeOfImage 0x7DB000.
//   1.1.5.8: TimeDateStamp 0x6B1A8927, SizeOfImage 0x7F5000. The functions the host versions
//     replace have the same instructions as in 1.1.5.6 (only addresses moved), apart from
//     `mbTriggerManager::hasTrigger` (a range test instead of rounding, `has_trigger_range`) and
//     `rglAsyncTaskPool::endBatch` (`m_tasksUnreleased`: addTask now wakes the workers in eights
//     and endBatch releases the rest first, so every later field moved by 4).
//   1.1.5.9: TimeDateStamp 0x6B2F8052, SizeOfImage 0x859000 (2026-12-28). Every replaced function was
//     compared with 1.1.5.8's instruction by instruction. The ones that differ: `hasTrigger` (keeps
//     one bit per special interval in the manager; the answers are the same), the task pool (a batch
//     belongs to the thread that starts it, `pool_owner`), and mbGame's lists from the troops on
//     (0x40 further, `game_shift`). What drawing changed is in game_native_opt.h.

#pragma once

#include <cstdint>
#include <cstring>

namespace wse::recomp {
struct CpuState;
}

namespace wse::recomp::game_build {

struct Build {
    const char* name;
    std::uint32_t pe_timestamp;
    std::uint32_t size_of_image;

    // Functions (the PDB names these; tests call the original bytes at them).
    std::uint64_t rgl_perlin;
    std::uint64_t rgl_perlin_octave;
    std::uint64_t get_quad_at_position;
    std::uint64_t quad_contains;
    std::uint64_t has_trigger;
    std::uint64_t ipo_quat_get_key_for_time;
    std::uint64_t cull_bounding_box;
    std::uint64_t transform_to_parent;
    std::uint64_t transform_rotation_to_parent;
    std::uint64_t get_skinning_transform;
    std::uint64_t shortest_segment;
    std::uint64_t quad_capsule;
    std::uint64_t orthonormalize;
    std::uint64_t vec4_normalize;
    std::uint64_t get_min_bound;  // rglBodyPart::getMinBound
    std::uint64_t get_max_bound;  // rglBodyPart::getMaxBound

    // Data the host versions read.
    std::uint64_t perlin_perm;     // 256 bytes, a permutation of 0..255 (rglPerlin's table)
    std::uint64_t perlin_grad;     // 256 gradients of 3 floats
    std::uint64_t quad_grid_slot;  // the global holding the map's quad grid pointer
    std::uint64_t vec4_zero;       // ?Zero@rglVector4@@2V1@B

    // hasTrigger: false = round the check interval to the nearest int (1.1.5.6), true = the
    // interval lies in (id - 0.5, id + 0.5] (1.1.5.8).
    bool has_trigger_range;

    // rglAsyncTaskPool (g_taskPool): field offsets. unreleased_off 0 = no such field.
    std::uint64_t task_pool;
    std::uint64_t pool_unreleased_off;
    std::uint64_t pool_started_off;
    std::uint64_t pool_completed_off;
    std::uint64_t pool_in_batch_off;
    std::uint64_t pool_span;
    // What +pool_in_batch_off holds: false = a byte, 1 in a batch; true = the id of the thread whose
    // batch it is, 0 for none (1.1.5.9). Another thread's addTask then runs its task at once and its
    // endBatch does nothing.
    bool pool_owner;

    // mbParty::aiCollectPossibleTargets (game_native_party.h): the function, its callees, the
    // globals and .rdata constants it reads.
    std::uint64_t party_ai_collect;
    std::uint64_t party_get_raw_index;     // rglHashVector<mbParty>::getRawIndex
    std::uint64_t party_is_valid;          // mbGame::isValidParty
    std::uint64_t party_detectability;     // mbParty::getDetectability
    std::uint64_t party_get_skill;         // mbParty::getSkill
    std::uint64_t party_is_night;          // mbGame::isNight
    std::uint64_t party_execute_script;    // mbGame::executeMappedScript(int, int, int)
    std::uint64_t party_game_slot;         // the global mbGame*
    std::uint64_t party_script_result;     // the script result global (an int64)
    std::uint64_t party_k_skill;           // 0.1
    std::uint64_t party_k_one;             // 1.0
    std::uint64_t party_k_range;           // 6.5
    std::uint64_t party_k_night;           // 0.5
    std::uint64_t party_k_det_big;         // 3.0
    std::uint64_t party_k_det_scale;       // 0.02
    std::uint64_t party_k_det_add;         // 0.4

    std::uint64_t game_shift;             // mbGame's fields from the troop list (+0x13E30) on
    std::uint64_t mission_template_size;  // sizeof(mbMissionTemplate)
    std::uint64_t capsule_capsule_off;    // rglCheckCapsuleCapsuleIntersection - shortest_segment
    std::uint64_t open_windows;           // mbGameScreen::m_openWindows, after the window slots (39 since 1.1.5.9)

    // Return addresses the inner calls of the collision functions push (x86 frames reproduced):
    // the call sites are at the same offsets in every build.
    std::uint64_t ret_quad_capsule_to_segment() const { return quad_capsule + 0x38D; }
    std::uint64_t ret_capsules_to_segment() const { return shortest_segment + capsule_capsule_off + 0x55; }
    std::uint64_t ret_segment_to_orthonormalize() const { return shortest_segment + 0x21C; }
    std::uint64_t ret_orthonormalize_to_normalize1() const { return orthonormalize + 0x20; }
    std::uint64_t ret_orthonormalize_to_normalize2() const { return orthonormalize + 0x97; }
};

inline constexpr Build kV1156{
    "1.1.5.6", 0x6AF97C73U, 0x7DB000U,
    0x1402CB890ULL, 0x1402CB710ULL, 0x1400DCE80ULL, 0x1402D5E40ULL, 0x140245100ULL, 0x1401035E0ULL,
    0x140259A20ULL, 0x1402B7330ULL, 0x1402B7680ULL, 0x140258980ULL, 0x14025E9A0ULL, 0x14025F710ULL,
    0x1402B6720ULL, 0x1403197D0ULL, 0x140258680ULL, 0x140258690ULL,
    0x140619970ULL, 0x140618D70ULL, 0x140668888ULL, 0x140735C00ULL,
    false,
    0x1406251E0ULL, 0, 0x7C, 0x80, 0x84, 0x88, false,
    0x1401C1460ULL, 0x140085710ULL, 0x1400DC800ULL, 0x1401C2FD0ULL, 0x1401BB220ULL, 0x1400DC230ULL, 0x1400DBFD0ULL,
    0x140620070ULL, 0x140663BE0ULL,
    0x140577390ULL, 0x1405776ACULL, 0x1406183D8ULL, 0x14057755CULL, 0x1405778E8ULL, 0x1405772D4ULL, 0x140577500ULL,
    0, 0x108, 0x1B20, 0x130};

inline constexpr Build kV1158{
    "1.1.5.8", 0x6B1A8927U, 0x7F5000U,
    0x1402E1830ULL, 0x1402E16B0ULL, 0x1400E0F70ULL, 0x1402F1270ULL, 0x14024CFD0ULL, 0x140107C30ULL,
    0x140261970ULL, 0x1402CD2D0ULL, 0x1402CD620ULL, 0x1402608D0ULL, 0x140272FA0ULL, 0x140273D10ULL,
    0x1402CC6C0ULL, 0x140335060ULL, 0x1402605D0ULL, 0x1402605E0ULL,
    0x1406319A0ULL, 0x140630DA0ULL, 0x140680B38ULL, 0x14074DF28ULL,
    true,
    0x14063D340ULL, 0x7C, 0x80, 0x84, 0x88, 0x90, false,
    0x1401C79E0ULL, 0x1400861E0ULL, 0x1400E08F0ULL, 0x1401C9550ULL, 0x1401C17A0ULL, 0x1400E0320ULL, 0x1400E00C0ULL,
    0x1406381A0ULL, 0x14067BE90ULL,
    0x14058CE44ULL, 0x14058D164ULL, 0x140630454ULL, 0x14058D010ULL, 0x14058D3B8ULL, 0x14058CD88ULL, 0x14058CFB0ULL,
    0, 0x108, 0x1B20, 0x130};

inline constexpr Build kV1159{
    "1.1.5.9", 0x6B2F8052U, 0x859000U,
    0x140325680ULL, 0x140325500ULL, 0x14010E320ULL, 0x1403350C0ULL, 0x14028AE50ULL, 0x140134EF0ULL,
    0x1402A2D20ULL, 0x140310D00ULL, 0x140311050ULL, 0x1402A1C80ULL, 0x1402B4350ULL, 0x1402B50B0ULL,
    0x1403100F0ULL, 0x14037F080ULL, 0x1402A1980ULL, 0x1402A1990ULL,
    0x1406907D0ULL, 0x1406908D0ULL, 0x1406E18A8ULL, 0x1407AEC58ULL,
    true,
    0x14069D650ULL, 0x7C, 0x80, 0x84, 0x88, 0x90, true,
    0x1401F8930ULL, 0x140086160ULL, 0x14010DCB0ULL, 0x1401FA4A0ULL, 0x1401F26F0ULL, 0x14010D6E0ULL, 0x14010D480ULL,
    0x140697E40ULL, 0x1406DCC00ULL,
    0x1405E14B8ULL, 0x1405E185CULL, 0x1406902D0ULL, 0x1405E16D8ULL, 0x1405E1AB0ULL, 0x1405E13A0ULL, 0x1405E1670ULL,
    0x40, 0x128, 0x1B10, 0x138};

inline constexpr const Build* kBuilds[] = {&kV1156, &kV1158, &kV1159};

inline const Build* find(std::uint32_t pe_timestamp, std::uint32_t size_of_image) {
    for (const Build* b : kBuilds) {
        if (b->pe_timestamp == pe_timestamp && b->size_of_image == size_of_image) return b;
    }
    return nullptr;
}

// The build of a PE image held in memory (file bytes or mapped), or nullptr.
inline const Build* find_in_image(const std::uint8_t* pe, std::size_t size) {
    if (pe == nullptr || size < 0x40 || pe[0] != 'M' || pe[1] != 'Z') return nullptr;
    std::uint32_t lfanew = 0;
    std::memcpy(&lfanew, pe + 0x3C, 4);
    if (lfanew > size - 0x58) return nullptr;
    const std::uint8_t* nt = pe + lfanew;
    if (std::memcmp(nt, "PE\0\0", 4) != 0) return nullptr;
    std::uint32_t ts = 0;
    std::uint32_t soi = 0;
    std::memcpy(&ts, nt + 8, 4);           // IMAGE_FILE_HEADER.TimeDateStamp
    std::memcpy(&soi, nt + 24 + 56, 4);    // IMAGE_OPTIONAL_HEADER64.SizeOfImage
    return find(ts, soi);
}

// The running build; r4_startup sets it before any host function runs. 1.1.5.6 until then, so the
// unit tests that do not load an exe keep their addresses.
inline const Build*& current_ref() {
    static const Build* b = &kV1156;
    return b;
}
inline const Build& current() { return *current_ref(); }
inline void set_current(const Build* b) { current_ref() = b != nullptr ? b : &kV1156; }

// The game's own hasTrigger, kept by `ScriptBlocks::resolve` before r4_startup puts the host version in
// its place, so that `game_native::opt::install` can give it back where the game's is fast by itself.
inline void (*own_has_trigger)(CpuState*) = nullptr;

}  // namespace wse::recomp::game_build
