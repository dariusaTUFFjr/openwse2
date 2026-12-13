// Simplistic procedural 2D vector icon library for touch controls and mod hotkeys
// (Phase 5 R6, `docs/RECOMP_PLAN.md` "R6").
//
// Port infrastructure: emits minimalist geometric shapes (thick strokes, rings, triangles,
// diamonds) with feathered, anti-aliased edges (`FeatherPen`) directly into a pre-reserved
// `GeometryFrame` (`texture = 0`) at native display resolution with zero texture assets and
// zero per-frame allocations. Covers every core Warband touch control plus 30+ mod-specific and
// general RPG icons (Phantasy Calradia, Warsword Conquest, TLD, PBOD, Viking Conquest, AWOIAF,
// BannerPage, World of Vasnar, 108 Heroes, Five Dynasties, Gekokujo, etc.).

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "wse/platform/rhi_geometry.h"

namespace wse::platform {

enum class TouchIconId : std::uint8_t {
    none = 0,
    // Core Battle & Camera controls
    sword,           // Attack / Slide-to-aim
    shield,          // Defend / Block
    boot_kick,       // Kick (on foot)
    jump_arrow,      // Jump
    hand_use,        // Use / Interact / Talk / Pick up
    horse_mount,     // Mount horse
    horse_dismount,  // Easy dismount
    crosshair,       // Zoom / Aim
    switch_weapon,   // Next weapon
    next_shield,     // Next shield
    weapon_mode,     // Toggle weapon mode (couch / melee-thrown)
    crouch,          // Crouch
    drop_item,       // Drop weapon
    eye_cam,         // 1st / 3rd person camera toggle
    door_exit,       // Leave area
    pause_bars,      // Pause / Quick menu
    banner_orders,   // Tactical orders
    orders_more,     // Orders page 2
    arrow_up,        // Orders / Dialog Up
    arrow_down,      // Orders / Dialog Down
    arrow_left,      // Orders Back
    arrow_right,     // Orders Choose
    check_select,    // Dialog Select / Confirm
    // Campaign Map, Party, Trade & UI controls
    compass_look,    // Map Look pan/zoom toggle
    fast_forward,    // Fast travel (Ctrl+Space)
    map_home,        // Recenter camera on party
    map_follow,      // Follow party camera
    hourglass,       // Stop / Rest (Space)
    stack_all,       // Move stack / Take all
    give_all,        // Give all
    ten_badge,       // Move 10 (Shift)
    cancel_x,        // Cancel / Close / Back
    keyboard,        // Soft keyboard
    chat_bubble,     // Multiplayer chat
    // Mod-specific simplistic icons (Warband total conversions & OSP kits)
    spell_spark,     // Arcane spells (Phantasy Calradia, Warsword Conquest)
    sun_blessing,    // Divine blessings / Faith (Phantasy Calradia)
    horse_whistle,   // Whistle horse (Viking Conquest, Floris, AWOIAF)
    spear_brace,     // Brace spear / Pike wall (PBOD, Perisno, PoP, BannerPage)
    shield_bash,     // Shield bash (Viking Conquest, AWOIAF, Floris)
    war_horn,        // Warcry / Battle shout / Taunt (VC, TLD, Five Dynasties)
    formation_wall,  // Shieldwall / Formations (PBOD, TLD, VC, Floris)
    sprint_dash,     // Sprint / Dodge roll (Five Dynasties, BannerPage)
    volley_arrows,   // Volley fire / Salvo (PBOD, Gekokujo, Napoleonic)
    helm_anchor,     // Naval / Ship helm (Viking Conquest, AWOIAF)
    tactical_map,    // Battle tactical minimap (Backspace)
    heal_cross,      // Heal / Bandage / Medkit
    flask_potion,    // Drink / Cycle potion (Warsword Conquest, RPG mods)
    skull_necro,     // Necromancy / Dark magic / Vampire (World of Vasnar)
    book_grimoire,   // Spellbook / Grimoire / Magic info (Warsword, Vasnar)
    yin_yang,        // Wuxia / Qi / Hero career skill (108 Heroes, Five Dynasties)
    flame_aura,      // Rage / Focus willpower / Special aura (Warsword, 108 Heroes)
    eye_insight,     // Mind-read / Scout / Inspect (108 Heroes)
    fist_martial,    // Martial / Unarmed / Duel ability (108 Heroes)
    horse_rear,      // Rear horse / Instant stop (BannerPage)
    // General assignable extra icons
    star,
    crown,
    tower,
    torch,
    purse,
    scroll,
    tent,
    key_item,
    heart,
    bell,
    lightning,
    bag,
    target_flag,
    // Cheat menu icons (shown only when cheats are enabled)
    cheat_menu,       // Expandable Cheats menu toggle
    cheat_heal,       // Heal Self (Ctrl+H)
    cheat_heal_horse, // Heal Horse (Ctrl+Shift+H)
    cheat_ko_one,     // Knock out one enemy (Ctrl+F4)
    cheat_ko_all,     // Knock out all enemies (Ctrl+Alt+F4)
    cheat_slowmo,     // Slow motion (Ctrl+F9)
    cheat_ai_ctrl,    // AI takeover (Ctrl+F5)
    cheat_teleport,   // Map teleport (Ctrl+Click)
    cheat_reveal_map, // Reveal whole map (Ctrl+T)
    cheat_gold,       // +1000 Denars (Ctrl+X)
    cheat_xp,         // +1000 XP / Upgrade (Ctrl+X)
    cheat_console,    // Command console (Ctrl+~)
    count_
};

[[nodiscard]] inline std::string_view touch_icon_name(TouchIconId id) noexcept {
    switch (id) {
    case TouchIconId::sword: return "sword";
    case TouchIconId::shield: return "shield";
    case TouchIconId::boot_kick: return "kick";
    case TouchIconId::jump_arrow: return "jump";
    case TouchIconId::hand_use: return "use";
    case TouchIconId::horse_mount: return "mount";
    case TouchIconId::horse_dismount: return "dismount";
    case TouchIconId::crosshair: return "zoom";
    case TouchIconId::switch_weapon: return "weapon";
    case TouchIconId::next_shield: return "next_shield";
    case TouchIconId::weapon_mode: return "weapon_mode";
    case TouchIconId::crouch: return "crouch";
    case TouchIconId::drop_item: return "drop";
    case TouchIconId::eye_cam: return "camera";
    case TouchIconId::door_exit: return "leave";
    case TouchIconId::pause_bars: return "pause";
    case TouchIconId::banner_orders: return "orders";
    case TouchIconId::orders_more: return "orders_more";
    case TouchIconId::arrow_up: return "up";
    case TouchIconId::arrow_down: return "down";
    case TouchIconId::arrow_left: return "left";
    case TouchIconId::arrow_right: return "right";
    case TouchIconId::check_select: return "select";
    case TouchIconId::compass_look: return "map_look";
    case TouchIconId::fast_forward: return "fast_travel";
    case TouchIconId::map_home: return "map_home";
    case TouchIconId::map_follow: return "map_follow";
    case TouchIconId::hourglass: return "rest";
    case TouchIconId::stack_all: return "stack_all";
    case TouchIconId::give_all: return "give_all";
    case TouchIconId::ten_badge: return "ten";
    case TouchIconId::cancel_x: return "cancel";
    case TouchIconId::keyboard: return "keyboard";
    case TouchIconId::chat_bubble: return "chat";
    case TouchIconId::spell_spark: return "spell";
    case TouchIconId::sun_blessing: return "blessing";
    case TouchIconId::horse_whistle: return "whistle";
    case TouchIconId::spear_brace: return "brace";
    case TouchIconId::shield_bash: return "shield_bash";
    case TouchIconId::war_horn: return "warcry";
    case TouchIconId::formation_wall: return "formation";
    case TouchIconId::sprint_dash: return "sprint";
    case TouchIconId::volley_arrows: return "volley";
    case TouchIconId::helm_anchor: return "naval";
    case TouchIconId::tactical_map: return "tactical_map";
    case TouchIconId::heal_cross: return "heal";
    case TouchIconId::flask_potion: return "potion";
    case TouchIconId::skull_necro: return "necro";
    case TouchIconId::book_grimoire: return "grimoire";
    case TouchIconId::yin_yang: return "hero_skill";
    case TouchIconId::flame_aura: return "aura";
    case TouchIconId::eye_insight: return "insight";
    case TouchIconId::fist_martial: return "martial";
    case TouchIconId::horse_rear: return "rear_horse";
    case TouchIconId::star: return "star";
    case TouchIconId::crown: return "crown";
    case TouchIconId::tower: return "tower";
    case TouchIconId::torch: return "torch";
    case TouchIconId::purse: return "purse";
    case TouchIconId::scroll: return "scroll";
    case TouchIconId::tent: return "tent";
    case TouchIconId::key_item: return "key";
    case TouchIconId::heart: return "heart";
    case TouchIconId::bell: return "bell";
    case TouchIconId::lightning: return "lightning";
    case TouchIconId::bag: return "bag";
    case TouchIconId::target_flag: return "flag";
    case TouchIconId::cheat_menu: return "cheats";
    case TouchIconId::cheat_heal: return "heal_self";
    case TouchIconId::cheat_heal_horse: return "heal_horse";
    case TouchIconId::cheat_ko_one: return "ko_enemy";
    case TouchIconId::cheat_ko_all: return "ko_all";
    case TouchIconId::cheat_slowmo: return "slowmo";
    case TouchIconId::cheat_ai_ctrl: return "ai_ctrl";
    case TouchIconId::cheat_teleport: return "teleport";
    case TouchIconId::cheat_reveal_map: return "reveal_map";
    case TouchIconId::cheat_gold: return "gold";
    case TouchIconId::cheat_xp: return "xp";
    case TouchIconId::cheat_console: return "console";
    case TouchIconId::none:
    case TouchIconId::count_:
    default: return "none";
    }
}

// Anti-aliasing by geometry for the untextured touch overlay, which the GPU draws without MSAA:
// every shape gets an outer feather `kTouchFeatherPx` wide whose inner vertices carry the shape's
// alpha and whose outer vertices carry alpha 0, so alpha blending gives a smooth edge. The solid
// core is pulled in by half the feather, so the 50 % contour sits where the old hard edge was and
// the visual size is unchanged.
inline constexpr float kTouchFeatherPx = 1.0F;
inline constexpr float kTouchPi = 3.14159265358979323846F;

// Segments for a circle of `radius` px: about 0.2 px chord error, so big buttons are round and
// small dots stay cheap (8 segments at r <= 2.5 px, 48 at r = 90 px, 64 from r = 160 px).
[[nodiscard]] inline int touch_circle_segments(float radius) noexcept {
    const int n = static_cast<int>(std::ceil(5.0F * std::sqrt(std::max(radius, 0.0F))));
    return std::clamp(n, 8, 64);
}

// Writes feathered shapes of one colour into an open `GeometryFrame` batch (indices relative to
// `base_vertex`). Cost per shape: stroke / triangle / rect 8 or 6 vertices and 30 or 21 indices;
// disc 2n vertices and 9n - 6 indices; closed ring 4n vertices and 18n indices (n segments).
struct FeatherPen {
    GeometryFrame& frame;
    std::size_t base_vertex = 0U;
    float r = 1.0F;
    float g = 1.0F;
    float b = 1.0F;
    float a = 1.0F;

