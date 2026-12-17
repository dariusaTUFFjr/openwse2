// Automatic Warband Mod Controls Detector (Phase 5 R6, `docs/RECOMP_PLAN.md` "R6").
//
// Port infrastructure: inspects a user-supplied Warband module folder (`module.ini`,
// `mission_templates.txt`, `scripts.txt`, `strings.txt`, `quick_strings.txt`,
// `variables.txt`, `presentations.txt`) through `wse::platform::Vfs` and automatically
// activates matching extra touch buttons (with simplistic procedural icons and plain-English
// labels) whenever a mod uses crouch, spell casting, blessings, potions, horse whistling,
// spear bracing, shield bash, warcries, formations, sprint/dodge, volley fire, naval helms,
// hero skills, or necromancy/grimoire triggers. Header-only, zero retail assets.

#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "wse/platform/touch_icons.h"
#include "wse/platform/vfs.h"

namespace wse::platform {

struct DetectedModButton {
    std::string id;
    std::string label;  // Plain player words (e.g. "Spells", "Whistle", "Brace")
    TouchIconId icon = TouchIconId::star;
    std::uint8_t dik_code = 0U;  // DirectInput scan code (DIK_*)
    bool need_ctrl = false;
    bool need_shift = false;
    bool toggle_mode = false;
    std::string reason;  // Plain-English explanation shown in Launcher / Controls settings
};

struct DetectedModControls {
    std::string module_name;
    bool crouch_supported = false;
    bool advanced_formations = false;
    std::vector<DetectedModButton> buttons;

    [[nodiscard]] std::string summary_text() const {
        if (buttons.empty() && !crouch_supported) {
            return {};
        }
        std::string out;
        if (crouch_supported) {
            out += "Crouch";
        }
        for (const auto& b : buttons) {
            if (!out.empty()) out += ", ";
            out += b.label;
        }
        return out;
    }
};

namespace mod_detect_detail {

// Standard Warband / DirectInput scan codes (matching `wse/platform/input.h`).
inline constexpr std::uint8_t kDikBackspace = 0x0EU;
inline constexpr std::uint8_t kDikQ = 0x10U;
inline constexpr std::uint8_t kDikT = 0x14U;
inline constexpr std::uint8_t kDikU = 0x16U;
inline constexpr std::uint8_t kDikO = 0x18U;
inline constexpr std::uint8_t kDikH = 0x23U;
inline constexpr std::uint8_t kDikJ = 0x24U;
inline constexpr std::uint8_t kDikK = 0x25U;
inline constexpr std::uint8_t kDikL = 0x26U;
inline constexpr std::uint8_t kDikSemicolon = 0x27U;
inline constexpr std::uint8_t kDikZ = 0x2CU;
inline constexpr std::uint8_t kDikC = 0x2EU;
inline constexpr std::uint8_t kDikV = 0x2FU;
inline constexpr std::uint8_t kDikB = 0x30U;
inline constexpr std::uint8_t kDikN = 0x31U;
inline constexpr std::uint8_t kDikM = 0x32U;
inline constexpr std::uint8_t kDikF4 = 0x3EU;
inline constexpr std::uint8_t kDikEnd = 0xCFU;

inline std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

inline bool parse_ini_bool(std::string_view ini_lower, std::string_view key, bool& out_val) {
    std::size_t pos = 0U;
    while (pos < ini_lower.size()) {
        std::size_t end = ini_lower.find('\n', pos);
        if (end == std::string_view::npos) end = ini_lower.size();
        std::string_view line = ini_lower.substr(pos, end - pos);
        pos = (end < ini_lower.size()) ? end + 1U : end;

        // Strip comments (#) and leading whitespace.
        const std::size_t hash = line.find('#');
        if (hash != std::string_view::npos) line = line.substr(0U, hash);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t' || line.front() == '\r')) {
            line.remove_prefix(1U);
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        std::string_view lhs = line.substr(0U, eq);
        while (!lhs.empty() && (lhs.back() == ' ' || lhs.back() == '\t')) lhs.remove_suffix(1U);
        if (lhs != key) continue;
        std::string_view rhs = line.substr(eq + 1U);
        while (!rhs.empty() && (rhs.front() == ' ' || rhs.front() == '\t')) rhs.remove_prefix(1U);
        if (!rhs.empty() && (rhs.front() == '1' || rhs.rfind("true", 0U) == 0U)) {
            out_val = true;
            return true;
        }
        if (!rhs.empty() && (rhs.front() == '0' || rhs.rfind("false", 0U) == 0U)) {
            out_val = false;
            return true;
        }
    }
    return false;
}

// Scans compiled Warband `mission_templates.txt` statements for opcode 70 (`key_is_down`) and
// opcode 71 (`key_clicked`) followed by operand count `1` and an immediate DIK scan code `1..255`.
// Format in compiled txt: `71 1 48` (opcode 71 = key_clicked, 1 arg, 48 = 0x30 = DIK_B).
inline void scan_mission_template_keys(std::string_view text, std::array<bool, 256>& keys_used) {
    const std::size_t n = text.size();
    std::size_t i = 0U;
    std::int64_t prev2 = -1;
    std::int64_t prev1 = -1;
    while (i < n) {
        while (i < n && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n')) {
            ++i;
        }
        if (i >= n) break;
        const std::size_t start = i;
        while (i < n && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' && text[i] != '\n') {
            ++i;
        }
        const std::string_view tok = text.substr(start, i - start);
        bool all_digits = !tok.empty();
        std::uint64_t val = 0U;
        bool overflow = false;
        for (char c : tok) {
            if (c < '0' || c > '9') {
                all_digits = false;
                break;
            }
            if (val <= 1800000000000000000ULL) {
                val = val * 10ULL + static_cast<std::uint64_t>(c - '0');
            } else {
                overflow = true;
            }
        }
        if (!all_digits) {
            prev2 = -1;
            prev1 = -1;
            continue;
        }
        // Check for `(70|71) 1 <key_code>` with optional `neg` (0x80000000) / `this_or_next` (0x40000000).
        // Ignore 64-bit global-variable / register IDs (>= 256) and unrelated opcodes.
        const std::uint64_t op_u = (prev2 >= 0) ? (static_cast<std::uint64_t>(prev2) & ~0xC0000000ULL) : 0ULL;
        if (!overflow && (op_u == 70ULL || op_u == 71ULL) && prev1 == 1 && val > 0U && val < 256U) {
            keys_used[static_cast<std::size_t>(val)] = true;
        }
        prev2 = prev1;
        prev1 = overflow ? -1 : static_cast<std::int64_t>(val);
    }
}

inline bool contains_any(std::string_view haystack, std::initializer_list<std::string_view> needles) {
    for (std::string_view needle : needles) {
        if (haystack.find(needle) != std::string_view::npos) {
            return true;
        }
    }
    return false;
}

// Parsed keybinds from Warband `controls.dat` and/or WSE2 `module_controls.ini` / `controls.ini`.
// Mod touch buttons are ONLY activated when their keybind is actually bound in `controls.dat` or
// `module_controls.ini` (plus WSE2 Custom1..Custom20 bindings), preventing spurious buttons on
// modules that have no keybind configured.
struct ControlsDatBindings {
    bool found_any_file = false;
    std::array<bool, 256> bound_diks{};
    struct CustomSlot {
        int slot_index = 0;         // 1..20 (Custom1..Custom20)
        std::string name;           // Optional display name if present in controls.dat / ini
        std::uint8_t dik_code = 0U; // Primary DirectInput scan code (1..255)
        bool need_ctrl = false;
        bool need_shift = false;
    };
    std::vector<CustomSlot> custom_slots;

