// Unified R6 Input Hub, Adaptive v4.3-Style Touch Controller & Procedural Overlay Builder
// (Phase 5 R6, `docs/RECOMP_PLAN.md` "R6 — Audio, Input, Touch Controls & Desktop Mode").
//
// Single thread-safe source of truth feeding:
//   - DirectInput 8 (`shim_d3d9.h`: keyboard state/events, mouse relative deltas/buttons)
//   - USER32 (`shim_user32.h`: cursor position, WM_MOUSE*, WM_KEY*, WM_CHAR, ShowCursor)
//   - XInput 1.3 (`shim_system.h`: controller state + rumble callback)
//   - Vulkan `Present()` touch overlay (`platform/vulkan/d3d9_vulkan.cpp`: full-res GeometryFrame
//     with simplistic procedural vector icons, zero per-frame heap allocations, and menu pinch-zoom)
//
// Clean-room, header-only, standalone-compilable.

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "wse/platform/input.h"
#include "wse/platform/mod_controls_detector.h"
#include "wse/platform/rhi_geometry.h"
#include "wse/platform/touch_icons.h"
#include "wse/recomp/session_replay.h"

namespace wse::recomp::shim {

// Standard DirectInput 8 scan codes (subset used by Warband & mod controls).
namespace dik {
inline constexpr std::uint8_t kEscape = 0x01U;
inline constexpr std::uint8_t k1 = 0x02U;
inline constexpr std::uint8_t k2 = 0x03U;
inline constexpr std::uint8_t k3 = 0x04U;
inline constexpr std::uint8_t k4 = 0x05U;
inline constexpr std::uint8_t k5 = 0x06U;
inline constexpr std::uint8_t k6 = 0x07U;
inline constexpr std::uint8_t k7 = 0x08U;
inline constexpr std::uint8_t k8 = 0x09U;
inline constexpr std::uint8_t k9 = 0x0AU;
inline constexpr std::uint8_t k0 = 0x0BU;
inline constexpr std::uint8_t kMinus = 0x0CU;
inline constexpr std::uint8_t kEquals = 0x0DU;
inline constexpr std::uint8_t kBackspace = 0x0EU;
inline constexpr std::uint8_t kTab = 0x0FU;
inline constexpr std::uint8_t kQ = 0x10U;
inline constexpr std::uint8_t kW = 0x11U;
inline constexpr std::uint8_t kE = 0x12U;
inline constexpr std::uint8_t kR = 0x13U;
inline constexpr std::uint8_t kT = 0x14U;
inline constexpr std::uint8_t kY = 0x15U;
inline constexpr std::uint8_t kU = 0x16U;
inline constexpr std::uint8_t kI = 0x17U;
inline constexpr std::uint8_t kO = 0x18U;
inline constexpr std::uint8_t kP = 0x19U;
inline constexpr std::uint8_t kLBracket = 0x1AU;
inline constexpr std::uint8_t kRBracket = 0x1BU;
inline constexpr std::uint8_t kReturn = 0x1CU;
inline constexpr std::uint8_t kLCtrl = 0x1DU;
inline constexpr std::uint8_t kA = 0x1EU;
inline constexpr std::uint8_t kS = 0x1FU;
inline constexpr std::uint8_t kD = 0x20U;
inline constexpr std::uint8_t kF = 0x21U;
inline constexpr std::uint8_t kG = 0x22U;
inline constexpr std::uint8_t kH = 0x23U;
inline constexpr std::uint8_t kJ = 0x24U;
inline constexpr std::uint8_t kK = 0x25U;
inline constexpr std::uint8_t kL = 0x26U;
inline constexpr std::uint8_t kSemicolon = 0x27U;
inline constexpr std::uint8_t kApostrophe = 0x28U;
inline constexpr std::uint8_t kGrave = 0x29U;
inline constexpr std::uint8_t kLShift = 0x2AU;
inline constexpr std::uint8_t kBackslash = 0x2BU;
inline constexpr std::uint8_t kZ = 0x2CU;
inline constexpr std::uint8_t kX = 0x2DU;
inline constexpr std::uint8_t kC = 0x2EU;
inline constexpr std::uint8_t kV = 0x2FU;
inline constexpr std::uint8_t kB = 0x30U;
inline constexpr std::uint8_t kN = 0x31U;
inline constexpr std::uint8_t kM = 0x32U;
inline constexpr std::uint8_t kComma = 0x33U;
inline constexpr std::uint8_t kPeriod = 0x34U;
inline constexpr std::uint8_t kSlash = 0x35U;
inline constexpr std::uint8_t kRShift = 0x36U;
inline constexpr std::uint8_t kNumpadMultiply = 0x37U;
inline constexpr std::uint8_t kLAlt = 0x38U;
inline constexpr std::uint8_t kSpace = 0x39U;
inline constexpr std::uint8_t kCapsLock = 0x3AU;
inline constexpr std::uint8_t kF1 = 0x3BU;
inline constexpr std::uint8_t kF2 = 0x3CU;
inline constexpr std::uint8_t kF3 = 0x3DU;
inline constexpr std::uint8_t kF4 = 0x3EU;
inline constexpr std::uint8_t kF5 = 0x3FU;
inline constexpr std::uint8_t kF6 = 0x40U;
inline constexpr std::uint8_t kF7 = 0x41U;
inline constexpr std::uint8_t kF8 = 0x42U;
inline constexpr std::uint8_t kF9 = 0x43U;
inline constexpr std::uint8_t kF10 = 0x44U;
inline constexpr std::uint8_t kNumLock = 0x45U;
inline constexpr std::uint8_t kScrollLock = 0x46U;
inline constexpr std::uint8_t kNumpad7 = 0x47U;
inline constexpr std::uint8_t kNumpad8 = 0x48U;
inline constexpr std::uint8_t kNumpad9 = 0x49U;
inline constexpr std::uint8_t kNumpadSubtract = 0x4AU;
inline constexpr std::uint8_t kNumpad4 = 0x4BU;
inline constexpr std::uint8_t kNumpad5 = 0x4CU;
inline constexpr std::uint8_t kNumpad6 = 0x4DU;
inline constexpr std::uint8_t kNumpadAdd = 0x4EU;
inline constexpr std::uint8_t kNumpad1 = 0x4FU;
inline constexpr std::uint8_t kNumpad2 = 0x50U;
inline constexpr std::uint8_t kNumpad3 = 0x51U;
inline constexpr std::uint8_t kNumpad0 = 0x52U;
inline constexpr std::uint8_t kNumpadDecimal = 0x53U;
inline constexpr std::uint8_t kOem102 = 0x56U;
inline constexpr std::uint8_t kF11 = 0x57U;
inline constexpr std::uint8_t kF12 = 0x58U;
inline constexpr std::uint8_t kNumpadEquals = 0x8DU;
inline constexpr std::uint8_t kNumPadEnter = 0x9CU;
inline constexpr std::uint8_t kRCtrl = 0x9DU;
inline constexpr std::uint8_t kNumpadComma = 0xB3U;
inline constexpr std::uint8_t kNumpadDivide = 0xB5U;
inline constexpr std::uint8_t kSysRq = 0xB7U;
inline constexpr std::uint8_t kRAlt = 0xB8U;
inline constexpr std::uint8_t kPause = 0xC5U;
inline constexpr std::uint8_t kHome = 0xC7U;
inline constexpr std::uint8_t kUp = 0xC8U;
inline constexpr std::uint8_t kPgUp = 0xC9U;
inline constexpr std::uint8_t kLeft = 0xCBU;
inline constexpr std::uint8_t kRight = 0xCDU;
inline constexpr std::uint8_t kEnd = 0xCFU;
inline constexpr std::uint8_t kDown = 0xD0U;
inline constexpr std::uint8_t kPgDown = 0xD1U;
inline constexpr std::uint8_t kInsert = 0xD2U;
inline constexpr std::uint8_t kDelete = 0xD3U;
inline constexpr std::uint8_t kLWin = 0xDBU;
inline constexpr std::uint8_t kRWin = 0xDCU;
inline constexpr std::uint8_t kApps = 0xDDU;
}  // namespace dik

enum class TouchScene : std::uint8_t {
    main_menu = 0,
    battle = 1,
    orders = 2,
    campaign_map = 3,
    party = 4,
    trade = 5,
    dialog = 6,
    screens = 7,
};

// The game's open-window stack, read for the automatic touch layout. Evidence (v1.1.5.6):
// `g_gameScreen` (`0x14069b590`, `mbGameScreen`, PDB TPI `0xae09`, 328 B) holds
// `m_windows : mbGameWindow*[38]` at +0x0 and `m_openWindows : rglVector<int>` at +0x130.
// `mbGameScreen::isWindowOpen` (`0x1400f0db0`) compares the int before `end` (+0x138) with
// `begin` (+0x130) as the guard, so the vector is {begin, end, capacity} and the top window is
// `end[-1]`. 1.1.5.9 has one window more (38, the scene editor), so the vector is 8 bytes further:
// `game_build::Build::open_windows`.
inline constexpr std::int32_t kGameScreenWindowCount = 39;

// The window open on top, or -1 when the stack is empty or does not look like one (read while
// the game thread may be changing it: a torn read yields -1 or a stale id, never a wild pointer
// beyond `end[-1]`).
inline std::int32_t top_open_window(const std::uint8_t* game_screen, std::size_t open_windows = 0x130U) noexcept {
    if (game_screen == nullptr) return -1;
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    std::memcpy(&begin, game_screen + open_windows, sizeof(begin));
    std::memcpy(&end, game_screen + open_windows + 8, sizeof(end));
    if (begin < 0x10000U || end <= begin || ((end - begin) % sizeof(std::int32_t)) != 0U ||
        (end - begin) > 256U * sizeof(std::int32_t)) {
        return -1;
    }
    std::int32_t top = -1;
    std::memcpy(&top, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(end - sizeof(std::int32_t))), sizeof(top));
    return (top >= 0 && top < kGameScreenWindowCount) ? top : -1;
}

// `m_windows` slot -> touch layout. Slots from `mbGameScreen::createWindows` (`0x1400ef870`),
// each named by its constructor or vtable in the PDB: 0 mbYesNoWindow, 1 mbSelectionWindow,
// 2 mbStartingWindow, 3 mbLoadingWindow, 4 mbInitialWindow, 5 mbEscapeWindow, 6 mbMapWindow,
// 7 mbInventoryWindow, 8 mbPartyWindow, 9 mbDummyWindow, 10 mbTacticalWindow,
// 11 mbCharacterWindow, 12 mbConversationWindow, 18 mbMenuWindow, 21 mbNotesWindow,
// 22 mbPresentationWindow (the rest are options, save/load, stats and multiplayer screens).
inline TouchScene scene_for_open_window(std::int32_t slot) noexcept {
    switch (slot) {
    case 2:   // mbStartingWindow
    case 3:   // mbLoadingWindow
    case 4:   // mbInitialWindow (the main menu)
        return TouchScene::main_menu;
    case 6:   // mbMapWindow
        return TouchScene::campaign_map;
    case 7:   // mbInventoryWindow (inventory, trade and loot)
        return TouchScene::trade;
    case 8:   // mbPartyWindow
        return TouchScene::party;
    case 10:  // mbTacticalWindow (scenes and battles)
        return TouchScene::battle;
    case 12:  // mbConversationWindow
        return TouchScene::dialog;
    default:
        return TouchScene::screens;
    }
}

// The inventory's window slot in `mbGameScreen::m_windows` (pointers from +0), and where
// `mbInventoryWindow` keeps whether an item is picked up (int32, the same in 1.1.5.6, 1.1.5.8 and 1.1.5.9:
// read by its `frameMove`, set by its `updateItemAction`). A picked up item is drawn at the cursor,
// and the window does not close while there is one.
inline constexpr std::size_t kGameScreenInventoryWindow = 7U * 8U;
inline constexpr std::size_t kInventoryItemHeld = 0xEA0U;

enum class ActiveInputMode : std::uint8_t {
    touch = 0,
    gamepad = 1,
    keyboard_mouse = 2,
};

// Where `mbTacticalWindow` keeps its use state (type, object number, in range: three int32),
// read from `mbTacticalWindow::updateUse`'s own code: the one `mov qword ptr [reg + disp32], -1`
// in it clears type and number together. 1.1.5.6 has it at +0x3F0, 1.1.5.8 at +0x400 (its window
// grew), 1.1.5.9 too, through r12, whose instruction has one byte more (49 C7 84 24); `fallback` when the pattern is not found exactly once.
[[nodiscard]] inline std::uint32_t use_state_offset_from_code(const std::uint8_t* code, std::size_t n,
                                                              std::uint32_t fallback) noexcept {
    std::uint32_t found = 0U;
    int hits = 0;
    for (std::size_t i = 0; code != nullptr && i + 11U <= n; ++i) {
        const std::uint8_t modrm = code[i + 2U];
        if ((code[i] != 0x48U && code[i] != 0x49U) || code[i + 1U] != 0xC7U || modrm < 0x80U || modrm > 0x87U) continue;
        if (modrm == 0x84U) {
            if (code[i] != 0x49U || code[i + 3U] != 0x24U || i + 12U > n) continue;
            ++i;  // the displacement is one byte further
        }
        if (code[i + 7U] != 0xFFU || code[i + 8U] != 0xFFU || code[i + 9U] != 0xFFU || code[i + 10U] != 0xFFU) continue;
        std::uint32_t disp = 0U;
        std::memcpy(&disp, code + i + 3U, sizeof(disp));
        if (disp < 0x100U || disp > 0x1000U) continue;
        found = disp;
        ++hits;
    }
    return hits == 1 ? found : fallback;
}

// Within-battle context flags (read via PDB symbols when available; any bit absent from
// `known_mask` falls back to visible so the player is never locked out of an action).
struct BattleContextFlags {
    static constexpr std::uint32_t kInteract = 1U << 0;
    static constexpr std::uint32_t kMount = 1U << 1;
    static constexpr std::uint32_t kDismount = 1U << 2;
    static constexpr std::uint32_t kOnFoot = 1U << 3;
    static constexpr std::uint32_t kRiding = 1U << 4;
    static constexpr std::uint32_t kArmed = 1U << 5;
    static constexpr std::uint32_t kHasWeapons = 1U << 6;
    static constexpr std::uint32_t kHasShield = 1U << 7;
    static constexpr std::uint32_t kHasAltMode = 1U << 8;
    static constexpr std::uint32_t kCrouchAllowed = 1U << 9;
    static constexpr std::uint32_t kHasTroops = 1U << 10;
    static constexpr std::uint32_t kMultiplayer = 1U << 11;
    static constexpr std::uint32_t kSpectating = 1U << 12;
    static constexpr std::uint32_t kDialogChoices = 1U << 13;
    static constexpr std::uint32_t kPartyMovable = 1U << 14;

    std::uint32_t value_mask = kOnFoot | kArmed | kHasWeapons | kHasShield | kHasTroops | kPartyMovable;
    // Bits set in `known_mask` are authoritative; unset bits fall back gracefully. Interact stays
    // unknown until the game's use-object state is read, so Use shows when that read fails.
    std::uint32_t known_mask = kCrouchAllowed | kMultiplayer;

    [[nodiscard]] bool test_or_default(std::uint32_t bit, bool fallback_if_unknown) const noexcept {
        if ((known_mask & bit) != 0U) {
            return (value_mask & bit) != 0U;
        }
        return fallback_if_unknown;
    }
};

// Customizable touch overlay color theme (buttons, borders, highlights, icons/labels, radial wheel).
struct TouchThemeColors {
    float fill_r = 0.10F, fill_g = 0.11F, fill_b = 0.13F;
    float rim_r = 0.74F, rim_g = 0.70F, rim_b = 0.64F;
    float active_fill_r = 0.24F, active_fill_g = 0.19F, active_fill_b = 0.11F;
    float active_rim_r = 0.92F, active_rim_g = 0.74F, active_rim_b = 0.30F;
    float icon_r = 0.92F, icon_g = 0.90F, icon_b = 0.84F;
    float active_icon_r = 0.98F, active_icon_g = 0.88F, active_icon_b = 0.58F;
    float wheel_fill_r = 0.08F, wheel_fill_g = 0.09F, wheel_fill_b = 0.11F;
    float wheel_active_r = 0.30F, wheel_active_g = 0.24F, wheel_active_b = 0.13F;
    float wheel_rim_r = 0.78F, wheel_rim_g = 0.64F, wheel_rim_b = 0.36F;
};

// Screen-space circle for buttons that have a user-picked external PNG icon or non-ASCII
// (e.g. Chinese/Cyrillic/Arabic) custom label overlaid on Android.
struct CustomIconButtonPos {
    std::string id;
    float cx = 0.0F;
    float cy = 0.0F;
    float radius = 0.0F;
    float alpha = 1.0F;
    std::string label;
    float label_y = 0.0F;
    float label_h = 0.0F;
    std::uint32_t label_rgb = 0xFFFFFFU;
};

struct TouchControlConfig {
    float opacity = 0.55F;           // Idle button visibility (0.2..1.0)
    float button_scale = 1.0F;       // Overall button sizing multiplier
    float look_sensitivity = 1.0F;   // Right drag-to-look multiplier
    float aim_sensitivity = 0.55F;   // Multiplier applied while zooming/aiming
    bool aim_hold = true;            // Hold Zoom to zoom/aim instead of toggle
    bool gyro_enabled = false;       // Opt-in gyro aiming (default OFF)
    float gyro_sensitivity = 1.0F;
    bool gyro_invert_y = false;
    bool show_touch_controls = true;
    bool cheats_enabled = false;     // Auto-enabled when `cheat_mode = 1` in rgl_config.txt
    bool show_button_labels = false; // Draw crisp small names below touch buttons
    bool reduce_map_buttons_to_gestures = false;  // Replace map camera buttons with 2-finger gestures (never hides battle buttons)
    std::uint8_t trade_ctrl_mode = 0U;  // Inventory/Trade Ctrl: 0=toggle button, 1=hold button, 2=none (hold item = Ctrl+Click)
    bool gamepad_enabled = true;     // Translate player-0 controller inputs into Warband battle/map/UI controls
    float gamepad_deadzone = 0.18F;  // Analog stick deadzone (0.05..0.45)
    float gamepad_sensitivity = 1.0F;// Controller camera & cursor speed multiplier (0.25..2.5)
    TouchThemeColors theme{};
};

// Menu pinch-to-zoom viewport transform applied by Vulkan `Present()` in cursor scenes.
struct MenuZoomView {
    float zoom = 1.0F;   // 1.0 = full frame, up to 2.25
    float pan_x = 0.5F;  // normalized center [0..1]
    float pan_y = 0.5F;
};

struct BufferedInputEvent {
    std::uint32_t ofs = 0U;
    std::uint32_t data = 0U;
    std::uint32_t timestamp_ms = 0U;
    std::uint32_t sequence = 0U;
};

struct XInputPadState {
    bool connected = false;
    std::uint32_t packet_number = 0U;
    std::uint16_t buttons = 0U;
    std::uint8_t left_trigger = 0U;
    std::uint8_t right_trigger = 0U;
    std::int16_t thumb_lx = 0;
    std::int16_t thumb_ly = 0;
    std::int16_t thumb_rx = 0;
    std::int16_t thumb_ry = 0;
};

// ---- Controller bindings (2026-12-13) ----
// Buttons by their XInput bits; LT and RT use the two bits XInput leaves free (0x0400, 0x0800).
// Start (pause, Esc) and Back (the app's quick menu) are fixed and never bound to an action.
namespace pad_btn {
inline constexpr std::uint16_t kUp = 0x0001U, kDown = 0x0002U, kLeft = 0x0004U, kRight = 0x0008U;
inline constexpr std::uint16_t kStart = 0x0010U, kBack = 0x0020U, kL3 = 0x0040U, kR3 = 0x0080U;
inline constexpr std::uint16_t kLb = 0x0100U, kRb = 0x0200U, kLt = 0x0400U, kRt = 0x0800U;
inline constexpr std::uint16_t kA = 0x1000U, kB = 0x2000U, kX = 0x4000U, kY = 0x8000U;
inline constexpr std::uint16_t kDpad = kUp | kDown | kLeft | kRight;
}  // namespace pad_btn

// One action per row of the app's controller editor. Battle: battle and scenes; map: the world
// map; menus: every other screen (main menu, inventory, party, character, conversations, menus).
enum class PadAction : std::uint8_t {
    attack, block, jump, use, kick, weapon_mode, next_weapon, prev_weapon, orders_wheel, zoom, camera,
    orders_move, orders_formation, orders_fire, select_all, leave,
    crouch, drop_weapon, battle_map, orders_dismount,
    map_select, map_back, map_wait, map_fast_wait, map_center, map_pan, map_zoom_in, map_zoom_out,
    map_character, map_inventory, map_party, map_quests,
    menu_click, menu_right_click, menu_back, menu_confirm, menu_stack, menu_ten,
    count
};
inline constexpr std::size_t kPadActionCount = static_cast<std::size_t>(PadAction::count);

struct PadCustomBind {
    std::string id;
    std::uint16_t chord = 0U;  // 1 or 2 pad_btn bits (e.g. kUp | kX)
    std::uint8_t dik_code = 0U;
    bool need_ctrl = false;
    bool need_shift = false;
    bool need_alt = false;
    bool toggle_mode = false;
};

struct PadBindings {
    std::array<std::uint16_t, kPadActionCount> button{};
    std::vector<PadCustomBind> custom_binds;
    bool swap_sticks = false;    // right stick moves, left stick looks / moves the cursor
    bool invert_look_y = false;  // battle camera up/down
};

// Names shared with the Android app (GamepadBindings.kt): same order as PadAction.
inline constexpr std::array<std::string_view, kPadActionCount> kPadActionNames = {
    "attack", "block", "jump", "use", "kick", "weapon_mode", "next_weapon", "prev_weapon", "orders_wheel",
    "zoom", "camera", "orders_move", "orders_formation", "orders_fire", "select_all", "leave",
    "crouch", "drop_weapon", "battle_map", "orders_dismount",
    "map_select", "map_back", "map_wait", "map_fast_wait", "map_center", "map_pan", "map_zoom_in", "map_zoom_out",
    "map_character", "map_inventory", "map_party", "map_quests",
    "menu_click", "menu_right_click", "menu_back", "menu_confirm", "menu_stack", "menu_ten",
};

[[nodiscard]] inline std::uint16_t pad_single_button_from_name(std::string_view n) noexcept {
    using namespace pad_btn;
    struct Entry { std::string_view name; std::uint16_t bit; };
    static constexpr Entry kNames[] = {
        {"A", kA}, {"B", kB}, {"X", kX}, {"Y", kY}, {"LB", kLb}, {"RB", kRb}, {"LT", kLt}, {"RT", kRt},
        {"L3", kL3}, {"R3", kR3}, {"UP", kUp}, {"DOWN", kDown}, {"LEFT", kLeft}, {"RIGHT", kRight},
    };
    for (const auto& e : kNames) {
        if (e.name == n) return e.bit;
    }
    return 0U;  // "NONE" or unknown: unbound
}

// Parses a single button ("A", "RT") or a '+'-joined button combination ("UP+X", "LB+A").
// Returns 0 if empty, "NONE", or if any component is unknown.
[[nodiscard]] inline std::uint16_t pad_button_from_name(std::string_view n) noexcept {
    if (n.empty() || n == "NONE") return 0U;
    std::uint16_t mask = 0U;
    while (!n.empty()) {
        const std::size_t plus = n.find('+');
        const std::string_view part = n.substr(0, plus);
        const std::uint16_t bit = pad_single_button_from_name(part);
        if (bit == 0U) return 0U;
        mask = static_cast<std::uint16_t>(mask | bit);
        if (plus == std::string_view::npos) break;
        n = n.substr(plus + 1U);
    }
    return mask;
}

// Defaults follow the game's own controller table (mbGameKeyManager's gamepad keys: RT attack,
// LT block, A jump, Y use, X kick, RB next weapon, R3 zoom, L3 camera) with the orders wheel on LB.
[[nodiscard]] inline PadBindings default_pad_bindings() noexcept {
    using namespace pad_btn;
    PadBindings b{};
    auto set = [&b](PadAction a, std::uint16_t bit) { b.button[static_cast<std::size_t>(a)] = bit; };
    set(PadAction::attack, kRt);
    set(PadAction::block, kLt);
    set(PadAction::jump, kA);
    set(PadAction::use, kY);
    set(PadAction::kick, kX);
    set(PadAction::weapon_mode, kB);
    set(PadAction::next_weapon, kRb);
    set(PadAction::orders_wheel, kLb);
    set(PadAction::zoom, kR3);
    set(PadAction::camera, kL3);
    set(PadAction::orders_move, kUp);
    set(PadAction::orders_formation, kLeft);
    set(PadAction::orders_fire, kRight);
    set(PadAction::leave, kDown);
    set(PadAction::map_select, kA);
    set(PadAction::map_back, kB);
    set(PadAction::map_wait, kY);
    set(PadAction::map_fast_wait, kX);
    set(PadAction::map_center, kRb);
    set(PadAction::map_pan, kLb);
    set(PadAction::map_zoom_in, kRt);
    set(PadAction::map_zoom_out, kLt);
    set(PadAction::map_character, kUp);
    set(PadAction::map_inventory, kDown);
    set(PadAction::map_party, kLeft);
    set(PadAction::map_quests, kRight);
    set(PadAction::menu_click, kA);
    set(PadAction::menu_right_click, kX);
    set(PadAction::menu_back, kB);
    set(PadAction::menu_confirm, kY);
    set(PadAction::menu_stack, kLb);
    set(PadAction::menu_ten, kRb);
    return b;
}

// Reads "attack=RT;jump=A;...;custom=mod_spells:48:0:UP+X;swap_sticks=1;invert_look_y=0" over the
// defaults. Unknown names are skipped, so an older or newer app never breaks the game's controls.
[[nodiscard]] inline PadBindings parse_pad_bindings(std::string_view spec) {
    PadBindings out = default_pad_bindings();
    auto parse_uint = [](std::string_view s, unsigned& out_v) noexcept -> bool {
        if (s.empty()) return false;
        unsigned v = 0U;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            v = v * 10U + static_cast<unsigned>(c - '0');
            if (v > 65535U) return false;
        }
        out_v = v;
        return true;
    };
    while (!spec.empty()) {
        const std::size_t semi = spec.find(';');
        const std::string_view item = spec.substr(0, semi);
        spec = (semi == std::string_view::npos) ? std::string_view{} : spec.substr(semi + 1U);
        const std::size_t eq = item.find('=');
        if (eq == std::string_view::npos) continue;
        const std::string_view key = item.substr(0, eq);
        const std::string_view val = item.substr(eq + 1U);
        if (key == "swap_sticks") {
            out.swap_sticks = (val == "1");
        } else if (key == "invert_look_y") {
            out.invert_look_y = (val == "1");
        } else if (key == "custom") {
            // Format: <id>:<dik>:<flags>:<chord> (flags: 1=ctrl, 2=shift, 4=alt, 8=toggle)
            if (out.custom_binds.size() >= 32U) continue;
            const std::size_t c1 = val.find(':');
            if (c1 == std::string_view::npos) continue;
            const std::size_t c2 = val.find(':', c1 + 1U);
            if (c2 == std::string_view::npos) continue;
            const std::size_t c3 = val.find(':', c2 + 1U);
            if (c3 == std::string_view::npos) continue;
            const std::string_view id = val.substr(0U, c1);
            unsigned dik_u = 0U;
            unsigned flags_u = 0U;
            if (id.empty() || !parse_uint(val.substr(c1 + 1U, c2 - c1 - 1U), dik_u) ||
                !parse_uint(val.substr(c2 + 1U, c3 - c2 - 1U), flags_u)) {
                continue;
            }
            if (dik_u == 0U || dik_u >= 256U) continue;
            const std::uint16_t chord = pad_button_from_name(val.substr(c3 + 1U));
            if (chord == 0U) continue;
            PadCustomBind cb{};
            cb.id = std::string(id);
            cb.chord = chord;
            cb.dik_code = static_cast<std::uint8_t>(dik_u);
            cb.need_ctrl = (flags_u & 1U) != 0U;
            cb.need_shift = (flags_u & 2U) != 0U;
            cb.need_alt = (flags_u & 4U) != 0U;
            cb.toggle_mode = (flags_u & 8U) != 0U;
            out.custom_binds.push_back(std::move(cb));
        } else {
            for (std::size_t i = 0; i < kPadActionCount; ++i) {
                if (kPadActionNames[i] == key) {
                    out.button[i] = pad_button_from_name(val);
                    break;
                }
            }
        }
    }
    return out;
}

enum class OverlayActionKind : std::uint8_t {
    none = 0,
    key_hold,           // Hold `dik_code` (+ optional Ctrl/Shift)
    key_toggle,         // Sticky toggle `dik_code` (+ optional Ctrl/Shift)
    mouse_button,       // Hold mouse button 0=LMB, 1=RMB, 2=MMB
    mouse_wheel_step,   // Pulse wheel delta (+120 / -120)
    slide_attack,       // Slide-to-aim melee direction + LMB attack
    easy_dismount,      // Interact / dismount (plain F; no auto camera pitch)
    zoom_hold,          // Hold-to-zoom (aim slowdown + opt-in gyro)
    orders_open,        // Switch to Orders 4-button sub-pad
    orders_close,       // Return from Orders sub-pad to Battle
    orders_radial,      // Tap: Orders sub-pad; Hold+Flick: 6-wedge tactical orders wheel
    weapon_radial,      // Tap: Next weapon; Hold+Flick: Shield / Mode / Kick / Drop
    mod_menu_toggle,    // Expand / collapse auto-detected mod buttons
    map_look_toggle,    // Toggle Campaign Map pan/zoom mode
    map_camera_action,  // Follow party / Home recenter
    map_stop_rest,      // Pause/resume map time (Space)
    trade_take_all,     // Bulk transfer shortcut
    trade_give_all,
    scene_cycle,        // Manual corner scene override pill
    pause_drawer,       // Open in-game pause/quick settings
    soft_keyboard,      // Request Android soft keyboard
    cheat_menu_toggle,  // Expand / collapse context-aware Cheats strip
    cheat_chord_pulse,  // Send 1-frame Ctrl(+Shift)(+Alt)+key cheat chord
};