    std::int32_t vtx(float x, float y, float alpha) {
        GeometryVertex v{};
        v.x = x;
        v.y = y;
        v.r = r;
        v.g = g;
        v.b = b;
        v.a = alpha;
        const auto idx = static_cast<std::int32_t>(frame.vertices.size() - base_vertex);
        frame.vertices.push_back(v);
        return idx;
    }

    void tri_idx(std::int32_t i0, std::int32_t i1, std::int32_t i2) {
        frame.indices.push_back(i0);
        frame.indices.push_back(i1);
        frame.indices.push_back(i2);
    }

    // Fans the convex core loop `core[0..n)` and joins it to the outer loop `outer[0..n)` (same
    // order) with the feather strip.
    void fill_and_feather(std::int32_t core, std::int32_t outer, int n) {
        for (int i = 1; i + 1 < n; ++i) tri_idx(core, core + i, core + i + 1);
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            tri_idx(core + i, outer + i, outer + j);
            tri_idx(core + i, outer + j, core + j);
        }
    }

    // Convex polygon of `n` (3..8) points `xy` = {x0, y0, x1, y1, ...}, either winding.
    void convex(const float* xy, int n) {
        if (n < 3 || n > 8) return;
        float area2 = 0.0F;
        for (int i = 0; i < n; ++i) {
            const int j = (i + 1) % n;
            area2 += xy[2 * i] * xy[2 * j + 1] - xy[2 * j] * xy[2 * i + 1];
        }
        if (std::fabs(area2) < 1e-6F) return;
        const float s = area2 > 0.0F ? 1.0F : -1.0F;
        float enx[8];
        float eny[8];
        for (int i = 0; i < n; ++i) {  // outward normal of edge i -> i+1
            const int j = (i + 1) % n;
            const float dx = xy[2 * j] - xy[2 * i];
            const float dy = xy[2 * j + 1] - xy[2 * i + 1];
            const float len = std::sqrt(dx * dx + dy * dy);
            enx[i] = len > 1e-6F ? s * dy / len : 0.0F;
            eny[i] = len > 1e-6F ? -s * dx / len : 0.0F;
        }
        const float h = 0.5F * kTouchFeatherPx;
        float ox[8];
        float oy[8];
        for (int i = 0; i < n; ++i) {  // miter offset at vertex i, capped at 4x for sharp tips
            const int p = (i + n - 1) % n;
            float mx = 0.5F * (enx[p] + enx[i]);
            float my = 0.5F * (eny[p] + eny[i]);
            const float d2 = mx * mx + my * my;
            const float inv = d2 > 1e-6F ? std::min(1.0F / d2, 16.0F) : 0.0F;
            ox[i] = mx * inv * h;
            oy[i] = my * inv * h;
        }
        const std::int32_t core = vtx(xy[0] - ox[0], xy[1] - oy[0], a);
        for (int i = 1; i < n; ++i) (void)vtx(xy[2 * i] - ox[i], xy[2 * i + 1] - oy[i], a);
        const std::int32_t outer = vtx(xy[0] + ox[0], xy[1] + oy[0], 0.0F);
        for (int i = 1; i < n; ++i) (void)vtx(xy[2 * i] + ox[i], xy[2 * i + 1] + oy[i], 0.0F);
        fill_and_feather(core, outer, n);
    }

    // Line of `width` px from (x0, y0) to (x1, y1). The solid core keeps the full length so joints
    // of a polyline stay solid; the feather runs half a feather past each end.
    void stroke(float x0, float y0, float x1, float y1, float width) {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 1e-4F || width <= 0.0F) return;
        const float h = 0.5F * kTouchFeatherPx;
        const float ux = dx / len;
        const float uy = dy / len;
        const float half = 0.5F * width;
        const float hi = std::max(half - h, 0.0F);
        const float ho = half + h;
        const float alpha = width < kTouchFeatherPx ? a * (width / kTouchFeatherPx) : a;
        const float ex = ux * h;
        const float ey = uy * h;
        const std::int32_t core = vtx(x0 - uy * hi, y0 + ux * hi, alpha);
        (void)vtx(x1 - uy * hi, y1 + ux * hi, alpha);
        (void)vtx(x1 + uy * hi, y1 - ux * hi, alpha);
        (void)vtx(x0 + uy * hi, y0 - ux * hi, alpha);
        const std::int32_t outer = vtx(x0 - ex - uy * ho, y0 - ey + ux * ho, 0.0F);
        (void)vtx(x1 + ex - uy * ho, y1 + ey + ux * ho, 0.0F);
        (void)vtx(x1 + ex + uy * ho, y1 + ey - ux * ho, 0.0F);
        (void)vtx(x0 - ex + uy * ho, y0 - ey - ux * ho, 0.0F);
        fill_and_feather(core, outer, 4);
    }

    void disc(float cx, float cy, float radius) {
        if (radius <= 0.0F) return;
        const int n = touch_circle_segments(radius);
        const float h = 0.5F * kTouchFeatherPx;
        const float ri = std::max(radius - h, 0.0F);
        const float ro = radius + h;
        float cs[64];
        float sn[64];
        for (int i = 0; i < n; ++i) {
            const float t = (2.0F * kTouchPi * static_cast<float>(i)) / static_cast<float>(n);
            cs[i] = std::cos(t);
            sn[i] = std::sin(t);
        }
        const std::int32_t core = vtx(cx + cs[0] * ri, cy + sn[0] * ri, a);
        for (int i = 1; i < n; ++i) (void)vtx(cx + cs[i] * ri, cy + sn[i] * ri, a);
        const std::int32_t outer = vtx(cx + cs[0] * ro, cy + sn[0] * ro, 0.0F);
        for (int i = 1; i < n; ++i) (void)vtx(cx + cs[i] * ro, cy + sn[i] * ro, 0.0F);
        fill_and_feather(core, outer, n);
    }

    // Band between radii `r_in` and `r_out` from angle `a0` to `a1` (radians, a0 < a1): a closed
    // ring when `closed`, else an annular wedge whose two straight ends are feathered too.
    void band(float cx, float cy, float r_in, float r_out, float a0, float a1, bool closed) {
        if (r_out <= r_in) return;
        const float h = 0.5F * kTouchFeatherPx;
        float l1 = r_in + h;
        float l2 = r_out - h;
        float alpha = a;
        if (l2 < l1) {  // thinner than the feather: a single crest with the coverage as alpha
            l1 = l2 = 0.5F * (r_in + r_out);
            alpha = a * ((r_out - r_in) / kTouchFeatherPx);
        }
        const float rad[4] = {std::max(r_in - h, 0.0F), l1, l2, r_out + h};
        const float span = a1 - a0;
        const int full = touch_circle_segments(r_out);
        const int segs = std::max(closed ? 8 : 1,
                                  static_cast<int>(std::ceil(static_cast<float>(full) * span / (2.0F * kTouchPi))));
        const std::int32_t first = static_cast<std::int32_t>(frame.vertices.size() - base_vertex);
        // One column = the 4 radii at angle `t`, moved `shift` px along the tangent.
        auto column = [&](float t, float shift, float on) {
            const float c = std::cos(t);
            const float s = std::sin(t);
            const float tx = -s * shift;
            const float ty = c * shift;
            for (int k = 0; k < 4; ++k) {
                (void)vtx(cx + c * rad[k] + tx, cy + s * rad[k] + ty, (k == 1 || k == 2) ? alpha * on : 0.0F);
            }
        };
        int cols = 0;
        if (closed) {
            for (int i = 0; i < segs; ++i) column(a0 + span * static_cast<float>(i) / static_cast<float>(segs), 0.0F, 1.0F);
            cols = segs;
        } else {
            column(a0, -h, 0.0F);
            for (int i = 0; i <= segs; ++i) {
                const float shift = i == 0 ? h : (i == segs ? -h : 0.0F);
                column(a0 + span * static_cast<float>(i) / static_cast<float>(segs), shift, 1.0F);
            }
            column(a1, h, 0.0F);
            cols = segs + 3;
        }
        const int pairs = closed ? cols : cols - 1;
        for (int c = 0; c < pairs; ++c) {
            const std::int32_t c0 = first + c * 4;
            const std::int32_t c1 = first + ((c + 1) % cols) * 4;
            for (int k = 0; k < 3; ++k) {
                tri_idx(c0 + k, c0 + k + 1, c1 + k + 1);
                tri_idx(c0 + k, c1 + k + 1, c1 + k);
            }
        }
    }
};