    void mark_dik(std::uint32_t code) noexcept {
        if (code > 0U && code < 256U) {
            bound_diks[code] = true;
        }
    }

    void add_or_update_custom(int slot_idx, std::uint8_t dik, std::string_view name = {},
                              bool ctrl = false, bool shift = false) {
        if (slot_idx < 1 || slot_idx > 20 || dik == 0U) return;
        mark_dik(dik);
        for (auto& cs : custom_slots) {
            if (cs.slot_index == slot_idx) {
                cs.dik_code = dik;
                if (!name.empty()) cs.name = std::string(name);
                cs.need_ctrl = ctrl;
                cs.need_shift = shift;
                return;
            }
        }
        custom_slots.push_back(CustomSlot{
            slot_idx,
            name.empty() ? ("Custom " + std::to_string(slot_idx)) : std::string(name),
            dik,
            ctrl,
            shift,
        });
    }
};

// Parses WSE2 `module_controls.ini` (`Custom1[0]=<dik>`, `Custom1[0][0]=<mod0>`, etc.) or
// text-based `controls.dat` (`key_name = <dik>`).
inline void parse_controls_ini_text(std::string_view text, ControlsDatBindings& out) {
    std::size_t pos = 0U;
    std::array<std::uint8_t, 21> custom_dik{};
    std::array<bool, 21> custom_ctrl{};
    std::array<bool, 21> custom_shift{};
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = (end < text.size()) ? end + 1U : end;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1U);
        const std::size_t hash = line.find('#');
        if (hash != std::string_view::npos) line = line.substr(0U, hash);
        const std::size_t semi = line.find(';');
        if (semi != std::string_view::npos) line = line.substr(0U, semi);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1U);
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos || eq == 0U) continue;
        std::string_view lhs = line.substr(0U, eq);
        while (!lhs.empty() && (lhs.back() == ' ' || lhs.back() == '\t')) lhs.remove_suffix(1U);
        std::string_view rhs = line.substr(eq + 1U);
        while (!rhs.empty() && (rhs.front() == ' ' || rhs.front() == '\t')) rhs.remove_prefix(1U);
        while (!rhs.empty() && (rhs.back() == ' ' || rhs.back() == '\t')) rhs.remove_suffix(1U);

        // Parse integer value (handles decimal or 0x hex, ignores -1 / 0).
        int val = -1;
        if (!rhs.empty()) {
            bool neg = (rhs.front() == '-');
            if (!neg) {
                std::size_t p = 0U;
                int base = 10;
                if (rhs.size() > 2U && rhs[0] == '0' && (rhs[1] == 'x' || rhs[1] == 'X')) {
                    base = 16;
                    p = 2U;
                }
                int acc = 0;
                bool any = false;
                while (p < rhs.size()) {
                    const char c = rhs[p++];
                    int d = -1;
                    if (c >= '0' && c <= '9') d = c - '0';
                    else if (base == 16 && c >= 'a' && c <= 'f') d = 10 + (c - 'a');
                    else if (base == 16 && c >= 'A' && c <= 'F') d = 10 + (c - 'A');
                    else break;
                    any = true;
                    acc = acc * base + d;
                    if (acc > 100000) break;
                }
                if (any) val = acc;
            }
        }
        if (val <= 0 || val >= 256) continue;

        const std::string lhs_low = to_lower_ascii(lhs);
        if (lhs_low.rfind("custom", 0U) == 0U) {
            // Match `custom<N>[0]` (primary key) or `custom<N>[0][0..1]` (modifiers).
            std::size_t p = 6U;
            int slot_no = 0;
            while (p < lhs_low.size() && lhs_low[p] >= '0' && lhs_low[p] <= '9') {
                slot_no = slot_no * 10 + (lhs_low[p++] - '0');
            }
            if (slot_no >= 1 && slot_no <= 20) {
                const std::string_view tail = std::string_view(lhs_low).substr(p);
                if (tail.empty() || tail == "[0]") {
                    custom_dik[static_cast<std::size_t>(slot_no)] = static_cast<std::uint8_t>(val);
                } else if (tail == "[0][0]" || tail == "[0][1]") {
                    if (val == 0x1D || val == 0x9D) custom_ctrl[static_cast<std::size_t>(slot_no)] = true;
                    if (val == 0x2A || val == 0x36) custom_shift[static_cast<std::size_t>(slot_no)] = true;
                }
            }
        } else {
            out.mark_dik(static_cast<std::uint32_t>(val));
        }
    }
    for (int s = 1; s <= 20; ++s) {
        const auto idx = static_cast<std::size_t>(s);
        if (custom_dik[idx] != 0U) {
            out.add_or_update_custom(s, custom_dik[idx], {}, custom_ctrl[idx], custom_shift[idx]);
        }
    }
}