struct TouchButtonSpec {
    std::string id;
    std::string label;
    TouchScene scene = TouchScene::battle;
    wse::platform::TouchIconId icon = wse::platform::TouchIconId::none;
    OverlayActionKind action = OverlayActionKind::none;
    std::uint8_t dik_code = 0U;
    std::uint8_t mouse_btn = 0U;
    bool need_ctrl = false;
    bool need_shift = false;
    float nx = 0.5F;        // Normalized screen center X [0..1]
    float ny = 0.5F;        // Normalized screen center Y [0..1]
    float size_short = 0.11F;  // Diameter as fraction of screen short side
    bool visible = true;
    bool enabled = true;
    bool latched = false;   // Visual gold highlight for sticky toggles
    bool pressed = false;
    bool is_extra = false;  // Assignable extra or auto-detected mod button
    bool need_alt = false;  // Alt modifier (e.g. Ctrl+Alt+F4)
    bool is_cheat = false;  // Shown only when `cfg_.cheats_enabled` and cheat strip is open
    bool any_scene = false; // Shown in every scene (e.g. Cheats toggle / Console)
    bool is_user = false;   // Added by the player in the controls editor, with a key of their choice
    bool custom_icon = false;      // User-picked external image overlaid by Android UI
    bool has_custom_color = false; // Per-button color override (otherwise follows `cfg_.theme`)
    float custom_fill_r = 0.10F, custom_fill_g = 0.11F, custom_fill_b = 0.13F;
    float custom_rim_r = 0.74F, custom_rim_g = 0.70F, custom_rim_b = 0.64F;
};

class RecompInputHub {
public:
    using PostWindowMsgFn =
        std::function<void(std::uint32_t message, std::uint64_t wparam, std::uint64_t lparam)>;
    using UiActionFn = std::function<void(std::string_view action)>;
    using RumbleFn = std::function<void(std::uint16_t left_motor, std::uint16_t right_motor)>;

    // Global hook instance used by `r4_jni.cpp` and shims without modifying `r4_startup.cpp`.
    static RecompInputHub& shared() {
        static RecompInputHub instance;
        return instance;
    }

    RecompInputHub() : start_(std::chrono::steady_clock::now()) {
        init_default_buttons();
    }

    // ---- Embedder callbacks ----
    void set_window_msg_sink(PostWindowMsgFn fn) {
        const std::lock_guard<std::mutex> lock(m_);
        post_msg_ = std::move(fn);
    }
    void set_ui_action_sink(UiActionFn fn) {
        const std::lock_guard<std::mutex> lock(m_);
        on_ui_action_ = std::move(fn);
    }
    void set_rumble_sink(RumbleFn fn) {
        const std::lock_guard<std::mutex> lock(m_);
        on_rumble_ = std::move(fn);
    }

    // ---- Configuration & Mod Auto-Detection ----
    void set_config(const TouchControlConfig& cfg) {
        const std::lock_guard<std::mutex> lock(m_);
        cfg_ = cfg;
        clamp_and_sync_config_locked();
    }
    template <typename Fn>
    void update_config(Fn&& fn) {
        const std::lock_guard<std::mutex> lock(m_);
        fn(cfg_);
        clamp_and_sync_config_locked();
    }
    void set_theme(const TouchThemeColors& theme) {
        const std::lock_guard<std::mutex> lock(m_);
        cfg_.theme = theme;
    }
    void set_gamepad_config(bool enabled, float deadzone, float sensitivity) {
        const std::lock_guard<std::mutex> lock(m_);
        cfg_.gamepad_enabled = enabled;
        cfg_.gamepad_deadzone = std::clamp(deadzone, 0.05F, 0.45F);
        cfg_.gamepad_sensitivity = std::clamp(sensitivity, 0.25F, 2.5F);
        if (!enabled) {
            release_gamepad_state_locked();
        }
    }
    [[nodiscard]] TouchControlConfig config() const {
        const std::lock_guard<std::mutex> lock(m_);
        return cfg_;
    }

    void set_screen_size(int width, int height) {
        const std::lock_guard<std::mutex> lock(m_);
        screen_w_ = std::max(1, width);
        screen_h_ = std::max(1, height);
        if (surface_w_ <= 0 || surface_h_ <= 0) {
            surface_w_ = screen_w_;
            surface_h_ = screen_h_;
        }
        cursor_x_ = std::clamp(cursor_x_, 0, screen_w_ - 1);
        cursor_y_ = std::clamp(cursor_y_, 0, screen_h_ - 1);
    }

    // Tracks the live Android SurfaceView / DeX / external display pixel size so touch and mouse
    // coordinates are inverse-mapped through the same letterbox rect used by Vulkan Present.
    void set_surface_size(int width, int height) {
        const std::lock_guard<std::mutex> lock(m_);
        surface_w_ = std::max(1, width);
        surface_h_ = std::max(1, height);
    }

    // Releases all held touches, stick keys, physical keys, mouse buttons, and modifiers (called on app pause).
    void release_all() {
        PostWindowMsgFn sink;
        int cx = 0;
        int cy = 0;
        bool release_lmb = false;
        bool release_rmb = false;
        bool release_mmb = false;
        std::vector<std::pair<std::uint32_t, std::uint64_t>> released_vks;
        {
            const std::lock_guard<std::mutex> lock(m_);
            sink = post_msg_;
            cx = cursor_x_;
            cy = cursor_y_;
            relative_cursor_read_ = false;
            touches_.clear();
            stick_pointer_ = -1;
            stick_lost_ = false;
            update_stick_keys_locked(0.0F, 0.0F);
            attack_slide_active_ = false;
            zoom_active_ = false;
            dismount_frames_ = 0;
            if (pulse_release_dik_ != 0U) {
                set_key_locked(pulse_release_dik_, false);
                pulse_release_dik_ = 0U;
            }
            pulse_release_ctrl_ = false;
            pulse_release_shift_ = false;
            pulse_release_alt_ = false;
            phys_ctrl_ = false;
            phys_shift_ = false;
            phys_alt_ = false;
            pad_ctrl_ = false;
            pad_shift_ = false;
            pad_alt_ = false;
            for (auto& b : buttons_) {
                if (b.pressed) {
                    b.pressed = false;
                    if (b.dik_code != 0U) set_key_locked(b.dik_code, false);
                }
            }
            for (int mb = 0; mb < 8; ++mb) {
                if (mouse_buttons_[static_cast<std::size_t>(mb)] != 0U) {
                    set_mouse_button_locked(mb, false);
                    if (mb == 0) release_lmb = true;
                    else if (mb == 1) release_rmb = true;
                    else if (mb == 2) release_mmb = true;
                }
            }
            tap_phase_ = TapPhase::idle;
            tap_release_queued_ = false;
            tap_hold_frames_ = 0;
            tap_rmb_ = false;
            tap_ctrl_ = false;
            two_finger_rmb_ = false;
            two_finger_gesture_active_ = false;
            map_look_rmb_ = false;
            map_last_tap_valid_ = false;
            clear_map_pan_keys_locked();
            release_gamepad_state_locked();
            // Their keys go up below; the modifiers stay latched (`recompute_modifiers_locked`).
            for (auto& b : buttons_) {
                if (b.action == OverlayActionKind::key_toggle && b.dik_code != 0U && b.dik_code != dik::kLCtrl &&
                    b.dik_code != dik::kLShift && b.dik_code != dik::kLAlt) {
                    b.latched = false;
                }
                if (b.action == OverlayActionKind::zoom_hold) b.latched = false;  // `zoom_active_` ended above
            }
            radial_mode_ = RadialMode::none;
            radial_pointer_ = -1;
            radial_open_ = false;
            radial_selected_ = -1;
            if (macro_active_dik_ != 0U) {
                set_key_locked(macro_active_dik_, false);
                macro_active_dik_ = 0U;
            }
            macro_keys_.clear();
            macro_hold_frames_ = 0;
            macro_gap_frames_ = 0;
            // Release every remaining held physical key (e.g. WASD, RShift, RCtrl, RAlt) so
            // pausing or opening Quick Options never leaves a key stuck down. Left modifiers are
            // reconciled below by recompute_modifiers_locked() so latched toggles don't glitch.
            for (std::size_t k = 1U; k < keys_.size(); ++k) {
                const auto dik = static_cast<std::uint8_t>(k);
                if (dik == dik::kLCtrl || dik == dik::kLShift || dik == dik::kLAlt) continue;
                if (keys_[k] != 0U) {
                    set_key_locked(dik, false);
                }
            }
            for (std::size_t k = 1U; k < held_phys_dik_vk_.size(); ++k) {
                if (held_phys_dik_vk_[k] != 0U) {
                    const auto dik = static_cast<std::uint8_t>(k);
                    released_vks.emplace_back(held_phys_dik_vk_[k], make_key_lparam(dik, false, true));
                    held_phys_dik_vk_[k] = 0U;
                }
            }
            recompute_modifiers_locked(false);
        }
        if (sink) {
            for (const auto& kv : released_vks) {
                sink(0x0101U, kv.first, kv.second);  // WM_KEYUP
            }
            if (release_lmb) sink(0x0202U, 0U, pack_lparam(cx, cy));
            if (release_rmb) sink(0x0205U, 0U, pack_lparam(cx, cy));
            if (release_mmb) sink(0x0208U, 0U, pack_lparam(cx, cy));
        }
    }

    void set_safe_area(const wse::platform::SafeAreaInsets& insets) {
        const std::lock_guard<std::mutex> lock(m_);
        safe_area_ = insets;
    }

    // ---- P14.2 In-Game Touch Layout Editor & Per-Module Layout JSON ----
    void set_edit_mode(bool enabled) {
        const std::lock_guard<std::mutex> lock(m_);
        edit_mode_ = enabled;
        edit_drag_pointer_ = -1;
        edit_selected_btn_ = static_cast<std::size_t>(-1);
        if (enabled) {
            // The fingers are forgotten below, so what they hold goes up here.
            for (auto& b : buttons_) {
                if (!b.pressed) continue;
                b.pressed = false;
                activate_button_up_locked(b);
            }
            radial_mode_ = RadialMode::none;
            radial_pointer_ = -1;
            radial_open_ = false;
            radial_selected_ = -1;
            touches_.clear();
            stick_pointer_ = -1;
            stick_lost_ = false;
            update_stick_keys_locked(0.0F, 0.0F);
        }
    }
    [[nodiscard]] bool edit_mode() const {
        const std::lock_guard<std::mutex> lock(m_);
        return edit_mode_;
    }

    void reset_layout_to_defaults() {
        const std::lock_guard<std::mutex> lock(m_);
        for (const auto& b : buttons_) {  // the new buttons are all up: let go of what these hold
            if (b.dik_code != 0U && (b.pressed || (b.action == OverlayActionKind::key_toggle && b.latched))) {
                set_key_locked(b.dik_code, false);
            }
        }
        init_default_buttons();
        for (auto& b : buttons_) {
            if (b.action == OverlayActionKind::map_look_toggle) b.latched = map_look_mode_;
            if (b.action == OverlayActionKind::zoom_hold) b.latched = zoom_active_;
        }
        cfg_.theme = TouchThemeColors{};
        last_layout_json_.clear();
        // The mod's own buttons are part of its default layout.
        if (detected_mod_count_ > 0U) place_detected_mod_controls_locked();
        edit_drag_pointer_ = -1;
        edit_selected_btn_ = static_cast<std::size_t>(-1);
        recompute_modifiers_locked();
    }

    // The built-in button and wheel names in the player's language, one per line: id, tab, built-in
    // English name, tab, name to show. The layout keeps the English name, so saved layouts follow a
    // change of language, and a name the player typed never matches the built-in one and stays.
    void set_built_in_names(std::string_view spec) {
        const std::lock_guard<std::mutex> lock(m_);
        built_in_names_.clear();
        while (!spec.empty()) {
            const std::size_t end = std::min(spec.find('\n'), spec.size());
            const std::string_view line = spec.substr(0U, end);
            spec.remove_prefix(std::min(end + 1U, spec.size()));
            const std::size_t t1 = line.find('\t');
            const std::size_t t2 = t1 == std::string_view::npos ? t1 : line.find('\t', t1 + 1U);
            if (t1 == 0U || t2 == std::string_view::npos || t2 + 1U >= line.size()) continue;
            built_in_names_[std::string(line.substr(0U, t1))] = {std::string(line.substr(t1 + 1U, t2 - t1 - 1U)),
                                                                truncate_utf8_codepoints(line.substr(t2 + 1U), 18U)};
        }
    }

    [[nodiscard]] static bool has_non_ascii(std::string_view s) noexcept {
        for (const char ch : s) {
            if (static_cast<unsigned char>(ch) >= 0x80U) return true;
        }
        return false;
    }

    [[nodiscard]] static std::string truncate_utf8_codepoints(std::string_view s, std::size_t max_cp) {
        std::string out;
        out.reserve(std::min(s.size(), max_cp * 4U));
        std::size_t i = 0U;
        std::size_t cp = 0U;
        while (i < s.size() && cp < max_cp) {
            const auto b = static_cast<unsigned char>(s[i]);
            std::size_t len = 1U;
            if (b < 0x80U) {
                len = 1U;
            } else if ((b & 0xE0U) == 0xC0U) {
                len = 2U;
            } else if ((b & 0xF0U) == 0xE0U) {
                len = 3U;
            } else if ((b & 0xF8U) == 0xF0U) {
                len = 4U;
            } else {
                ++i;
                continue;
            }
            if (i + len > s.size()) break;
            bool valid_cont = true;
            for (std::size_t k = 1U; k < len; ++k) {
                if ((static_cast<unsigned char>(s[i + k]) & 0xC0U) != 0x80U) {
                    valid_cont = false;
                    break;
                }
            }
            if (!valid_cont) {
                ++i;
                continue;
            }
            out.append(s.data() + i, len);
            i += len;
            ++cp;
        }
        return out;
    }