namespace touch_icon_detail {

inline constexpr float kIconPi = kTouchPi;

// Icon strokes in normalized [-1, 1] coordinates (y+ downward, matching screen space) around
// (cx, cy) with radius r, drawn feathered through `pen`.
struct IconPen {
    FeatherPen pen;
    float cx = 0.0F;
    float cy = 0.0F;
    float r = 16.0F;
    float stroke = 2.4F;

    void tri(float x0, float y0, float x1, float y1, float x2, float y2) {
        const float xy[6] = {cx + x0 * r, cy + y0 * r, cx + x1 * r, cy + y1 * r, cx + x2 * r, cy + y2 * r};
        pen.convex(xy, 3);
    }

    void rect(float x0, float y0, float x1, float y1) {
        const float xy[8] = {cx + x0 * r, cy + y0 * r, cx + x1 * r, cy + y0 * r,
                             cx + x1 * r, cy + y1 * r, cx + x0 * r, cy + y1 * r};
        pen.convex(xy, 4);
    }

    void line(float x0, float y0, float x1, float y1, float width_scale = 1.0F) {
        pen.stroke(cx + x0 * r, cy + y0 * r, cx + x1 * r, cy + y1 * r, stroke * width_scale);
    }

    void dot(float nx, float ny, float rad_norm) {
        pen.disc(cx + nx * r, cy + ny * r, rad_norm * r);
    }

    void ring(float nx, float ny, float rad_norm, float width_scale = 1.0F) {
        const float half = 0.5F * stroke * width_scale;
        const float r_in = std::max(0.5F, rad_norm * r - half);
        pen.band(cx + nx * r, cy + ny * r, r_in, rad_norm * r + half, 0.0F, 2.0F * kIconPi, true);
    }

    void shield_outline(float scale = 1.0F) {
        const float s = scale;
        line(-0.58F * s, -0.65F * s, 0.58F * s, -0.65F * s);
        line(-0.58F * s, -0.65F * s, -0.52F * s, 0.12F * s);
        line(0.58F * s, -0.65F * s, 0.52F * s, 0.12F * s);
        line(-0.52F * s, 0.12F * s, 0.0F, 0.78F * s);
        line(0.52F * s, 0.12F * s, 0.0F, 0.78F * s);
    }

    void chevron(float cx_n, float cy_n, float dir_x, float dir_y, float size_n) {
        const float px = -dir_y;
        const float py = dir_x;
        const float tip_x = cx_n + dir_x * size_n;
        const float tip_y = cy_n + dir_y * size_n;
        const float bx = cx_n - dir_x * size_n * 0.45F;
        const float by = cy_n - dir_y * size_n * 0.45F;
        line(bx + px * size_n * 0.85F, by + py * size_n * 0.85F, tip_x, tip_y);
        line(bx - px * size_n * 0.85F, by - py * size_n * 0.85F, tip_x, tip_y);
    }
};

}  // namespace touch_icon_detail