// Parses Warband's binary `controls.dat` (little-endian uint32 header + key-code table, or text).
// Standard Warband `controls.dat` starts with a binding count (typically 40..120) followed by
// uint32 DirectInput key codes (slots 0..74 are core Warband keys; any extra custom slots >= 75
// or explicit non-standard DIK bindings are recorded).
inline void parse_controls_dat_bytes(const std::vector<std::uint8_t>& raw, ControlsDatBindings& out) {
    if (raw.empty()) return;
    // Detect text-based controls.dat (printable ASCII with '=' lines).
    std::size_t eq_count = 0U;
    std::size_t non_text = 0U;
    const std::size_t sample_n = std::min<std::size_t>(raw.size(), 512U);
    for (std::size_t i = 0U; i < sample_n; ++i) {
        const std::uint8_t c = raw[i];
        if (c == '=') ++eq_count;
        if (c < 0x09U || (c > 0x0DU && c < 0x20U)) ++non_text;
    }
    if (eq_count > 0U && non_text == 0U) {
        parse_controls_ini_text(std::string_view(reinterpret_cast<const char*>(raw.data()), raw.size()), out);
        return;
    }
    // Binary controls.dat: uint32 count followed by `count` uint32 DIK scan codes (or pairs).
    if (raw.size() < 8U) return;
    auto read_u32 = [&](std::size_t off) noexcept -> std::uint32_t {
        return static_cast<std::uint32_t>(raw[off]) |
               (static_cast<std::uint32_t>(raw[off + 1U]) << 8U) |
               (static_cast<std::uint32_t>(raw[off + 2U]) << 16U) |
               (static_cast<std::uint32_t>(raw[off + 3U]) << 24U);
    };
    const std::uint32_t first = read_u32(0U);
    std::size_t start_off = 0U;
    std::size_t count = raw.size() / 4U;
    if (first >= 16U && first <= 256U && (4U + static_cast<std::size_t>(first) * 4U) <= raw.size()) {
        start_off = 4U;
        count = first;
    }
    for (std::size_t i = 0U; i < count && (start_off + (i + 1U) * 4U) <= raw.size(); ++i) {
        const std::uint32_t code = read_u32(start_off + i * 4U);
        if (code > 0U && code < 256U) {
            out.mark_dik(code);
            if (i >= 75U && i < 95U) {
                out.add_or_update_custom(static_cast<int>(i - 74U), static_cast<std::uint8_t>(code));
            }
        }
    }
}