    [[nodiscard]] static std::uint32_t pack_rgb(float r, float g, float b) noexcept {
        auto to_u8 = [](float v) noexcept -> std::uint32_t {
            return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(v * 255.0F)), 0, 255));
        };
        return (to_u8(r) << 16U) | (to_u8(g) << 8U) | to_u8(b);
    }

    static void append_json_escaped(std::string& out, std::string_view s) {
        out.push_back('"');
        for (const char ch : s) {
            if (ch == '"' || ch == '\\') out.push_back('\\');
            else if (static_cast<unsigned char>(ch) < 0x20U) continue;
            out.push_back(ch);
        }
        out.push_back('"');
    }

    static std::string rgb_to_hex(float r, float g, float b) {
        auto to_u8 = [](float v) noexcept -> unsigned {
            return static_cast<unsigned>(std::clamp(static_cast<int>(std::lround(v * 255.0F)), 0, 255));
        };
        char buf[10]{};
        std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", to_u8(r), to_u8(g), to_u8(b));
        return std::string(buf);
    }

    static bool hex_to_rgb(std::string_view s, float& out_r, float& out_g, float& out_b) noexcept {
        if (!s.empty() && s.front() == '#') s.remove_prefix(1U);
        if (s.size() != 6U) return false;
        auto hex = [](char c) noexcept -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
            if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
            return -1;
        };
        const int r0 = hex(s[0]), r1 = hex(s[1]), g0 = hex(s[2]), g1 = hex(s[3]), b0 = hex(s[4]), b1 = hex(s[5]);
        if (r0 < 0 || r1 < 0 || g0 < 0 || g1 < 0 || b0 < 0 || b1 < 0) return false;
        out_r = static_cast<float>((r0 << 4) | r1) / 255.0F;
        out_g = static_cast<float>((g0 << 4) | g1) / 255.0F;
        out_b = static_cast<float>((b0 << 4) | b1) / 255.0F;
        return true;
    }

    // Index of the '}' closing the object that opens at `open`, skipping braces inside strings
    // (a user label may contain '}'), or npos.
    static std::size_t find_json_object_end(std::string_view json, std::size_t open) noexcept {
        int depth = 0;
        bool in_str = false;
        for (std::size_t i = open; i < json.size(); ++i) {
            const char c = json[i];
            if (in_str) {
                if (c == '\\') ++i;
                else if (c == '"') in_str = false;
            } else if (c == '"') {
                in_str = true;
            } else if (c == '{') {
                ++depth;
            } else if (c == '}' && --depth == 0) {
                return i;
            }
        }
        return std::string_view::npos;
    }

    static void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7FU) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFU) {
            out.push_back(static_cast<char>(0xC0U | (cp >> 6U)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0xFFFFU) {
            out.push_back(static_cast<char>(0xE0U | (cp >> 12U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        } else if (cp <= 0x10FFFFU) {
            out.push_back(static_cast<char>(0xF0U | (cp >> 18U)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 12U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | ((cp >> 6U) & 0x3FU)));
            out.push_back(static_cast<char>(0x80U | (cp & 0x3FU)));
        }
    }

    static bool parse_hex4(std::string_view s, std::size_t pos, std::uint32_t& out) noexcept {
        if (pos + 4U > s.size()) return false;
        std::uint32_t v = 0U;
        for (std::size_t i = 0U; i < 4U; ++i) {
            const char c = s[pos + i];
            std::uint32_t d = 0U;
            if (c >= '0' && c <= '9') d = static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') d = static_cast<std::uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') d = static_cast<std::uint32_t>(10 + (c - 'A'));
            else return false;
            v = (v << 4U) | d;
        }
        out = v;
        return true;
    }

    // The position after `"key":` at `depth` levels of brackets, or npos. A label that reads like a
    // key ("shift", "theme") is a value, or deeper, and never matches.
    static std::size_t find_json_key(std::string_view json, std::string_view key, int depth) noexcept {
        int at = 0;
        for (std::size_t i = 0; i < json.size(); ++i) {
            const char c = json[i];
            if (c == '{' || c == '[') {
                ++at;
            } else if (c == '}' || c == ']') {
                --at;
            } else if (c == '"') {
                const std::size_t begin = ++i;
                while (i < json.size() && json[i] != '"') i += json[i] == '\\' ? 2U : 1U;
                if (i >= json.size()) return std::string_view::npos;
                if (at != depth || json.substr(begin, i - begin) != key) continue;
                std::size_t p = i + 1U;
                while (p < json.size() && (json[p] == ' ' || json[p] == '\t' || json[p] == '\n' || json[p] == '\r')) ++p;
                if (p < json.size() && json[p] == ':') return p + 1U;
            }
        }
        return std::string_view::npos;
    }

    // `obj`: the inside of an object, without its brackets.
    static std::string extract_json_string_field(std::string_view obj, std::string_view key) {
        std::size_t pos = find_json_key(obj, key, 0);
        if (pos == std::string_view::npos) return {};
        while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t')) ++pos;
        if (pos >= obj.size() || obj[pos] != '"') return {};
        ++pos;
        std::string val;
        while (pos < obj.size() && obj[pos] != '"') {
            if (obj[pos] == '\\' && pos + 1U < obj.size()) {
                ++pos;
                const char esc = obj[pos++];
                if (esc == 'u') {
                    std::uint32_t cp = 0U;
                    if (parse_hex4(obj, pos, cp)) {
                        pos += 4U;
                        if (cp >= 0xD800U && cp <= 0xDBFFU) {
                            std::uint32_t lo = 0U;
                            if (pos + 6U <= obj.size() && obj[pos] == '\\' && obj[pos + 1U] == 'u' &&
                                parse_hex4(obj, pos + 2U, lo) && lo >= 0xDC00U && lo <= 0xDFFFU) {
                                pos += 6U;
                                cp = 0x10000U + (((cp - 0xD800U) << 10U) | (lo - 0xDC00U));
                                append_utf8_codepoint(val, cp);
                            }
                            // Drop unpaired high surrogate instead of emitting invalid UTF-8.
                        } else if (cp >= 0xDC00U && cp <= 0xDFFFU) {
                            // Drop unpaired low surrogate instead of emitting invalid UTF-8.
                        } else if (cp != 0U) {
                            append_utf8_codepoint(val, cp);
                        }
                    } else {
                        // Skip malformed or truncated \u escape payload instead of leaking raw hex text.
                        pos = std::min(pos + 4U, obj.size());
                    }
                } else if (esc == 'n' || esc == 'r' || esc == 't') {
                    val.push_back(' ');
                } else if (esc == 'b' || esc == 'f') {
                    // Drop control characters.
                } else {
                    val.push_back(esc);
                }
            } else {
                val.push_back(obj[pos++]);
            }
        }
        return val;
    }

    static int extract_json_int_field(std::string_view obj, std::string_view key, int fallback) noexcept {
        std::size_t pos = find_json_key(obj, key, 0);
        if (pos == std::string_view::npos) return fallback;
        while (pos < obj.size() && (obj[pos] == ' ' || obj[pos] == '\t')) ++pos;
        if (pos >= obj.size()) return fallback;
        if (obj.substr(pos, 4U) == "true") return 1;
        if (obj.substr(pos, 5U) == "false") return 0;
        int val = fallback;
        (void)std::sscanf(std::string(obj.substr(pos, 16U)).c_str(), "%d", &val);
        return val;
    }

    // Serializes customized button coordinates/sizes/visibility, per-button metadata (label/icon/
    // custom_icon/colors), and global touch theme to JSON (v2, backward-compatible with v1).
    [[nodiscard]] std::string export_layout_json() const {
        const std::lock_guard<std::mutex> lock(m_);
        std::string out = "{\"version\":2,\"buttons\":{";
        bool first = true;
        char buf[128]{};
        for (const auto& b : buttons_) {
            if (b.id.empty()) continue;
            if (!first) out.push_back(',');
            first = false;
            append_json_escaped(out, b.id);
            std::snprintf(buf, sizeof(buf), ":[%.4f,%.4f,%.4f,%d]",
                          static_cast<double>(b.nx), static_cast<double>(b.ny),
                          static_cast<double>(b.size_short), b.visible ? 1 : 0);
            out += buf;
        }
        out += "},\"meta\":{";
        bool first_meta = true;
        for (const auto& b : buttons_) {
            if (b.id.empty()) continue;
            if (!first_meta) out.push_back(',');
            first_meta = false;
            append_json_escaped(out, b.id);
            out += ":{\"label\":";
            append_json_escaped(out, b.label);
            out += ",\"icon\":";
            append_json_escaped(out, wse::platform::touch_icon_name(b.icon));
            if (b.is_user) {
                out += ",\"dik\":" + std::to_string(static_cast<unsigned>(b.dik_code));
                out += ",\"scene\":";
                append_json_escaped(out, user_button_scene_name(b.scene));
                if (b.need_ctrl) out += ",\"ctrl\":1";
                if (b.need_shift) out += ",\"shift\":1";
                if (b.need_alt) out += ",\"alt\":1";
            }
            if (b.custom_icon) {
                out += ",\"custom_icon\":1";
            }
            if (b.has_custom_color) {
                out += ",\"fill\":";
                append_json_escaped(out, rgb_to_hex(b.custom_fill_r, b.custom_fill_g, b.custom_fill_b));
                out += ",\"rim\":";
                append_json_escaped(out, rgb_to_hex(b.custom_rim_r, b.custom_rim_g, b.custom_rim_b));
            }
            out.push_back('}');
        }
        for (const auto& [id, name] : kWheelLabels) {  // only the player's own names
            const std::string& label = *wheel_label_slot_locked(id);
            if (label == name) continue;
            if (!first_meta) out.push_back(',');
            first_meta = false;
            append_json_escaped(out, id);
            out += ":{\"label\":";
            append_json_escaped(out, label);
            out.push_back('}');
        }
        out += "},\"theme\":{\"fill\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.fill_r, cfg_.theme.fill_g, cfg_.theme.fill_b));
        out += ",\"rim\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.rim_r, cfg_.theme.rim_g, cfg_.theme.rim_b));
        out += ",\"active_fill\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.active_fill_r, cfg_.theme.active_fill_g, cfg_.theme.active_fill_b));
        out += ",\"active_rim\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.active_rim_r, cfg_.theme.active_rim_g, cfg_.theme.active_rim_b));
        out += ",\"icon\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.icon_r, cfg_.theme.icon_g, cfg_.theme.icon_b));
        out += ",\"active_icon\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.active_icon_r, cfg_.theme.active_icon_g, cfg_.theme.active_icon_b));
        out += ",\"wheel_fill\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.wheel_fill_r, cfg_.theme.wheel_fill_g, cfg_.theme.wheel_fill_b));
        out += ",\"wheel_active\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.wheel_active_r, cfg_.theme.wheel_active_g, cfg_.theme.wheel_active_b));
        out += ",\"wheel_rim\":";
        append_json_escaped(out, rgb_to_hex(cfg_.theme.wheel_rim_r, cfg_.theme.wheel_rim_g, cfg_.theme.wheel_rim_b));
        out += "}}";
        return out;
    }

    // Restores button positions/sizes/visibility, per-button metadata, and theme from JSON (v1 or v2).
    bool import_layout_json(std::string_view json) {
        const std::lock_guard<std::mutex> lock(m_);
        last_layout_json_ = std::string(json);
        return import_layout_json_locked(json);
    }

    // Buttons the player added in the controls editor. Their ids start with this prefix and their
    // `"meta"` entry also holds the key (`"dik"`), its modifiers and the scene.
    static constexpr std::string_view kUserButtonPrefix = "user_key_";
    static constexpr std::size_t kMaxUserButtons = 12U;

    [[nodiscard]] static std::string_view user_button_scene_name(TouchScene s) noexcept {
        switch (s) {
        case TouchScene::orders: return "orders";
        case TouchScene::campaign_map: return "campaign_map";
        case TouchScene::trade: return "trade";
        case TouchScene::party: return "party";
        default: return "battle";
        }
    }

    [[nodiscard]] static TouchScene user_button_scene(std::string_view name) noexcept {
        for (const TouchScene s : {TouchScene::orders, TouchScene::campaign_map, TouchScene::trade, TouchScene::party}) {
            if (name == user_button_scene_name(s)) return s;
        }
        return TouchScene::battle;
    }

    // Replaces the player's own buttons with the ones in `json` (none if it lists none). They sit at
    // the end of `buttons_`, so the other buttons keep their indices.
    void sync_user_buttons_locked(std::string_view json) {
        if (user_start_index_ < buttons_.size()) {
            for (std::size_t i = user_start_index_; i < buttons_.size(); ++i) {
                if (buttons_[i].pressed) set_key_locked(buttons_[i].dik_code, false);
            }
            const int first = static_cast<int>(user_start_index_);
            touches_.erase(std::remove_if(touches_.begin(), touches_.end(),
                                          [first](const ActiveTouch& t) { return t.button_index >= first; }),
                           touches_.end());
            buttons_.resize(user_start_index_);
            recompute_modifiers_locked();
        }
        std::size_t pos = find_json_key(json, "meta", 1);
        if (pos == std::string_view::npos) return;
        const std::string needle = "\"" + std::string(kUserButtonPrefix);
        while (buttons_.size() - user_start_index_ < kMaxUserButtons &&
               (pos = json.find(needle, pos)) != std::string_view::npos) {
            const std::size_t id_begin = pos + 1U;
            const std::size_t id_end = json.find('"', id_begin);
            if (id_end == std::string_view::npos) return;
            pos = id_end + 1U;
            if (json[id_begin - 2U] == '\\') continue;  // inside a label
            std::size_t open = pos;
            while (open < json.size() && (json[open] == ':' || json[open] == ' ' || json[open] == '\n' ||
                                          json[open] == '\r' || json[open] == '\t')) {
                ++open;
            }
            if (open >= json.size() || json[open] != '{') continue;
            const std::size_t close = find_json_object_end(json, open);
            if (close == std::string_view::npos) return;
            const std::string_view entry = json.substr(open + 1U, close - open - 1U);
            pos = close + 1U;
            const int dik_code = extract_json_int_field(entry, "dik", 0);
            if (dik_code <= 0 || dik_code > 255) continue;
            TouchButtonSpec b{};
            b.id = std::string(json.substr(id_begin, id_end - id_begin));
            const bool duplicate = std::any_of(buttons_.begin(), buttons_.end(),
                                               [&b](const TouchButtonSpec& other) { return other.id == b.id; });
            if (duplicate) continue;
            b.label = "Key";
            b.scene = user_button_scene(extract_json_string_field(entry, "scene"));
            b.icon = wse::platform::TouchIconId::star;
            b.action = OverlayActionKind::key_hold;
            b.dik_code = static_cast<std::uint8_t>(dik_code);
            b.need_ctrl = extract_json_int_field(entry, "ctrl", 0) != 0;
            b.need_shift = extract_json_int_field(entry, "shift", 0) != 0;
            b.need_alt = extract_json_int_field(entry, "alt", 0) != 0;
            b.ny = 0.30F;
            b.size_short = 0.100F;
            b.is_user = true;
            buttons_.push_back(std::move(b));
        }
    }

    bool import_layout_json_locked(std::string_view json) {
        std::size_t applied = 0U;
        sync_user_buttons_locked(json);

        auto find_button = [&](std::string_view id) -> TouchButtonSpec* {
            std::string_view mapped = id;
            if (mapped == "leave") mapped = "battle_tab";
            else if (mapped == "pause_drawer") mapped = "game_esc";
            for (auto& b : buttons_) {
                if (b.id == mapped) return &b;
            }
            return nullptr;
        };

        // 1. Parse `"buttons": { "id": [nx, ny, size, vis], ... }`
        const std::size_t bpos = find_json_key(json, "buttons", 1);
        if (bpos != std::string_view::npos) {
            const std::size_t open = json.find('{', bpos);
            if (open != std::string_view::npos) {
                std::size_t pos = open + 1U;
                while (pos < json.size()) {
                    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ',' || json[pos] == '\n' ||
                                                 json[pos] == '\r' || json[pos] == '\t')) {
                        ++pos;
                    }
                    if (pos >= json.size() || json[pos] == '}') break;
                    if (json[pos] != '"') break;
                    ++pos;
                    std::string id;
                    while (pos < json.size() && json[pos] != '"') {
                        if (json[pos] == '\\' && pos + 1U < json.size()) ++pos;
                        id.push_back(json[pos++]);
                    }
                    if (pos >= json.size()) break;
                    ++pos;
                    const std::size_t arr_open = json.find('[', pos);
                    const std::size_t arr_close = arr_open == std::string_view::npos ? std::string_view::npos
                                                                                     : json.find(']', arr_open);
                    if (arr_open == std::string_view::npos || arr_close == std::string_view::npos) break;
                    const std::string slice(json.substr(arr_open + 1U, arr_close - arr_open - 1U));
                    float nx = 0.0F, ny = 0.0F, sz = 0.0F;
                    int vis = 1;
                    if (std::sscanf(slice.c_str(), "%f,%f,%f,%d", &nx, &ny, &sz, &vis) >= 3) {
                        if (TouchButtonSpec* b = find_button(id)) {
                            b->nx = std::clamp(nx, 0.03F, 0.97F);
                            b->ny = std::clamp(ny, 0.04F, 0.96F);
                            b->size_short = std::clamp(sz, 0.06F, 0.24F);
                            b->visible = (vis != 0);
                            ++applied;
                        }
                    }
                    pos = arr_close + 1U;
                }
            }
        }

        // 2. Parse optional `"meta": { "id": { "label": "...", "icon": "...", "custom_icon": 1, "fill": "#..", "rim": "#.." } }`
        const std::size_t mpos = find_json_key(json, "meta", 1);
        if (mpos != std::string_view::npos) {
            reset_wheel_labels_locked();  // a wedge the layout does not name has its built-in name
            const std::size_t open = json.find('{', mpos);
            if (open != std::string_view::npos) {
                std::size_t pos = open + 1U;
                while (pos < json.size()) {
                    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ',' || json[pos] == '\n' ||
                                                 json[pos] == '\r' || json[pos] == '\t')) {
                        ++pos;
                    }
                    if (pos >= json.size() || json[pos] == '}') break;
                    if (json[pos] != '"') break;
                    ++pos;
                    std::string id;
                    while (pos < json.size() && json[pos] != '"') {
                        if (json[pos] == '\\' && pos + 1U < json.size()) ++pos;
                        id.push_back(json[pos++]);
                    }
                    if (pos >= json.size()) break;
                    ++pos;
                    const std::size_t obj_open = json.find('{', pos);
                    const std::size_t obj_close = obj_open == std::string_view::npos ? std::string_view::npos
                                                                                     : find_json_object_end(json, obj_open);
                    if (obj_open == std::string_view::npos || obj_close == std::string_view::npos) break;
                    const std::string_view entry = json.substr(obj_open + 1U, obj_close - obj_open - 1U);
                    if (TouchButtonSpec* b = find_button(id)) {
                        const std::string lbl = extract_json_string_field(entry, "label");
                        if (!lbl.empty()) {
                            b->label = truncate_utf8_codepoints(lbl, 18U);
                        }
                        const std::string ic = extract_json_string_field(entry, "icon");
                        if (!ic.empty()) {
                            const auto parsed_ic = wse::platform::touch_icon_from_name(ic);
                            if (parsed_ic != wse::platform::TouchIconId::none) {
                                b->icon = parsed_ic;
                            }
                        }
                        b->custom_icon = extract_json_int_field(entry, "custom_icon", 0) != 0;
                        const std::string fill_hex = extract_json_string_field(entry, "fill");
                        const std::string rim_hex = extract_json_string_field(entry, "rim");
                        float fr = 0.0F, fg = 0.0F, fb = 0.0F, rr = 0.0F, rg = 0.0F, rb = 0.0F;
                        if (hex_to_rgb(fill_hex, fr, fg, fb)) {
                            b->has_custom_color = true;
                            b->custom_fill_r = fr; b->custom_fill_g = fg; b->custom_fill_b = fb;
                            if (hex_to_rgb(rim_hex, rr, rg, rb)) {
                                b->custom_rim_r = rr; b->custom_rim_g = rg; b->custom_rim_b = rb;
                            }
                        } else {
                            b->has_custom_color = false;
                        }
                        ++applied;
                    } else if (std::string* wlbl = wheel_label_slot_locked(id)) {
                        const std::string lbl = extract_json_string_field(entry, "label");
                        if (!lbl.empty()) {
                            *wlbl = truncate_utf8_codepoints(lbl, 18U);
                            ++applied;
                        }
                    }
                    pos = obj_close + 1U;
                }
            }
        }

        // 3. Parse optional `"theme": { "fill": "#..", ... }`
        const std::size_t tpos = find_json_key(json, "theme", 1);
        if (tpos != std::string_view::npos) {
            const std::size_t open = json.find('{', tpos);
            const std::size_t close = open == std::string_view::npos ? std::string_view::npos : find_json_object_end(json, open);
            if (open != std::string_view::npos && close != std::string_view::npos) {
                const std::string_view tobj = json.substr(open + 1U, close - open - 1U);
                auto load_rgb = [&](std::string_view k, float& r, float& g, float& b) {
                    const std::string h = extract_json_string_field(tobj, k);
                    if (!h.empty()) (void)hex_to_rgb(h, r, g, b);
                };
                load_rgb("fill", cfg_.theme.fill_r, cfg_.theme.fill_g, cfg_.theme.fill_b);
                load_rgb("rim", cfg_.theme.rim_r, cfg_.theme.rim_g, cfg_.theme.rim_b);
                load_rgb("active_fill", cfg_.theme.active_fill_r, cfg_.theme.active_fill_g, cfg_.theme.active_fill_b);
                load_rgb("active_rim", cfg_.theme.active_rim_r, cfg_.theme.active_rim_g, cfg_.theme.active_rim_b);
                load_rgb("icon", cfg_.theme.icon_r, cfg_.theme.icon_g, cfg_.theme.icon_b);
                load_rgb("active_icon", cfg_.theme.active_icon_r, cfg_.theme.active_icon_g, cfg_.theme.active_icon_b);
                load_rgb("wheel_fill", cfg_.theme.wheel_fill_r, cfg_.theme.wheel_fill_g, cfg_.theme.wheel_fill_b);
                load_rgb("wheel_active", cfg_.theme.wheel_active_r, cfg_.theme.wheel_active_g, cfg_.theme.wheel_active_b);
                load_rgb("wheel_rim", cfg_.theme.wheel_rim_r, cfg_.theme.wheel_rim_g, cfg_.theme.wheel_rim_b);
                ++applied;
            }
        }
        return applied > 0U;
    }

    // Returns live viewport-space circles for visible buttons using user-picked external PNG icons.
    // Maps through the same letterbox rect as Vulkan Present when viewport aspect differs from
    // the game backbuffer, so custom icons stay aligned on 16:9 / 4:3 / tablet displays.
    [[nodiscard]] std::vector<CustomIconButtonPos> visible_custom_icon_buttons(std::uint32_t viewport_w,
                                                                               std::uint32_t viewport_h) const {
        std::vector<CustomIconButtonPos> out;
        if (viewport_w == 0U || viewport_h == 0U) return out;
        const std::lock_guard<std::mutex> lock(m_);
        const bool touch_ui = cfg_.show_touch_controls && input_mode_ == ActiveInputMode::touch;
        const bool pad_wheel = input_mode_ == ActiveInputMode::gamepad && radial_pointer_ == kPadRadialPointer;
        if (!touch_ui && !pad_wheel) return out;  // a controller's wheel has names too, but no buttons
        float rx = 0.0F;
        float ry = 0.0F;
        float rw = static_cast<float>(viewport_w);
        float rh = static_cast<float>(viewport_h);
        if (screen_w_ > 0 && screen_h_ > 0) {
            const std::int64_t lhs = static_cast<std::int64_t>(viewport_w) * screen_h_;
            const std::int64_t rhs = static_cast<std::int64_t>(viewport_h) * screen_w_;
            if (lhs > rhs) {
                rh = static_cast<float>(viewport_h);
                rw = std::max(1.0F, static_cast<float>(rhs) / static_cast<float>(screen_h_));
                rx = (static_cast<float>(viewport_w) - rw) * 0.5F;
            } else if (lhs < rhs) {
                rw = static_cast<float>(viewport_w);
                rh = std::max(1.0F, static_cast<float>(lhs) / static_cast<float>(screen_w_));
                ry = (static_cast<float>(viewport_h) - rh) * 0.5F;
            }
        }
        const float idle_a = cfg_.opacity;
        const float press_a = std::min(0.92F, cfg_.opacity + 0.30F);
        const float short_side = std::min(rw, rh);
        const float ch = std::clamp(short_side * 0.022F, 11.0F, 15.0F);
        for (const auto& b : buttons_) {
            if (!touch_ui || !is_button_visible_locked(b)) continue;
            const std::string& label = shown_name_locked(b.id, b.label);
            const bool need_unicode_label = cfg_.show_button_labels && !label.empty() && has_non_ascii(label);
            if (!b.custom_icon && !need_unicode_label) continue;
            float cx = 0.0F, cy = 0.0F, cr = 0.0F;
            button_pixel_circle_locked(b, rw, rh, cx, cy, cr);
            const bool hi = b.pressed || b.latched;
            const float a = !b.enabled ? (idle_a * 0.32F) : (hi ? press_a : idle_a);
            const float ly = (cy + cr + ch * 0.95F < rh - 4.0F) ? (cy + cr + ch * 0.72F)
                                                                : (cy - cr - ch * 0.72F);
            const float ic_r = hi ? cfg_.theme.active_icon_r : cfg_.theme.icon_r;
            const float ic_g = hi ? cfg_.theme.active_icon_g : cfg_.theme.icon_g;
            const float ic_b = hi ? cfg_.theme.active_icon_b : cfg_.theme.icon_b;
            const float icon_a = b.enabled ? std::min(1.0F, a + 0.25F) : a;
            out.push_back(CustomIconButtonPos{
                b.id,
                rx + cx,
                ry + cy,
                cr,
                icon_a,
                need_unicode_label ? label : std::string(),
                ry + ly,
                ch,
                pack_rgb(ic_r, ic_g, ic_b),
            });
        }
        if (radial_mode_ != RadialMode::none && radial_open_ && scene_ == TouchScene::battle) {
            constexpr float kPi = 3.14159265358979323846F;
            constexpr float kTwoPi = 6.28318530717958647692F;
            const bool is_orders = (radial_mode_ == RadialMode::orders);
            const int wedges = is_orders ? 6 : 4;
            const float uw = rw * (1.0F - safe_area_.left - safe_area_.right);
            const float uh = rh * (1.0F - safe_area_.top - safe_area_.bottom);
            const float r_out = short_side * (is_orders ? 0.195F : 0.160F) * aspect_button_scale(uw, uh);
            const float r_in = r_out * 0.34F;
            // The wheel is placed in the game's pixels, which are fewer than the screen's above 1080p.
            const float px = screen_w_ > 0 ? rw / static_cast<float>(screen_w_) : 1.0F;
            const float edge = r_out + 12.0F * px;
            const float wcx = std::clamp(pad_wheel ? rw * 0.5F : radial_anchor_x_ * px, edge, rw - edge);
            const float wcy = std::clamp(pad_wheel ? rh * 0.5F : radial_anchor_y_ * px, edge, rh - edge);
            const float step = kTwoPi / static_cast<float>(wedges);
            const float ring_thick = r_out - r_in;
            const float label_h = std::clamp(ring_thick * 0.155F, 10.0F, 14.0F);
            const float mid_r = 0.5F * (r_in + r_out);
            const TouchThemeColors& th = cfg_.theme;
            for (int i = 0; i < wedges; ++i) {
                const std::string& lbl = shown_wedge_locked(is_orders, i);
                if (lbl.empty() || !has_non_ascii(lbl)) continue;
                const float center_a = -kPi * 0.5F + static_cast<float>(i) * step;
                const float ix = wcx + std::cos(center_a) * mid_r;
                const float iy = wcy + std::sin(center_a) * mid_r;
                const bool sel = (radial_selected_ == i);
                const float fg_r = sel ? th.active_icon_r : th.icon_r;
                const float fg_g = sel ? th.active_icon_g : th.icon_g;
                const float fg_b = sel ? th.active_icon_b : th.icon_b;
                const float fg_a = sel ? 0.98F : 0.88F;
                out.push_back(CustomIconButtonPos{
                    (is_orders ? "wheel_orders_" : "wheel_weapon_") + std::to_string(i),
                    rx + ix,
                    ry + iy,
                    0.0F,
                    fg_a,
                    lbl,
                    ry + iy + ring_thick * 0.22F,
                    label_h,
                    pack_rgb(fg_r, fg_g, fg_b),
                });
            }
            const std::string& center_lbl = shown_wedge_locked(is_orders, -1);
            if (!center_lbl.empty() && has_non_ascii(center_lbl)) {
                out.push_back(CustomIconButtonPos{
                    is_orders ? "wheel_orders_cancel" : "wheel_weapon_next",
                    rx + wcx,
                    ry + wcy,
                    0.0F,
                    0.92F,
                    center_lbl,
                    ry + wcy + r_in * 0.42F,
                    std::max(9.0F, label_h * 0.85F),
                    pack_rgb(th.active_icon_r, th.active_icon_g, th.active_icon_b),
                });
            }
        }
        return out;
    }

    // Applies automatically detected mod controls (from `detect_mod_controls`) into the
    // assignable extra slots without overwriting user-customized buttons.
    void apply_detected_mod_controls(const wse::platform::DetectedModControls& detected) {
        const std::lock_guard<std::mutex> lock(m_);
        if (detected.crouch_supported) {
            battle_ctx_.known_mask |= BattleContextFlags::kCrouchAllowed;
            battle_ctx_.value_mask |= BattleContextFlags::kCrouchAllowed;
        }
        detected_mod_controls_ = detected;
        place_detected_mod_controls_locked();
        detected_mod_controls_json_ = wse::platform::detected_mod_controls_to_json(detected);
        if (!last_layout_json_.empty()) {
            (void)import_layout_json_locked(last_layout_json_);
        }
    }

    void place_detected_mod_controls_locked() {
        // Populate extra slots 0..9 along the upper-right / mid-left edge cleanly.
        std::size_t slot = 0U;
        for (const auto& mod_btn : detected_mod_controls_.buttons) {
            if (slot >= 10U) break;
            const std::size_t idx = extra_start_index_ + slot;
            if (idx >= buttons_.size()) break;
            TouchButtonSpec& dst = buttons_[idx];
            dst.id = mod_btn.id;
            dst.label = mod_btn.label;
            dst.icon = mod_btn.icon;
            dst.dik_code = mod_btn.dik_code;
            dst.need_ctrl = mod_btn.need_ctrl;
            dst.need_shift = mod_btn.need_shift;
            dst.action = mod_btn.toggle_mode ? OverlayActionKind::key_toggle : OverlayActionKind::key_hold;
            dst.visible = true;
            dst.enabled = true;
            ++slot;
        }
        detected_mod_count_ = slot;  // the buttons placed, before the loop below runs `slot` to 10
        // Hide unused extra slots unless manually enabled.
        for (; slot < 10U; ++slot) {
            const std::size_t idx = extra_start_index_ + slot;
            if (idx < buttons_.size()) {
                buttons_[idx].visible = false;
            }
        }
        mods_expanded_ = false;
        for (auto& b : buttons_) {
            if (b.id == "mod_menu") {
                b.latched = false;
            }
        }
    }

    [[nodiscard]] std::string detected_mod_controls_json() const {
        const std::lock_guard<std::mutex> lock(m_);
        return detected_mod_controls_json_;
    }

    void set_cheats_enabled(bool enabled, bool auto_expand = false) {
        const std::lock_guard<std::mutex> lock(m_);
        cfg_.cheats_enabled = enabled;
        if (!enabled) {
            cheats_expanded_ = false;
        } else if (auto_expand) {
            cheats_expanded_ = true;
        }
        for (auto& b : buttons_) {
            if (b.id == "cheat_menu") b.latched = cheats_expanded_;
        }
        recompute_modifiers_locked();
    }
    [[nodiscard]] bool cheats_enabled() const {
        const std::lock_guard<std::mutex> lock(m_);
        return cfg_.cheats_enabled;
    }

    // Whether the inventory has an item picked up. The cursor then stays where the finger left it,
    // as the item is drawn there; it leaves the window once the item is put down.
    void set_item_held(bool held) {
        const std::lock_guard<std::mutex> lock(m_);
        if (item_held_ == held) return;
        item_held_ = held;
        if (!held && parks_cursor_locked() && cursor_x_ >= 0) park_frames_ = kParkCursorFrames;
    }

    // ---- Scene & Cursor State ----
    void on_show_cursor(bool visible) {
        UiActionFn ui_sink;
        bool vis_changed = false;
        {
            const std::lock_guard<std::mutex> lock(m_);
            vis_changed = (cursor_visible_ != visible);
            cursor_visible_ = visible;
            if (!manual_scene_override_ && !force_cursor_mode_) {
                const TouchScene prev = scene_;
                if (!visible) {
                    if (scene_ != TouchScene::orders) {
                        scene_ = TouchScene::battle;
                    }
                    if (vis_changed) {
                        cursor_x_ = screen_w_ / 2;
                        cursor_y_ = screen_h_ / 2;
                        park_frames_ = 0;
                        relative_cursor_read_ = false;
                    }
                    reset_menu_zoom_locked();
                } else if (scene_ == TouchScene::battle || scene_ == TouchScene::orders) {
                    scene_ = inferred_ui_scene_;
                }
                if (scene_ != prev) {
                    on_scene_changed_locked(prev, scene_);
                }
            }
            if (vis_changed) {
                ui_sink = on_ui_action_;
            }
        }
        if (vis_changed && ui_sink) {
            ui_sink(visible ? "cursor_visible" : "cursor_hidden");
        }
    }

    [[nodiscard]] bool cursor_visible() const {
        const std::lock_guard<std::mutex> lock(m_);
        return cursor_visible_;
    }

    // Whether the last finger down landed on an on-screen control (or in the layout editor), so
    // the game never saw it.
    [[nodiscard]] bool last_touch_on_control() const {
        const std::lock_guard<std::mutex> lock(m_);
        return last_touch_on_control_;
    }

    void set_inferred_scene(TouchScene s) {
        const std::lock_guard<std::mutex> lock(m_);
        const bool left_battle_screen = battle_screen_open_locked() && s != TouchScene::battle;
        last_inferred_scene_ = s;
        // The cursor stayed inside the window over the battle; a menu may take it out again.
        if (left_battle_screen && parks_cursor_locked()) park_frames_ = kParkCursorFrames;
        if (s != TouchScene::battle && s != TouchScene::orders) {
            inferred_ui_scene_ = s;
        }
        if (force_cursor_mode_) {
            const TouchScene prev = scene_;
            scene_ = TouchScene::screens;
            if (scene_ != prev) {
                on_scene_changed_locked(prev, scene_);
            }
            return;
        }
        if (!manual_scene_override_) {
            // When mbTacticalWindow (battle) is on top but the game is showing the mouse cursor
            // (e.g. Viking Conquest's 3D settlement menu, Backspace tactical map, or any mod's
            // interactive in-scene presentation), stay in cursor-tap UI mode instead of covering
            // the menu with battle controls.
            // The Orders sub-pad belongs to the battle and the game knows nothing of it: "battle",
            // which is told every frame, leaves it open (its Back button closes it).
            const TouchScene effective = (s == TouchScene::battle && cursor_visible_) ? TouchScene::screens
                                         : (s == TouchScene::battle && scene_ == TouchScene::orders) ? TouchScene::orders
                                                                                                     : s;
            const TouchScene prev = scene_;
            scene_ = effective;
            if (effective == TouchScene::battle || effective == TouchScene::orders) {
                reset_menu_zoom_locked();
            }
            if (scene_ != prev) {
                on_scene_changed_locked(prev, scene_);
            }
        }
    }

    // Escape hatch from the in-game Quick Options menu: hides battle/map buttons and forces
    // plain cursor-tap input even if a mod shows a custom clickable UI with the cursor hidden.
    void set_force_cursor_mode(bool enabled) {
        const std::lock_guard<std::mutex> lock(m_);
        if (force_cursor_mode_ == enabled) return;
        force_cursor_mode_ = enabled;
        const TouchScene prev = scene_;
        if (enabled) {
            manual_scene_override_ = false;
            scene_ = TouchScene::screens;
        } else if (!manual_scene_override_) {
            const TouchScene target =
                (last_inferred_scene_ == TouchScene::battle)
                    ? (cursor_visible_ ? TouchScene::screens : TouchScene::battle)
                    : inferred_ui_scene_;
            scene_ = target;
            if (target == TouchScene::battle || target == TouchScene::orders) {
                reset_menu_zoom_locked();
            }
        }
        if (scene_ != prev) {
            on_scene_changed_locked(prev, scene_);
        }
    }

    [[nodiscard]] bool force_cursor_mode() const {
        const std::lock_guard<std::mutex> lock(m_);
        return force_cursor_mode_;
    }

    void set_battle_context(const BattleContextFlags& ctx) {
        const std::lock_guard<std::mutex> lock(m_);
        battle_ctx_ = ctx;
    }

    [[nodiscard]] TouchScene current_scene() const {
        const std::lock_guard<std::mutex> lock(m_);
        return scene_;
    }

    [[nodiscard]] ActiveInputMode active_input_mode() const {
        const std::lock_guard<std::mutex> lock(m_);
        return input_mode_;
    }

    [[nodiscard]] MenuZoomView menu_zoom_view() const {
        const std::lock_guard<std::mutex> lock(m_);
        return menu_zoom_;
    }

    static void record_session_input(SessionEventTag tag, std::int32_t a, std::int32_t b = 0,
                                     float fx = 0.0F, float fy = 0.0F) {
        auto& log = SessionLog::shared();
        if (log.mode() == SessionMode::record) {
            log.record_input(SessionInputEvent{tag, a, b, fx, fy});
        }
    }

    // ---- Physical Keyboard & Mouse (Desktop Mode / DeX / Host) ----
    // Encodes Win32 WM_KEYDOWN / WM_KEYUP lParam: repeat count (1), 7-bit OEM scan code,
    // extended-key flag (bit 24 for arrows/nav/RCtrl/RAlt/NumpadEnter/NumpadDivide/Win/Apps),
    // previous-key-state (bit 30), and transition-state (bit 31).
    [[nodiscard]] static std::uint64_t make_key_lparam(std::uint8_t dik_code, bool down, bool was_down) noexcept {
        std::uint64_t lp = 1ULL;  // repeat count = 1
        lp |= static_cast<std::uint64_t>(dik_code & 0x7FU) << 16U;
        if ((dik_code & 0x80U) != 0U) {
            lp |= (1ULL << 24U);  // extended key
        }
        if (was_down || !down) {
            lp |= (1ULL << 30U);  // previous key state
        }
        if (!down) {
            lp |= (1ULL << 31U);  // transition state (key release)
        }
        return lp;
    }

    void inject_key(std::uint8_t dik_code, bool down, std::uint32_t vk_code = 0U, bool switch_input_mode = true) {
        record_session_input(SessionEventTag::input_key, static_cast<std::int32_t>(dik_code), down ? 1 : 0);
        PostWindowMsgFn sink;
        std::uint64_t lparam = 0U;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (switch_input_mode) {
                if (input_mode_ == ActiveInputMode::gamepad) release_gamepad_state_locked();
                input_mode_ = ActiveInputMode::keyboard_mouse;
            }
            const bool was_down = (dik_code != 0U && keys_[dik_code] != 0U);
            lparam = make_key_lparam(dik_code, down, was_down);
            if (dik_code == dik::kLCtrl) {
                phys_ctrl_ = down;
                recompute_modifiers_locked();
            } else if (dik_code == dik::kLShift) {
                phys_shift_ = down;
                recompute_modifiers_locked();
            } else if (dik_code == dik::kLAlt) {
                phys_alt_ = down;
                recompute_modifiers_locked();
            } else {
                if (down) set_key_locked(dik_code, true);
                else release_key_once_read_locked(dik_code);
            }
            if (dik_code != 0U && vk_code != 0U) {
                held_phys_dik_vk_[dik_code] = down ? vk_code : 0U;
            }
            sink = post_msg_;
        }
        if (sink && vk_code != 0U) {
            sink(down ? 0x0100U : 0x0101U, vk_code, lparam);  // WM_KEYDOWN / WM_KEYUP
        }
    }

    // Injects a single character directly into USER32 `WM_CHAR` for physical keyboard typing
    // (after `inject_key` already delivered `WM_KEYDOWN`), avoiding duplicate `WM_KEYDOWN`/`WM_KEYUP`
    // pairs on Backspace and Enter.
    void inject_char(std::uint32_t codepoint, std::uint8_t dik_code = 0U) {
        if (codepoint == 0U || codepoint > 0xFFFFU) return;
        PostWindowMsgFn sink;
        {
            const std::lock_guard<std::mutex> lock(m_);
            sink = post_msg_;
        }
        if (!sink) return;
        const std::uint64_t lp = 1ULL | (static_cast<std::uint64_t>(dik_code & 0x7FU) << 16U);
        sink(0x0102U, codepoint, lp);  // WM_CHAR
    }

    // Injects UTF-16 / ASCII text from Android's soft keyboard or physical keyboard into USER32 `WM_CHAR`.
    void inject_text_utf8(std::string_view utf8) {
        PostWindowMsgFn sink;
        {
            const std::lock_guard<std::mutex> lock(m_);
            sink = post_msg_;
        }
        if (!sink) return;
        std::size_t i = 0U;
        while (i < utf8.size()) {
            std::uint32_t cp = 0U;
            const auto b0 = static_cast<std::uint8_t>(utf8[i]);
            if (b0 < 0x80U) {
                cp = b0;
                i += 1U;
            } else if ((b0 & 0xE0U) == 0xC0U && i + 1U < utf8.size()) {
                cp = ((b0 & 0x1FU) << 6U) | (static_cast<std::uint8_t>(utf8[i + 1U]) & 0x3FU);
                i += 2U;
            } else if ((b0 & 0xF0U) == 0xE0U && i + 2U < utf8.size()) {
                cp = ((b0 & 0x0FU) << 12U) | ((static_cast<std::uint8_t>(utf8[i + 1U]) & 0x3FU) << 6U) |
                     (static_cast<std::uint8_t>(utf8[i + 2U]) & 0x3FU);
                i += 3U;
            } else {
                ++i;
                continue;
            }
            if (cp == '\n') {
                sink(0x0100U, 0x0DU, 0U);  // VK_RETURN
                sink(0x0102U, 0x0DU, 0U);
                sink(0x0101U, 0x0DU, 0U);
            } else if (cp == '\b') {
                sink(0x0100U, 0x08U, 0U);  // VK_BACK
                sink(0x0102U, 0x08U, 0U);
                sink(0x0101U, 0x08U, 0U);
            } else if (cp <= 0xFFFFU) {
                sink(0x0102U, cp, 1U);  // WM_CHAR
            }
        }
    }

    void inject_mouse_move_abs(int x, int y) {
        record_session_input(SessionEventTag::input_mouse_abs, x, y);
        PostWindowMsgFn sink;
        int cx = 0;
        int cy = 0;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (input_mode_ == ActiveInputMode::gamepad) release_gamepad_state_locked();
            input_mode_ = ActiveInputMode::keyboard_mouse;
            float bbx = static_cast<float>(x);
            float bby = static_cast<float>(y);
            map_surface_to_backbuffer_locked(bbx, bby);
            const int nx = std::clamp(static_cast<int>(std::lround(bbx)), 0, screen_w_ - 1);
            const int ny = std::clamp(static_cast<int>(std::lround(bby)), 0, screen_h_ - 1);
            add_mouse_delta_float_locked(static_cast<float>(nx - cursor_x_), static_cast<float>(ny - cursor_y_));
            cursor_x_ = nx;
            cursor_y_ = ny;
            cx = cursor_x_;
            cy = cursor_y_;
            sink = post_msg_;
        }
        if (sink) {
            sink(0x0200U, 0U, pack_lparam(cx, cy));  // WM_MOUSEMOVE
        }
    }

    void inject_mouse_delta(int dx, int dy) {
        record_session_input(SessionEventTag::input_mouse_delta, dx, dy);
        PostWindowMsgFn sink;
        int cx = 0;
        int cy = 0;
        bool emit_move = false;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (input_mode_ == ActiveInputMode::gamepad) release_gamepad_state_locked();
            input_mode_ = ActiveInputMode::keyboard_mouse;
            mouse_dx_ = static_cast<int>(std::clamp<std::int64_t>(
                static_cast<std::int64_t>(mouse_dx_) + dx,
                std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
            mouse_dy_ = static_cast<int>(std::clamp<std::int64_t>(
                static_cast<std::int64_t>(mouse_dy_) + dy,
                std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
            push_mouse_event_locked(0U, static_cast<std::uint32_t>(dx));
            push_mouse_event_locked(4U, static_cast<std::uint32_t>(dy));
            const bool moved_cursor = advance_relative_cursor_locked(dx, dy);
            emit_move = moved_cursor && cursor_visible_;
            cx = cursor_x_;
            cy = cursor_y_;
            sink = post_msg_;
        }
        if (emit_move && sink) {
            sink(0x0200U, 0U, pack_lparam(cx, cy));  // WM_MOUSEMOVE
        }
    }

    void inject_mouse_button(int button, bool down) {
        record_session_input(SessionEventTag::input_mouse_btn, button, down ? 1 : 0);
        PostWindowMsgFn sink;
        int cx = 0;
        int cy = 0;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (input_mode_ == ActiveInputMode::gamepad) release_gamepad_state_locked();
            input_mode_ = ActiveInputMode::keyboard_mouse;
            if (down) set_mouse_button_locked(button, true);
            else release_mouse_button_once_read_locked(button);
            cx = cursor_x_;
            cy = cursor_y_;
            sink = post_msg_;
        }
        if (sink) {
            std::uint32_t msg = 0U;
            if (button == 0) msg = down ? 0x0201U : 0x0202U;       // WM_LBUTTONDOWN / UP
            else if (button == 1) msg = down ? 0x0204U : 0x0205U;  // WM_RBUTTONDOWN / UP
            else if (button == 2) msg = down ? 0x0207U : 0x0208U;  // WM_MBUTTONDOWN / UP
            if (msg != 0U) {
                sink(msg, down ? 1U : 0U, pack_lparam(cx, cy));
            }
        }
    }

    void inject_mouse_wheel(int wheel_delta) {
        record_session_input(SessionEventTag::input_mouse_wheel, wheel_delta, 0);
        PostWindowMsgFn sink;
        int cx = 0;
        int cy = 0;
        {
            const std::lock_guard<std::mutex> lock(m_);
            mouse_dz_ += wheel_delta;
            push_mouse_event_locked(8U, static_cast<std::uint32_t>(wheel_delta));
            cx = cursor_x_;
            cy = cursor_y_;
            sink = post_msg_;
        }
        if (sink) {
            const auto wp = static_cast<std::uint64_t>(static_cast<std::uint16_t>(wheel_delta)) << 16U;
            sink(0x020AU, wp, pack_lparam(cx, cy));  // WM_MOUSEWHEEL
        }
    }

    // ---- Gamepad (XInput + full native Battle / Campaign Map / UI translation) ----
    void update_gamepad(std::uint32_t user_index, const XInputPadState& state) {
        if (user_index >= 4U) return;
        PostWindowMsgFn msg_sink;
        UiActionFn ui_sink;
        std::string triggered_ui_action;
        std::vector<std::pair<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>> queued_msgs;
        {
            const std::lock_guard<std::mutex> lock(m_);
            const XInputPadState prev = pads_[user_index];
            pads_[user_index] = state;
            pads_[user_index].packet_number = prev.packet_number + 1U;
            const int dz_raw = static_cast<int>(cfg_.gamepad_deadzone * 32767.0F);
            const bool pad_active = state.connected &&
                (state.buttons != 0U || state.left_trigger > 24U || state.right_trigger > 24U ||
                 std::abs(state.thumb_lx) > dz_raw || std::abs(state.thumb_ly) > dz_raw ||
                 std::abs(state.thumb_rx) > dz_raw || std::abs(state.thumb_ry) > dz_raw);
            // A controller that connects (or is there when the game starts) takes over at once, so
            // the touch buttons hide until the screen is touched again.
            const bool just_connected = state.connected && !prev.connected;
            if ((pad_active || just_connected) && cfg_.gamepad_enabled && user_index == 0U) {
                if (input_mode_ != ActiveInputMode::gamepad && cursor_x_ < 0) {
                    // The cursor was parked off-screen after a tap: bring it back to the middle.
                    cursor_x_ = screen_w_ / 2;
                    cursor_y_ = screen_h_ / 2;
                    queued_msgs.push_back({0x0200U, {0U, pack_lparam(cursor_x_, cursor_y_)}});
                }
                input_mode_ = ActiveInputMode::gamepad;
            }

            if (user_index == 0U) {
                msg_sink = post_msg_;
                ui_sink = on_ui_action_;
                if (!state.connected || !cfg_.gamepad_enabled) {
                    release_gamepad_state_locked();
                } else {
                    translate_gamepad_buttons_locked(prev, state, queued_msgs, triggered_ui_action);
                }
            }
        }
        if (msg_sink) {
            for (const auto& ev : queued_msgs) {
                msg_sink(ev.first, ev.second.first, ev.second.second);
            }
        }
        if (ui_sink && !triggered_ui_action.empty()) {
            ui_sink(triggered_ui_action);
        }
    }

    // ---- Opt-in Gyro Aiming (active only while zooming/aiming when enabled) ----
    // Android TYPE_GYROSCOPE in landscape (ROTATION_90): values[0] (device X, vertical) = yaw,
    // values[1] (device Y, horizontal) = pitch. Under ROTATION_270 both axes flip sign.
    void on_gyro_sample(float rad_per_sec_x, float rad_per_sec_y, float dt_sec, bool rotated_270 = false) {
        const std::lock_guard<std::mutex> lock(m_);
        if (!cfg_.gyro_enabled || !zoom_active_ || scene_ != TouchScene::battle) {
            return;
        }
        if (!std::isfinite(rad_per_sec_x) || !std::isfinite(rad_per_sec_y) || dt_sec <= 0.0F || dt_sec > 0.25F) {
            return;
        }
        // Low-pass filter (alpha = 0.35) + small deadzone to suppress hand tremor.
        gyro_lp_x_ = gyro_lp_x_ * 0.65F + rad_per_sec_x * 0.35F;
        gyro_lp_y_ = gyro_lp_y_ * 0.65F + rad_per_sec_y * 0.35F;
        const float yaw_rate = (std::fabs(gyro_lp_x_) < 0.025F) ? 0.0F : gyro_lp_x_;
        const float pitch_rate = (std::fabs(gyro_lp_y_) < 0.025F) ? 0.0F : gyro_lp_y_;
        const float scale = 320.0F * cfg_.gyro_sensitivity * cfg_.aim_sensitivity * dt_sec;
        const float rot_sign = rotated_270 ? -1.0F : 1.0F;
        const float sy = cfg_.gyro_invert_y ? -1.0F : 1.0F;
        add_mouse_delta_float_locked(-yaw_rate * scale * rot_sign, -pitch_rate * scale * rot_sign * sy);
    }

    // ---- Android Multi-Touch Input (`action`: 0=DOWN, 1=UP, 2=MOVE, 3=CANCEL) ----
    void on_touch_event(int pointer_id, int action, float x_px, float y_px) {
        record_session_input(SessionEventTag::input_touch, pointer_id, action, x_px, y_px);
        PostWindowMsgFn msg_sink;
        UiActionFn ui_sink;
        std::string triggered_ui_action;
        int move_cx = -1;
        int move_cy = -1;
        int flush_btn = -1;
        int flush_cx = 0;
        int flush_cy = 0;

        {
            const std::lock_guard<std::mutex> lock(m_);
            if (input_mode_ == ActiveInputMode::gamepad) release_gamepad_state_locked();
            input_mode_ = ActiveInputMode::touch;
            float bx = x_px;
            float by = y_px;
            map_surface_to_backbuffer_locked(bx, by);
            const float nx = std::clamp(bx / static_cast<float>(screen_w_), 0.0F, 1.0F);
            const float ny = std::clamp(by / static_cast<float>(screen_h_), 0.0F, 1.0F);

            if (action == 0) last_touch_on_control_ = true;  // until the game itself gets it, below
            if (edit_mode_) {
                const float w = static_cast<float>(screen_w_);
                const float h = static_cast<float>(screen_h_);
                const float left = safe_area_.left * w;
                const float top = safe_area_.top * h;
                const float uw = std::max(1.0F, w * (1.0F - safe_area_.left - safe_area_.right));
                const float uh = std::max(1.0F, h * (1.0F - safe_area_.top - safe_area_.bottom));
                if (action == 0) {
                    std::size_t best = static_cast<std::size_t>(-1);
                    float best_d2 = 1e30F;
                    for (std::size_t i = 0; i < buttons_.size(); ++i) {
                        const auto& b = buttons_[i];
                        if (!is_button_visible_locked(b)) continue;
                        float cx = 0.0F, cy = 0.0F, cr = 0.0F;
                        button_pixel_circle_locked(b, w, h, cx, cy, cr);
                        const float dx = bx - cx;
                        const float dy = by - cy;
                        const float d2 = dx * dx + dy * dy;
                        if (d2 <= (cr * 1.25F) * (cr * 1.25F) && d2 < best_d2) {
                            best = i;
                            best_d2 = d2;
                        }
                    }
                    if (best < buttons_.size()) {
                        edit_selected_btn_ = best;
                        edit_drag_pointer_ = pointer_id;
                    }
                } else if (action == 2 && pointer_id == edit_drag_pointer_ &&
                           edit_selected_btn_ < buttons_.size()) {
                    buttons_[edit_selected_btn_].nx = std::clamp((bx - left) / uw, 0.03F, 0.97F);
                    buttons_[edit_selected_btn_].ny = std::clamp((by - top) / uh, 0.04F, 0.96F);
                } else if (action != 2 && pointer_id == edit_drag_pointer_) {
                    edit_drag_pointer_ = -1;
                }
                return;
            }

            if (action == 0) {  // DOWN
                handle_pointer_down_locked(pointer_id, bx, by, nx, ny, triggered_ui_action,
                                           move_cx, move_cy, flush_btn, flush_cx, flush_cy);
                const ActiveTouch* const t = find_touch_locked(pointer_id);
                last_touch_on_control_ = t == nullptr || t->button_index >= 0 || t->is_stick;
            } else if (action == 2) {  // MOVE
                handle_pointer_move_locked(pointer_id, bx, by, nx, ny, move_cx, move_cy);
            } else {  // UP (1) or CANCEL (3)
                handle_pointer_up_locked(pointer_id, bx, by, action == 3, move_cx, move_cy);
            }
            msg_sink = post_msg_;
            ui_sink = on_ui_action_;
        }

        if (msg_sink && flush_btn >= 0) {
            msg_sink(flush_btn == 1 ? 0x0205U : 0x0202U, 0U, pack_lparam(flush_cx, flush_cy));
        }
        if (msg_sink && move_cx >= 0 && move_cy >= 0) {
            msg_sink(0x0200U, 0U, pack_lparam(move_cx, move_cy));
        }
        if (ui_sink && !triggered_ui_action.empty()) {
            ui_sink(triggered_ui_action);
        }
    }

    // Advances the two-phase cursor tap/drop state machine, radial wheel hold reveal,
    // multi-key order macros, and easy-dismount micro-sequence once per presented frame.
    void tick_frame() {
        PostWindowMsgFn sink;
        std::vector<std::pair<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>> queued_msgs;
        {
            const std::lock_guard<std::mutex> lock(m_);
            sink = post_msg_;

            const std::uint32_t now = now_ms_locked();
            float dt_scale = 1.0F;
            if (last_tick_ms_ != 0U && now > last_tick_ms_) {
                const float dt_sec = std::clamp(static_cast<float>(now - last_tick_ms_) * 0.001F, 0.004F, 0.050F);
                dt_scale = dt_sec * 60.0F;
            }
            last_tick_ms_ = now;

            // Reveal radial wheel automatically after holding Orders or Weapon button for >= 220 ms.
            if (radial_mode_ != RadialMode::none && !radial_open_ &&
                (now - radial_down_ms_) >= 220U) {
                radial_open_ = true;
            }

            // Inventory / Trade mode 2 ("None (hold item)"): holding a stationary finger on an item
            // for kTradeHoldMs fires a clean Ctrl+Click quick-transfer without first picking the item
            // up. It matches Android's long-press time, so a slow tap stays a plain click.
            if (scene_ == TouchScene::trade && cfg_.trade_ctrl_mode == 2U && !two_finger_gesture_active_ &&
                tap_phase_ == TapPhase::idle && count_cursor_touches_locked() == 1U) {
                for (auto& t : touches_) {
                    if (t.is_cursor && t.defer_tap && !t.dragged && !t.long_press_fired &&
                        (now - t.down_ms) >= kTradeHoldMs) {
                        t.long_press_fired = true;
                        map_screen_to_game_locked(t.start_x, t.start_y, cursor_x_, cursor_y_);
                        tap_rmb_ = false;
                        tap_ctrl_ = true;
                        tap_phase_ = TapPhase::hover_then_down;
                        tap_release_queued_ = true;
                        break;
                    }
                }
            }

            // Two-phase menu tap: frame N moves cursor, frame N+1 clicks (held >=2 frames so
            // DirectInput polling & Warband UI click handlers never miss a fast tap), then releases.
            // Supports LMB (default), RMB (campaign_map double-tap), and Ctrl+LMB (trade double-tap).
            if (tap_phase_ == TapPhase::hover_then_down) {
                queued_msgs.push_back({0x0200U, {0U, pack_lparam(cursor_x_, cursor_y_)}});
                if (tap_ctrl_) {
                    pulse_release_ctrl_ = true;
                    recompute_modifiers_locked();
                }
                const int btn = tap_rmb_ ? 1 : 0;
                const std::uint32_t down_msg = tap_rmb_ ? 0x0204U : 0x0201U;
                set_mouse_button_locked(btn, true);
                queued_msgs.push_back({down_msg, {tap_rmb_ ? 2U : 1U, pack_lparam(cursor_x_, cursor_y_)}});
                if (tap_release_queued_) {
                    tap_phase_ = TapPhase::hold_then_up;
                    tap_hold_frames_ = 2;
                } else {
                    tap_phase_ = TapPhase::holding;
                    tap_hold_frames_ = 0;
                }
                tap_release_queued_ = false;
            } else if (tap_phase_ == TapPhase::hold_then_up) {
                if (tap_hold_frames_ > 1) {
                    --tap_hold_frames_;
                } else {
                    tap_hold_frames_ = 0;
                    const int btn = tap_rmb_ ? 1 : 0;
                    const std::uint32_t up_msg = tap_rmb_ ? 0x0205U : 0x0202U;
                    set_mouse_button_locked(btn, false);
                    queued_msgs.push_back({up_msg, {0U, pack_lparam(cursor_x_, cursor_y_)}});
                    if (tap_ctrl_) {
                        tap_ctrl_ = false;
                        pulse_release_ctrl_ = false;
                        recompute_modifiers_locked();
                    }
                    tap_rmb_ = false;
                    tap_phase_ = TapPhase::idle;
                }
            }

            // A finger is not a mouse: after a menu tap, move the cursor out of the window so the
            // item under the finger does not stay highlighted (Warband highlights what the cursor
            // is over). Waits until the click is released and a few frames more. Below the bottom
            // left corner: in a conversation the whole left side above the middle, the area past
            // the top edge included, counts as the character's face, which shows the relation box
            // and opens the notes on a click (`mbConversationWindow::frameMove`, `0x140087600`).
            // Not over a battle: while a presentation shows the cursor there, the game turns the
            // camera for as long as the cursor is within 1% of an edge or past it
            // (`mbTacticalWindow::updateControls`, read in 1.1.5.8). It stays inside.
            if (battle_screen_open_locked() && input_mode_ == ActiveInputMode::touch) {
                if (tap_phase_ == TapPhase::idle && count_cursor_touches_locked() == 0U) {
                    park_frames_ = 0;
                    const int margin_x = screen_w_ / 32;
                    const int margin_y = screen_h_ / 32;
                    const int cx = std::clamp(cursor_x_, margin_x, screen_w_ - 1 - margin_x);
                    const int cy = std::clamp(cursor_y_, margin_y, screen_h_ - 1 - margin_y);
                    if (cx != cursor_x_ || cy != cursor_y_) {
                        cursor_x_ = cx;
                        cursor_y_ = cy;
                        queued_msgs.push_back({0x0200U, {0U, pack_lparam(cursor_x_, cursor_y_)}});
                    }
                }
            } else if (park_frames_ > 0) {
                if (tap_phase_ != TapPhase::idle || count_cursor_touches_locked() != 0U || !parks_cursor_locked()) {
                    if (tap_phase_ == TapPhase::idle && count_cursor_touches_locked() == 0U) park_frames_ = 0;
                } else if (--park_frames_ == 0) {
                    cursor_x_ = -1;
                    cursor_y_ = screen_h_;
                    queued_msgs.push_back({0x0200U, {0U, pack_lparam(cursor_x_, cursor_y_)}});
                }
            }

            // Continuous gamepad stick translation (battle movement/aim + cursor/map camera/scroll).
            if (cfg_.gamepad_enabled && input_mode_ == ActiveInputMode::gamepad && pads_[0].connected) {
                tick_gamepad_locked(queued_msgs, dt_scale);
            }

            // Legacy dismount sequence kept harmless (no automatic camera pitch on Use).
            if (dismount_frames_ > 0) {
                if (dismount_frames_ == 2) {
                    set_key_locked(dik::kF, true);
                } else if (dismount_frames_ == 1) {
                    set_key_locked(dik::kF, false);
                }
                --dismount_frames_;
            }

            // Multi-step key macro sequencer (used for 1-flick troop orders like F1 -> F3).
            if (macro_active_dik_ != 0U) {
                if (macro_hold_frames_ > 1) {
                    --macro_hold_frames_;
                } else {
                    set_key_locked(macro_active_dik_, false);
                    macro_active_dik_ = 0U;
                    macro_hold_frames_ = 0;
                    macro_gap_frames_ = 1;
                }
            } else if (macro_gap_frames_ > 0) {
                --macro_gap_frames_;
            } else if (!macro_keys_.empty()) {
                macro_active_dik_ = macro_keys_.front();
                macro_keys_.pop_front();
                set_key_locked(macro_active_dik_, true);
                macro_hold_frames_ = 2;
            }

            // Hidden-cursor battle/spectator mode: once the game has polled GetCursorPos on
            // this frame, spring the virtual cursor back to screen center (matching Windows
            // Warband) so cursor-polling deathcams (e.g. Prophesy of Pendor) never hit the
            // screen edge and stall on continuous swipes.
            if (!cursor_visible_ && relative_cursor_read_) {
                cursor_x_ = screen_w_ / 2;
                cursor_y_ = screen_h_ / 2;
                relative_cursor_read_ = false;
            }

            drop_hidden_latches_locked();
            tick_late_releases_locked();
            // Pulse release for discrete UI & cheat chord actions, once the game has read the key.
            if (pulse_release_dik_ != 0U && keys_read_[pulse_release_dik_] == 0U && ++pulse_wait_frames_ < kUnreadFrames) {
                // The key went down after this frame's read: the next frame reads it.
            } else if (pulse_release_dik_ != 0U) {
                pulse_wait_frames_ = 0;
                set_key_locked(pulse_release_dik_, false);
                pulse_release_dik_ = 0U;
                pulse_release_ctrl_ = false;
                pulse_release_shift_ = false;
                pulse_release_alt_ = false;
                recompute_modifiers_locked();
            }
        }
        if (sink) {
            for (const auto& ev : queued_msgs) {
                sink(ev.first, ev.second.first, ev.second.second);
            }
        }
    }

    // ---- Consumer APIs for Shims (DirectInput 8, USER32, XInput 1.3) ----
    void get_cursor_pos(int& out_x, int& out_y, bool mark_relative_read = true) const {
        const std::lock_guard<std::mutex> lock(m_);
        out_x = cursor_x_;
        out_y = cursor_y_;
        if (mark_relative_read) {
            relative_cursor_read_ = true;
        }
    }

    void set_cursor_pos(int x, int y) {
        const std::lock_guard<std::mutex> lock(m_);
        cursor_x_ = std::clamp(x, 0, screen_w_ - 1);
        cursor_y_ = std::clamp(y, 0, screen_h_ - 1);
        relative_cursor_read_ = false;
    }

    void fill_dinput_keyboard_state(std::uint8_t* out_256, std::size_t size) const {
        if (out_256 == nullptr || size == 0U) return;
        const std::lock_guard<std::mutex> lock(m_);
        const std::size_t n = std::min<std::size_t>(size, keys_.size());
        std::memcpy(out_256, keys_.data(), n);
        keys_read_ = keys_;
        if (size > n) std::memset(out_256 + n, 0, size - n);
    }

    void fill_dinput_mouse_state(void* out_ptr, std::size_t size) {
        if (out_ptr == nullptr || size < 16U) return;
        const std::lock_guard<std::mutex> lock(m_);
        auto* dst = static_cast<std::uint8_t*>(out_ptr);
        std::memset(dst, 0, size);
        const std::int32_t lx = mouse_dx_;
        const std::int32_t ly = mouse_dy_;
        const std::int32_t lz = mouse_dz_;
        mouse_dx_ = 0;
        mouse_dy_ = 0;
        mouse_dz_ = 0;
        std::memcpy(dst + 0U, &lx, 4U);
        std::memcpy(dst + 4U, &ly, 4U);
        std::memcpy(dst + 8U, &lz, 4U);
        const std::size_t btn_count = std::min<std::size_t>(size - 12U, mouse_buttons_.size());
        std::memcpy(dst + 12U, mouse_buttons_.data(), btn_count);
        mouse_buttons_read_ = mouse_buttons_;
    }

    std::uint32_t read_dinput_events(bool is_mouse,
                                     std::uint32_t stride,
                                     void* out_buf,
                                     std::uint32_t max_count,
                                     bool peek) {
        const std::lock_guard<std::mutex> lock(m_);
        auto& q = is_mouse ? mouse_events_ : key_events_;
        if (out_buf == nullptr) {
            const auto avail = static_cast<std::uint32_t>(q.size());
            if (!peek && max_count == 0xFFFFFFFFU) {
                q.clear();
            }
            return std::min(avail, max_count);
        }
        const std::uint32_t count = std::min<std::uint32_t>(max_count, static_cast<std::uint32_t>(q.size()));
        const std::uint32_t eff_stride = std::max<std::uint32_t>(stride, 16U);
        auto* dst = static_cast<std::uint8_t*>(out_buf);
        for (std::uint32_t i = 0U; i < count; ++i) {
            const BufferedInputEvent& ev = q[i];
            std::uint8_t* slot = dst + static_cast<std::size_t>(i) * eff_stride;
            std::memset(slot, 0, eff_stride);
            std::memcpy(slot + 0U, &ev.ofs, 4U);
            std::memcpy(slot + 4U, &ev.data, 4U);
            std::memcpy(slot + 8U, &ev.timestamp_ms, 4U);
            std::memcpy(slot + 12U, &ev.sequence, 4U);
        }
        if (!peek) {
            for (std::uint32_t i = 0U; i < count; ++i) {
                q.pop_front();
            }
        }
        return count;
    }

    bool get_xinput_state(std::uint32_t user_index, XInputPadState& out) const {
        if (user_index >= 4U) return false;
        const std::lock_guard<std::mutex> lock(m_);
        if (!pads_[user_index].connected) {
            return false;
        }
        if (!xinput_enabled_ || cfg_.gamepad_enabled) {
            // Per XInput 1.3 spec, XInputEnable(FALSE) returns ERROR_SUCCESS with neutral state.
            // While this hub turns the controller into the game's keys and mouse, the game sees a
            // connected pad at rest too: its own controller keys (Y use, B drop weapon, Back leave,
            // D-pad up quests...) would otherwise fire next to ours, one press doing two things.
            // Connected, so vibration (XInputSetState) still reaches the controller.
            out = XInputPadState{};
            out.connected = true;
            out.packet_number = pads_[user_index].packet_number;
            return true;
        }
        out = pads_[user_index];
        return true;
    }

    bool set_xinput_vibration(std::uint32_t user_index, std::uint16_t left_motor, std::uint16_t right_motor) {
        RumbleFn cb;
        {
            const std::lock_guard<std::mutex> lock(m_);
            if (user_index >= 4U || !pads_[user_index].connected) return false;
            cb = on_rumble_;
        }
        if (cb) cb(left_motor, right_motor);
        return true;
    }

    void set_xinput_enabled(bool enabled) {
        const std::lock_guard<std::mutex> lock(m_);
        xinput_enabled_ = enabled;
    }

    // Controller editor bindings for the running module (see parse_pad_bindings).
    void set_gamepad_bindings(const PadBindings& b) {
        const std::lock_guard<std::mutex> lock(m_);
        release_gamepad_state_locked();
        pad_bind_ = b;
    }

    // ---- Full-Resolution Procedural Touch Overlay Builder (Zero Per-Frame Allocations) ----
    // Fills `out_frame` (reusing its capacity) with iron-and-gold touch controls and simplistic
    // vector icons for the active scene. Returns false when touch overlay is hidden (e.g. gamepad
    // or keyboard/mouse active).
    bool build_overlay_geometry(wse::platform::GeometryFrame& out_frame,
                                std::uint32_t viewport_w,
                                std::uint32_t viewport_h) const {
        out_frame.vertices.clear();
        out_frame.indices.clear();
        out_frame.batches.clear();
        out_frame.width = viewport_w;
        out_frame.height = viewport_h;
        if (viewport_w == 0U || viewport_h == 0U) {
            return false;
        }

        const std::lock_guard<std::mutex> lock(m_);
        if (input_mode_ == ActiveInputMode::gamepad || input_mode_ == ActiveInputMode::keyboard_mouse) {
            return build_gamepad_overlay_locked(out_frame, viewport_w, viewport_h);
        }
        if (!cfg_.show_touch_controls || input_mode_ != ActiveInputMode::touch) {
            return false;
        }

        const float w = static_cast<float>(viewport_w);
        const float h = static_cast<float>(viewport_h);
        const float short_side = std::min(w, h);
        const std::size_t base_vtx = out_frame.vertices.size();
        const std::size_t base_idx = out_frame.indices.size();

        // Customizable touch theme palette.
        const TouchThemeColors& th = cfg_.theme;
        const float idle_a = cfg_.opacity;
        const float press_a = std::min(0.92F, cfg_.opacity + 0.30F);

        // 1. Left virtual movement joystick (Battle & Orders scenes).
        if (scene_ == TouchScene::battle || scene_ == TouchScene::orders) {
            const float sx = stick_center_px_x(w);
            const float sy = stick_center_px_y(h);
            const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
            const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
            const float sr = short_side * 0.135F * cfg_.button_scale * aspect_button_scale(uw, uh);
            const bool active = (stick_pointer_ >= 0);
            const float a = active ? press_a : idle_a;
            emit_disc(out_frame, base_vtx, sx, sy, sr, th.fill_r, th.fill_g, th.fill_b, a * 0.55F);
            emit_ring(out_frame, base_vtx, sx, sy, sr, 2.4F,
                      active ? th.active_rim_r : th.rim_r,
                      active ? th.active_rim_g : th.rim_g,
                      active ? th.active_rim_b : th.rim_b, a * 0.90F);
            const float kx = sx + stick_dx_ * sr * 0.72F;
            const float ky = sy + stick_dy_ * sr * 0.72F;
            emit_disc(out_frame, base_vtx, kx, ky, sr * 0.36F,
                      active ? th.active_rim_r : th.icon_r,
                      active ? th.active_rim_g : th.icon_g,
                      active ? th.active_rim_b : th.icon_b, a * 0.88F);
        }

        // 2. Scene-filtered & context-gated touch buttons + vector icons & optional crisp names.
        for (const auto& btn : buttons_) {
            if (!is_button_visible_locked(btn)) {
                continue;
            }
            float bx = 0.0F;
            float by = 0.0F;
            float br = 0.0F;
            button_pixel_circle_locked(btn, w, h, bx, by, br);

            const bool hi = btn.pressed || btn.latched;
            const bool gold_cheat = btn.is_cheat || btn.id == "cheat_menu";
            const bool eff_enabled = btn.enabled;
            const float alpha = !eff_enabled ? (idle_a * 0.32F) : (hi ? press_a : idle_a);
            float fill_r = hi ? th.active_fill_r : (gold_cheat ? 0.19F : th.fill_r);
            float fill_g = hi ? th.active_fill_g : (gold_cheat ? 0.14F : th.fill_g);
            float fill_b = hi ? th.active_fill_b : (gold_cheat ? 0.08F : th.fill_b);
            float rim_r = (hi || gold_cheat) ? th.active_rim_r : th.rim_r;
            float rim_g = (hi || gold_cheat) ? th.active_rim_g : th.rim_g;
            float rim_b = (hi || gold_cheat) ? th.active_rim_b : th.rim_b;
            if (btn.has_custom_color && !hi) {
                fill_r = btn.custom_fill_r; fill_g = btn.custom_fill_g; fill_b = btn.custom_fill_b;
                rim_r = btn.custom_rim_r; rim_g = btn.custom_rim_g; rim_b = btn.custom_rim_b;
            }

            emit_disc(out_frame, base_vtx, bx, by, br, fill_r, fill_g, fill_b, alpha * 0.70F);
            emit_ring(out_frame, base_vtx, bx, by, br, hi ? 2.8F : 2.0F, rim_r, rim_g, rim_b, alpha * 0.95F);

            // Slide-to-attack visual swing direction indicator arc on the Attack button.
            if (btn.action == OverlayActionKind::slide_attack && attack_slide_active_) {
                const float ax = bx + std::cos(attack_slide_angle_) * (br * 1.18F);
                const float ay = by + std::sin(attack_slide_angle_) * (br * 1.18F);
                emit_disc(out_frame, base_vtx, ax, ay, br * 0.22F,
                          th.active_rim_r, th.active_rim_g, th.active_rim_b, 0.95F);
            }

            const float icon_a = btn.enabled ? std::min(1.0F, alpha + 0.25F) : alpha;
            const float ic_r = hi ? th.active_icon_r : th.icon_r;
            const float ic_g = hi ? th.active_icon_g : th.icon_g;
            const float ic_b = hi ? th.active_icon_b : th.icon_b;
            if (!btn.custom_icon) {
                const wse::platform::TouchIconId icon = resolved_icon_locked(btn);
                const float icon_r = br * 0.56F;
                wse::platform::emit_touch_icon(out_frame, base_vtx, icon, bx, by, icon_r,
                                               ic_r, ic_g, ic_b, icon_a);
            }
            const std::string& label = shown_name_locked(btn.id, btn.label);
            if (cfg_.show_button_labels && !label.empty() && !has_non_ascii(label)) {
                const float ch = std::clamp(short_side * 0.022F, 11.0F, 15.0F);
                const float ly = (by + br + ch * 0.95F < h - 4.0F) ? (by + br + ch * 0.72F)
                                                                   : (by - br - ch * 0.72F);
                wse::platform::emit_touch_label(out_frame, base_vtx, label, bx, ly, ch,
                                                ic_r, ic_g, ic_b, std::min(0.95F, icon_a));
            }
        }

        // 3. Minimal Iron & Gold hold-and-flick radial wheel (Orders 6-wedge or Weapon/Gear 4-wedge).
        if (radial_mode_ != RadialMode::none && radial_open_ && scene_ == TouchScene::battle) {
            emit_radial_overlay_locked(out_frame, base_vtx, w, h, short_side);
        }

        if (out_frame.indices.size() > base_idx) {
            wse::platform::GeometryBatch batch{};
            batch.texture = 0U;
            batch.blend = wse::platform::BlendMode::alpha;
            batch.first_vertex = static_cast<std::uint32_t>(base_vtx);
            batch.vertex_count = static_cast<std::uint32_t>(out_frame.vertices.size() - base_vtx);
            batch.first_index = static_cast<std::uint32_t>(base_idx);
            batch.index_count = static_cast<std::uint32_t>(out_frame.indices.size() - base_idx);
            out_frame.batches.push_back(batch);
            return true;
        }
        return false;
    }

    // Test/inspection helper returning visible buttons for the current scene & context.
    [[nodiscard]] std::string wheel_label(std::string_view id) const {
        const std::lock_guard<std::mutex> lock(m_);
        if (id == "wheel_orders_cancel") return orders_wheel_cancel_label_;
        if (id == "wheel_weapon_next") return weapon_wheel_next_label_;
        if (id.rfind("wheel_orders_", 0) == 0 && id.size() == 14U && id[13] >= '0' && id[13] <= '5') {
            return orders_wheel_labels_[static_cast<std::size_t>(id[13] - '0')];
        }
        if (id.rfind("wheel_weapon_", 0) == 0 && id.size() == 14U && id[13] >= '0' && id[13] <= '3') {
            return weapon_wheel_labels_[static_cast<std::size_t>(id[13] - '0')];
        }
        return {};
    }

    [[nodiscard]] std::vector<TouchButtonSpec> visible_buttons_snapshot() const {
        const std::lock_guard<std::mutex> lock(m_);
        std::vector<TouchButtonSpec> out;
        for (const auto& b : buttons_) {
            if (is_button_visible_locked(b)) {
                TouchButtonSpec copy = b;
                copy.icon = resolved_icon_locked(b);
                out.push_back(std::move(copy));
            }
        }
        return out;
    }

private:
    enum class TapPhase : std::uint8_t { idle = 0, hover_then_down = 1, holding = 2, hold_then_up = 3 };
    enum class RadialMode : std::uint8_t { none = 0, orders = 1, weapon = 2 };

    struct ActiveTouch {
        int pointer_id = -1;
        float start_x = 0.0F;
        float start_y = 0.0F;
        float last_x = 0.0F;
        float last_y = 0.0F;
        int button_index = -1;  // index into `buttons_` if bound to a button
        bool is_stick = false;
        bool is_look = false;
        bool is_cursor = false;
        bool defer_tap = false;
        bool dragged = false;
        bool is_double_tap = false;
        bool long_press_fired = false;
        bool press_at_start = false;  // trade mode 2 drag: cursor waits at the item until pressed
        std::uint32_t down_ms = 0U;
        float scroll_accum = 0.0F;
    };

    static constexpr std::uint32_t kTradeHoldMs = 450U;  // Android ViewConfiguration long-press range

    static std::uint64_t pack_lparam(int x, int y) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint16_t>(y)) << 16U) |
               static_cast<std::uint64_t>(static_cast<std::uint16_t>(x));
    }

    std::uint32_t now_ms_locked() const noexcept {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_).count());
    }

    void reset_menu_zoom_locked() noexcept {
        menu_zoom_ = MenuZoomView{1.0F, 0.5F, 0.5F};
    }

    void set_key_locked(std::uint8_t dik_code, bool down) {
        if (dik_code == 0U) return;
        const std::uint8_t val = down ? 0x80U : 0x00U;
        late_keys_[dik_code] = 0U;
        if (keys_[dik_code] == val) return;
        keys_[dik_code] = val;
        keys_read_[dik_code] = 0U;
        if (key_events_.size() >= 256U) key_events_.pop_front();
        key_events_.push_back(BufferedInputEvent{dik_code, val, now_ms_locked(), ++event_seq_});
    }

    void set_mouse_button_locked(int button, bool down) {
        if (button < 0 || button >= 8) return;
        const std::uint8_t val = down ? 0x80U : 0x00U;
        late_mouse_buttons_[static_cast<std::size_t>(button)] = 0U;
        if (mouse_buttons_[static_cast<std::size_t>(button)] == val) return;
        mouse_buttons_[static_cast<std::size_t>(button)] = val;
        mouse_buttons_read_[static_cast<std::size_t>(button)] = 0U;
        push_mouse_event_locked(static_cast<std::uint32_t>(12 + button), val);
    }

    // The game reads the keys once a frame (`GetDeviceState`): one that goes down and up between two
    // reads never happened for it. In a big battle a frame lasts longer than a quick tap, so the
    // release waits until the game has read the press (`tick_late_releases_locked`).
    void release_key_once_read_locked(std::uint8_t dik_code) {
        if (dik_code != 0U && keys_[dik_code] != 0U && keys_read_[dik_code] == 0U) {
            if (late_keys_[dik_code] == 0U) late_keys_[dik_code] = kUnreadFrames;
        } else {
            set_key_locked(dik_code, false);
        }
    }

    void release_mouse_button_once_read_locked(int button) {
        if (button < 0 || button >= 8) return;
        const auto i = static_cast<std::size_t>(button);
        if (mouse_buttons_[i] != 0U && mouse_buttons_read_[i] == 0U) {
            if (late_mouse_buttons_[i] == 0U) late_mouse_buttons_[i] = kUnreadFrames;
        } else {
            set_mouse_button_locked(button, false);
        }
    }

    [[nodiscard]] static constexpr bool is_left_modifier(std::size_t k) {
        return k == dik::kLCtrl || k == dik::kLShift || k == dik::kLAlt;
    }

    // Whether a key other than the modifiers is down that the game has not read yet: without its
    // Ctrl, Shift or Alt it would be another key.
    [[nodiscard]] bool unread_key_locked() const {
        for (std::size_t k = 1U; k < keys_.size(); ++k) {
            if (keys_[k] != 0U && keys_read_[k] == 0U && !is_left_modifier(k)) return true;
        }
        return false;
    }

    // Lets go of what waited for the game, or has waited for `kUnreadFrames` (a screen that does
    // not read the keys).
    void tick_late_releases_locked() {
        for (std::size_t k = 1U; k < late_keys_.size(); ++k) {
            if (late_keys_[k] != 0U && !is_left_modifier(k) && (keys_read_[k] != 0U || --late_keys_[k] == 0U)) {
                set_key_locked(static_cast<std::uint8_t>(k), false);
            }
        }
        for (const std::uint8_t k : {dik::kLCtrl, dik::kLShift, dik::kLAlt}) {  // after the keys they belong to
            if (late_keys_[k] != 0U && ((keys_read_[k] != 0U && !unread_key_locked()) || --late_keys_[k] == 0U)) {
                set_key_locked(k, false);
            }
        }
        for (std::size_t b = 0U; b < late_mouse_buttons_.size(); ++b) {
            if (late_mouse_buttons_[b] != 0U && (mouse_buttons_read_[b] != 0U || --late_mouse_buttons_[b] == 0U)) {
                set_mouse_button_locked(static_cast<int>(b), false);
            }
        }
    }

    void push_mouse_event_locked(std::uint32_t ofs, std::uint32_t data) {
        if (mouse_events_.size() >= 256U) mouse_events_.pop_front();
        mouse_events_.push_back(BufferedInputEvent{ofs, data, now_ms_locked(), ++event_seq_});
    }

    float stick_center_px_x(float w) const noexcept {
        const float left = safe_area_.left * w;
        const float usable_w = w * (1.0F - safe_area_.left - safe_area_.right);
        return left + usable_w * 0.135F;
    }

    float stick_center_px_y(float h) const noexcept {
        const float top = safe_area_.top * h;
        const float usable_h = h * (1.0F - safe_area_.top - safe_area_.bottom);
        return top + usable_h * 0.72F;
    }

    // Default touch spacing was authored for ~20:9 phones (aspect >= 1.85). On narrower displays
    // (16:9, 16:10, 3:2, 4:3 tablets), scale control radii smoothly so adjacent buttons stay
    // separated and tablet controls remain ergonomically proportioned.
    [[nodiscard]] static float aspect_button_scale(float uw, float uh) noexcept {
        if (uw <= 1.0F || uh <= 1.0F) return 1.0F;
        return std::clamp((uw / uh) / 1.85F, 0.70F, 1.0F);
    }

    void button_pixel_circle_locked(const TouchButtonSpec& btn, float w, float h,
                                    float& out_cx, float& out_cy, float& out_r) const noexcept {
        const float left = safe_area_.left * w;
        const float top = safe_area_.top * h;
        const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
        const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
        const float short_side = std::min(w, h);
        out_r = std::max(14.0F, 0.5F * short_side * btn.size_short * cfg_.button_scale * aspect_button_scale(uw, uh));
        out_cx = std::clamp(left + btn.nx * uw, left + out_r + 4.0F, left + uw - out_r - 4.0F);
        out_cy = std::clamp(top + btn.ny * uh, top + out_r + 4.0F, top + uh - out_r - 4.0F);
    }

    // Maps raw screen touch pixel into game back-buffer coordinates, accounting for menu pinch-zoom.
    void map_screen_to_game_locked(float x_px, float y_px, int& out_gx, int& out_gy) const noexcept {
        const float u = std::clamp(x_px / static_cast<float>(screen_w_), 0.0F, 1.0F);
        const float v = std::clamp(y_px / static_cast<float>(screen_h_), 0.0F, 1.0F);
        const float z = std::max(1.0F, menu_zoom_.zoom);
        const float gu = std::clamp(menu_zoom_.pan_x + (u - 0.5F) / z, 0.0F, 1.0F);
        const float gv = std::clamp(menu_zoom_.pan_y + (v - 0.5F) / z, 0.0F, 1.0F);
        out_gx = std::clamp(static_cast<int>(std::lround(gu * static_cast<float>(screen_w_ - 1))), 0, screen_w_ - 1);
        out_gy = std::clamp(static_cast<int>(std::lround(gv * static_cast<float>(screen_h_ - 1))), 0, screen_h_ - 1);
    }

    [[nodiscard]] bool is_button_visible_locked(const TouchButtonSpec& b) const noexcept {
        if (!b.visible) return false;
        // Warband ESC / Game Menu button: visible everywhere except Main Menu (Android Back opens Launcher Options).
        if (b.id == "game_esc") {
            return scene_ != TouchScene::main_menu;
        }
        if (b.id == "scene_mode") {
            return true;
        }
        if (b.id == "cheat_menu") {
            return cfg_.cheats_enabled;
        }
        if (b.is_cheat) {
            if (!cfg_.cheats_enabled || !cheats_expanded_) return false;
            return b.any_scene || b.scene == scene_;
        }
        if (b.id == "soft_keyboard") {
            return scene_ == TouchScene::main_menu || scene_ == TouchScene::screens ||
                   scene_ == TouchScene::dialog || scene_ == TouchScene::trade || scene_ == TouchScene::party;
        }
        if (b.id == "mod_menu") {
            return scene_ == TouchScene::battle && detected_mod_count_ > 0U;
        }
        if (b.is_extra) {
            return mods_expanded_ && (scene_ == TouchScene::battle ||
                                      (b.id == "mod_tactical_map" && battle_screen_open_locked()));
        }
        // The key that opened a screen over the battle often closes it too, so the player's own
        // battle buttons stay (Backspace opens and closes the troop overview).
        if (b.is_user && b.scene == TouchScene::battle && battle_screen_open_locked()) {
            return true;
        }
        if (b.scene != scene_) {
            return false;
        }
        // In Edit HUD mode, expose contextual scene buttons (like Use/Crouch) so players can
        // reposition them even when not actively standing next to a horse or door.
        if (edit_mode_) {
            return true;
        }
        if (scene_ == TouchScene::battle) {
            // Interact / Mount / Dismount: hidden unless the input is actually available in Warband.
            // Shown while riding is unknown, so a failed read never leaves the player stuck on a horse.
            if (b.id == "use") {
                return battle_ctx_.test_or_default(BattleContextFlags::kInteract, true) ||
                       battle_ctx_.test_or_default(BattleContextFlags::kMount, false) ||
                       battle_ctx_.test_or_default(BattleContextFlags::kDismount, false) ||
                       battle_ctx_.test_or_default(BattleContextFlags::kRiding, true);
            }
            // Kick & Crouch are unavailable while mounted on horseback.
            if (b.id == "kick") {
                return battle_ctx_.test_or_default(BattleContextFlags::kOnFoot, true) &&
                       !battle_ctx_.test_or_default(BattleContextFlags::kRiding, false);
            }
            if (b.id == "switch_weapon") {
                return battle_ctx_.test_or_default(BattleContextFlags::kHasWeapons, true);
            }
            if (b.id == "next_shield") {
                return battle_ctx_.test_or_default(BattleContextFlags::kHasShield, true);
            }
            if (b.id == "weapon_mode") {
                return battle_ctx_.test_or_default(BattleContextFlags::kHasAltMode, true);
            }
            if (b.id == "drop") {
                return battle_ctx_.test_or_default(BattleContextFlags::kArmed, true);
            }
            if (b.id == "crouch") {
                return battle_ctx_.test_or_default(BattleContextFlags::kCrouchAllowed, false) &&
                       battle_ctx_.test_or_default(BattleContextFlags::kOnFoot, true) &&
                       !battle_ctx_.test_or_default(BattleContextFlags::kRiding, false);
            }
            if (b.id == "orders" || b.id == "orders_more") {
                return battle_ctx_.test_or_default(BattleContextFlags::kHasTroops, true);
            }
            if (b.id == "chat") {
                return battle_ctx_.test_or_default(BattleContextFlags::kMultiplayer, false);
            }
        }
        if (scene_ == TouchScene::campaign_map) {
            // Optional gesture mode hides map camera buttons (2-finger drag/pinch + double-tap RMB replace them).
            // Never hides battle buttons!
            if (cfg_.reduce_map_buttons_to_gestures &&
                (b.id == "map_look" || b.id == "map_camera")) {
                return false;
            }
        }
        if (scene_ == TouchScene::trade) {
            if (b.id == "trade_ctrl") {
                return cfg_.trade_ctrl_mode != 2U;  // mode 2 = None (hold item sends Ctrl+Click)
            }
        }
        if (scene_ == TouchScene::party) {
            if (b.id == "party_stack" || b.id == "party_ten") {
                return battle_ctx_.test_or_default(BattleContextFlags::kPartyMovable, true);
            }
        }
        return true;
    }

    [[nodiscard]] wse::platform::TouchIconId resolved_icon_locked(const TouchButtonSpec& b) const noexcept {
        if (b.id == "use") {
            if (battle_ctx_.test_or_default(BattleContextFlags::kInteract, false)) {
                return wse::platform::TouchIconId::hand_use;
            }
            if (battle_ctx_.test_or_default(BattleContextFlags::kDismount, false) ||
                battle_ctx_.test_or_default(BattleContextFlags::kRiding, false)) {
                return wse::platform::TouchIconId::horse_dismount;
            }
            if (battle_ctx_.test_or_default(BattleContextFlags::kMount, false)) {
                return wse::platform::TouchIconId::horse_mount;
            }
            return wse::platform::TouchIconId::hand_use;
        }
        if (b.id == "map_camera") {
            return map_look_mode_ ? wse::platform::TouchIconId::map_home : wse::platform::TouchIconId::map_follow;
        }
        return b.icon;
    }

    void update_stick_keys_locked(float dx, float dy) {
        stick_dx_ = dx;
        stick_dy_ = dy;
        constexpr float kDead = 0.24F;
        set_key_locked(dik::kW, dy < -kDead);
        set_key_locked(dik::kS, dy > kDead);
        set_key_locked(dik::kA, dx < -kDead);
        set_key_locked(dik::kD, dx > kDead);
    }

    // The stick follows a finger at this place, also outside its circle.
    void move_stick_locked(float x_px, float y_px) {
        const float w = static_cast<float>(screen_w_);
        const float h = static_cast<float>(screen_h_);
        const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
        const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
        const float norm = std::max(std::min(w, h) * 0.135F * cfg_.button_scale * aspect_button_scale(uw, uh), 1.0F);
        float vx = (x_px - stick_center_px_x(w)) / norm;
        float vy = (y_px - stick_center_px_y(h)) / norm;
        const float len = std::sqrt(vx * vx + vy * vy);
        if (len > 1.0F) {
            vx /= len;
            vy /= len;
        }
        update_stick_keys_locked(vx, vy);
    }

    // A new touch so soon and so near is the thumb that just left the stick, not a new gesture.
    static constexpr std::uint32_t kStickBackMs = 150U;
    [[nodiscard]] bool stick_back_locked(float x_px, float y_px, float short_side) const {
        if (!stick_lost_ || stick_pointer_ >= 0 || (scene_ != TouchScene::battle && scene_ != TouchScene::orders) ||
            now_ms_locked() - stick_lost_ms_ > kStickBackMs) {
            return false;
        }
        const float dx = x_px - stick_lost_x_;
        const float dy = y_px - stick_lost_y_;
        const float reach = short_side * 0.10F;
        if (dx * dx + dy * dy > reach * reach) return false;
        // A button there wins, unless the thumb was already over it while it held the stick.
        const std::size_t button = button_at_locked(x_px, y_px);
        return button == buttons_.size() || button == button_at_locked(stick_lost_x_, stick_lost_y_);
    }

    // The button a touch at this place presses; `buttons_.size()` for none.
    [[nodiscard]] std::size_t button_at_locked(float x_px, float y_px) const {
        std::size_t i = 0U;
        for (; i < buttons_.size(); ++i) {
            const TouchButtonSpec& b = buttons_[i];
            if (!is_button_visible_locked(b) || !b.enabled) continue;
            float bx = 0.0F, by = 0.0F, br = 0.0F;
            button_pixel_circle_locked(b, static_cast<float>(screen_w_), static_cast<float>(screen_h_), bx, by, br);
            const float dx = x_px - bx;
            const float dy = y_px - by;
            if (dx * dx + dy * dy <= (br * 1.15F) * (br * 1.15F)) break;
        }
        return i;
    }

    void set_map_pan_key_locked(bool& flag, std::uint8_t dik_code, bool down) {
        if (flag == down) return;
        flag = down;
        if (down) {
            set_key_locked(dik_code, true);
        } else if (held_phys_dik_vk_[dik_code] == 0U && !pad_keys_[dik_code]) {
            set_key_locked(dik_code, false);
        }
    }

    void clear_map_pan_keys_locked() {
        set_map_pan_key_locked(map_pan_w_, dik::kW, false);
        set_map_pan_key_locked(map_pan_s_, dik::kS, false);
        set_map_pan_key_locked(map_pan_a_, dik::kA, false);
        set_map_pan_key_locked(map_pan_d_, dik::kD, false);
    }

    void update_map_pan_keys_locked(float total_dx, float total_dy, float slop) {
        const float dist = std::sqrt(total_dx * total_dx + total_dy * total_dy);
        if (dist < slop * 0.5F) {
            clear_map_pan_keys_locked();
            return;
        }
        // Direct-manipulation drag: Warband pans camera-relative, so pulling the map
        // down sends camera-forward (W) and pulling right sends camera-left (A).
        const float nx = total_dx / dist;
        const float ny = total_dy / dist;
        constexpr float kAxisThresh = 0.38F;
        set_map_pan_key_locked(map_pan_w_, dik::kW, ny > kAxisThresh);
        set_map_pan_key_locked(map_pan_s_, dik::kS, ny < -kAxisThresh);
        set_map_pan_key_locked(map_pan_a_, dik::kA, nx > kAxisThresh);
        set_map_pan_key_locked(map_pan_d_, dik::kD, nx < -kAxisThresh);
    }

    void handle_pointer_down_locked(int pointer_id, float x_px, float y_px, float, float,
                                    std::string& out_ui_action, int& out_move_cx, int& out_move_cy,
                                    int& out_flush_btn, int& out_flush_cx, int& out_flush_cy) {
        // If a system gesture or freeform/fullscreen transition swallowed ACTION_UP/ACTION_CANCEL,
        // cancel the orphaned entry first so it never shadows the fresh touch in find_touch_locked.
        if (find_touch_locked(pointer_id) != nullptr) {
            handle_pointer_up_locked(pointer_id, x_px, y_px, true, out_move_cx, out_move_cy);
        }
        const float w = static_cast<float>(screen_w_);
        const float h = static_cast<float>(screen_h_);
        const float short_side = std::min(w, h);

        ActiveTouch t{};
        t.pointer_id = pointer_id;
        t.start_x = t.last_x = x_px;
        t.start_y = t.last_y = y_px;

        // The screen can lose a pressed thumb for a moment. Pushed past the stick's circle, it would
        // come back as a camera touch (issue 23): walking stopped and the same push looked up.
        if (cfg_.show_touch_controls && stick_back_locked(x_px, y_px, short_side)) {
            stick_pointer_ = pointer_id;
            t.is_stick = true;
            touches_.push_back(t);
            move_stick_locked(x_px, y_px);
            return;
        }

        // 1. Hit-test visible & enabled touch buttons first (when touch overlay is shown).
        if (cfg_.show_touch_controls) {
            for (std::size_t i = 0U; i < buttons_.size(); ++i) {
                TouchButtonSpec& b = buttons_[i];
                if (!is_button_visible_locked(b) || !b.enabled) continue;
                float bx = 0.0F, by = 0.0F, br = 0.0F;
                button_pixel_circle_locked(b, w, h, bx, by, br);
                const float dx = x_px - bx;
                const float dy = y_px - by;
                if (dx * dx + dy * dy <= (br * 1.15F) * (br * 1.15F)) {
                    t.button_index = static_cast<int>(i);
                    b.pressed = true;
                    if (b.action == OverlayActionKind::orders_radial ||
                        b.action == OverlayActionKind::weapon_radial) {
                        radial_mode_ = (b.action == OverlayActionKind::orders_radial)
                            ? RadialMode::orders : RadialMode::weapon;
                        radial_pointer_ = pointer_id;
                        radial_down_ms_ = now_ms_locked();
                        radial_open_ = false;
                        radial_selected_ = -1;
                        radial_anchor_x_ = bx;
                        radial_anchor_y_ = by;
                        radial_cursor_dx_ = 0.0F;
                        radial_cursor_dy_ = 0.0F;
                    } else {
                        activate_button_down_locked(b, out_ui_action);
                    }
                    touches_.push_back(t);
                    return;
                }
            }

            // 2. Hit-test left virtual movement stick in Battle / Orders.
            if ((scene_ == TouchScene::battle || scene_ == TouchScene::orders) && stick_pointer_ < 0) {
                const float sx = stick_center_px_x(w);
                const float sy = stick_center_px_y(h);
                const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
                const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
                const float sr = short_side * 0.16F * cfg_.button_scale * aspect_button_scale(uw, uh);
                const float dx = x_px - sx;
                const float dy = y_px - sy;
                if (dx * dx + dy * dy <= sr * sr) {
                    stick_pointer_ = pointer_id;
                    t.is_stick = true;
                    const float len = std::sqrt(dx * dx + dy * dy);
                    const float norm = std::max(sr * 0.85F, 1.0F);
                    const float scale = (len > norm) ? (norm / len) : 1.0F;
                    update_stick_keys_locked((dx * scale) / norm, (dy * scale) / norm);
                    touches_.push_back(t);
                    return;
                }
            }
        }

        // 3. In Battle / Orders: any remaining touch drives drag-to-look camera.
        if (scene_ == TouchScene::battle || scene_ == TouchScene::orders) {
            t.is_look = true;
            touches_.push_back(t);
            return;
        }

        // 4. In cursor scenes (Main Menu, Campaign Map, Party, Trade, Dialog, Screens):
        //    Two fingers engage pinch-to-zoom / map camera rotate; single finger starts two-phase tap!
        t.is_cursor = true;
        t.down_ms = now_ms_locked();
        touches_.push_back(t);
        if (count_cursor_touches_locked() >= 2U) {
            map_last_tap_valid_ = false;
            clear_map_pan_keys_locked();
            end_map_look_drag_locked();  // the gesture presses the button itself when it turns the camera
            two_finger_gesture_active_ = true;
            // Cancel any pending single-finger tap cleanly when second finger lands for pinch/rotate.
            if (tap_phase_ == TapPhase::hover_then_down) {
                tap_phase_ = TapPhase::idle;
                tap_rmb_ = false;
                tap_ctrl_ = false;
            } else if (tap_phase_ == TapPhase::holding || tap_phase_ == TapPhase::hold_then_up) {
                const int active_btn = tap_rmb_ ? 1 : 0;
                set_mouse_button_locked(active_btn, false);
                out_flush_btn = active_btn;
                out_flush_cx = cursor_x_;
                out_flush_cy = cursor_y_;
                tap_phase_ = TapPhase::idle;
                tap_release_queued_ = false;
                tap_hold_frames_ = 0;
                tap_rmb_ = false;
                if (tap_ctrl_) {
                    tap_ctrl_ = false;
                    pulse_release_ctrl_ = false;
                    recompute_modifiers_locked();
                }
            }
            begin_two_finger_gesture_locked();
            return;
        }

        // Campaign Map in `Map Look` mode: single finger pans/rotates camera via RMB drag.
        if (scene_ == TouchScene::campaign_map && map_look_mode_) {
            map_last_tap_valid_ = false;
            set_mouse_button_locked(1, true);
            map_look_rmb_ = true;
            return;
        }

        // Flush any pending LMB/RMB release cleanly (including WM_LBUTTONUP / WM_RBUTTONUP) before a rapid second tap.
        if (tap_phase_ == TapPhase::hold_then_up || mouse_buttons_[0] != 0U || (tap_rmb_ && mouse_buttons_[1] != 0U)) {
            const int active_btn = tap_rmb_ ? 1 : 0;
            set_mouse_button_locked(active_btn, false);
            out_flush_btn = active_btn;
            out_flush_cx = cursor_x_;
            out_flush_cy = cursor_y_;
            tap_phase_ = TapPhase::idle;
            tap_release_queued_ = false;
            tap_hold_frames_ = 0;
            tap_rmb_ = false;
            if (tap_ctrl_) {
                tap_ctrl_ = false;
                pulse_release_ctrl_ = false;
                recompute_modifiers_locked();
            }
        }

        const std::uint32_t now = t.down_ms;
        const float dtap_r = std::max(48.0F, short_side * 0.055F);

        // World Map double-tap -> Right Click (RMB), without conflicting with single tap or 2-finger rotate!
        if (scene_ == TouchScene::campaign_map && map_last_tap_valid_ &&
            (now - map_last_tap_ms_) <= 300U) {
            const float ddx = x_px - map_last_tap_x_;
            const float ddy = y_px - map_last_tap_y_;
            if (ddx * ddx + ddy * ddy <= dtap_r * dtap_r) {
                map_last_tap_valid_ = false;
                map_screen_to_game_locked(x_px, y_px, cursor_x_, cursor_y_);
                out_move_cx = cursor_x_;
                out_move_cy = cursor_y_;
                touches_.back().is_double_tap = true;
                tap_rmb_ = true;
                tap_ctrl_ = false;
                tap_phase_ = TapPhase::hover_then_down;
                tap_release_queued_ = false;
                return;
            }
        }

        map_screen_to_game_locked(x_px, y_px, cursor_x_, cursor_y_);
        out_move_cx = cursor_x_;
        out_move_cy = cursor_y_;
        tap_rmb_ = false;
        tap_ctrl_ = false;
        if (scene_ == TouchScene::dialog || scene_ == TouchScene::screens ||
            scene_ == TouchScene::campaign_map ||
            (scene_ == TouchScene::trade && cfg_.trade_ctrl_mode == 2U)) {
            touches_.back().defer_tap = true;
        } else {
            tap_phase_ = TapPhase::hover_then_down;
            tap_release_queued_ = false;
        }
    }

    void handle_pointer_move_locked(int pointer_id, float x_px, float y_px, float, float,
                                    int& out_move_cx, int& out_move_cy) {
        ActiveTouch* t = find_touch_locked(pointer_id);
        if (t == nullptr) return;
        const float dx = x_px - t->last_x;
        const float dy = y_px - t->last_y;
        t->last_x = x_px;
        t->last_y = y_px;

        const float w = static_cast<float>(screen_w_);
        const float h = static_cast<float>(screen_h_);
        const float short_side = std::min(w, h);

        if (t->is_stick) {
            move_stick_locked(x_px, y_px);
            return;
        }

        if (t->button_index >= 0 && static_cast<std::size_t>(t->button_index) < buttons_.size()) {
            const TouchButtonSpec& b = buttons_[static_cast<std::size_t>(t->button_index)];
            if (b.action == OverlayActionKind::orders_radial ||
                b.action == OverlayActionKind::weapon_radial) {
                if (radial_pointer_ == pointer_id && radial_mode_ != RadialMode::none) {
                    const float total_dx = x_px - t->start_x;
                    const float total_dy = y_px - t->start_y;
                    radial_cursor_dx_ = total_dx;
                    radial_cursor_dy_ = total_dy;
                    const float dist = std::sqrt(total_dx * total_dx + total_dy * total_dy);
                    const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
                    const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
                    const float ascale = aspect_button_scale(uw, uh);
                    const float open_r = std::max(36.0F, short_side * 0.048F * ascale);
                    if (!radial_open_ && (dist >= open_r || (now_ms_locked() - radial_down_ms_) >= 220U)) {
                        radial_open_ = true;
                    }
                    if (radial_open_) {
                        select_radial_wedge_locked(total_dx, total_dy, dist, std::max(26.0F, short_side * 0.036F * ascale));
                    }
                }
                return;
            }
            if (b.action == OverlayActionKind::slide_attack) {
                const float total_dx = x_px - t->start_x;
                const float total_dy = y_px - t->start_y;
                if (total_dx * total_dx + total_dy * total_dy > 144.0F) {
                    attack_slide_active_ = true;
                    attack_slide_angle_ = std::atan2(total_dy, total_dx);
                }
                const float sens = 0.65F * cfg_.look_sensitivity * (zoom_active_ ? cfg_.aim_sensitivity : 1.0F);
                add_mouse_delta_float_locked(dx * sens, dy * sens);
                return;
            }
            // Holding Shield (Defend / RMB in battle) and holding Zoom are both smoothly aimable!
            if ((b.action == OverlayActionKind::mouse_button && b.mouse_btn == 1U && scene_ == TouchScene::battle) ||
                b.action == OverlayActionKind::zoom_hold) {
                const float sens = 0.72F * cfg_.look_sensitivity * (zoom_active_ ? cfg_.aim_sensitivity : 1.0F);
                add_mouse_delta_float_locked(dx * sens, dy * sens);
            }
            return;
        }

        if (t->is_look) {
            const float sens = 0.85F * cfg_.look_sensitivity * (zoom_active_ ? cfg_.aim_sensitivity : 1.0F);
            const int prev_mdx = mouse_dx_;
            const int prev_mdy = mouse_dy_;
            add_mouse_delta_float_locked(dx * sens, dy * sens);
            const int dmx = mouse_dx_ - prev_mdx;
            const int dmy = mouse_dy_ - prev_mdy;
            if (advance_relative_cursor_locked(dmx, dmy) && cursor_visible_) {
                out_move_cx = cursor_x_;
                out_move_cy = cursor_y_;
            }
            return;
        }

        if (t->is_cursor) {
            if (count_cursor_touches_locked() >= 2U) {
                update_two_finger_gesture_locked();
                return;
            }
            if (two_finger_gesture_active_) {
                return;
            }
            if (scene_ == TouchScene::campaign_map && map_look_mode_) {
                add_mouse_delta_float_locked(dx * 0.8F, dy * 0.8F);
                return;
            }
            // Resolution-aware touch slop (~34 px on 1080p) so normal thumb wobble never
            // swallows taps in Dialog / Screens, while deliberate drags scroll/drag smoothly.
            const float slop = std::max(28.0F, short_side * 0.032F);
            const float total_dx = x_px - t->start_x;
            const float total_dy = y_px - t->start_y;
            const float dist_sq = total_dx * total_dx + total_dy * total_dy;
            if (!t->dragged) {
                if (scene_ == TouchScene::dialog || scene_ == TouchScene::screens) {
                    if (std::fabs(total_dy) > slop || dist_sq > (slop * 1.4F) * (slop * 1.4F)) {
                        t->dragged = true;
                        // Sideways on a menu screen: a mouse drag from where the finger landed, so
                        // sliders (the character designer's) follow the finger; up and down scrolls.
                        // Not in conversations, where a press would pick a reply.
                        if (scene_ == TouchScene::screens && std::fabs(total_dx) > std::fabs(total_dy) &&
                            !t->long_press_fired && tap_phase_ == TapPhase::idle) {
                            t->defer_tap = false;
                            t->press_at_start = true;
                            map_screen_to_game_locked(t->start_x, t->start_y, cursor_x_, cursor_y_);
                            tap_rmb_ = false;
                            tap_ctrl_ = false;
                            tap_phase_ = TapPhase::hover_then_down;
                            tap_release_queued_ = false;
                        }
                    }
                } else if (dist_sq > slop * slop) {
                    t->dragged = true;
                    map_last_tap_valid_ = false;
                    // Trade mode 2 defers taps; a drag still picks the item up where the finger
                    // landed (as the other modes do) and drops it where the finger lifts.
                    if (t->defer_tap && scene_ == TouchScene::trade && !t->long_press_fired &&
                        tap_phase_ == TapPhase::idle) {
                        t->defer_tap = false;
                        t->press_at_start = true;
                        map_screen_to_game_locked(t->start_x, t->start_y, cursor_x_, cursor_y_);
                        tap_rmb_ = false;
                        tap_ctrl_ = false;
                        tap_phase_ = TapPhase::hover_then_down;
                        tap_release_queued_ = false;
                    }
                }
            }
            if (t->is_double_tap && scene_ == TouchScene::campaign_map && t->dragged) {
                add_mouse_delta_float_locked(dx * 0.8F, dy * 0.8F);
                return;
            }
            if (scene_ == TouchScene::campaign_map && t->dragged) {
                update_map_pan_keys_locked(total_dx, total_dy, slop);
                return;
            }
            if (t->dragged && !t->press_at_start && (scene_ == TouchScene::dialog || scene_ == TouchScene::screens)) {
                // Warband scrolls a list by the wheel amount it reads, any amount, so the list
                // follows the finger: 120 (one notch) per 36 px, sent as the finger moves.
                t->scroll_accum += dy * (120.0F / 36.0F);
                const int step = static_cast<int>(t->scroll_accum);  // the whole part; the rest waits
                if (step != 0) {
                    mouse_dz_ += step;
                    push_mouse_event_locked(8U, static_cast<std::uint32_t>(step));
                    t->scroll_accum -= static_cast<float>(step);
                }
            }
            // Only move cursor during an active drag so slight thumb jitter on a tap stays locked
            // onto the exact UI button where the finger landed.
            if (t->press_at_start && tap_phase_ == TapPhase::hover_then_down) {
                return;  // the press at the item has not been sent yet
            }
            if (t->dragged || !t->defer_tap) {
                map_screen_to_game_locked(x_px, y_px, cursor_x_, cursor_y_);
                out_move_cx = cursor_x_;
                out_move_cy = cursor_y_;
            }
        }
    }

    void handle_pointer_up_locked(int pointer_id, float x_px, float y_px, bool canceled,
                                  int& out_move_cx, int& out_move_cy) {
        for (auto it = touches_.begin(); it != touches_.end(); ++it) {
            if (it->pointer_id != pointer_id) continue;
            const ActiveTouch t = *it;
            touches_.erase(it);

            if (t.is_stick) {
                stick_pointer_ = -1;
                stick_lost_ = !canceled;
                stick_lost_ms_ = now_ms_locked();
                stick_lost_x_ = t.last_x;
                stick_lost_y_ = t.last_y;
                update_stick_keys_locked(0.0F, 0.0F);
                return;
            }
            if (t.button_index >= 0 && static_cast<std::size_t>(t.button_index) < buttons_.size()) {
                TouchButtonSpec& b = buttons_[static_cast<std::size_t>(t.button_index)];
                b.pressed = false;
                if (radial_pointer_ == pointer_id && radial_mode_ != RadialMode::none) {
                    if (canceled) {
                        radial_mode_ = RadialMode::none;
                        radial_pointer_ = -1;
                        radial_open_ = false;
                        radial_selected_ = -1;
                        radial_cursor_dx_ = 0.0F;
                        radial_cursor_dy_ = 0.0F;
                    } else {
                        finish_radial_release_locked();
                    }
                } else {
                    activate_button_up_locked(b);
                }
                return;
            }
            if (t.is_cursor) {
                // However the touch ends (fast taps that overlap count as two fingers).
                park_frames_ = parks_cursor_locked() ? kParkCursorFrames : 0;
                clear_map_pan_keys_locked();
                if (two_finger_rmb_ && count_cursor_touches_locked() < 2U) {
                    set_mouse_button_locked(1, false);
                    two_finger_rmb_ = false;
                }
                if (two_finger_gesture_active_) {
                    if (count_cursor_touches_locked() == 0U) {
                        two_finger_gesture_active_ = false;
                    }
                    // Fast taps in a conversation can overlap. A short touch that did not move is
                    // still a tap there, unless the two fingers pinched or panned.
                    const float mx = x_px - t.start_x;
                    const float my = y_px - t.start_y;
                    const float still = tap_slop_locked();
                    if (scene_ == TouchScene::dialog && !canceled && !two_finger_moved_ && tap_phase_ == TapPhase::idle &&
                        (now_ms_locked() - t.down_ms) <= 300U && mx * mx + my * my <= still * still) {
                        map_screen_to_game_locked(t.start_x, t.start_y, cursor_x_, cursor_y_);
                        out_move_cx = cursor_x_;
                        out_move_cy = cursor_y_;
                        tap_rmb_ = false;
                        tap_ctrl_ = false;
                        tap_phase_ = TapPhase::hover_then_down;
                        tap_release_queued_ = true;
                    }
                    return;
                }
                if (scene_ == TouchScene::campaign_map && map_look_mode_) {
                    end_map_look_drag_locked();
                    return;
                }
                if (canceled) {
                    if (tap_phase_ == TapPhase::hover_then_down) {
                        tap_phase_ = TapPhase::idle;
                        tap_rmb_ = false;
                        tap_ctrl_ = false;
                    } else if (tap_phase_ == TapPhase::holding) {
                        tap_phase_ = TapPhase::hold_then_up;
                        tap_hold_frames_ = 0;
                    }
                    return;
                }
                if (t.long_press_fired) return;
                // Record clean single taps for double-tap RMB detection on World Map.
                if (!t.dragged && !t.is_double_tap) {
                    if (scene_ == TouchScene::campaign_map) {
                        map_last_tap_ms_ = now_ms_locked();
                        map_last_tap_x_ = t.start_x;
                        map_last_tap_y_ = t.start_y;
                        map_last_tap_valid_ = true;
                    }
                }
                // Keep quick taps (and press-at-start drags whose LMB press has not fired yet)
                // anchored to touch-down coords so finger-lift roll or a fast flick doesn't miss
                // small Warband buttons or slider handles; active drags drop at the lift position.
                const bool keep_start = !t.dragged || (t.press_at_start && tap_phase_ == TapPhase::hover_then_down);
                const float final_x = keep_start ? t.start_x : x_px;
                const float final_y = keep_start ? t.start_y : y_px;
                map_screen_to_game_locked(final_x, final_y, cursor_x_, cursor_y_);
                out_move_cx = cursor_x_;
                out_move_cy = cursor_y_;
                if (t.defer_tap) {
                    // Only click if the user tapped cleanly without scrolling/dragging.
                    if (!t.dragged) {
                        tap_rmb_ = false;
                        tap_ctrl_ = false;
                        tap_phase_ = TapPhase::hover_then_down;
                        tap_release_queued_ = true;
                    }
                } else if (tap_phase_ == TapPhase::hover_then_down) {
                    // Quick tap: ensure press happens on next frame and holds >=2 frames before up.
                    tap_release_queued_ = true;
                } else if (tap_phase_ == TapPhase::holding) {
                    tap_phase_ = TapPhase::hold_then_up;
                    tap_hold_frames_ = 1;
                }
            }
            return;
        }
    }

    void activate_button_down_locked(TouchButtonSpec& b, std::string& out_ui_action) {
        switch (b.action) {
        case OverlayActionKind::key_hold:
            set_key_locked(b.dik_code, true);
            recompute_modifiers_locked();
            break;
        case OverlayActionKind::key_toggle:
            b.latched = !b.latched;
            if (b.dik_code != dik::kLCtrl && b.dik_code != dik::kLShift && b.dik_code != dik::kLAlt) {
                set_key_locked(b.dik_code, b.latched);
            }
            recompute_modifiers_locked();
            break;
        case OverlayActionKind::mouse_button:
            set_mouse_button_locked(b.mouse_btn, true);
            break;
        case OverlayActionKind::mouse_wheel_step: {
            const int delta = (b.mouse_btn == 0U) ? 120 : -120;
            mouse_dz_ += delta;
            push_mouse_event_locked(8U, static_cast<std::uint32_t>(delta));
            break;
        }
        case OverlayActionKind::slide_attack:
            attack_slide_active_ = false;
            set_mouse_button_locked(0, true);
            break;
        case OverlayActionKind::easy_dismount:
            set_key_locked(dik::kF, true);
            break;
        case OverlayActionKind::zoom_hold:
            if (cfg_.aim_hold) {
                zoom_active_ = true;
                b.latched = true;
            } else {
                zoom_active_ = !zoom_active_;
                b.latched = zoom_active_;
            }
            recompute_modifiers_locked();
            break;
        case OverlayActionKind::orders_open: {
            const TouchScene prev = scene_;
            scene_ = TouchScene::orders;
            on_scene_changed_locked(prev, scene_);
            break;
        }
        case OverlayActionKind::orders_close: {
            const TouchScene prev = scene_;
            scene_ = TouchScene::battle;
            on_scene_changed_locked(prev, scene_);
            break;
        }
        case OverlayActionKind::map_look_toggle:
            clear_map_pan_keys_locked();
            end_map_look_drag_locked();
            map_look_mode_ = !map_look_mode_;
            b.latched = map_look_mode_;
            break;
        case OverlayActionKind::map_camera_action:
            clear_map_pan_keys_locked();
            end_map_look_drag_locked();
            if (map_look_mode_) {
                map_look_mode_ = false;
                for (auto& ob : buttons_) {
                    if (ob.id == "map_look") ob.latched = false;
                }
            }
            // Home recenters/snaps camera on the player party (Space is reserved for Rest/Pause).
            pulse_key_locked(dik::kHome);
            break;
        case OverlayActionKind::map_stop_rest:
            set_key_locked(dik::kSpace, true);
            break;
        case OverlayActionKind::trade_take_all:
            pulse_release_ctrl_ = true;
            recompute_modifiers_locked();
            pulse_key_locked(dik::kA);
            break;
        case OverlayActionKind::trade_give_all:
            pulse_release_ctrl_ = true;
            recompute_modifiers_locked();
            pulse_key_locked(dik::kD);
            break;
        case OverlayActionKind::scene_cycle: {
            const TouchScene prev = scene_;
            if (manual_scene_override_ && scene_ == TouchScene::screens) {
                // Final slot returns to automatic PDB/cursor scene detection.
                manual_scene_override_ = false;
                b.latched = false;
                scene_ = cursor_visible_ ? inferred_ui_scene_ : TouchScene::battle;
            } else {
                manual_scene_override_ = true;
                b.latched = true;
                const auto next_val = (static_cast<std::uint8_t>(scene_) + 1U) % 8U;
                scene_ = static_cast<TouchScene>(next_val);
                if (scene_ == TouchScene::orders) scene_ = TouchScene::campaign_map;
            }
            if (scene_ != prev) {
                on_scene_changed_locked(prev, scene_);
            }
            break;
        }
        case OverlayActionKind::pause_drawer:
            out_ui_action = "pause_drawer";
            break;
        case OverlayActionKind::soft_keyboard:
            out_ui_action = "soft_keyboard";
            break;
        case OverlayActionKind::cheat_menu_toggle:
            cheats_expanded_ = !cheats_expanded_;
            b.latched = cheats_expanded_;
            recompute_modifiers_locked();  // a latched Ctrl button that is hidden lets go
            break;
        case OverlayActionKind::mod_menu_toggle:
            mods_expanded_ = !mods_expanded_;
            b.latched = mods_expanded_;
            recompute_modifiers_locked();
            break;
        case OverlayActionKind::cheat_chord_pulse:
            pulse_release_ctrl_ = b.need_ctrl;
            pulse_release_shift_ = b.need_shift;
            pulse_release_alt_ = b.need_alt;
            recompute_modifiers_locked();
            pulse_key_locked(b.dik_code);
            break;
        case OverlayActionKind::none:
        default:
            break;
        }
    }

    void activate_button_up_locked(TouchButtonSpec& b) {
        switch (b.action) {
        case OverlayActionKind::key_hold:
            release_key_once_read_locked(b.dik_code);
            recompute_modifiers_locked();
            break;
        case OverlayActionKind::mouse_button:
            release_mouse_button_once_read_locked(b.mouse_btn);
            break;
        case OverlayActionKind::slide_attack:
            attack_slide_active_ = false;
            release_mouse_button_once_read_locked(0);
            break;
        case OverlayActionKind::easy_dismount:
            release_key_once_read_locked(dik::kF);
            break;
        case OverlayActionKind::zoom_hold:
            if (cfg_.aim_hold) {
                zoom_active_ = false;
                b.latched = false;
                recompute_modifiers_locked();
            }
            break;
        case OverlayActionKind::map_stop_rest:
            release_key_once_read_locked(dik::kSpace);
            break;
        default:
            break;
        }
    }

    // Map Look holds the right mouse button for one finger. However that ends, the button goes up.
    void end_map_look_drag_locked() {
        if (map_look_rmb_) set_mouse_button_locked(1, false);
        map_look_rmb_ = false;
    }

    // Presses `dik` until the game has read it. A second one in the same frame lets the first go.
    void pulse_key_locked(std::uint8_t dik) {
        if (pulse_release_dik_ != 0U && pulse_release_dik_ != dik) set_key_locked(pulse_release_dik_, false);
        set_key_locked(dik, true);
        pulse_release_dik_ = dik;
        pulse_wait_frames_ = 0;
    }

    void on_scene_changed_locked(TouchScene prev, TouchScene next) {
        if (prev == next) return;
        for (auto& b : buttons_) {
            if (b.action == OverlayActionKind::key_toggle && b.latched &&
                b.scene != next && b.id != "scene_mode" && b.id != "cheat_menu") {
                b.latched = false;
                if (b.dik_code != 0U && b.dik_code != dik::kLCtrl && b.dik_code != dik::kLShift &&
                    b.dik_code != dik::kLAlt) {
                    set_key_locked(b.dik_code, false);
                }
            }
        }
        if (next != TouchScene::battle) {
            zoom_active_ = false;
            for (auto& b : buttons_) {
                if (b.action == OverlayActionKind::zoom_hold) b.latched = false;
            }
        }
        // Leaving the battle (the Orders sub-pad is part of it): a held radial wheel closes
        // without firing, and queued order keys are dropped, so none reach a menu.
        if (next != TouchScene::battle && next != TouchScene::orders) {
            dismount_frames_ = 0;
            radial_mode_ = RadialMode::none;
            radial_pointer_ = -1;
            radial_open_ = false;
            radial_selected_ = -1;
            if (macro_active_dik_ != 0U) {
                set_key_locked(macro_active_dik_, false);
                macro_active_dik_ = 0U;
            }
            macro_keys_.clear();
            macro_hold_frames_ = 0;
            macro_gap_frames_ = 0;
        } else if (prev != TouchScene::battle && prev != TouchScene::orders) {
            // Drop any accumulated cursor deltas and buffered axis events from dialog/menus
            // so returning to battle cannot snap the camera pitch on the first frame.
            dismount_frames_ = 0;
            mouse_dx_ = 0;
            mouse_dy_ = 0;
            mouse_rem_x_ = 0.0F;
            mouse_rem_y_ = 0.0F;
            mouse_events_.erase(
                std::remove_if(mouse_events_.begin(), mouse_events_.end(),
                               [](const BufferedInputEvent& ev) {
                                   return ev.ofs == 0U || ev.ofs == 4U || ev.ofs == 8U;
                               }),
                mouse_events_.end());
        }
        if (next != TouchScene::campaign_map) {
            clear_map_pan_keys_locked();
            end_map_look_drag_locked();
            map_look_mode_ = false;
            map_last_tap_valid_ = false;
            if (two_finger_rmb_) {
                set_mouse_button_locked(1, false);
                two_finger_rmb_ = false;
            }
            for (auto& b : buttons_) {
                if (b.action == OverlayActionKind::map_look_toggle) b.latched = false;
            }
        }
        two_finger_gesture_active_ = false;
        const bool within_battle =
            (prev == TouchScene::battle && next == TouchScene::orders) ||
            (prev == TouchScene::orders && next == TouchScene::battle);
        if (!within_battle) {
            // Cancel pending/deferred cursor taps across window changes so a tap started
            // on the world map cannot click into a newly opened settlement menu or scene.
            if (tap_phase_ == TapPhase::hover_then_down) {
                tap_phase_ = TapPhase::idle;
                tap_release_queued_ = false;
                tap_hold_frames_ = 0;
                tap_rmb_ = false;
                if (tap_ctrl_) pulse_release_ctrl_ = false;
                tap_ctrl_ = false;
            } else if (tap_phase_ == TapPhase::holding || tap_phase_ == TapPhase::hold_then_up) {
                tap_phase_ = TapPhase::hold_then_up;
                tap_hold_frames_ = 1;
                tap_release_queued_ = false;
            }
            for (auto& t : touches_) {
                if (t.is_cursor) {
                    t.defer_tap = false;
                    t.press_at_start = false;
                }
            }
            // The tap that opened this window (on the map, say) left the cursor where it was.
            if (parks_cursor_locked() && cursor_x_ >= 0) park_frames_ = kParkCursorFrames;
        }
        if (input_mode_ == ActiveInputMode::gamepad) {
            release_gamepad_state_locked();
            // The button that opened this window is still down: it counts again once it was let go.
            if (!within_battle) pad_scene_suppress_ = pad_bits(pads_[0]);
        }
        recompute_modifiers_locked();
    }

    // A button that is on but no longer shown (the touch controls went off, a controller took over, the
    // layout or the game hid it) could not be turned off, so it lets go.
    void drop_hidden_latches_locked() {
        const bool shown = cfg_.show_touch_controls && input_mode_ == ActiveInputMode::touch;
        bool changed = false;
        for (auto& b : buttons_) {
            if (!b.latched || (shown && is_button_visible_locked(b))) continue;
            if (b.action == OverlayActionKind::key_toggle) {
                if (!is_left_modifier(b.dik_code)) set_key_locked(b.dik_code, false);
            } else if (b.action == OverlayActionKind::zoom_hold) {
                if (!pad_zoom_) zoom_active_ = false;
            } else {
                continue;
            }
            b.latched = false;
            changed = true;
        }
        if (changed) recompute_modifiers_locked();
    }

    // `wait`: one that goes up stays until the game has read it and the keys pressed with it.
    void recompute_modifiers_locked(bool wait = true) {
        bool ctrl = phys_ctrl_ || pulse_release_ctrl_ || pad_ctrl_;
        bool shift = phys_shift_ || pulse_release_shift_ || pad_shift_ || zoom_active_;
        bool alt = phys_alt_ || pulse_release_alt_ || pad_alt_;
        for (const auto& b : buttons_) {
            // Only a hold button counts by the finger on it. The others keep their own state (latch, pulse,
            // zoom), which can end while the finger is still there, and nothing looks again when it lifts:
            // the tap that turned Ctrl off left it held (issue 28).
            if (b.pressed && b.action == OverlayActionKind::key_hold) {
                if (b.need_ctrl || b.dik_code == dik::kLCtrl) ctrl = true;
                if (b.need_shift || b.dik_code == dik::kLShift) shift = true;
                if (b.need_alt || b.dik_code == dik::kLAlt) alt = true;
            }
            if (b.action == OverlayActionKind::key_toggle && b.latched && is_button_visible_locked(b)) {
                if (b.need_ctrl || b.dik_code == dik::kLCtrl) ctrl = true;
                if (b.need_shift || b.dik_code == dik::kLShift) shift = true;
                if (b.need_alt || b.dik_code == dik::kLAlt) alt = true;
            }
        }
        for (const auto& [dik, down] : {std::pair{dik::kLCtrl, ctrl}, std::pair{dik::kLShift, shift}, std::pair{dik::kLAlt, alt}}) {
            if (!down && wait && keys_[dik] != 0U && (keys_read_[dik] == 0U || unread_key_locked())) {
                if (late_keys_[dik] == 0U) late_keys_[dik] = kUnreadFrames;
            } else {
                set_key_locked(dik, down);
            }
        }
    }

    // Advances the virtual cursor for relative mouse/touch look while avoiding a jump from the
    // parked (-1, -1) menu sentinel to (0, 0). Returns true when cursor coordinates changed.
    bool advance_relative_cursor_locked(int dx, int dy) {
        if (dx == 0 && dy == 0) return false;
        if (cursor_x_ < 0 || cursor_y_ < 0 || cursor_x_ >= screen_w_ || cursor_y_ >= screen_h_) {
            cursor_x_ = screen_w_ / 2;
            cursor_y_ = screen_h_ / 2;
        }
        const int old_cx = cursor_x_;
        const int old_cy = cursor_y_;
        cursor_x_ = static_cast<int>(std::clamp<std::int64_t>(
            static_cast<std::int64_t>(cursor_x_) + dx, 0, screen_w_ - 1));
        cursor_y_ = static_cast<int>(std::clamp<std::int64_t>(
            static_cast<std::int64_t>(cursor_y_) + dy, 0, screen_h_ - 1));
        relative_cursor_read_ = false;
        return (cursor_x_ != old_cx || cursor_y_ != old_cy);
    }

    void add_mouse_delta_float_locked(float fdx, float fdy) {
        if (!std::isfinite(fdx)) fdx = 0.0F;
        if (!std::isfinite(fdy)) fdy = 0.0F;
        mouse_rem_x_ += fdx;
        mouse_rem_y_ += fdy;
        const int ix = static_cast<int>(std::trunc(mouse_rem_x_));
        const int iy = static_cast<int>(std::trunc(mouse_rem_y_));
        if (ix != 0) {
            mouse_rem_x_ -= static_cast<float>(ix);
            mouse_dx_ += ix;
            push_mouse_event_locked(0U, static_cast<std::uint32_t>(ix));
        }
        if (iy != 0) {
            mouse_rem_y_ -= static_cast<float>(iy);
            mouse_dy_ += iy;
            push_mouse_event_locked(4U, static_cast<std::uint32_t>(iy));
        }
    }

    // Inverse-maps live SurfaceView/DeX pixel coordinates through Vulkan's letterbox rect into
    // D3D9 backbuffer pixels [0..screen_w_) x [0..screen_h_).
    void map_surface_to_backbuffer_locked(float& x_px, float& y_px) const noexcept {
        if (surface_w_ <= 0 || surface_h_ <= 0 || (surface_w_ == screen_w_ && surface_h_ == screen_h_)) {
            return;
        }
        const std::int64_t lhs = static_cast<std::int64_t>(surface_w_) * screen_h_;
        const std::int64_t rhs = static_cast<std::int64_t>(surface_h_) * screen_w_;
        float rx = 0.0F;
        float ry = 0.0F;
        float rw = static_cast<float>(surface_w_);
        float rh = static_cast<float>(surface_h_);
        if (lhs > rhs) {
            rh = static_cast<float>(surface_h_);
            rw = std::max(1.0F, static_cast<float>(rhs) / static_cast<float>(screen_h_));
            rx = (static_cast<float>(surface_w_) - rw) * 0.5F;
            ry = 0.0F;
        } else {
            rw = static_cast<float>(surface_w_);
            rh = std::max(1.0F, static_cast<float>(lhs) / static_cast<float>(screen_w_));
            rx = 0.0F;
            ry = (static_cast<float>(surface_h_) - rh) * 0.5F;
        }
        x_px = std::clamp((x_px - rx) / rw, 0.0F, 1.0F) * static_cast<float>(screen_w_);
        y_px = std::clamp((y_px - ry) / rh, 0.0F, 1.0F) * static_cast<float>(screen_h_);
    }

    ActiveTouch* find_touch_locked(int pointer_id) noexcept {
        for (auto& t : touches_) {
            if (t.pointer_id == pointer_id) return &t;
        }
        return nullptr;
    }

    std::size_t count_cursor_touches_locked() const noexcept {
        std::size_t n = 0U;
        for (const auto& t : touches_) {
            if (t.is_cursor) ++n;
        }
        return n;
    }

    void begin_two_finger_gesture_locked() {
        const ActiveTouch* p0 = nullptr;
        const ActiveTouch* p1 = nullptr;
        for (const auto& t : touches_) {
            if (!t.is_cursor) continue;
            if (!p0) p0 = &t;
            else {
                p1 = &t;
                break;
            }
        }
        if (!p0 || !p1) return;
        const float dx = p1->last_x - p0->last_x;
        const float dy = p1->last_y - p0->last_y;
        pinch_prev_dist_ = std::max(10.0F, std::sqrt(dx * dx + dy * dy));
        pinch_prev_mid_x_ = 0.5F * (p0->last_x + p1->last_x);
        pinch_prev_mid_y_ = 0.5F * (p0->last_y + p1->last_y);
        pinch_start_mid_x_ = pinch_prev_mid_x_;
        pinch_start_mid_y_ = pinch_prev_mid_y_;
        pinch_start_dist_ = pinch_prev_dist_;
        two_finger_moved_ = false;
    }

    // How far a finger may move and still tap.
    float tap_slop_locked() const {
        return std::max(28.0F, static_cast<float>(std::min(screen_w_, screen_h_)) * 0.032F);
    }

    void update_two_finger_gesture_locked() {
        const ActiveTouch* p0 = nullptr;
        const ActiveTouch* p1 = nullptr;
        for (const auto& t : touches_) {
            if (!t.is_cursor) continue;
            if (!p0) p0 = &t;
            else {
                p1 = &t;
                break;
            }
        }
        if (!p0 || !p1) return;
        const float dx = p1->last_x - p0->last_x;
        const float dy = p1->last_y - p0->last_y;
        const float dist = std::max(10.0F, std::sqrt(dx * dx + dy * dy));
        const float mid_x = 0.5F * (p0->last_x + p1->last_x);
        const float mid_y = 0.5F * (p0->last_y + p1->last_y);
        const float delta_dist = dist - pinch_prev_dist_;
        const float delta_mx = mid_x - pinch_prev_mid_x_;
        const float delta_my = mid_y - pinch_prev_mid_y_;
        const float moved_x = mid_x - pinch_start_mid_x_;
        const float moved_y = mid_y - pinch_start_mid_y_;
        const float still = tap_slop_locked();
        if (std::fabs(dist - pinch_start_dist_) > still || moved_x * moved_x + moved_y * moved_y > still * still) {
            two_finger_moved_ = true;
        }

        if (scene_ == TouchScene::campaign_map) {
            // Campaign Map: two-finger pinch -> zoom (wheel); engage RMB camera rotate only once
            // midpoint actually moves >= 10 px so pure pinch-to-zoom never triggers an RMB popup!
            if (std::fabs(delta_dist) >= 12.0F) {
                const int wheel = (delta_dist > 0.0F) ? 120 : -120;
                mouse_dz_ += wheel;
                push_mouse_event_locked(8U, static_cast<std::uint32_t>(wheel));
                pinch_prev_dist_ = dist;
            }
            const float total_mx = mid_x - pinch_start_mid_x_;
            const float total_my = mid_y - pinch_start_mid_y_;
            if (!two_finger_rmb_ && (total_mx * total_mx + total_my * total_my) >= 100.0F) {
                set_mouse_button_locked(1, true);
                two_finger_rmb_ = true;
            }
            if (two_finger_rmb_) {
                add_mouse_delta_float_locked(delta_mx * 0.85F, delta_my * 0.85F);
            }
        } else {
            // Readable Menus (P14.5): pinch zooms and pans the rendered frame cleanly in Present().
            if (pinch_prev_dist_ > 1.0F) {
                const float ratio = dist / pinch_prev_dist_;
                menu_zoom_.zoom = std::clamp(menu_zoom_.zoom * ratio, 1.0F, 2.25F);
            }
            if (menu_zoom_.zoom <= 1.02F) {
                reset_menu_zoom_locked();
            } else {
                const float z = menu_zoom_.zoom;
                const float half = 0.5F / z;
                menu_zoom_.pan_x = std::clamp(menu_zoom_.pan_x - (delta_mx / static_cast<float>(screen_w_)) / z,
                                              half, 1.0F - half);
                menu_zoom_.pan_y = std::clamp(menu_zoom_.pan_y - (delta_my / static_cast<float>(screen_h_)) / z,
                                              half, 1.0F - half);
            }
            pinch_prev_dist_ = dist;
        }
        pinch_prev_mid_x_ = mid_x;
        pinch_prev_mid_y_ = mid_y;
    }

    // Feathered (anti-aliased) circle shapes; segment counts follow the on-screen radius.
    static void emit_disc(wse::platform::GeometryFrame& f, std::size_t base_vtx,
                          float cx, float cy, float r,
                          float cr, float cg, float cb, float ca) {
        wse::platform::FeatherPen{f, base_vtx, cr, cg, cb, ca}.disc(cx, cy, r);
    }

    static void emit_ring(wse::platform::GeometryFrame& f, std::size_t base_vtx,
                          float cx, float cy, float r, float thickness,
                          float cr, float cg, float cb, float ca) {
        const float r_in = std::max(1.0F, r - thickness * 0.5F);
        wse::platform::FeatherPen{f, base_vtx, cr, cg, cb, ca}.band(
            cx, cy, r_in, r + thickness * 0.5F, 0.0F, 2.0F * wse::platform::kTouchPi, true);
    }

    static void emit_radial_wedge(wse::platform::GeometryFrame& f, std::size_t base_vtx,
                                  float cx, float cy, float r_in, float r_out,
                                  float a0, float a1,
                                  float cr, float cg, float cb, float ca) {
        wse::platform::FeatherPen{f, base_vtx, cr, cg, cb, ca}.band(cx, cy, r_in, r_out, a0, a1, false);
    }

    void emit_radial_overlay_locked(wse::platform::GeometryFrame& out_frame, std::size_t base_vtx,
                                    float w, float h, float short_side) const {
        using Icon = wse::platform::TouchIconId;
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kTwoPi = 6.28318530717958647692F;
        const TouchThemeColors& th = cfg_.theme;
        const bool is_orders = (radial_mode_ == RadialMode::orders);
        const int wedges = is_orders ? 6 : 4;
        const float uw = w * (1.0F - safe_area_.left - safe_area_.right);
        const float uh = h * (1.0F - safe_area_.top - safe_area_.bottom);
        const float r_out = short_side * (is_orders ? 0.195F : 0.160F) * aspect_button_scale(uw, uh);
        const float r_in = r_out * 0.34F;
        const bool pad_wheel = (radial_pointer_ == kPadRadialPointer);  // controller: screen middle
        const float cx = std::clamp(pad_wheel ? w * 0.5F : radial_anchor_x_, r_out + 12.0F, w - r_out - 12.0F);
        const float cy = std::clamp(pad_wheel ? h * 0.5F : radial_anchor_y_, r_out + 12.0F, h - r_out - 12.0F);
        const float step = kTwoPi / static_cast<float>(wedges);
        const float gap = 0.035F;

        static constexpr Icon kOrdersIcons[6] = {
            Icon::sword,          // 0: Top - Charge! (F1->F3)
            Icon::arrow_right,    // 1: Top-Right - Follow (F1->F2)
            Icon::shield,         // 2: Bottom-Right - Hold Pos (F1->F1)
            Icon::horse_mount,    // 3: Bottom - Cavalry (3)
            Icon::crosshair,      // 4: Bottom-Left - Archers (2)
            Icon::formation_wall, // 5: Top-Left - Infantry (1)
        };
        static constexpr Icon kWeaponIcons[4] = {
            Icon::weapon_mode,    // 0: Top - Weapon Mode (X)
            Icon::boot_kick,      // 1: Right - Kick (E)
            Icon::drop_item,      // 2: Bottom - Drop Weapon (G)
            Icon::next_shield,    // 3: Left - Next Shield (wheel-)
        };

        const float ring_thick = r_out - r_in;
        const float label_h = std::clamp(ring_thick * 0.155F, 10.0F, 14.0F);

        for (int i = 0; i < wedges; ++i) {
            const float center_a = -kPi * 0.5F + static_cast<float>(i) * step;
            const float a0 = center_a - step * 0.5F + gap;
            const float a1 = center_a + step * 0.5F - gap;
            const bool sel = (radial_selected_ == i);
            emit_radial_wedge(out_frame, base_vtx, cx, cy, r_in, r_out, a0, a1,
                              sel ? th.wheel_active_r : th.wheel_fill_r,
                              sel ? th.wheel_active_g : th.wheel_fill_g,
                              sel ? th.wheel_active_b : th.wheel_fill_b,
                              sel ? 0.90F : 0.74F);
            const float mid_r = 0.5F * (r_in + r_out);
            const float ix = cx + std::cos(center_a) * mid_r;
            const float iy = cy + std::sin(center_a) * mid_r;
            const Icon ic = is_orders ? kOrdersIcons[i] : kWeaponIcons[i];
            const std::string& lbl = shown_wedge_locked(is_orders, i);
            const float fg_r = sel ? th.active_icon_r : th.icon_r;
            const float fg_g = sel ? th.active_icon_g : th.icon_g;
            const float fg_b = sel ? th.active_icon_b : th.icon_b;
            const float fg_a = sel ? 0.98F : 0.88F;
            wse::platform::emit_touch_icon(out_frame, base_vtx, ic, ix, iy - label_h * 0.65F,
                                           ring_thick * 0.24F, fg_r, fg_g, fg_b, fg_a);
            if (!lbl.empty() && !has_non_ascii(lbl)) {
                wse::platform::emit_touch_label(out_frame, base_vtx, lbl, ix, iy + ring_thick * 0.22F,
                                                label_h, fg_r, fg_g, fg_b, fg_a);
            }
        }
        emit_ring(out_frame, base_vtx, cx, cy, r_out, 2.2F, th.wheel_rim_r, th.wheel_rim_g, th.wheel_rim_b, 0.82F);
        const bool center_sel = (radial_selected_ == -1);
        emit_disc(out_frame, base_vtx, cx, cy, r_in * 0.92F,
                  center_sel ? th.active_fill_r : th.fill_r,
                  center_sel ? th.active_fill_g : th.fill_g,
                  center_sel ? th.active_fill_b : th.fill_b,
                  0.86F);
        emit_ring(out_frame, base_vtx, cx, cy, r_in * 0.92F, 2.0F,
                  th.active_rim_r, th.active_rim_g, th.active_rim_b, 0.90F);
        wse::platform::emit_touch_icon(out_frame, base_vtx,
                                       is_orders ? Icon::banner_orders : Icon::switch_weapon,
                                       cx, cy - label_h * 0.55F, r_in * 0.34F,
                                       th.active_icon_r, th.active_icon_g, th.active_icon_b, 0.95F);
        const std::string& center_lbl = shown_wedge_locked(is_orders, -1);
        if (!center_lbl.empty() && !has_non_ascii(center_lbl)) {
            wse::platform::emit_touch_label(out_frame, base_vtx, center_lbl,
                                            cx, cy + r_in * 0.42F, std::max(9.0F, label_h * 0.85F),
                                            th.active_icon_r, th.active_icon_g, th.active_icon_b, 0.92F);
        }

        // Live thumb indicator dot inside the wheel showing exact flick direction from start.
        const float cur_len = std::sqrt(radial_cursor_dx_ * radial_cursor_dx_ + radial_cursor_dy_ * radial_cursor_dy_);
        const float max_len = r_out * 0.86F;
        const float scale = (cur_len > max_len && cur_len > 1.0F) ? (max_len / cur_len) : 1.0F;
        const float px = cx + radial_cursor_dx_ * scale;
        const float py = cy + radial_cursor_dy_ * scale;
        emit_disc(out_frame, base_vtx, px, py, std::max(5.0F, short_side * 0.008F),
                  th.active_rim_r, th.active_rim_g, th.active_rim_b, 0.95F);
    }

    void enqueue_key_macro_locked(std::uint8_t k1, std::uint8_t k2 = 0U) {
        if (k1 != 0U) macro_keys_.push_back(k1);
        if (k2 != 0U) macro_keys_.push_back(k2);
    }

    // Picks the wheel wedge under the direction (dx, dy) (screen axes, +y down); within `dead_r`
    // of the middle nothing is picked (cancel).
    void select_radial_wedge_locked(float dx, float dy, float dist, float dead_r) {
        const float exit_dead_r = (radial_selected_ >= 0) ? (dead_r * 0.80F) : dead_r;
        if (dist < exit_dead_r) {
            radial_selected_ = -1;
            return;
        }
        // Angle from -pi/2 (straight up), clockwise in [0, 2*pi), with 12% hysteresis.
        constexpr float kPi = 3.14159265358979323846F;
        constexpr float kTwoPi = 6.28318530717958647692F;
        const int wedges = (radial_mode_ == RadialMode::orders) ? 6 : 4;
        const float step = kTwoPi / static_cast<float>(wedges);
        const float raw_angle = std::atan2(dy, dx);
        float a = raw_angle + (kPi * 0.5F) + (step * 0.5F);
        while (a < 0.0F) a += kTwoPi;
        while (a >= kTwoPi) a -= kTwoPi;
        const int cand = std::clamp(static_cast<int>(a / step), 0, wedges - 1);
        if (radial_selected_ < 0 || radial_selected_ == cand) {
            radial_selected_ = cand;
        } else {
            // Only switch wedge when clearly past boundary (0.56 * step from current center).
            const float cur_center = -kPi * 0.5F + static_cast<float>(radial_selected_) * step;
            float diff = raw_angle - cur_center;
            while (diff > kPi) diff -= kTwoPi;
            while (diff < -kPi) diff += kTwoPi;
            if (std::fabs(diff) > step * 0.56F) {
                radial_selected_ = cand;
            }
        }
    }

    // Controller and mouse modes draw no touch buttons, only what needs to be seen: the
    // orders wheel while held on a controller, and the cursor arrow on screens that have one.
    // Warband shows its cursor through the D3D9 hardware cursor (IDirect3DDevice9::ShowCursor),
    // which Android never draws, so this arrow replaces the hidden Android system pointer.
    bool build_gamepad_overlay_locked(wse::platform::GeometryFrame& out_frame,
                                      std::uint32_t viewport_w, std::uint32_t viewport_h) const {
        const float w = static_cast<float>(viewport_w);
        const float h = static_cast<float>(viewport_h);
        const float short_side = std::min(w, h);
        const std::size_t base_vtx = out_frame.vertices.size();
        const std::size_t base_idx = out_frame.indices.size();
        if (input_mode_ == ActiveInputMode::gamepad && radial_pointer_ == kPadRadialPointer &&
            radial_open_ && scene_ == TouchScene::battle) {
            emit_radial_overlay_locked(out_frame, base_vtx, w, h, short_side);
        }
        const bool cursor_scene = scene_ != TouchScene::battle && scene_ != TouchScene::orders;
        if (cursor_scene && cursor_visible_ && cursor_x_ >= 0 && cursor_y_ >= 0) {
            // Backbuffer position to viewport, through the menu pinch zoom (inverse of the touch
            // mapping: screen = (game - pan) * zoom + 0.5).
            const float z = std::max(1.0F, menu_zoom_.zoom);
            const float gu = static_cast<float>(cursor_x_) / static_cast<float>(std::max(1, screen_w_));
            const float gv = static_cast<float>(cursor_y_) / static_cast<float>(std::max(1, screen_h_));
            const float px = ((gu - menu_zoom_.pan_x) * z + 0.5F) * w;
            const float py = ((gv - menu_zoom_.pan_y) * z + 0.5F) * h;
            const float s = std::max(14.0F, short_side * 0.034F);
            const float o = std::max(1.5F, s * 0.09F);  // dark outline width
            // Classic arrow: tip at (px, py), shaft down the left edge.
            auto arrow = [&](float grow, float r, float g, float b, float a) {
                const float tx = px - grow * 0.6F;
                const float ty = py - grow;
                emit_tri(out_frame, base_vtx, tx, ty, tx, py + s + grow, px + s * 0.72F + grow, py + s * 0.72F + grow * 0.4F,
                         r, g, b, a);
                emit_tri(out_frame, base_vtx, px + s * 0.18F, py + s * 0.62F, px + s * 0.36F - grow, py + s * 1.15F + grow,
                         px + s * 0.52F + grow, py + s * 1.05F + grow, r, g, b, a);
            };
            arrow(o, 0.05F, 0.04F, 0.03F, 0.92F);
            arrow(0.0F, 0.98F, 0.90F, 0.66F, 1.0F);
        }
        if (out_frame.indices.size() > base_idx) {
            wse::platform::GeometryBatch batch{};
            batch.texture = 0U;
            batch.blend = wse::platform::BlendMode::alpha;
            batch.first_vertex = static_cast<std::uint32_t>(base_vtx);
            batch.vertex_count = static_cast<std::uint32_t>(out_frame.vertices.size() - base_vtx);
            batch.first_index = static_cast<std::uint32_t>(base_idx);
            batch.index_count = static_cast<std::uint32_t>(out_frame.indices.size() - base_idx);
            out_frame.batches.push_back(batch);
            return true;
        }
        return false;
    }

    static void emit_tri(wse::platform::GeometryFrame& f, std::size_t base_vtx,
                         float x0, float y0, float x1, float y1, float x2, float y2,
                         float r, float g, float b, float a) {
        const auto first = static_cast<std::int32_t>(f.vertices.size() - base_vtx);
        const float xs[3] = {x0, x1, x2};
        const float ys[3] = {y0, y1, y2};
        for (int i = 0; i < 3; ++i) {
            wse::platform::GeometryVertex v{};
            v.x = xs[i];
            v.y = ys[i];
            v.r = r;
            v.g = g;
            v.b = b;
            v.a = a;
            f.vertices.push_back(v);
        }
        f.indices.push_back(first);
        f.indices.push_back(first + 1);
        f.indices.push_back(first + 2);
    }

    void finish_radial_release_locked() {
        const RadialMode mode = radial_mode_;
        const bool opened = radial_open_;
        const int sel = radial_selected_;
        radial_mode_ = RadialMode::none;
        radial_pointer_ = -1;
        radial_open_ = false;
        radial_selected_ = -1;
        radial_cursor_dx_ = 0.0F;
        radial_cursor_dy_ = 0.0F;

        if (mode == RadialMode::orders) {
            if (!opened) {
                // Quick tap opens the manual Orders sub-pad for full F1/F2/F3 navigation.
                const TouchScene prev = scene_;
                scene_ = TouchScene::orders;
                on_scene_changed_locked(prev, scene_);
                return;
            }
            switch (sel) {
            case 0: enqueue_key_macro_locked(dik::kF1, dik::kF3); break;  // Charge!
            case 1: enqueue_key_macro_locked(dik::kF1, dik::kF2); break;  // Follow Me
            case 2: enqueue_key_macro_locked(dik::kF1, dik::kF1); break;  // Hold Position
            case 3: enqueue_key_macro_locked(dik::k3); break;             // Cavalry
            case 4: enqueue_key_macro_locked(dik::k2); break;             // Archers
            case 5: enqueue_key_macro_locked(dik::k1); break;             // Infantry
            default: break;                                               // Center = Cancel
            }
            return;
        }
        if (mode == RadialMode::weapon) {
            if (!opened || sel < 0) {
                // Quick tap (or center): Next Weapon (mouse wheel up).
                mouse_dz_ += 120;
                push_mouse_event_locked(8U, 120U);
                return;
            }
            switch (sel) {
            case 0: enqueue_key_macro_locked(dik::kX); break;  // Toggle Weapon Mode
            case 1: enqueue_key_macro_locked(dik::kE); break;  // Kick
            case 2: enqueue_key_macro_locked(dik::kG); break;  // Drop Weapon
            case 3:                                            // Next Shield (mouse wheel down)
                mouse_dz_ -= 120;
                push_mouse_event_locked(8U, static_cast<std::uint32_t>(-120));
                break;
            default: break;
            }
        }
    }

    void sync_trade_ctrl_mode_locked() {
        bool changed = false;
        for (auto& b : buttons_) {
            if (b.id == "trade_ctrl") {
                const OverlayActionKind action = (cfg_.trade_ctrl_mode == 1U) ? OverlayActionKind::key_hold
                                                                              : OverlayActionKind::key_toggle;
                changed = b.action != action || (cfg_.trade_ctrl_mode != 0U && b.latched);
                b.action = action;
                if (cfg_.trade_ctrl_mode != 0U) b.latched = false;
                break;
            }
        }
        if (changed) {
            recompute_modifiers_locked();
        }
    }

    void clamp_and_sync_config_locked() {
        cfg_.opacity = std::clamp(cfg_.opacity, 0.15F, 1.0F);
        cfg_.button_scale = std::clamp(cfg_.button_scale, 0.7F, 1.45F);
        cfg_.look_sensitivity = std::clamp(cfg_.look_sensitivity, 0.25F, 3.0F);
        cfg_.aim_sensitivity = std::clamp(cfg_.aim_sensitivity, 0.15F, 1.5F);
        cfg_.trade_ctrl_mode = static_cast<std::uint8_t>(std::min<unsigned>(cfg_.trade_ctrl_mode, 2U));
        cfg_.gamepad_deadzone = std::clamp(cfg_.gamepad_deadzone, 0.05F, 0.45F);
        cfg_.gamepad_sensitivity = std::clamp(cfg_.gamepad_sensitivity, 0.25F, 2.5F);
        sync_trade_ctrl_mode_locked();
        if (cfg_.reduce_map_buttons_to_gestures && map_look_mode_) {
            // The button that turns Map Look off is hidden from now on.
            end_map_look_drag_locked();
            map_look_mode_ = false;
            for (auto& b : buttons_) {
                if (b.action == OverlayActionKind::map_look_toggle) b.latched = false;
            }
        }
        if (!cfg_.gamepad_enabled) {
            release_gamepad_state_locked();
        }
    }

    void release_gamepad_state_locked() {
        bool mod_dirty = false;
        for (std::size_t k = 0; k < pad_keys_.size(); ++k) {
            if (pad_keys_[k]) {
                set_key_locked(static_cast<std::uint8_t>(k), false);
                pad_keys_[k] = false;
            }
        }
        if (pad_lmb_) { set_mouse_button_locked(0, false); pad_lmb_ = false; }
        if (pad_rmb_ || pad_rs_rmb_) { set_mouse_button_locked(1, false); pad_rmb_ = false; pad_rs_rmb_ = false; }
        if (pad_zoom_) { zoom_active_ = false; pad_zoom_ = false; mod_dirty = true; }
        if (radial_pointer_ == kPadRadialPointer) {
            radial_mode_ = RadialMode::none;
            radial_pointer_ = -1;
            radial_open_ = false;
            radial_selected_ = -1;
        }
        if (pad_ctrl_ || pad_shift_ || pad_alt_ || mod_dirty) {
            pad_ctrl_ = false;
            pad_shift_ = false;
            pad_alt_ = false;
            recompute_modifiers_locked();
        }
        pad_combo_suppress_ = 0U;
        pad_prev_action_held_.fill(false);
        pad_prev_custom_held_.clear();
        pad_custom_latched_.clear();
        pad_cursor_rem_x_ = 0.0F;
        pad_cursor_rem_y_ = 0.0F;
        pad_scroll_accum_ = 0.0F;
    }

    // Buttons held in `s` as pad_btn bits, the triggers as kLt / kRt.
    [[nodiscard]] static std::uint16_t pad_bits(const XInputPadState& s) noexcept {
        auto bits = static_cast<std::uint16_t>(s.buttons & ~(pad_btn::kLt | pad_btn::kRt));
        if (s.left_trigger > 64U) bits |= pad_btn::kLt;
        if (s.right_trigger > 64U) bits |= pad_btn::kRt;
        return bits;
    }

    [[nodiscard]] static bool pad_is_combo(std::uint16_t mask) noexcept {
        return mask != 0U && (mask & static_cast<std::uint16_t>(mask - 1U)) != 0U;
    }

    [[nodiscard]] static bool pad_chord_matches(std::uint16_t mask, std::uint16_t bits) noexcept {
        return mask != 0U && (bits & mask) == mask;
    }

    [[nodiscard]] bool pad_held_locked(PadAction a, std::uint16_t bits) const noexcept {
        const std::uint16_t b = pad_bind_.button[static_cast<std::size_t>(a)];
        if (!pad_chord_matches(b, bits)) return false;
        if (!pad_is_combo(b) && (pad_combo_suppress_ & b) != 0U) return false;
        return true;
    }

    [[nodiscard]] static bool is_pad_move_key(std::size_t k) noexcept {
        return k == dik::kW || k == dik::kA || k == dik::kS || k == dik::kD;  // owned by the stick (tick)
    }

    void set_pad_key_locked(std::uint8_t k, bool down) {
        if (pad_keys_[k] == down) return;
        pad_keys_[k] = down;
        set_key_locked(k, down);
    }

    // Button changes to the game's keys and mouse, through the controller editor's bindings.
    // Supports single buttons and 2-button combinations (e.g. UP+X): while any combination is held,
    // single-button bindings sharing its buttons stay suppressed until those buttons are released.
    // Start is Esc (pause / game menu) everywhere; Back opens the app's quick menu.
    void translate_gamepad_buttons_locked(
        const XInputPadState& prev,
        const XInputPadState& cur,
        std::vector<std::pair<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>>& queued_msgs,
        std::string& out_ui_action) {
        using A = PadAction;
        pad_scene_suppress_ = static_cast<std::uint16_t>(pad_scene_suppress_ & pad_bits(cur));
        const auto now_bits = static_cast<std::uint16_t>(pad_bits(cur) & ~pad_scene_suppress_);
        const std::uint16_t was_bits = pad_bits(prev);

        if ((now_bits & pad_btn::kBack) != 0U && (was_bits & pad_btn::kBack) == 0U) {
            out_ui_action = "pause_drawer";
        }

        const bool battle = (scene_ == TouchScene::battle || scene_ == TouchScene::orders);
        const bool on_map = (!battle && scene_ == TouchScene::campaign_map);
        const std::size_t ctx_begin = battle ? 0U : (on_map ? static_cast<std::size_t>(A::map_select)
                                                            : static_cast<std::size_t>(A::menu_click));
        const std::size_t ctx_end = battle ? static_cast<std::size_t>(A::map_select)
                                           : (on_map ? static_cast<std::size_t>(A::menu_click) : kPadActionCount);

        // Release suppression only for buttons physically let go; latch suppression for any active combo.
        pad_combo_suppress_ = static_cast<std::uint16_t>(pad_combo_suppress_ & now_bits);
        std::uint16_t active_combo_bits = 0U;
        for (std::size_t i = ctx_begin; i < ctx_end; ++i) {
            const std::uint16_t m = pad_bind_.button[i];
            if (pad_is_combo(m) && pad_chord_matches(m, now_bits)) {
                active_combo_bits = static_cast<std::uint16_t>(active_combo_bits | m);
            }
        }
        if (battle) {
            for (const auto& cb : pad_bind_.custom_binds) {
                if (pad_is_combo(cb.chord) && pad_chord_matches(cb.chord, now_bits)) {
                    active_combo_bits = static_cast<std::uint16_t>(active_combo_bits | cb.chord);
                }
            }
        }
        pad_combo_suppress_ = static_cast<std::uint16_t>(pad_combo_suppress_ | active_combo_bits);

        std::array<bool, kPadActionCount> now_action_held{};
        for (std::size_t i = ctx_begin; i < ctx_end; ++i) {
            now_action_held[i] = pad_held_locked(static_cast<A>(i), now_bits);
        }
        auto held = [&](A a) noexcept { return now_action_held[static_cast<std::size_t>(a)]; };
        auto pressed = [&](A a) noexcept {
            const auto idx = static_cast<std::size_t>(a);
            return now_action_held[idx] && !pad_prev_action_held_[idx];
        };

        std::array<bool, 256> want{};
        want[dik::kEscape] = (now_bits & pad_btn::kStart) != 0U;
        bool want_lmb = false;
        bool want_rmb = false;
        bool want_ctrl = false;
        bool want_shift = false;
        bool want_alt = false;
        bool want_zoom = false;

        if (battle) {
            want_lmb = held(A::attack);
            want_rmb = held(A::block);
            want_zoom = held(A::zoom);
            want[dik::kSpace] = want[dik::kSpace] || held(A::jump);
            want[dik::kF] = want[dik::kF] || held(A::use);
            want[dik::kE] = want[dik::kE] || held(A::kick);
            want[dik::kX] = want[dik::kX] || held(A::weapon_mode);
            want[dik::kR] = want[dik::kR] || held(A::camera);
            want[dik::kTab] = want[dik::kTab] || held(A::leave);
            want[dik::kF1] = want[dik::kF1] || held(A::orders_move);
            want[dik::kF2] = want[dik::kF2] || held(A::orders_formation);
            want[dik::kF3] = want[dik::kF3] || held(A::orders_fire);
            want[dik::k0] = want[dik::k0] || held(A::select_all);
            want[dik::kZ] = want[dik::kZ] || held(A::crouch);
            want[dik::kG] = want[dik::kG] || held(A::drop_weapon);
            want[dik::kBackspace] = want[dik::kBackspace] || held(A::battle_map);
            want[dik::kF4] = want[dik::kF4] || held(A::orders_dismount);
            if (pressed(A::next_weapon)) {
                mouse_dz_ += 120;
                push_mouse_event_locked(8U, 120U);
            }
            if (pressed(A::prev_weapon)) {
                mouse_dz_ -= 120;
                push_mouse_event_locked(8U, static_cast<std::uint32_t>(-120));
            }
            // Orders wheel: hold, point the right stick at an order, let go to give it.
            if (pressed(A::orders_wheel) && radial_mode_ == RadialMode::none) {
                radial_mode_ = RadialMode::orders;
                radial_pointer_ = kPadRadialPointer;
                radial_open_ = true;
                radial_selected_ = -1;
                radial_down_ms_ = now_ms_locked();
            } else if (!held(A::orders_wheel) && radial_pointer_ == kPadRadialPointer) {
                finish_radial_release_locked();
            }
            // Extra / mod keybinds configured by the player (single buttons or 2-button combos).
            if (pad_prev_custom_held_.size() != pad_bind_.custom_binds.size()) {
                pad_prev_custom_held_.assign(pad_bind_.custom_binds.size(), false);
                pad_custom_latched_.assign(pad_bind_.custom_binds.size(), false);
            }
            for (std::size_t i = 0; i < pad_bind_.custom_binds.size(); ++i) {
                const auto& cb = pad_bind_.custom_binds[i];
                if (cb.dik_code == 0U || cb.chord == 0U) continue;
                const bool chord_down = pad_chord_matches(cb.chord, now_bits) &&
                                        (pad_is_combo(cb.chord) || (pad_combo_suppress_ & cb.chord) == 0U);
                const bool rising = chord_down && !pad_prev_custom_held_[i];
                pad_prev_custom_held_[i] = chord_down;
                bool active = chord_down;
                if (cb.toggle_mode) {
                    if (rising) pad_custom_latched_[i] = !pad_custom_latched_[i];
                    active = pad_custom_latched_[i];
                }
                if (active) {
                    want[cb.dik_code] = true;
                    if (cb.need_ctrl) want_ctrl = true;
                    if (cb.need_shift) want_shift = true;
                    if (cb.need_alt) want_alt = true;
                }
            }
        } else if (on_map) {
            want_lmb = held(A::map_select);
            want_ctrl = held(A::map_fast_wait);
            want[dik::kEscape] = want[dik::kEscape] || held(A::map_back);
            want[dik::kSpace] = want[dik::kSpace] || held(A::map_wait) || held(A::map_fast_wait);
            want[dik::kHome] = want[dik::kHome] || held(A::map_center);
            want[dik::kC] = want[dik::kC] || held(A::map_character);
            want[dik::kI] = want[dik::kI] || held(A::map_inventory);
            want[dik::kP] = want[dik::kP] || held(A::map_party);
            want[dik::kQ] = want[dik::kQ] || held(A::map_quests);
        } else {
            want_lmb = held(A::menu_click);
            want_rmb = held(A::menu_right_click);
            want_ctrl = held(A::menu_stack);    // inventory: Ctrl+click moves at once; party: a whole stack
            want_shift = held(A::menu_ten);     // party: ten at a time
            want[dik::kEscape] = want[dik::kEscape] || held(A::menu_back);
            want[dik::kReturn] = want[dik::kReturn] || held(A::menu_confirm);
        }
        pad_prev_action_held_ = now_action_held;

        for (std::size_t k = 1; k < want.size(); ++k) {
            if (!is_pad_move_key(k)) set_pad_key_locked(static_cast<std::uint8_t>(k), want[k]);
        }
        if (want_lmb != pad_lmb_) {
            pad_lmb_ = want_lmb;
            set_mouse_button_locked(0, want_lmb);
            if (!battle) {
                queued_msgs.push_back({want_lmb ? 0x0201U : 0x0202U,
                                       {want_lmb ? 1U : 0U, pack_lparam(cursor_x_, cursor_y_)}});
            }
        }
        if (want_rmb != pad_rmb_) {
            pad_rmb_ = want_rmb;
            set_mouse_button_locked(1, pad_rmb_ || pad_rs_rmb_);
            if (!battle) {
                queued_msgs.push_back({want_rmb ? 0x0204U : 0x0205U,
                                       {want_rmb ? 2U : 0U, pack_lparam(cursor_x_, cursor_y_)}});
            }
        }
        const bool zoom_changed = (want_zoom != pad_zoom_);
        if (zoom_changed) {
            pad_zoom_ = want_zoom;
            zoom_active_ = want_zoom;
        }
        if (want_ctrl != pad_ctrl_ || want_shift != pad_shift_ || want_alt != pad_alt_ || zoom_changed) {
            pad_ctrl_ = want_ctrl;
            pad_shift_ = want_shift;
            pad_alt_ = want_alt;
            recompute_modifiers_locked();
        }
    }

    void tick_gamepad_locked(
        std::vector<std::pair<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>>& queued_msgs,
        float dt_scale) {
        const XInputPadState& pad = pads_[0];
        const float dz = cfg_.gamepad_deadzone;
        auto norm_axis = [dz](std::int16_t raw) noexcept -> float {
            const float f = std::clamp(static_cast<float>(raw) / 32767.0F, -1.0F, 1.0F);
            const float mag = std::fabs(f);
            if (mag <= dz) return 0.0F;
            const float scaled = (mag - dz) / std::max(0.05F, 1.0F - dz);
            return (f < 0.0F) ? -scaled : scaled;
        };

        float lx = norm_axis(pad.thumb_lx);
        float ly = norm_axis(pad.thumb_ly);  // XInput: +Y is UP
        float rx = norm_axis(pad.thumb_rx);
        float ry = norm_axis(pad.thumb_ry);  // XInput: +Y is UP
        if (pad_bind_.swap_sticks) {
            std::swap(lx, rx);
            std::swap(ly, ry);
        }
        const auto bits = static_cast<std::uint16_t>(pad_bits(pad) & ~pad_scene_suppress_);
        const bool battle = (scene_ == TouchScene::battle || scene_ == TouchScene::orders);
        const bool map_pan_active =
            (scene_ == TouchScene::campaign_map) && pad_held_locked(PadAction::map_pan, bits);

        if (!battle && !map_pan_active) {
            for (const std::uint8_t k : {dik::kW, dik::kA, dik::kS, dik::kD}) set_pad_key_locked(k, false);
        }
        if (scene_ != TouchScene::campaign_map && pad_rs_rmb_) {
            pad_rs_rmb_ = false;
            set_mouse_button_locked(1, pad_rmb_);
        }

        if (battle) {
            set_pad_key_locked(dik::kW, ly > 0.15F);
            set_pad_key_locked(dik::kS, ly < -0.15F);
            set_pad_key_locked(dik::kA, lx < -0.15F);
            set_pad_key_locked(dik::kD, lx > 0.15F);

            if (radial_pointer_ == kPadRadialPointer) {
                // The right stick points at an order while the wheel is held; the camera stays.
                select_radial_wedge_locked(rx, -ry, std::sqrt(rx * rx + ry * ry), 0.45F);
            } else if (rx != 0.0F || ry != 0.0F) {
                const float r_mag = std::min(1.0F, std::sqrt(rx * rx + ry * ry));
                const float curve = 0.35F + 0.65F * r_mag;
                const float sens = 22.0F * cfg_.gamepad_sensitivity * dt_scale * (zoom_active_ ? cfg_.aim_sensitivity : 1.0F);
                const float inv = pad_bind_.invert_look_y ? -1.0F : 1.0F;
                add_mouse_delta_float_locked(rx * curve * sens, -ry * curve * sens * inv);
            }
            return;
        }

        // World map free camera pan: while map_pan (default LB/L1) is held, the left stick
        // drives WASD to pan across the campaign map instead of moving the mouse cursor.
        if (map_pan_active) {
            set_pad_key_locked(dik::kW, ly > 0.15F);
            set_pad_key_locked(dik::kS, ly < -0.15F);
            set_pad_key_locked(dik::kA, lx < -0.15F);
            set_pad_key_locked(dik::kD, lx > 0.15F);
        }

        // Cursor screens: the left stick moves the cursor; a D-pad direction no menu action uses
        // moves it slowly, for small buttons.
        float mvx = map_pan_active ? 0.0F : lx;
        float mvy = map_pan_active ? 0.0F : -ly;
        if (scene_ != TouchScene::campaign_map) {
            std::uint16_t menu_bound = 0U;
            for (std::size_t a = static_cast<std::size_t>(PadAction::menu_click); a < kPadActionCount; ++a) {
                menu_bound = static_cast<std::uint16_t>(menu_bound | pad_bind_.button[a]);
            }
            const std::uint16_t dpad = static_cast<std::uint16_t>(bits & pad_btn::kDpad & ~menu_bound);
            mvx += 0.4F * (((dpad & pad_btn::kRight) != 0U ? 1.0F : 0.0F) - ((dpad & pad_btn::kLeft) != 0U ? 1.0F : 0.0F));
            mvy += 0.4F * (((dpad & pad_btn::kDown) != 0U ? 1.0F : 0.0F) - ((dpad & pad_btn::kUp) != 0U ? 1.0F : 0.0F));
        }
        if (mvx != 0.0F || mvy != 0.0F) {
            const float speed = std::max(10.0F, static_cast<float>(std::min(screen_w_, screen_h_)) * 0.018F) *
                                cfg_.gamepad_sensitivity * dt_scale;
            if (cursor_x_ < 0 || cursor_y_ < 0) {
                cursor_x_ = screen_w_ / 2;
                cursor_y_ = screen_h_ / 2;
            }
            pad_cursor_rem_x_ += mvx * speed;
            pad_cursor_rem_y_ += mvy * speed;
            const int dx = static_cast<int>(std::trunc(pad_cursor_rem_x_));
            const int dy = static_cast<int>(std::trunc(pad_cursor_rem_y_));
            if (dx != 0 || dy != 0) {
                pad_cursor_rem_x_ -= static_cast<float>(dx);
                pad_cursor_rem_y_ -= static_cast<float>(dy);
                cursor_x_ = std::clamp(cursor_x_ + dx, 0, screen_w_ - 1);
                cursor_y_ = std::clamp(cursor_y_ + dy, 0, screen_h_ - 1);
                queued_msgs.push_back({0x0200U, {0U, pack_lparam(cursor_x_, cursor_y_)}});
            }
        }
        if (scene_ == TouchScene::campaign_map) {
            // Right stick turns the map camera (a right-button drag).
            const bool rs_active = (rx != 0.0F || ry != 0.0F);
            if (rs_active != pad_rs_rmb_) {
                pad_rs_rmb_ = rs_active;
                set_mouse_button_locked(1, pad_rmb_ || pad_rs_rmb_);
            }
            if (rs_active) {
                const float sens = 18.0F * cfg_.gamepad_sensitivity * dt_scale;
                add_mouse_delta_float_locked(rx * sens, -ry * sens);
            }
            // Map zoom in / out, about ten steps a second while held.
            const bool zin = pad_held_locked(PadAction::map_zoom_in, bits);
            const bool zout = pad_held_locked(PadAction::map_zoom_out, bits);
            const std::uint32_t now = now_ms_locked();
            if (zin != zout && (now - pad_zoom_last_ms_) >= 100U) {
                const int dz_step = zin ? 120 : -120;
                mouse_dz_ += dz_step;
                push_mouse_event_locked(8U, static_cast<std::uint32_t>(dz_step));
                pad_zoom_last_ms_ = now;
            }
        } else if (ry != 0.0F) {
            // Right stick vertical scrolls lists/dialogs/inventory smoothly.
            pad_scroll_accum_ += ry * 14.0F * cfg_.gamepad_sensitivity * dt_scale;
            while (pad_scroll_accum_ >= 36.0F) {
                mouse_dz_ += 120;
                push_mouse_event_locked(8U, 120U);
                pad_scroll_accum_ -= 36.0F;
            }
            while (pad_scroll_accum_ <= -36.0F) {
                mouse_dz_ -= 120;
                push_mouse_event_locked(8U, static_cast<std::uint32_t>(-120));
                pad_scroll_accum_ += 36.0F;
            }
        }
    }

    void init_default_buttons() {
        using Icon = wse::platform::TouchIconId;
        buttons_.clear();
        reset_wheel_labels_locked();
        auto add = [&](TouchButtonSpec b) { buttons_.push_back(std::move(b)); };

        // Global corner buttons: top-left pauses / opens Warband's actual ESC game menu
        // (Launcher Quick Options moved to Android Back button).
        add({"game_esc", "Esc", TouchScene::battle, Icon::pause_bars, OverlayActionKind::key_hold, dik::kEscape, 0, false, false, 0.045F, 0.095F, 0.092F});
        add({"scene_mode", "Mode", TouchScene::battle, Icon::compass_look, OverlayActionKind::scene_cycle, 0, 0, false, false, 0.105F, 0.095F, 0.085F, false});
        add({"cheat_menu", "Cheats", TouchScene::battle, Icon::cheat_menu, OverlayActionKind::cheat_menu_toggle, 0, 0, false, false, 0.045F, 0.340F, 0.092F, true, true, false, false, false, false, false, true});
        add({"soft_keyboard", "Keyboard", TouchScene::main_menu, Icon::keyboard, OverlayActionKind::soft_keyboard, 0, 0, false, false, 0.945F, 0.095F, 0.095F});

        // Context-aware Cheats strip (expanded on left margin only when cheats are enabled & toggled open)
        auto add_cheat = [&](std::string id, std::string label, TouchScene sc, Icon ic, OverlayActionKind act,
                             std::uint8_t k, bool ctrl, bool shift, bool alt, float x, float y, bool all_sc = false) {
            TouchButtonSpec cb{};
            cb.id = std::move(id);
            cb.label = std::move(label);
            cb.scene = sc;
            cb.icon = ic;
            cb.action = act;
            cb.dik_code = k;
            cb.need_ctrl = ctrl;
            cb.need_shift = shift;
            cb.need_alt = alt;
            cb.nx = x;
            cb.ny = y;
            cb.size_short = 0.088F;
            cb.visible = true;
            cb.enabled = true;
            cb.is_cheat = true;
            cb.any_scene = all_sc;
            buttons_.push_back(std::move(cb));
        };
        // Universal cheat console: beside Cheats in Battle/Orders, or stacked in left margin on UI screens
        add_cheat("cheat_console_b", "Console", TouchScene::battle, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.105F, 0.340F);
        add_cheat("cheat_console_o", "Console", TouchScene::orders, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.105F, 0.340F);
        add_cheat("cheat_console_m", "Console", TouchScene::campaign_map, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.220F);
        add_cheat("cheat_console_t", "Console", TouchScene::trade, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.580F);
        add_cheat("cheat_console_p", "Console", TouchScene::party, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.580F);
        add_cheat("cheat_console_d", "Console", TouchScene::dialog, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.580F);
        add_cheat("cheat_console_s", "Console", TouchScene::screens, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.580F);
        add_cheat("cheat_console_mm", "Console", TouchScene::main_menu, Icon::cheat_console, OverlayActionKind::cheat_chord_pulse, dik::kGrave, true, false, false, 0.045F, 0.460F);
        // Battle cheats (neat row extending right from Cheats button, above joystick)
        add_cheat("cheat_heal", "Heal", TouchScene::battle, Icon::cheat_heal, OverlayActionKind::cheat_chord_pulse, dik::kH, true, false, false, 0.165F, 0.340F);
        add_cheat("cheat_heal_horse", "Heal Horse", TouchScene::battle, Icon::cheat_heal_horse, OverlayActionKind::cheat_chord_pulse, dik::kH, true, true, false, 0.225F, 0.340F);
        add_cheat("cheat_ko_one", "KO Enemy", TouchScene::battle, Icon::cheat_ko_one, OverlayActionKind::cheat_chord_pulse, dik::kF4, true, false, false, 0.285F, 0.340F);
        add_cheat("cheat_ko_all", "KO All", TouchScene::battle, Icon::cheat_ko_all, OverlayActionKind::cheat_chord_pulse, dik::kF4, true, false, true, 0.345F, 0.340F);
        add_cheat("cheat_slowmo", "Slow-Mo", TouchScene::battle, Icon::cheat_slowmo, OverlayActionKind::cheat_chord_pulse, dik::kF9, true, false, false, 0.405F, 0.340F);
        add_cheat("cheat_ai_ctrl", "AI Control", TouchScene::battle, Icon::cheat_ai_ctrl, OverlayActionKind::cheat_chord_pulse, dik::kF5, true, false, false, 0.465F, 0.340F);
        // Campaign Map cheats (left margin above map travel buttons)
        add_cheat("cheat_teleport", "Teleport", TouchScene::campaign_map, Icon::cheat_teleport, OverlayActionKind::key_toggle, dik::kLCtrl, false, false, false, 0.045F, 0.460F);
        add_cheat("cheat_reveal_map", "Reveal Map", TouchScene::campaign_map, Icon::cheat_reveal_map, OverlayActionKind::cheat_chord_pulse, dik::kT, true, false, false, 0.045F, 0.580F);
        // Trade / Inventory cheats (left 20:9 margin, outside merchant grid)
        add_cheat("cheat_gold", "+1000 Gold", TouchScene::trade, Icon::cheat_gold, OverlayActionKind::cheat_chord_pulse, dik::kX, true, false, false, 0.045F, 0.460F);
        // Party cheats (left 20:9 margin, outside garrison list)
        add_cheat("cheat_party_xp", "+1000 XP", TouchScene::party, Icon::cheat_xp, OverlayActionKind::cheat_chord_pulse, dik::kX, true, false, false, 0.045F, 0.460F);
        // Character / Screens / Dialog cheats (left 20:9 margin)
        add_cheat("cheat_screen_xp", "+1000 XP", TouchScene::screens, Icon::cheat_xp, OverlayActionKind::cheat_chord_pulse, dik::kX, true, false, false, 0.045F, 0.460F);
        add_cheat("cheat_dialog_xp", "+1000 XP", TouchScene::dialog, Icon::cheat_xp, OverlayActionKind::cheat_chord_pulse, dik::kX, true, false, false, 0.045F, 0.460F);

        // Battle controls — minimalistic ergonomic 20:9 layout:
        // Core right arc + top-left strip + holdable TAB Battle Map.
        // Secondary gear/combat actions fold into `switch_weapon`'s radial; troop commands fold into
        // `orders`'s radial; auto-detected mod buttons (strictly gated by controls.dat) fold behind `mod_menu`.
        add({"attack", "Attack", TouchScene::battle, Icon::sword, OverlayActionKind::slide_attack, 0, 0, false, false, 0.905F, 0.71F, 0.165F});
        add({"defend", "Defend", TouchScene::battle, Icon::shield, OverlayActionKind::mouse_button, 0, 1, false, false, 0.785F, 0.74F, 0.130F});
        add({"jump", "Jump", TouchScene::battle, Icon::jump_arrow, OverlayActionKind::key_hold, dik::kSpace, 0, false, false, 0.910F, 0.49F, 0.110F});
        add({"kick", "Kick", TouchScene::battle, Icon::boot_kick, OverlayActionKind::key_hold, dik::kE, 0, false, false, 0.815F, 0.49F, 0.102F, false});
        add({"use", "Use", TouchScene::battle, Icon::hand_use, OverlayActionKind::easy_dismount, dik::kF, 0, false, false, 0.910F, 0.30F, 0.108F});
        add({"zoom", "Zoom", TouchScene::battle, Icon::crosshair, OverlayActionKind::zoom_hold, dik::kLShift, 0, false, false, 0.805F, 0.54F, 0.104F});
        add({"switch_weapon", "Weapon", TouchScene::battle, Icon::switch_weapon, OverlayActionKind::weapon_radial, 0, 0, false, false, 0.695F, 0.78F, 0.100F});
        add({"next_shield", "Shield", TouchScene::battle, Icon::next_shield, OverlayActionKind::mouse_wheel_step, 0, 1, false, false, 0.765F, 0.82F, 0.092F, false});
        add({"weapon_mode", "Mode", TouchScene::battle, Icon::weapon_mode, OverlayActionKind::key_hold, dik::kX, 0, false, false, 0.690F, 0.59F, 0.094F, false});
        add({"drop", "Drop", TouchScene::battle, Icon::drop_item, OverlayActionKind::key_hold, dik::kG, 0, false, false, 0.610F, 0.80F, 0.088F, false});
        add({"crouch", "Crouch", TouchScene::battle, Icon::crouch, OverlayActionKind::key_toggle, dik::kZ, 0, false, false, 0.065F, 0.44F, 0.098F});
        add({"camera", "Camera", TouchScene::battle, Icon::eye_cam, OverlayActionKind::key_hold, dik::kR, 0, false, false, 0.112F, 0.095F, 0.090F});
        add({"orders", "Orders", TouchScene::battle, Icon::banner_orders, OverlayActionKind::orders_radial, 0, 0, false, false, 0.179F, 0.155F, 0.095F});
        add({"mod_menu", "Mods", TouchScene::battle, Icon::star, OverlayActionKind::mod_menu_toggle, 0, 0, false, false, 0.246F, 0.095F, 0.090F});
        add({"orders_more", "More", TouchScene::battle, Icon::orders_more, OverlayActionKind::key_hold, dik::kF2, 0, false, false, 0.325F, 0.095F, 0.088F, false});
        // Holdable TAB button to view the Battle Map / retreat overview.
        add({"battle_tab", "Tab", TouchScene::battle, Icon::tactical_map, OverlayActionKind::key_hold, dik::kTab, 0, false, false, 0.945F, 0.095F, 0.092F});
        add({"chat", "Chat", TouchScene::battle, Icon::chat_bubble, OverlayActionKind::key_hold, dik::kT, 0, false, false, 0.315F, 0.095F, 0.088F});

        // Orders 4-button sub-pad (replaces battle action clutter when issuing troop commands)
        add({"orders_up", "Up", TouchScene::orders, Icon::arrow_up, OverlayActionKind::key_hold, dik::kF1, 0, false, false, 0.84F, 0.42F, 0.112F});
        add({"orders_choose", "Choose", TouchScene::orders, Icon::arrow_right, OverlayActionKind::key_hold, dik::kF3, 0, false, false, 0.92F, 0.58F, 0.112F});
        add({"orders_down", "Down", TouchScene::orders, Icon::arrow_down, OverlayActionKind::key_hold, dik::kF2, 0, false, false, 0.84F, 0.74F, 0.112F});
        add({"orders_back", "Back", TouchScene::orders, Icon::arrow_left, OverlayActionKind::orders_close, 0, 0, false, false, 0.76F, 0.58F, 0.112F});

        // Campaign Map controls (lifted above Warband's bottom toolbar and bottom-right Date/Gold bar)
        add({"stop_rest", "Rest", TouchScene::campaign_map, Icon::hourglass, OverlayActionKind::map_stop_rest, dik::kSpace, 0, false, false, 0.065F, 0.72F, 0.108F});
        add({"fast_travel", "Fast", TouchScene::campaign_map, Icon::fast_forward, OverlayActionKind::key_hold, dik::kSpace, 0, true, false, 0.145F, 0.72F, 0.108F});
        add({"map_camera", "Follow", TouchScene::campaign_map, Icon::map_follow, OverlayActionKind::map_camera_action, 0, 0, false, false, 0.855F, 0.72F, 0.108F});
        add({"map_look", "Look", TouchScene::campaign_map, Icon::compass_look, OverlayActionKind::map_look_toggle, 0, 0, false, false, 0.935F, 0.72F, 0.108F});

        // Party controls (vertical right-margin rail so troop lists and bottom Done/Cancel stay clear)
        add({"party_stack", "Stack", TouchScene::party, Icon::stack_all, OverlayActionKind::key_toggle, dik::kLCtrl, 0, false, false, 0.935F, 0.42F, 0.108F});
        add({"party_ten", "10", TouchScene::party, Icon::ten_badge, OverlayActionKind::key_toggle, dik::kLShift, 0, false, false, 0.935F, 0.58F, 0.108F});

        // Inventory / Trade / Collect: clean configurable Ctrl quick-transfer button
        // (non-working take-all/give-all/cancel & dialog buttons removed; touch screen handles menus directly).
        add({"trade_ctrl", "Ctrl", TouchScene::trade, Icon::stack_all, OverlayActionKind::key_toggle, dik::kLCtrl, 0, false, false, 0.935F, 0.56F, 0.108F});
        sync_trade_ctrl_mode_locked();

        // 10 Assignable Extra / Auto-Detected Mod Button Slots (hidden by default until detected or enabled).
        // Placed cleanly below the top bar (left & upper-right arcs) so the top-center kill feed and HUD stay clear.
        extra_start_index_ = buttons_.size();
        for (int i = 0; i < 10; ++i) {
            const float ex = (i < 5) ? (0.045F + static_cast<float>(i) * 0.068F) : (0.560F + static_cast<float>(i - 5) * 0.068F);
            const float ey = (i < 5) ? 0.235F : 0.095F;
            TouchButtonSpec ex_btn{};
            ex_btn.id = "extra" + std::to_string(i + 1);
            ex_btn.label = std::to_string(i + 1);
            ex_btn.scene = TouchScene::battle;
            ex_btn.icon = Icon::star;
            ex_btn.action = OverlayActionKind::key_hold;
            ex_btn.nx = ex;
            ex_btn.ny = ey;
            ex_btn.size_short = 0.090F;
            ex_btn.visible = false;
            ex_btn.enabled = true;
            ex_btn.is_extra = true;
            buttons_.push_back(std::move(ex_btn));
        }
        user_start_index_ = buttons_.size();
    }

    mutable std::mutex m_;
    std::chrono::steady_clock::time_point start_;
    TouchControlConfig cfg_{};
    wse::platform::SafeAreaInsets safe_area_{};
    int screen_w_ = 1920;
    int screen_h_ = 1080;
    int surface_w_ = 0;
    int surface_h_ = 0;
    int cursor_x_ = 960;
    int cursor_y_ = 540;
    mutable bool relative_cursor_read_ = false;
    float mouse_rem_x_ = 0.0F;
    float mouse_rem_y_ = 0.0F;
    bool phys_ctrl_ = false;
    bool phys_shift_ = false;
    bool phys_alt_ = false;
    bool pad_ctrl_ = false;
    bool pad_shift_ = false;
    bool pad_alt_ = false;
    std::array<bool, 256> pad_keys_{};  // keys the controller holds down
    bool pad_rs_rmb_ = false;            // right button held by the right stick (map camera)
    PadBindings pad_bind_ = default_pad_bindings();
    std::uint16_t pad_combo_suppress_ = 0U;
    std::array<bool, kPadActionCount> pad_prev_action_held_{};
    std::uint16_t pad_scene_suppress_ = 0U;  // held since before the last change of scene
    std::vector<bool> pad_prev_custom_held_;
    std::vector<bool> pad_custom_latched_;
    std::string detected_mod_controls_json_;
    static constexpr int kPadRadialPointer = -2;  // radial_pointer_ while the controller holds the wheel
    bool pad_lmb_ = false;
    bool pad_rmb_ = false;
    bool pad_zoom_ = false;
    float pad_cursor_rem_x_ = 0.0F;
    float pad_cursor_rem_y_ = 0.0F;
    float pad_scroll_accum_ = 0.0F;
    std::uint32_t pad_zoom_last_ms_ = 0U;
    bool cursor_visible_ = true;
    bool last_touch_on_control_ = false;
    bool manual_scene_override_ = false;
    bool force_cursor_mode_ = false;
    TouchScene scene_ = TouchScene::main_menu;
    TouchScene inferred_ui_scene_ = TouchScene::main_menu;
    TouchScene last_inferred_scene_ = TouchScene::main_menu;
    ActiveInputMode input_mode_ = ActiveInputMode::touch;
    BattleContextFlags battle_ctx_{};
    MenuZoomView menu_zoom_{};

    std::array<std::uint8_t, 256> keys_{};
    static constexpr std::uint8_t kUnreadFrames = 4U;
    mutable std::array<std::uint8_t, 256> keys_read_{};  // the held keys as the game last read them
    std::array<std::uint8_t, 256> late_keys_{};          // up already, frames left to wait for that read
    std::array<std::uint8_t, 8> mouse_buttons_read_{};
    std::array<std::uint8_t, 8> late_mouse_buttons_{};
    std::uint8_t pulse_wait_frames_ = 0U;
    std::array<std::uint32_t, 256> held_phys_dik_vk_{};
    std::array<std::uint8_t, 8> mouse_buttons_{};
    int mouse_dx_ = 0;
    int mouse_dy_ = 0;
    int mouse_dz_ = 0;
    std::deque<BufferedInputEvent> key_events_;
    std::deque<BufferedInputEvent> mouse_events_;
    std::uint32_t event_seq_ = 0U;

    std::array<XInputPadState, 4> pads_{};
    bool xinput_enabled_ = true;

    std::vector<TouchButtonSpec> buttons_;
    std::size_t extra_start_index_ = 0U;
    std::size_t user_start_index_ = 0U;  // the player's own buttons, after all others
    std::vector<ActiveTouch> touches_;
    int stick_pointer_ = -1;
    bool stick_lost_ = false;  // where and when the last finger left the stick (`stick_back_locked`)
    std::uint32_t stick_lost_ms_ = 0U;
    float stick_lost_x_ = 0.0F;
    float stick_lost_y_ = 0.0F;
    float stick_dx_ = 0.0F;
    float stick_dy_ = 0.0F;
    bool attack_slide_active_ = false;
    float attack_slide_angle_ = 0.0F;
    bool zoom_active_ = false;
    bool map_look_mode_ = false;
    bool map_pan_w_ = false;
    bool map_pan_s_ = false;
    bool map_pan_a_ = false;
    bool map_pan_d_ = false;
    float gyro_lp_x_ = 0.0F;
    float gyro_lp_y_ = 0.0F;

    TapPhase tap_phase_ = TapPhase::idle;
    // Frames left before the cursor leaves the window after a menu tap (0: not pending).
    int park_frames_ = 0;
    bool item_held_ = false;
    static constexpr int kParkCursorFrames = 3;
    // A mod's or the game's own presentation is open over a running battle and shows the cursor.
    [[nodiscard]] bool battle_screen_open_locked() const noexcept {
        return cursor_visible_ && last_inferred_scene_ == TouchScene::battle && !force_cursor_mode_ &&
               !manual_scene_override_;
    }
    // Screens where the cursor only points at menu items (not battle, orders or the world map).
    [[nodiscard]] bool parks_cursor_locked() const noexcept {
        return input_mode_ == ActiveInputMode::touch && cursor_visible_ &&
               (scene_ == TouchScene::main_menu || scene_ == TouchScene::party ||
                (scene_ == TouchScene::trade && !item_held_) ||
                scene_ == TouchScene::dialog || scene_ == TouchScene::screens);
    }
    bool tap_release_queued_ = false;
    int tap_hold_frames_ = 0;
    bool tap_rmb_ = false;
    bool tap_ctrl_ = false;
    bool two_finger_rmb_ = false;
    bool map_look_rmb_ = false;
    bool two_finger_gesture_active_ = false;
    bool two_finger_moved_ = false;  // since the second finger landed
    bool map_last_tap_valid_ = false;
    std::uint32_t map_last_tap_ms_ = 0U;
    float map_last_tap_x_ = 0.0F;
    float map_last_tap_y_ = 0.0F;
    int dismount_frames_ = 0;
    std::uint8_t pulse_release_dik_ = 0U;
    bool pulse_release_ctrl_ = false;
    bool pulse_release_shift_ = false;
    bool pulse_release_alt_ = false;
    bool cheats_expanded_ = false;
    std::size_t detected_mod_count_ = 0U;
    bool mods_expanded_ = false;
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 12> kWheelLabels{{
        {"wheel_orders_0", "CHARGE"}, {"wheel_orders_1", "FOLLOW"}, {"wheel_orders_2", "HOLD"},
        {"wheel_orders_3", "CAV"}, {"wheel_orders_4", "ARCH"}, {"wheel_orders_5", "INF"},
        {"wheel_orders_cancel", "CANCEL"},
        {"wheel_weapon_0", "MODE"}, {"wheel_weapon_1", "KICK"}, {"wheel_weapon_2", "DROP"},
        {"wheel_weapon_3", "SHIELD"}, {"wheel_weapon_next", "NEXT"}}};
    void reset_wheel_labels_locked() {
        for (const auto& [id, name] : kWheelLabels) *wheel_label_slot_locked(id) = name;
    }
    [[nodiscard]] const std::string* wheel_label_slot_locked(std::string_view id) const noexcept {
        return const_cast<RecompInputHub*>(this)->wheel_label_slot_locked(id);
    }
    std::string* wheel_label_slot_locked(std::string_view id) noexcept {
        if (id == "wheel_orders_cancel") return &orders_wheel_cancel_label_;
        if (id == "wheel_weapon_next") return &weapon_wheel_next_label_;
        if (id.rfind("wheel_orders_", 0) == 0 && id.size() == 14U && id[13] >= '0' && id[13] <= '5') {
            return &orders_wheel_labels_[static_cast<std::size_t>(id[13] - '0')];
        }
        if (id.rfind("wheel_weapon_", 0) == 0 && id.size() == 14U && id[13] >= '0' && id[13] <= '3') {
            return &weapon_wheel_labels_[static_cast<std::size_t>(id[13] - '0')];
        }
        return nullptr;
    }

    // The name to draw for a button or wedge whose stored name is `label` (`set_built_in_names`).
    [[nodiscard]] const std::string& shown_name_locked(const std::string& id, const std::string& label) const {
        const auto it = built_in_names_.find(id);
        return it != built_in_names_.end() && it->second.english == label ? it->second.shown : label;
    }
    // Wedge -1 is the middle of the wheel.
    [[nodiscard]] const std::string& shown_wedge_locked(bool orders, int wedge) const {
        if (wedge < 0) {
            return orders ? shown_name_locked("wheel_orders_cancel", orders_wheel_cancel_label_)
                          : shown_name_locked("wheel_weapon_next", weapon_wheel_next_label_);
        }
        const auto i = static_cast<std::size_t>(wedge);
        return orders ? shown_name_locked("wheel_orders_" + std::to_string(wedge), orders_wheel_labels_[i])
                      : shown_name_locked("wheel_weapon_" + std::to_string(wedge), weapon_wheel_labels_[i]);
    }

    struct BuiltInName {
        std::string english;
        std::string shown;
    };
    std::unordered_map<std::string, BuiltInName> built_in_names_;
    std::array<std::string, 6> orders_wheel_labels_;  // `kWheelLabels` until the player names them
    std::string orders_wheel_cancel_label_;
    std::array<std::string, 4> weapon_wheel_labels_;
    std::string weapon_wheel_next_label_;
    RadialMode radial_mode_ = RadialMode::none;
    int radial_pointer_ = -1;
    std::uint32_t radial_down_ms_ = 0U;
    bool radial_open_ = false;
    int radial_selected_ = -1;
    float radial_anchor_x_ = 0.0F;
    float radial_anchor_y_ = 0.0F;
    float radial_cursor_dx_ = 0.0F;
    float radial_cursor_dy_ = 0.0F;
    std::deque<std::uint8_t> macro_keys_;
    std::uint8_t macro_active_dik_ = 0U;
    int macro_hold_frames_ = 0;
    int macro_gap_frames_ = 0;
    float pinch_prev_dist_ = 0.0F;
    float pinch_prev_mid_x_ = 0.0F;
    float pinch_prev_mid_y_ = 0.0F;
    float pinch_start_mid_x_ = 0.0F;
    float pinch_start_mid_y_ = 0.0F;
    float pinch_start_dist_ = 0.0F;
    std::uint32_t last_tick_ms_ = 0U;
    std::string last_layout_json_;
    wse::platform::DetectedModControls detected_mod_controls_;
    bool edit_mode_ = false;
    int edit_drag_pointer_ = -1;
    std::size_t edit_selected_btn_ = static_cast<std::size_t>(-1);

    PostWindowMsgFn post_msg_;
    UiActionFn on_ui_action_;
    RumbleFn on_rumble_;
};

}  // namespace wse::recomp::shim