// Emits a simplistic vector icon centered at `(cx, cy)` inside radius `icon_radius` into an
// open `GeometryFrame` batch (caller creates the `GeometryDrawCall` around vertices/indices).
inline void emit_touch_icon(GeometryFrame& frame,
                            std::size_t base_vertex,
                            TouchIconId icon,
                            float cx,
                            float cy,
                            float icon_radius,
                            float cr,
                            float cg,
                            float cb,
                            float ca) {
    if (icon == TouchIconId::none || icon_radius <= 1.0F || ca <= 0.01F) {
        return;
    }
    const float stroke = std::clamp(icon_radius * 0.14F, 1.8F, 5.2F);
    touch_icon_detail::IconPen p{{frame, base_vertex, cr, cg, cb, ca}, cx, cy, icon_radius, stroke};

    switch (icon) {
    case TouchIconId::sword:
        // Diagonal blade + crossguard + pommel.
        p.line(-0.55F, 0.55F, 0.62F, -0.62F, 1.25F);
        p.tri(0.48F, -0.68F, 0.74F, -0.74F, 0.68F, -0.48F);
        p.line(-0.42F, 0.08F, -0.08F, 0.42F, 1.15F);
        p.dot(-0.62F, 0.62F, 0.12F);
        break;
    case TouchIconId::shield:
        p.shield_outline(1.0F);
        p.line(0.0F, -0.45F, 0.0F, 0.50F, 0.8F);
        break;
    case TouchIconId::boot_kick:
        // Simple boot silhouette + forward strike lines.
        p.line(-0.50F, -0.55F, -0.22F, 0.25F, 1.25F);
        p.line(-0.22F, 0.25F, 0.42F, 0.32F, 1.35F);
        p.line(0.45F, -0.15F, 0.78F, -0.25F, 0.85F);
        p.line(0.50F, 0.10F, 0.82F, 0.10F, 0.85F);
        break;
    case TouchIconId::jump_arrow:
        p.line(0.0F, 0.58F, 0.0F, -0.58F, 1.15F);
        p.chevron(0.0F, -0.35F, 0.0F, -1.0F, 0.42F);
        p.line(-0.48F, 0.68F, 0.48F, 0.68F, 0.9F);
        break;
    case TouchIconId::hand_use:
        // Open palm ring + 4 short fingers (minimalist interact glyph).
        p.ring(0.0F, 0.22F, 0.36F, 1.0F);
        p.line(-0.30F, -0.12F, -0.34F, -0.52F, 0.95F);
        p.line(-0.10F, -0.18F, -0.10F, -0.68F, 0.95F);
        p.line(0.12F, -0.18F, 0.14F, -0.65F, 0.95F);
        p.line(0.32F, -0.06F, 0.40F, -0.46F, 0.95F);
        break;
    case TouchIconId::horse_mount:
        // Stirrup / saddle arch + upward arrow.
        p.line(-0.55F, 0.45F, 0.55F, 0.45F, 1.1F);
        p.line(-0.45F, 0.45F, -0.35F, -0.05F, 1.0F);
        p.line(0.45F, 0.45F, 0.35F, -0.05F, 1.0F);
        p.line(0.0F, 0.15F, 0.0F, -0.62F, 1.05F);
        p.chevron(0.0F, -0.45F, 0.0F, -1.0F, 0.34F);
        break;
    case TouchIconId::horse_dismount:
        // Saddle line + downward arrow.
        p.line(-0.55F, -0.48F, 0.55F, -0.48F, 1.1F);
        p.line(0.0F, -0.22F, 0.0F, 0.58F, 1.05F);
        p.chevron(0.0F, 0.40F, 0.0F, 1.0F, 0.36F);
        break;
    case TouchIconId::crosshair:
        p.ring(0.0F, 0.0F, 0.56F, 0.95F);
        p.line(0.0F, -0.82F, 0.0F, -0.34F, 0.9F);
        p.line(0.0F, 0.34F, 0.0F, 0.82F, 0.9F);
        p.line(-0.82F, 0.0F, -0.34F, 0.0F, 0.9F);
        p.line(0.34F, 0.0F, 0.82F, 0.0F, 0.9F);
        p.dot(0.0F, 0.0F, 0.10F);
        break;
    case TouchIconId::switch_weapon:
        // Two opposite curved/diagonal cycle arrows around a short blade.
        p.line(-0.45F, -0.42F, 0.45F, -0.42F, 1.0F);
        p.chevron(0.35F, -0.42F, 1.0F, 0.0F, 0.25F);
        p.line(0.45F, 0.42F, -0.45F, 0.42F, 1.0F);
        p.chevron(-0.35F, 0.42F, -1.0F, 0.0F, 0.25F);
        p.line(-0.22F, 0.18F, 0.22F, -0.18F, 0.95F);
        break;
    case TouchIconId::next_shield:
        p.shield_outline(0.75F);
        p.chevron(0.55F, 0.0F, 1.0F, 0.0F, 0.28F);
        break;
    case TouchIconId::weapon_mode:
        // Double-ended spear/toggle glyph.
        p.line(-0.60F, 0.60F, 0.60F, -0.60F, 1.1F);
        p.chevron(0.45F, -0.45F, 0.707F, -0.707F, 0.30F);
        p.chevron(-0.45F, 0.45F, -0.707F, 0.707F, 0.30F);
        break;
    case TouchIconId::crouch:
        // Downward knee/body silhouette.
        p.dot(0.0F, -0.48F, 0.18F);
        p.line(0.0F, -0.22F, -0.28F, 0.22F, 1.15F);
        p.line(-0.28F, 0.22F, 0.38F, 0.22F, 1.15F);
        p.line(0.38F, 0.22F, 0.38F, 0.62F, 1.15F);
        p.line(-0.55F, 0.68F, 0.55F, 0.68F, 0.85F);
        break;
    case TouchIconId::drop_item:
        p.line(0.0F, -0.62F, 0.0F, 0.26F, 1.05F);
        p.chevron(0.0F, 0.14F, 0.0F, 1.0F, 0.34F);
        p.line(-0.56F, 0.58F, 0.56F, 0.58F, 1.05F);
        p.line(-0.56F, 0.36F, -0.56F, 0.58F, 1.0F);
        p.line(0.56F, 0.36F, 0.56F, 0.58F, 1.0F);
        break;
    case TouchIconId::eye_cam:
        p.line(-0.72F, 0.0F, 0.0F, -0.46F, 1.0F);
        p.line(0.0F, -0.46F, 0.72F, 0.0F, 1.0F);
        p.line(-0.72F, 0.0F, 0.0F, 0.46F, 1.0F);
        p.line(0.0F, 0.46F, 0.72F, 0.0F, 1.0F);
        p.dot(0.0F, 0.0F, 0.22F);
        break;
    case TouchIconId::door_exit:
        p.line(-0.48F, -0.62F, 0.18F, -0.62F, 1.0F);
        p.line(-0.48F, -0.62F, -0.48F, 0.62F, 1.0F);
        p.line(-0.48F, 0.62F, 0.18F, 0.62F, 1.0F);
        p.line(-0.08F, 0.0F, 0.68F, 0.0F, 1.1F);
        p.chevron(0.52F, 0.0F, 1.0F, 0.0F, 0.32F);
        break;
    case TouchIconId::pause_bars:
        p.rect(-0.38F, -0.52F, -0.12F, 0.52F);
        p.rect(0.12F, -0.52F, 0.38F, 0.52F);
        break;
    case TouchIconId::banner_orders:
        p.line(-0.45F, -0.68F, -0.45F, 0.70F, 1.1F);
        p.line(-0.45F, -0.60F, 0.55F, -0.32F, 1.05F);
        p.line(0.55F, -0.32F, -0.45F, 0.05F, 1.05F);
        break;
    case TouchIconId::orders_more:
        p.dot(-0.48F, 0.0F, 0.15F);
        p.dot(0.0F, 0.0F, 0.15F);
        p.dot(0.48F, 0.0F, 0.15F);
        break;
    case TouchIconId::arrow_up:
        p.chevron(0.0F, -0.08F, 0.0F, -1.0F, 0.52F);
        break;
    case TouchIconId::arrow_down:
        p.chevron(0.0F, 0.08F, 0.0F, 1.0F, 0.52F);
        break;
    case TouchIconId::arrow_left:
        p.chevron(-0.08F, 0.0F, -1.0F, 0.0F, 0.52F);
        break;
    case TouchIconId::arrow_right:
        p.chevron(0.08F, 0.0F, 1.0F, 0.0F, 0.52F);
        break;
    case TouchIconId::check_select:
        p.line(-0.52F, 0.06F, -0.14F, 0.48F, 1.2F);
        p.line(-0.14F, 0.48F, 0.60F, -0.45F, 1.2F);
        break;
    case TouchIconId::compass_look:
        p.ring(0.0F, 0.0F, 0.62F, 0.95F);
        p.tri(0.0F, -0.48F, -0.18F, 0.04F, 0.18F, 0.04F);
        p.line(-0.14F, 0.06F, 0.0F, 0.46F, 0.85F);
        p.line(0.14F, 0.06F, 0.0F, 0.46F, 0.85F);
        break;
    case TouchIconId::fast_forward:
        p.tri(-0.62F, -0.45F, 0.04F, 0.0F, -0.62F, 0.45F);
        p.tri(0.02F, -0.45F, 0.68F, 0.0F, 0.02F, 0.45F);
        break;
    case TouchIconId::map_home:
        p.line(-0.60F, 0.02F, 0.0F, -0.58F, 1.1F);
        p.line(0.0F, -0.58F, 0.60F, 0.02F, 1.1F);
        p.line(-0.42F, 0.02F, -0.42F, 0.58F, 1.0F);
        p.line(0.42F, 0.02F, 0.42F, 0.58F, 1.0F);
        p.line(-0.42F, 0.58F, 0.42F, 0.58F, 1.0F);
        break;
    case TouchIconId::map_follow:
        p.ring(0.0F, 0.0F, 0.45F, 1.0F);
        p.dot(0.0F, 0.0F, 0.16F);
        p.chevron(0.0F, -0.68F, 0.0F, -1.0F, 0.22F);
        break;
    case TouchIconId::hourglass:
        p.line(-0.46F, -0.60F, 0.46F, -0.60F, 1.1F);
        p.line(-0.46F, 0.60F, 0.46F, 0.60F, 1.1F);
        p.line(-0.38F, -0.60F, 0.38F, 0.60F, 0.95F);
        p.line(0.38F, -0.60F, -0.38F, 0.60F, 0.95F);
        break;
    case TouchIconId::stack_all:
        p.line(-0.55F, -0.38F, 0.55F, -0.38F, 1.05F);
        p.line(-0.55F, 0.0F, 0.55F, 0.0F, 1.05F);
        p.line(-0.55F, 0.38F, 0.55F, 0.38F, 1.05F);
        p.chevron(0.45F, 0.0F, 1.0F, 0.0F, 0.28F);
        break;
    case TouchIconId::give_all:
        p.line(-0.55F, -0.38F, 0.55F, -0.38F, 1.05F);
        p.line(-0.55F, 0.0F, 0.55F, 0.0F, 1.05F);
        p.line(-0.55F, 0.38F, 0.55F, 0.38F, 1.05F);
        p.chevron(-0.45F, 0.0F, -1.0F, 0.0F, 0.28F);
        break;
    case TouchIconId::ten_badge:
        // Crisp minimalist "10" glyph.
        p.line(-0.42F, -0.45F, -0.42F, 0.48F, 1.15F);
        p.line(-0.56F, -0.28F, -0.42F, -0.45F, 0.95F);
        p.ring(0.24F, 0.0F, 0.38F, 1.05F);
        break;
    case TouchIconId::cancel_x:
        p.line(-0.48F, -0.48F, 0.48F, 0.48F, 1.2F);
        p.line(0.48F, -0.48F, -0.48F, 0.48F, 1.2F);
        break;
    case TouchIconId::keyboard:
        p.line(-0.68F, -0.38F, 0.68F, -0.38F, 0.95F);
        p.line(-0.68F, 0.40F, 0.68F, 0.40F, 0.95F);
        p.line(-0.68F, -0.38F, -0.68F, 0.40F, 0.95F);
        p.line(0.68F, -0.38F, 0.68F, 0.40F, 0.95F);
        p.dot(-0.38F, -0.10F, 0.08F);
        p.dot(0.0F, -0.10F, 0.08F);
        p.dot(0.38F, -0.10F, 0.08F);
        p.line(-0.34F, 0.18F, 0.34F, 0.18F, 0.9F);
        break;
    case TouchIconId::chat_bubble:
        p.line(-0.60F, -0.45F, 0.60F, -0.45F, 0.95F);
        p.line(0.60F, -0.45F, 0.60F, 0.28F, 0.95F);
        p.line(0.60F, 0.28F, -0.10F, 0.28F, 0.95F);
        p.line(-0.10F, 0.28F, -0.48F, 0.60F, 0.95F);
        p.line(-0.48F, 0.60F, -0.40F, 0.28F, 0.95F);
        p.line(-0.40F, 0.28F, -0.60F, 0.28F, 0.95F);
        p.line(-0.60F, 0.28F, -0.60F, -0.45F, 0.95F);
        break;
    // ---- Mod-specific simplistic icons ----
    case TouchIconId::spell_spark:
        // 4-point arcane star + inner diamond.
        p.tri(0.0F, -0.78F, -0.16F, 0.0F, 0.16F, 0.0F);
        p.tri(0.0F, 0.78F, -0.16F, 0.0F, 0.16F, 0.0F);
        p.tri(-0.78F, 0.0F, 0.0F, -0.16F, 0.0F, 0.16F);
        p.tri(0.78F, 0.0F, 0.0F, -0.16F, 0.0F, 0.16F);
        break;
    case TouchIconId::sun_blessing:
        // Radiant sun / faith glyph.
        p.ring(0.0F, 0.0F, 0.32F, 1.0F);
        for (int i = 0; i < 8; ++i) {
            const float a = static_cast<float>(i) * (touch_icon_detail::kIconPi * 0.25F);
            p.line(std::cos(a) * 0.48F, std::sin(a) * 0.48F, std::cos(a) * 0.76F, std::sin(a) * 0.76F, 0.9F);
        }
        break;
    case TouchIconId::horse_whistle:
        // Minimalist horse-head silhouette + two sound waves.
        p.line(-0.45F, 0.55F, -0.25F, -0.35F, 1.25F);
        p.line(-0.25F, -0.35F, 0.15F, -0.10F, 1.2F);
        p.line(-0.25F, -0.35F, -0.35F, -0.62F, 1.0F);
        p.line(0.32F, -0.38F, 0.56F, -0.52F, 0.85F);
        p.line(0.38F, -0.08F, 0.68F, -0.10F, 0.85F);
        p.line(0.34F, 0.20F, 0.58F, 0.30F, 0.85F);
        break;
    case TouchIconId::spear_brace:
        // Angled braced polearm anchored on the ground.
        p.line(-0.55F, 0.58F, 0.58F, -0.55F, 1.15F);
        p.tri(0.38F, -0.62F, 0.72F, -0.72F, 0.62F, -0.38F);
        p.line(-0.70F, 0.62F, 0.18F, 0.62F, 1.0F);
        break;
    case TouchIconId::shield_bash:
        p.shield_outline(0.72F);
        p.line(0.46F, -0.30F, 0.76F, -0.45F, 0.95F);
        p.line(0.50F, 0.0F, 0.82F, 0.0F, 0.95F);
        p.line(0.46F, 0.30F, 0.76F, 0.45F, 0.95F);
        break;
    case TouchIconId::war_horn:
        // Curved war horn + shout rays.
        p.line(-0.62F, 0.32F, 0.15F, -0.15F, 1.0F);
        p.tri(0.05F, -0.18F, 0.58F, -0.58F, 0.58F, 0.22F);
        p.line(-0.62F, 0.32F, -0.40F, 0.54F, 1.0F);
        break;
    case TouchIconId::formation_wall:
        // Three interlocking shields side-by-side.
        p.rect(-0.68F, -0.38F, -0.28F, 0.42F);
        p.rect(-0.18F, -0.48F, 0.18F, 0.48F);
        p.rect(0.28F, -0.38F, 0.68F, 0.42F);
        break;
    case TouchIconId::sprint_dash:
        // Forward double-chevron + speed streaks.
        p.chevron(-0.15F, 0.0F, 1.0F, 0.0F, 0.42F);
        p.chevron(0.32F, 0.0F, 1.0F, 0.0F, 0.42F);
        p.line(-0.72F, -0.28F, -0.38F, -0.28F, 0.9F);
        p.line(-0.72F, 0.28F, -0.38F, 0.28F, 0.9F);
        break;
    case TouchIconId::volley_arrows:
        // Three parallel diagonal arrows.
        for (float off : {-0.34F, 0.0F, 0.34F}) {
            p.line(-0.48F + off * 0.5F, 0.48F + off * 0.5F, 0.48F + off * 0.5F, -0.48F + off * 0.5F, 0.85F);
            p.chevron(0.36F + off * 0.5F, -0.36F + off * 0.5F, 0.707F, -0.707F, 0.18F);
        }
        break;
    case TouchIconId::helm_anchor:
        // Ship helm / anchor cross.
        p.ring(0.0F, -0.46F, 0.16F, 0.9F);
        p.line(0.0F, -0.28F, 0.0F, 0.62F, 1.1F);
        p.line(-0.40F, -0.08F, 0.40F, -0.08F, 1.0F);
        p.line(-0.52F, 0.28F, 0.0F, 0.65F, 1.05F);
        p.line(0.52F, 0.28F, 0.0F, 0.65F, 1.05F);
        break;
    case TouchIconId::tactical_map:
        // Folded 3-panel map.
        p.line(-0.62F, -0.46F, -0.20F, -0.58F, 0.95F);
        p.line(-0.20F, -0.58F, 0.22F, -0.42F, 0.95F);
        p.line(0.22F, -0.42F, 0.62F, -0.56F, 0.95F);
        p.line(-0.62F, 0.54F, -0.20F, 0.42F, 0.95F);
        p.line(-0.20F, 0.42F, 0.22F, 0.58F, 0.95F);
        p.line(0.22F, 0.58F, 0.62F, 0.44F, 0.95F);
        p.line(-0.62F, -0.46F, -0.62F, 0.54F, 0.95F);
        p.line(-0.20F, -0.58F, -0.20F, 0.42F, 0.8F);
        p.line(0.22F, -0.42F, 0.22F, 0.58F, 0.8F);
        p.line(0.62F, -0.56F, 0.62F, 0.44F, 0.95F);
        break;
    case TouchIconId::heal_cross:
        p.rect(-0.18F, -0.60F, 0.18F, 0.60F);
        p.rect(-0.60F, -0.18F, 0.60F, 0.18F);
        break;
    case TouchIconId::flask_potion:
        p.line(-0.20F, -0.64F, 0.20F, -0.64F, 1.05F);
        p.line(-0.14F, -0.64F, -0.14F, -0.26F, 0.95F);
        p.line(0.14F, -0.64F, 0.14F, -0.26F, 0.95F);
        p.line(-0.14F, -0.26F, -0.52F, 0.42F, 1.0F);
        p.line(0.14F, -0.26F, 0.52F, 0.42F, 1.0F);
        p.line(-0.52F, 0.42F, -0.38F, 0.62F, 1.0F);
        p.line(0.52F, 0.42F, 0.38F, 0.62F, 1.0F);
        p.line(-0.38F, 0.62F, 0.38F, 0.62F, 1.0F);
        break;
    case TouchIconId::skull_necro:
        p.ring(0.0F, -0.14F, 0.46F, 1.0F);
        p.dot(-0.18F, -0.16F, 0.11F);
        p.dot(0.18F, -0.16F, 0.11F);
        p.line(-0.22F, 0.34F, -0.22F, 0.60F, 0.95F);
        p.line(0.0F, 0.34F, 0.0F, 0.60F, 0.95F);
        p.line(0.22F, 0.34F, 0.22F, 0.60F, 0.95F);
        break;
    case TouchIconId::book_grimoire:
        p.line(-0.58F, -0.52F, 0.0F, -0.38F, 1.0F);
        p.line(0.58F, -0.52F, 0.0F, -0.38F, 1.0F);
        p.line(-0.58F, 0.48F, 0.0F, 0.62F, 1.0F);
        p.line(0.58F, 0.48F, 0.0F, 0.62F, 1.0F);
        p.line(-0.58F, -0.52F, -0.58F, 0.48F, 1.0F);
        p.line(0.58F, -0.52F, 0.58F, 0.48F, 1.0F);
        p.line(0.0F, -0.38F, 0.0F, 0.62F, 0.9F);
        break;
    case TouchIconId::yin_yang:
        p.ring(0.0F, 0.0F, 0.62F, 1.0F);
        p.line(0.0F, -0.60F, 0.16F, -0.18F, 0.9F);
        p.line(0.16F, -0.18F, -0.16F, 0.18F, 0.9F);
        p.line(-0.16F, 0.18F, 0.0F, 0.60F, 0.9F);
        p.dot(0.0F, -0.30F, 0.10F);
        p.dot(0.0F, 0.30F, 0.10F);
        break;
    case TouchIconId::flame_aura:
        p.tri(0.0F, -0.74F, -0.46F, 0.22F, 0.46F, 0.22F);
        p.tri(-0.46F, 0.22F, 0.46F, 0.22F, 0.0F, 0.68F);
        break;
    case TouchIconId::eye_insight:
        p.line(-0.70F, 0.0F, 0.0F, -0.44F, 0.95F);
        p.line(0.0F, -0.44F, 0.70F, 0.0F, 0.95F);
        p.line(-0.70F, 0.0F, 0.0F, 0.44F, 0.95F);
        p.line(0.0F, 0.44F, 0.70F, 0.0F, 0.95F);
        p.ring(0.0F, 0.0F, 0.20F, 0.9F);
        p.line(0.0F, -0.74F, 0.0F, -0.54F, 0.85F);
        break;
    case TouchIconId::fist_martial:
        p.rect(-0.46F, -0.40F, 0.46F, 0.28F);
        p.rect(-0.28F, 0.28F, 0.28F, 0.62F);
        break;
    case TouchIconId::horse_rear:
        p.line(-0.45F, 0.52F, 0.15F, -0.48F, 1.2F);
        p.line(0.15F, -0.48F, 0.55F, -0.22F, 1.1F);
        p.line(-0.62F, 0.62F, 0.62F, 0.62F, 1.0F);
        break;
    // ---- General extra icons ----
    case TouchIconId::star:
        for (int i = 0; i < 5; ++i) {
            const float a0 = -touch_icon_detail::kIconPi * 0.5F + static_cast<float>(i) * (2.0F * touch_icon_detail::kIconPi / 5.0F);
            const float a1 = a0 + (2.0F * touch_icon_detail::kIconPi / 5.0F) * 2.0F;
            p.line(std::cos(a0) * 0.68F, std::sin(a0) * 0.68F, std::cos(a1) * 0.68F, std::sin(a1) * 0.68F, 0.95F);
        }
        break;
    case TouchIconId::crown:
        p.line(-0.60F, 0.44F, 0.60F, 0.44F, 1.1F);
        p.line(-0.60F, 0.44F, -0.60F, -0.34F, 1.0F);
        p.line(0.60F, 0.44F, 0.60F, -0.34F, 1.0F);
        p.line(-0.60F, -0.34F, -0.22F, 0.04F, 1.0F);
        p.line(-0.22F, 0.04F, 0.0F, -0.50F, 1.0F);
        p.line(0.0F, -0.50F, 0.22F, 0.04F, 1.0F);
        p.line(0.22F, 0.04F, 0.60F, -0.34F, 1.0F);
        break;
    case TouchIconId::tower:
        p.line(-0.38F, -0.56F, -0.38F, 0.62F, 1.05F);
        p.line(0.38F, -0.56F, 0.38F, 0.62F, 1.05F);
        p.line(-0.46F, 0.62F, 0.46F, 0.62F, 1.1F);
        p.line(-0.44F, -0.56F, 0.44F, -0.56F, 1.05F);
        p.rect(-0.14F, 0.16F, 0.14F, 0.62F);
        break;
    case TouchIconId::torch:
        p.line(0.0F, -0.10F, 0.0F, 0.68F, 1.15F);
        p.tri(0.0F, -0.72F, -0.28F, -0.14F, 0.28F, -0.14F);
        break;
    case TouchIconId::purse:
        p.ring(0.0F, 0.20F, 0.42F, 1.05F);
        p.line(-0.24F, -0.26F, 0.24F, -0.26F, 1.05F);
        p.line(-0.18F, -0.26F, -0.28F, -0.54F, 0.95F);
        p.line(0.18F, -0.26F, 0.28F, -0.54F, 0.95F);
        break;
    case TouchIconId::scroll:
        p.line(-0.44F, -0.56F, 0.44F, -0.56F, 1.05F);
        p.line(-0.44F, 0.56F, 0.44F, 0.56F, 1.05F);
        p.line(-0.44F, -0.56F, -0.44F, 0.56F, 0.95F);
        p.line(0.44F, -0.56F, 0.44F, 0.56F, 0.95F);
        p.line(-0.24F, -0.20F, 0.24F, -0.20F, 0.85F);
        p.line(-0.24F, 0.14F, 0.24F, 0.14F, 0.85F);
        break;
    case TouchIconId::tent:
        p.line(-0.64F, 0.54F, 0.0F, -0.56F, 1.1F);
        p.line(0.0F, -0.56F, 0.64F, 0.54F, 1.1F);
        p.line(-0.64F, 0.54F, 0.64F, 0.54F, 1.05F);
        p.line(0.0F, -0.02F, 0.0F, 0.54F, 0.95F);
        break;
    case TouchIconId::key_item:
        p.ring(-0.34F, 0.0F, 0.28F, 1.0F);
        p.line(-0.04F, 0.0F, 0.64F, 0.0F, 1.05F);
        p.line(0.38F, 0.0F, 0.38F, 0.26F, 1.0F);
        p.line(0.58F, 0.0F, 0.58F, 0.26F, 1.0F);
        break;
    case TouchIconId::heart:
        p.tri(-0.56F, -0.10F, 0.56F, -0.10F, 0.0F, 0.64F);
        p.dot(-0.28F, -0.20F, 0.30F);
        p.dot(0.28F, -0.20F, 0.30F);
        break;
    case TouchIconId::bell:
        p.line(-0.50F, 0.34F, 0.50F, 0.34F, 1.1F);
        p.line(-0.42F, 0.34F, -0.26F, -0.44F, 1.0F);
        p.line(0.42F, 0.34F, 0.26F, -0.44F, 1.0F);
        p.line(-0.26F, -0.44F, 0.26F, -0.44F, 1.0F);
        p.dot(0.0F, 0.56F, 0.12F);
        break;
    case TouchIconId::lightning:
        p.line(0.18F, -0.68F, -0.28F, 0.04F, 1.15F);
        p.line(-0.28F, 0.04F, 0.22F, 0.04F, 1.15F);
        p.line(0.22F, 0.04F, -0.18F, 0.68F, 1.15F);
        break;
    case TouchIconId::bag:
        p.line(-0.46F, -0.24F, 0.46F, -0.24F, 1.0F);
        p.line(-0.52F, 0.56F, 0.52F, 0.56F, 1.0F);
        p.line(-0.46F, -0.24F, -0.52F, 0.56F, 1.0F);
        p.line(0.46F, -0.24F, 0.52F, 0.56F, 1.0F);
        p.line(-0.24F, -0.24F, -0.24F, -0.52F, 0.95F);
        p.line(0.24F, -0.24F, 0.24F, -0.52F, 0.95F);
        p.line(-0.24F, -0.52F, 0.24F, -0.52F, 0.95F);
        break;
    case TouchIconId::target_flag:
        p.line(-0.34F, -0.64F, -0.34F, 0.64F, 1.1F);
        p.tri(-0.34F, -0.60F, 0.56F, -0.28F, -0.34F, 0.04F);
        p.line(-0.56F, 0.64F, 0.08F, 0.64F, 0.95F);
        break;
    // ---- Cheat menu icons ----
    case TouchIconId::cheat_menu:
        p.line(-0.56F, 0.44F, 0.56F, 0.44F, 1.05F);
        p.line(-0.56F, 0.44F, -0.48F, -0.22F, 1.0F);
        p.line(0.56F, 0.44F, 0.48F, -0.22F, 1.0F);
        p.line(-0.48F, -0.22F, -0.18F, 0.08F, 1.0F);
        p.line(-0.18F, 0.08F, 0.0F, -0.44F, 1.0F);
        p.line(0.0F, -0.44F, 0.18F, 0.08F, 1.0F);
        p.line(0.18F, 0.08F, 0.48F, -0.22F, 1.0F);
        p.dot(0.0F, -0.66F, 0.10F);
        break;
    case TouchIconId::cheat_heal:
        p.ring(0.0F, 0.0F, 0.62F, 0.9F);
        p.rect(-0.14F, -0.38F, 0.14F, 0.38F);
        p.rect(-0.38F, -0.14F, 0.38F, 0.14F);
        break;
    case TouchIconId::cheat_heal_horse:
        p.line(-0.54F, 0.50F, -0.34F, -0.34F, 1.2F);
        p.line(-0.34F, -0.34F, 0.02F, -0.12F, 1.15F);
        p.line(-0.34F, -0.34F, -0.42F, -0.60F, 0.95F);
        p.rect(0.28F, -0.34F, 0.46F, 0.26F);
        p.rect(0.08F, -0.14F, 0.66F, 0.06F);
        break;
    case TouchIconId::cheat_ko_one:
        p.ring(0.0F, 0.0F, 0.58F, 0.9F);
        p.line(0.14F, -0.42F, -0.16F, 0.04F, 1.05F);
        p.line(-0.16F, 0.04F, 0.14F, 0.04F, 1.05F);
        p.line(0.14F, 0.04F, -0.14F, 0.44F, 1.05F);
        break;
    case TouchIconId::cheat_ko_all:
        p.line(-0.14F, -0.64F, -0.46F, 0.02F, 1.05F);
        p.line(-0.46F, 0.02F, -0.14F, 0.02F, 1.05F);
        p.line(-0.14F, 0.02F, -0.44F, 0.64F, 1.05F);
        p.line(0.46F, -0.64F, 0.14F, 0.02F, 1.05F);
        p.line(0.14F, 0.02F, 0.46F, 0.02F, 1.05F);
        p.line(0.46F, 0.02F, 0.16F, 0.64F, 1.05F);
        break;
    case TouchIconId::cheat_slowmo:
        p.ring(0.0F, 0.0F, 0.62F, 0.95F);
        p.line(0.0F, 0.0F, 0.0F, -0.42F, 1.05F);
        p.line(0.0F, 0.0F, 0.34F, 0.22F, 1.05F);
        p.dot(0.0F, 0.0F, 0.10F);
        break;
    case TouchIconId::cheat_ai_ctrl:
        p.line(-0.48F, -0.34F, 0.48F, -0.34F, 1.0F);
        p.line(-0.48F, 0.44F, 0.48F, 0.44F, 1.0F);
        p.line(-0.48F, -0.34F, -0.48F, 0.44F, 1.0F);
        p.line(0.48F, -0.34F, 0.48F, 0.44F, 1.0F);
        p.line(0.0F, -0.34F, 0.0F, -0.62F, 0.95F);
        p.dot(0.0F, -0.66F, 0.10F);
        p.dot(-0.20F, 0.04F, 0.10F);
        p.dot(0.20F, 0.04F, 0.10F);
        break;
    case TouchIconId::cheat_teleport:
        p.ring(0.0F, -0.22F, 0.30F, 1.0F);
        p.tri(-0.26F, -0.02F, 0.26F, -0.02F, 0.0F, 0.48F);
        p.line(-0.56F, 0.60F, 0.56F, 0.60F, 0.95F);
        break;
    case TouchIconId::cheat_reveal_map:
        p.line(-0.62F, 0.0F, 0.0F, -0.36F, 0.95F);
        p.line(0.0F, -0.36F, 0.62F, 0.0F, 0.95F);
        p.line(-0.62F, 0.0F, 0.0F, 0.36F, 0.95F);
        p.line(0.0F, 0.36F, 0.62F, 0.0F, 0.95F);
        p.dot(0.0F, 0.0F, 0.16F);
        p.line(0.0F, -0.72F, 0.0F, -0.50F, 0.9F);
        p.line(0.0F, 0.50F, 0.0F, 0.72F, 0.9F);
        break;
    case TouchIconId::cheat_gold:
        p.ring(-0.14F, 0.06F, 0.46F, 1.0F);
        p.line(-0.14F, -0.18F, -0.14F, 0.30F, 0.95F);
        p.rect(0.42F, -0.62F, 0.56F, -0.22F);
        p.rect(0.29F, -0.49F, 0.69F, -0.35F);
        break;
    case TouchIconId::cheat_xp:
        p.chevron(-0.14F, -0.24F, 0.0F, -1.0F, 0.34F);
        p.chevron(-0.14F, 0.24F, 0.0F, -1.0F, 0.34F);
        p.rect(0.44F, -0.46F, 0.58F, -0.06F);
        p.rect(0.31F, -0.33F, 0.71F, -0.19F);
        break;
    case TouchIconId::cheat_console:
        p.chevron(-0.22F, 0.0F, 1.0F, 0.0F, 0.36F);
        p.line(0.10F, 0.34F, 0.62F, 0.34F, 1.15F);
        break;
    case TouchIconId::none:
    case TouchIconId::count_:
    default:
        break;
    }
}