inline ControlsDatBindings load_controls_dat_bindings(Vfs& install_vfs,
                                                      std::string_view module_dir,
                                                      std::string_view module_name,
                                                      Vfs* user_vfs) {
    ControlsDatBindings b{};
    std::string base(module_dir);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) base.pop_back();
    auto join = [&](std::string_view file) {
        return base.empty() ? std::string(file) : (base + "/" + std::string(file));
    };

    auto try_dat = [&](Vfs& vfs, const std::string& path) {
        std::vector<std::uint8_t> bytes;
        if (vfs.read_file(path, bytes) && !bytes.empty()) {
            b.found_any_file = true;
            parse_controls_dat_bytes(bytes, b);
        }
    };
    auto try_ini = [&](Vfs& vfs, const std::string& path) {
        std::string txt;
        if (vfs.read_text(path, txt) && !txt.empty()) {
            b.found_any_file = true;
            parse_controls_ini_text(txt, b);
        }
    };

    // Module-scoped keybind files (checked first).
    try_dat(install_vfs, join("controls.dat"));
    try_ini(install_vfs, join("module_controls.ini"));
    if (user_vfs != nullptr) {
        if (!module_name.empty()) {
            try_dat(*user_vfs, "Documents/Mount&Blade Warband/" + std::string(module_name) + "/controls.dat");
            try_ini(*user_vfs, "Documents/Mount&Blade Warband WSE2/" + std::string(module_name) + "/module_controls.ini");
            try_dat(*user_vfs, "profiles/" + std::string(module_name) + "/controls.dat");
        }
        try_dat(*user_vfs, "Documents/Mount&Blade Warband/controls.dat");
        try_ini(*user_vfs, "Documents/Mount&Blade Warband WSE2/module_controls.ini");
        try_ini(*user_vfs, "Documents/Mount&Blade Warband WSE2/controls.ini");
    }
    return b;
}

}  // namespace mod_detect_detail

// Detects mod-specific touch controls from a module's directory inside `vfs` (for example
// `module_dir = "Modules/Phantasy Calradia"`). A mod button appears only when the module's own
// code checks its key (`key_clicked` / `key_is_down` in mission_templates.txt, simple_triggers.txt
// or scripts.txt) or a WSE2 Custom1..Custom20 slot in `controls.dat` / `module_controls.ini` binds
// it, so buttons follow what the mod really reads, with or without a keybind file.
[[nodiscard]] inline DetectedModControls detect_mod_controls(Vfs& vfs,
                                                             std::string_view module_dir,
                                                             std::string_view module_name = {},
                                                             Vfs* user_vfs = nullptr) {
    DetectedModControls out{};
    out.module_name = std::string(module_name);
    std::string base(module_dir);
    while (!base.empty() && (base.back() == '/' || base.back() == '\\')) {
        base.pop_back();
    }
    const auto join = [&](std::string_view file) {
        return base.empty() ? std::string(file) : (base + "/" + std::string(file));
    };

    std::string ini_text;
    if (vfs.read_text(join("module.ini"), ini_text)) {
        const std::string ini_low = mod_detect_detail::to_lower_ascii(ini_text);
        bool flag = false;
        if (mod_detect_detail::parse_ini_bool(ini_low, "can_crouch", flag) && flag) {
            out.crouch_supported = true;
        }
        if (mod_detect_detail::parse_ini_bool(ini_low, "use_advanced_formation", flag) && flag) {
            out.advanced_formations = true;
        }
    }

    const mod_detect_detail::ControlsDatBindings bindings =
        mod_detect_detail::load_controls_dat_bindings(vfs, module_dir, module_name, user_vfs);

    // Keys the module's code checks (operations 70/71 key_is_down / key_clicked). Mods read their
    // hotkeys here, not from controls.dat; scripts.txt and simple_triggers.txt hold the ones called
    // from triggers. Track `mission_only_keys` separately so generic fallback detection only picks
    // up real battle/scene hotkeys from mission_templates.txt without menu/script false positives.
    std::array<bool, 256> mt_keys{};
    std::array<bool, 256> mission_only_keys{};
    {
        std::string txt;
        if (vfs.read_text(join("mission_templates.txt"), txt)) {
            mod_detect_detail::scan_mission_template_keys(txt, mt_keys);
            mission_only_keys = mt_keys;
        }
    }
    {
        std::string txt;
        if (vfs.read_text(join("simple_triggers.txt"), txt)) {
            mod_detect_detail::scan_mission_template_keys(txt, mt_keys);
        }
    }
    std::string scripts_txt;
    if (vfs.read_text(join("scripts.txt"), scripts_txt)) {
        mod_detect_detail::scan_mission_template_keys(scripts_txt, mt_keys);
    }
    std::array<bool, 256> custom_keys{};
    for (const auto& cs : bindings.custom_slots) {
        custom_keys[cs.dik_code] = true;
    }

    // Build a combined lowercase corpus of mod identifiers and UI strings (scripts/strings/vars/presentations).
    std::string corpus = mod_detect_detail::to_lower_ascii(module_name);
    corpus.push_back('\n');
    for (std::string_view fname : {"strings.txt", "quick_strings.txt", "variables.txt", "presentations.txt"}) {
        std::string txt;
        if (vfs.read_text(join(fname), txt)) {
            corpus += mod_detect_detail::to_lower_ascii(txt);
            corpus.push_back('\n');
        }
    }
    // Also inspect script header names (skip body numbers to keep memory/time minimal).
    if (!scripts_txt.empty()) {
        std::size_t pos = 0U;
        while (pos < scripts_txt.size()) {
            std::size_t end = scripts_txt.find('\n', pos);
            if (end == std::string_view::npos) end = scripts_txt.size();
            const std::string_view line = std::string_view(scripts_txt).substr(pos, end - pos);
            pos = (end < scripts_txt.size()) ? end + 1U : end;
            if (!line.empty() && std::isalpha(static_cast<unsigned char>(line.front()))) {
                corpus += mod_detect_detail::to_lower_ascii(line);
                corpus.push_back('\n');
            }
        }
    }

    const auto add_unique = [&](DetectedModButton btn) {
        if (out.buttons.size() >= 10U) return;  // fits within the 10 assignable extra button slots
        for (const auto& existing : out.buttons) {
            if (existing.id == btn.id || existing.dik_code == btn.dik_code) return;
        }
        out.buttons.push_back(std::move(btn));
    };

    // Gate: the module's code checks this key, or a WSE2 Custom slot binds it. A key that is merely
    // bound to some ordinary Warband action (Q, T, V...) does not count.
    const auto key_active = [&](std::uint8_t dik, bool = true) noexcept {
        return dik != 0U && (mt_keys[dik] || custom_keys[dik]);
    };

    // 1. Arcane Magic / Spells (Phantasy Calradia, Warsword Conquest, etc.)
    if (mod_detect_detail::contains_any(corpus, {"spell_list", "cast_spell", "spell_book", "magic_power",
                                                 "phantasy", "warsword", "arcane_magic"})) {
        const bool is_warsword = mod_detect_detail::contains_any(corpus, {"warsword", "focus_willpower", "winds_of_magic"});
        if (key_active(mod_detect_detail::kDikB)) {
            add_unique(DetectedModButton{
                "mod_spells",
                is_warsword ? "Next Spell" : "Spells",
                TouchIconId::spell_spark,
                mod_detect_detail::kDikB,
                false,
                false,
                false,
                "Magic spells detected in module",
            });
        }
        if (mod_detect_detail::contains_any(corpus, {"blessing", "divine_magic", "cleric", "faith_point", "phantasy"}) &&
            key_active(mod_detect_detail::kDikN)) {
            add_unique(DetectedModButton{
                "mod_blessings",
                "Blessings",
                TouchIconId::sun_blessing,
                mod_detect_detail::kDikN,
                false,
                false,
                false,
                "Divine blessings detected in module",
            });
        }
        if (is_warsword && key_active(mod_detect_detail::kDikM)) {
            add_unique(DetectedModButton{
                "mod_focus_will",
                "Focus Will",
                TouchIconId::flame_aura,
                mod_detect_detail::kDikM,
                false,
                false,
                false,
                "Focus Willpower detected in Warsword",
            });
        }
        if (is_warsword && key_active(mod_detect_detail::kDikN)) {
            add_unique(DetectedModButton{
                "mod_magic_info",
                "Grimoire",
                TouchIconId::book_grimoire,
                mod_detect_detail::kDikN,
                false,
                false,
                false,
                "Magic Info grimoire detected in Warsword",
            });
        }
    }

    // 2. Necromancy / Vampiric / Dark Grimoire (World of Vasnar & gothic fantasy mods)
    if (mod_detect_detail::contains_any(corpus, {"vasnar", "necromancy", "vampir", "lich_"})) {
        if (key_active(mod_detect_detail::kDikV)) {
            add_unique(DetectedModButton{
                "mod_necro",
                "Dark Art",
                TouchIconId::skull_necro,
                mod_detect_detail::kDikV,
                false,
                false,
                false,
                "Dark magic / vampiric abilities detected in module",
            });
        }
    }

    // 3. Potions & Consumables (Warsword Conquest, RPG overhauls)
    if (mod_detect_detail::contains_any(corpus, {"drink_potion", "health_potion", "healing_potion", "warsword"}) &&
        key_active(mod_detect_detail::kDikH)) {
        add_unique(DetectedModButton{
            "mod_potion",
            "Potion",
            TouchIconId::flask_potion,
            mod_detect_detail::kDikH,
            false,
            false,
            false,
            "Battle potions detected in module",
        });
    }

    // 4. Whistle Horse / Call Mount (Viking Conquest, Floris, AWOIAF, Diplomacy, BannerPage)
    if (mod_detect_detail::contains_any(corpus, {"whistle_for_horse", "horse_whistle", "call_horse",
                                                 "whistle_horse", "viking_conquest"}) &&
        key_active(mod_detect_detail::kDikH)) {
        add_unique(DetectedModButton{
            "mod_whistle",
            "Whistle",
            TouchIconId::horse_whistle,
            mod_detect_detail::kDikH,
            false,
            false,
            false,
            "Horse whistle detected in module",
        });
    }

    // 5. Spear Bracing / Pike Wall (PBOD, Perisno, Floris, AWOIAF, BannerPage, PoP)
    if (mod_detect_detail::contains_any(corpus, {"spear_bracing", "brace_spear", "pike_wall", "bracing_spear"}) &&
        key_active(mod_detect_detail::kDikB)) {
        const bool uses_b = mt_keys[mod_detect_detail::kDikB];
        add_unique(DetectedModButton{
            "mod_brace",
            "Brace",
            TouchIconId::spear_brace,
            mod_detect_detail::kDikB,
            !uses_b,  // PBOD uses Ctrl+B or B depending on mod
            false,
            true,
            "Spear bracing detected in module",
        });
    }

    // 6. Shield Bash (Viking Conquest, Brytenwalda, Floris, AWOIAF, Perisno)
    if (mod_detect_detail::contains_any(corpus, {"shield_bash", "bash_shield"}) &&
        key_active(mod_detect_detail::kDikQ)) {
        add_unique(DetectedModButton{
            "mod_shield_bash",
            "Bash",
            TouchIconId::shield_bash,
            mod_detect_detail::kDikQ,
            false,
            false,
            false,
            "Shield bash detected in module",
        });
    }

    // 7. Warcry / Battle Shout / Taunt / Horn (VC, TLD, Perisno, Five Dynasties, 108 Heroes)
    if (mod_detect_detail::contains_any(corpus, {"warcry", "war_cry", "battle_cry", "taunt_enemy",
                                                 "battle_shout", "blow_horn"})) {
        std::uint8_t k = 0U;
        for (std::uint8_t cand : {mod_detect_detail::kDikT, mod_detect_detail::kDikU, mod_detect_detail::kDikV}) {
            if (mt_keys[cand] && key_active(cand)) { k = cand; break; }
        }
        if (k == 0U) {
            for (std::uint8_t cand : {mod_detect_detail::kDikT, mod_detect_detail::kDikU, mod_detect_detail::kDikV}) {
                if (key_active(cand)) { k = cand; break; }
            }
        }
        if (k != 0U) {
            add_unique(DetectedModButton{
                "mod_warcry",
                "Warcry",
                TouchIconId::war_horn,
                k,
                false,
                false,
                false,
                "Warcry / battle shout detected in module",
            });
        }
    }

    // 8. Hero Skills / Wuxia / Qi / Special Ability (108 Heroes, Five Dynasties, RPG mods)
    if (mod_detect_detail::contains_any(corpus, {"108_heroes", "108heroes", "five_dynasties", "fivedynasties",
                                                 "hero_skill", "special_ability", "mind_read", "qi_skill"})) {
        std::uint8_t k = 0U;
        for (std::uint8_t cand : {mod_detect_detail::kDikV, mod_detect_detail::kDikT, mod_detect_detail::kDikQ}) {
            if (mt_keys[cand] && key_active(cand)) { k = cand; break; }
        }
        if (k == 0U) {
            for (std::uint8_t cand : {mod_detect_detail::kDikV, mod_detect_detail::kDikT, mod_detect_detail::kDikQ}) {
                if (key_active(cand)) { k = cand; break; }
            }
        }
        if (k != 0U) {
            add_unique(DetectedModButton{
                "mod_hero_skill",
                "Hero Skill",
                TouchIconId::yin_yang,
                k,
                false,
                false,
                false,
                "Hero special skill detected in module",
            });
        }
    }

    // 9. Formations (Shieldwall / Ranks / Wedge / Square — TLD, PBOD, VC, Floris, Five Dynasties)
    if (out.advanced_formations ||
        mod_detect_detail::contains_any(corpus, {"form_shieldwall", "shield_wall", "form_ranks",
                                                 "motomataru", "pbod_formations", "formation_ranks"})) {
        const bool has_k = mt_keys[mod_detect_detail::kDikK];
        const bool has_j = mt_keys[mod_detect_detail::kDikJ];
        const std::uint8_t wall_dik = (has_k || key_active(mod_detect_detail::kDikK))
                                          ? mod_detect_detail::kDikK
                                          : mod_detect_detail::kDikF4;
        if (key_active(wall_dik)) {
            add_unique(DetectedModButton{
                "mod_shieldwall",
                "Shieldwall",
                TouchIconId::formation_wall,
                wall_dik,
                false,
                false,
                false,
                "Shieldwall / formation orders detected in module",
            });
        }
        if (has_j && mt_keys[mod_detect_detail::kDikL] && key_active(mod_detect_detail::kDikJ)) {
            add_unique(DetectedModButton{
                "mod_ranks",
                "Ranks",
                TouchIconId::target_flag,
                mod_detect_detail::kDikJ,
                false,
                false,
                false,
                "Ranks formation detected in module",
            });
        }
        if (mt_keys[mod_detect_detail::kDikO] && key_active(mod_detect_detail::kDikO)) {
            add_unique(DetectedModButton{
                "mod_weapon_order",
                "Wep Order",
                TouchIconId::switch_weapon,
                mod_detect_detail::kDikO,
                false,
                false,
                false,
                "Weapon-type formation orders detected in module",
            });
        }
    }

    // 10. Sprint / Dodge Roll (Five Dynasties, BannerPage, Stamina mods)
    if (mod_detect_detail::contains_any(corpus, {"dodge_roll", "sprint_stamina", "stamina_sprint", "combat_roll"}) &&
        key_active(mod_detect_detail::kDikC)) {
        add_unique(DetectedModButton{
            "mod_sprint",
            "Sprint",
            TouchIconId::sprint_dash,
            mod_detect_detail::kDikC,
            false,
            false,
            false,
            "Sprint / dodge mechanic detected in module",
        });
    }

    // 11. Volley Fire (PBOD, Gekokujo, Napoleonic / Firearms mods)
    if (mod_detect_detail::contains_any(corpus, {"volley_fire", "fire_volley", "salvo_fire", "gekokujo"}) &&
        key_active(mod_detect_detail::kDikF4)) {
        add_unique(DetectedModButton{
            "mod_volley",
            "Volley",
            TouchIconId::volley_arrows,
            mod_detect_detail::kDikF4,
            false,
            false,
            false,
            "Volley fire order detected in module",
        });
    }

    // 12. Naval / Ship Battles (Viking Conquest, AWOIAF)
    if (mod_detect_detail::contains_any(corpus, {"sea_battle", "naval_battle", "ship_control", "viking_conquest"}) &&
        key_active(mod_detect_detail::kDikF4)) {
        add_unique(DetectedModButton{
            "mod_naval",
            "Helm",
            TouchIconId::helm_anchor,
            mod_detect_detail::kDikF4,
            false,
            false,
            false,
            "Naval battle controls detected in module",
        });
    }

    // 13. Rear Horse / Instant Stop (BannerPage)
    if (mod_detect_detail::contains_any(corpus, {"bannerpage", "rear_horse"}) &&
        key_active(mod_detect_detail::kDikJ)) {
        add_unique(DetectedModButton{
            "mod_rear_horse",
            "Rear",
            TouchIconId::horse_rear,
            mod_detect_detail::kDikJ,
            true,
            false,
            false,
            "Instant horse stop / rear detected in module",
        });
    }

    // 14. Crouch fallback from script corpus even if module.ini omitted `can_crouch`
    if (!out.crouch_supported &&
        mod_detect_detail::contains_any(corpus, {"crouch_toggle", "agent_crouch", "pbod_crouch"}) &&
        key_active(mod_detect_detail::kDikZ)) {
        out.crouch_supported = true;
    }

    // 15. Tactical Battle Map (`Backspace`) when a mod battle-map / PBOD presentation is detected
    // (avoid matching vanilla Native's `prsnt_battle` so Native stays clean).
    if (mod_detect_detail::contains_any(corpus, {"prsnt_pbod_battle", "tactical_map", "pbod_minimap",
                                                 "battle_minimap", "world_of_vasnar", "108_heroes"}) &&
        key_active(mod_detect_detail::kDikBackspace)) {
        add_unique(DetectedModButton{
            "mod_tactical_map",
            "Battle Map",
            TouchIconId::tactical_map,
            mod_detect_detail::kDikBackspace,
            false,
            false,
            true,
            "Tactical battle map overlay detected in module",
        });
    }

    // 16. Direct WSE2 Custom1..Custom20 keybinds from `controls.dat` / `module_controls.ini`.
    // Emits any bound custom key not already claimed by a named module rule above.
    for (const auto& cs : bindings.custom_slots) {
        if (cs.dik_code == 0U) continue;
        add_unique(DetectedModButton{
            "mod_custom_" + std::to_string(cs.slot_index),
            cs.name.empty() ? ("Key " + std::to_string(cs.slot_index)) : cs.name,
            TouchIconId::star,
            cs.dik_code,
            cs.need_ctrl,
            cs.need_shift,
            false,
            "Custom keybind in controls.dat / module_controls.ini",
        });
    }

    // 17. Unclaimed extra battle hotkeys directly checked in `mission_templates.txt` by mods
    // whose script names did not match a named rule above (never matches vanilla Native keys).
    struct GenericModKey {
        std::uint8_t dik;
        const char* id;
        const char* letter;
    };
    static constexpr GenericModKey kGenericModKeys[] = {
        {mod_detect_detail::kDikB, "mod_key_b", "B"},
        {mod_detect_detail::kDikH, "mod_key_h", "H"},
        {mod_detect_detail::kDikJ, "mod_key_j", "J"},
        {mod_detect_detail::kDikK, "mod_key_k", "K"},
        {mod_detect_detail::kDikM, "mod_key_m", "M"},
        {mod_detect_detail::kDikN, "mod_key_n", "N"},
        {mod_detect_detail::kDikO, "mod_key_o", "O"},
        {mod_detect_detail::kDikU, "mod_key_u", "U"},
        {mod_detect_detail::kDikV, "mod_key_v", "V"},
    };
    for (const auto& gk : kGenericModKeys) {
        if (mission_only_keys[gk.dik]) {
            add_unique(DetectedModButton{
                gk.id,
                std::string("Mod key (") + gk.letter + ")",
                TouchIconId::star,
                gk.dik,
                false,
                false,
                false,
                std::string("Extra battle hotkey (") + gk.letter + ") detected in module",
            });
        }
    }

    return out;
}