[[nodiscard]] inline TouchIconId touch_icon_from_name(std::string_view name) noexcept {
    if (name.empty() || name == "none") return TouchIconId::none;
    for (int i = 1; i < static_cast<int>(TouchIconId::count_); ++i) {
        const auto id = static_cast<TouchIconId>(i);
        if (touch_icon_name(id) == name) return id;
    }
    // Defensive aliases matching enum spellings for backwards compatibility with saved layouts.
    if (name == "jump_arrow") return TouchIconId::jump_arrow;
    if (name == "boot_kick") return TouchIconId::boot_kick;
    if (name == "hand_use") return TouchIconId::hand_use;
    if (name == "horse_mount") return TouchIconId::horse_mount;
    if (name == "horse_dismount") return TouchIconId::horse_dismount;
    if (name == "crosshair") return TouchIconId::crosshair;
    if (name == "switch_weapon") return TouchIconId::switch_weapon;
    if (name == "drop_item") return TouchIconId::drop_item;
    if (name == "eye_cam") return TouchIconId::eye_cam;
    if (name == "banner_orders") return TouchIconId::banner_orders;
    if (name == "pause_bars") return TouchIconId::pause_bars;
    if (name == "hourglass") return TouchIconId::hourglass;
    if (name == "fast_forward") return TouchIconId::fast_forward;
    if (name == "compass_look") return TouchIconId::compass_look;
    if (name == "ten_badge") return TouchIconId::ten_badge;
    if (name == "spell_spark") return TouchIconId::spell_spark;
    if (name == "flask_potion") return TouchIconId::flask_potion;
    if (name == "war_horn") return TouchIconId::war_horn;
    return TouchIconId::none;
}

// Compact procedural vector stroke font (uppercase ASCII A-Z, 0-9, +, -, /, .) with feathered
// (anti-aliased) strokes for small radial-wheel labels and optional button names inside the single Vulkan touch overlay draw call.
inline void emit_touch_label(GeometryFrame& frame,
                             std::size_t base_vtx,
                             std::string_view text,
                             float cx,
                             float cy,
                             float char_h,
                             float r,
                             float g,
                             float b,
                             float a) {
    if (text.empty() || char_h < 4.0F || a <= 0.01F) return;
    const std::size_t n = std::min<std::size_t>(text.size(), 14U);
    const float cw = char_h * 0.56F;
    const float gap = char_h * 0.22F;
    const float total_w = static_cast<float>(n) * cw + static_cast<float>(n > 0 ? n - 1U : 0U) * gap;
    const float stroke = std::max(1.6F, char_h * 0.16F);  // feathered, so it can be heavier
    const float x_start = cx - total_w * 0.5F;
    const float y_top = cy - char_h * 0.5F;

    FeatherPen pen{frame, base_vtx, r, g, b, a};
    auto seg = [&](float x0, float y0, float x1, float y1) { pen.stroke(x0, y0, x1, y1, stroke); };

    // Normalized [0..1] x [0..1] strokes per glyph.
    for (std::size_t i = 0U; i < n; ++i) {
        char ch = text[i];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        const float ox = x_start + static_cast<float>(i) * (cw + gap);
        auto L = [&](float u0, float v0, float u1, float v1) {
            seg(ox + u0 * cw, y_top + v0 * char_h, ox + u1 * cw, y_top + v1 * char_h);
        };
        switch (ch) {
        case 'A': L(0, 1, 0.5F, 0); L(0.5F, 0, 1, 1); L(0.2F, 0.65F, 0.8F, 0.65F); break;
        case 'B': L(0, 0, 0, 1); L(0, 0, 0.75F, 0); L(0.75F, 0, 0.9F, 0.22F); L(0.9F, 0.22F, 0.75F, 0.48F);
                  L(0, 0.48F, 0.8F, 0.48F); L(0.8F, 0.48F, 1, 0.72F); L(1, 0.72F, 0.8F, 1); L(0, 1, 0.8F, 1); break;
        case 'C': L(1, 0.15F, 0.75F, 0); L(0.75F, 0, 0.2F, 0); L(0.2F, 0, 0, 0.2F); L(0, 0.2F, 0, 0.8F);
                  L(0, 0.8F, 0.2F, 1); L(0.2F, 1, 0.75F, 1); L(0.75F, 1, 1, 0.85F); break;
        case 'D': L(0, 0, 0, 1); L(0, 0, 0.65F, 0); L(0.65F, 0, 1, 0.28F); L(1, 0.28F, 1, 0.72F);
                  L(1, 0.72F, 0.65F, 1); L(0.65F, 1, 0, 1); break;
        case 'E': L(0, 0, 0, 1); L(0, 0, 1, 0); L(0, 0.5F, 0.8F, 0.5F); L(0, 1, 1, 1); break;
        case 'F': L(0, 0, 0, 1); L(0, 0, 1, 0); L(0, 0.5F, 0.8F, 0.5F); break;
        case 'G': L(1, 0.15F, 0.7F, 0); L(0.7F, 0, 0.2F, 0); L(0.2F, 0, 0, 0.2F); L(0, 0.2F, 0, 0.8F);
                  L(0, 0.8F, 0.2F, 1); L(0.2F, 1, 0.85F, 1); L(0.85F, 1, 1, 0.8F); L(1, 0.8F, 1, 0.52F); L(0.55F, 0.52F, 1, 0.52F); break;
        case 'H': L(0, 0, 0, 1); L(1, 0, 1, 1); L(0, 0.5F, 1, 0.5F); break;
        case 'I': L(0.5F, 0, 0.5F, 1); L(0.15F, 0, 0.85F, 0); L(0.15F, 1, 0.85F, 1); break;
        case 'J': L(0.85F, 0, 0.85F, 0.8F); L(0.85F, 0.8F, 0.6F, 1); L(0.6F, 1, 0.2F, 1); L(0.2F, 1, 0, 0.75F); break;
        case 'K': L(0, 0, 0, 1); L(1, 0, 0, 0.52F); L(0.25F, 0.42F, 1, 1); break;
        case 'L': L(0, 0, 0, 1); L(0, 1, 1, 1); break;
        case 'M': L(0, 1, 0, 0); L(0, 0, 0.5F, 0.55F); L(0.5F, 0.55F, 1, 0); L(1, 0, 1, 1); break;
        case 'N': L(0, 1, 0, 0); L(0, 0, 1, 1); L(1, 1, 1, 0); break;
        case 'O': L(0.2F, 0, 0.8F, 0); L(0.8F, 0, 1, 0.2F); L(1, 0.2F, 1, 0.8F); L(1, 0.8F, 0.8F, 1);
                  L(0.8F, 1, 0.2F, 1); L(0.2F, 1, 0, 0.8F); L(0, 0.8F, 0, 0.2F); L(0, 0.2F, 0.2F, 0); break;
        case 'P': L(0, 0, 0, 1); L(0, 0, 0.8F, 0); L(0.8F, 0, 1, 0.22F); L(1, 0.22F, 0.8F, 0.52F); L(0.8F, 0.52F, 0, 0.52F); break;
        case 'Q': L(0.2F, 0, 0.8F, 0); L(0.8F, 0, 1, 0.2F); L(1, 0.2F, 1, 0.78F); L(1, 0.78F, 0.8F, 1);
                  L(0.8F, 1, 0.2F, 1); L(0.2F, 1, 0, 0.78F); L(0, 0.78F, 0, 0.2F); L(0, 0.2F, 0.2F, 0); L(0.6F, 0.7F, 1, 1); break;
        case 'R': L(0, 0, 0, 1); L(0, 0, 0.8F, 0); L(0.8F, 0, 1, 0.22F); L(1, 0.22F, 0.8F, 0.52F);
                  L(0.8F, 0.52F, 0, 0.52F); L(0.45F, 0.52F, 1, 1); break;
        case 'S': L(1, 0.14F, 0.78F, 0); L(0.78F, 0, 0.2F, 0); L(0.2F, 0, 0, 0.2F); L(0, 0.2F, 0.2F, 0.48F);
                  L(0.2F, 0.48F, 0.8F, 0.52F); L(0.8F, 0.52F, 1, 0.76F); L(1, 0.76F, 0.8F, 1); L(0.8F, 1, 0.2F, 1); L(0.2F, 1, 0, 0.84F); break;
        case 'T': L(0, 0, 1, 0); L(0.5F, 0, 0.5F, 1); break;
        case 'U': L(0, 0, 0, 0.8F); L(0, 0.8F, 0.22F, 1); L(0.22F, 1, 0.78F, 1); L(0.78F, 1, 1, 0.8F); L(1, 0.8F, 1, 0); break;
        case 'V': L(0, 0, 0.5F, 1); L(0.5F, 1, 1, 0); break;
        case 'W': L(0, 0, 0.2F, 1); L(0.2F, 1, 0.5F, 0.45F); L(0.5F, 0.45F, 0.8F, 1); L(0.8F, 1, 1, 0); break;
        case 'X': L(0, 0, 1, 1); L(1, 0, 0, 1); break;
        case 'Y': L(0, 0, 0.5F, 0.5F); L(1, 0, 0.5F, 0.5F); L(0.5F, 0.5F, 0.5F, 1); break;
        case 'Z': L(0, 0, 1, 0); L(1, 0, 0, 1); L(0, 1, 1, 1); break;
        case '0': L(0.15F, 0, 0.85F, 0); L(0.85F, 0, 1, 0.2F); L(1, 0.2F, 1, 0.8F); L(1, 0.8F, 0.85F, 1);
                  L(0.85F, 1, 0.15F, 1); L(0.15F, 1, 0, 0.8F); L(0, 0.8F, 0, 0.2F); L(0, 0.2F, 0.15F, 0); L(0.15F, 0.8F, 0.85F, 0.2F); break;
        case '1': L(0.25F, 0.22F, 0.55F, 0); L(0.55F, 0, 0.55F, 1); L(0.2F, 1, 0.9F, 1); break;
        case '2': L(0, 0.2F, 0.2F, 0); L(0.2F, 0, 0.8F, 0); L(0.8F, 0, 1, 0.22F); L(1, 0.22F, 0, 1); L(0, 1, 1, 1); break;
        case '3': L(0, 0, 0.85F, 0); L(0.85F, 0, 1, 0.25F); L(1, 0.25F, 0.7F, 0.5F); L(0.3F, 0.5F, 0.7F, 0.5F);
                  L(0.7F, 0.5F, 1, 0.75F); L(1, 0.75F, 0.85F, 1); L(0.85F, 1, 0, 1); break;
        case '4': L(0.75F, 1, 0.75F, 0); L(0.75F, 0, 0, 0.65F); L(0, 0.65F, 1, 0.65F); break;
        case '5': L(1, 0, 0, 0); L(0, 0, 0, 0.45F); L(0, 0.45F, 0.8F, 0.45F); L(0.8F, 0.45F, 1, 0.72F);
                  L(1, 0.72F, 0.8F, 1); L(0.8F, 1, 0, 1); break;
        case '6': L(0.85F, 0, 0.2F, 0); L(0.2F, 0, 0, 0.25F); L(0, 0.25F, 0, 0.8F); L(0, 0.8F, 0.2F, 1);
                  L(0.2F, 1, 0.8F, 1); L(0.8F, 1, 1, 0.78F); L(1, 0.78F, 0.8F, 0.5F); L(0.8F, 0.5F, 0, 0.5F); break;
        case '7': L(0, 0, 1, 0); L(1, 0, 0.35F, 1); break;
        case '8': L(0.2F, 0, 0.8F, 0); L(0.8F, 0, 1, 0.22F); L(1, 0.22F, 0.8F, 0.48F); L(0.8F, 0.48F, 0.2F, 0.48F);
                  L(0.2F, 0.48F, 0, 0.22F); L(0, 0.22F, 0.2F, 0); L(0.2F, 0.48F, 0, 0.76F); L(0, 0.76F, 0.2F, 1);
                  L(0.2F, 1, 0.8F, 1); L(0.8F, 1, 1, 0.76F); L(1, 0.76F, 0.8F, 0.48F); break;
        case '9': L(1, 0.5F, 0.2F, 0.5F); L(0.2F, 0.5F, 0, 0.25F); L(0, 0.25F, 0.2F, 0); L(0.2F, 0, 0.8F, 0);
                  L(0.8F, 0, 1, 0.22F); L(1, 0.22F, 1, 0.8F); L(1, 0.8F, 0.8F, 1); L(0.8F, 1, 0.15F, 1); break;
        case '+': L(0.5F, 0.2F, 0.5F, 0.8F); L(0.15F, 0.5F, 0.85F, 0.5F); break;
        case '-': L(0.15F, 0.5F, 0.85F, 0.5F); break;
        case '/': L(0.1F, 0.95F, 0.9F, 0.05F); break;
        case '.': L(0.45F, 0.88F, 0.55F, 0.98F); break;
        default: break;
        }
    }
}

}  // namespace wse::platform