// Serializes detected mod controls to compact JSON for Android controller keybind discovery.
[[nodiscard]] inline std::string detected_mod_controls_to_json(const DetectedModControls& d) {
    auto append_escaped = [](std::string& out, std::string_view s) {
        out.push_back('"');
        for (const char ch : s) {
            if (ch == '"' || ch == '\\') out.push_back('\\');
            else if (static_cast<unsigned char>(ch) < 0x20U) continue;
            out.push_back(ch);
        }
        out.push_back('"');
    };
    std::string out = "{\"module\":";
    append_escaped(out, d.module_name);
    out += ",\"crouch\":";
    out += d.crouch_supported ? "true" : "false";
    out += ",\"items\":[";
    for (std::size_t i = 0; i < d.buttons.size(); ++i) {
        const auto& b = d.buttons[i];
        if (i > 0U) out.push_back(',');
        out += "{\"id\":";
        append_escaped(out, b.id);
        out += ",\"label\":";
        append_escaped(out, b.label);
        out += ",\"dik\":";
        out += std::to_string(static_cast<unsigned>(b.dik_code));
        out += ",\"ctrl\":";
        out += b.need_ctrl ? "true" : "false";
        out += ",\"shift\":";
        out += b.need_shift ? "true" : "false";
        out += ",\"toggle\":";
        out += b.toggle_mode ? "true" : "false";
        out += ",\"reason\":";
        append_escaped(out, b.reason);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

}  // namespace wse::platform
