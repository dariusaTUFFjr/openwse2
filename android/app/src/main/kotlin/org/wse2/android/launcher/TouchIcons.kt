package org.wse2.android.launcher

import androidx.annotation.StringRes
import androidx.compose.foundation.Canvas
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import org.wse2.android.R
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin

enum class TouchIconCategory(@StringRes val labelRes: Int) {
    ALL(R.string.icon_cat_all),
    CORE(R.string.icon_cat_core),
    MAP_UI(R.string.icon_cat_map_ui),
    MODS_RPG(R.string.icon_cat_mods_rpg),
    CHEATS(R.string.icon_cat_cheats),
    SHINOBI(R.string.icon_cat_shinobi),
    MORE(R.string.icon_cat_more)
}

data class BuiltinTouchIcon(
    val key: String,
    @StringRes val labelRes: Int,
    val category: TouchIconCategory
)

/**
 * Complete catalog of the built-in procedural vector touch icons from
 * `engine/include/wse/platform/touch_icons.h`, rendered natively in Compose so the
 * Controls Editor canvas and icon picker match the in-game Vulkan touch overlay.
 */
object TouchIconCatalog {
    val ALL: List<BuiltinTouchIcon> = listOf(
        // Core Battle & Camera (23)
        BuiltinTouchIcon("sword", R.string.icon_sword, TouchIconCategory.CORE),
        BuiltinTouchIcon("shield", R.string.icon_shield, TouchIconCategory.CORE),
        BuiltinTouchIcon("kick", R.string.icon_kick, TouchIconCategory.CORE),
        BuiltinTouchIcon("jump", R.string.icon_jump, TouchIconCategory.CORE),
        BuiltinTouchIcon("use", R.string.icon_use, TouchIconCategory.CORE),
        BuiltinTouchIcon("mount", R.string.icon_mount, TouchIconCategory.CORE),
        BuiltinTouchIcon("dismount", R.string.icon_dismount, TouchIconCategory.CORE),
        BuiltinTouchIcon("zoom", R.string.icon_zoom, TouchIconCategory.CORE),
        BuiltinTouchIcon("weapon", R.string.icon_weapon, TouchIconCategory.CORE),
        BuiltinTouchIcon("next_shield", R.string.icon_next_shield, TouchIconCategory.CORE),
        BuiltinTouchIcon("weapon_mode", R.string.icon_weapon_mode, TouchIconCategory.CORE),
        BuiltinTouchIcon("crouch", R.string.icon_crouch, TouchIconCategory.CORE),
        BuiltinTouchIcon("drop", R.string.icon_drop, TouchIconCategory.CORE),
        BuiltinTouchIcon("camera", R.string.icon_camera, TouchIconCategory.CORE),
        BuiltinTouchIcon("leave", R.string.icon_leave, TouchIconCategory.CORE),
        BuiltinTouchIcon("pause", R.string.icon_pause, TouchIconCategory.CORE),
        BuiltinTouchIcon("orders", R.string.icon_orders, TouchIconCategory.CORE),
        BuiltinTouchIcon("orders_more", R.string.icon_orders_more, TouchIconCategory.CORE),
        BuiltinTouchIcon("up", R.string.icon_up, TouchIconCategory.CORE),
        BuiltinTouchIcon("down", R.string.icon_down, TouchIconCategory.CORE),
        BuiltinTouchIcon("left", R.string.icon_left, TouchIconCategory.CORE),
        BuiltinTouchIcon("right", R.string.icon_right, TouchIconCategory.CORE),
        BuiltinTouchIcon("select", R.string.icon_select, TouchIconCategory.CORE),
        // Campaign Map, Party, Trade & UI (11)
        BuiltinTouchIcon("map_look", R.string.icon_map_look, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("fast_travel", R.string.icon_fast_travel, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("map_home", R.string.icon_map_home, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("map_follow", R.string.icon_map_follow, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("rest", R.string.icon_rest, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("stack_all", R.string.icon_stack_all, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("give_all", R.string.icon_give_all, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("ten", R.string.icon_ten, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("cancel", R.string.icon_cancel, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("keyboard", R.string.icon_keyboard, TouchIconCategory.MAP_UI),
        BuiltinTouchIcon("chat", R.string.icon_chat, TouchIconCategory.MAP_UI),
        // Mod-specific & General RPG (33)
        BuiltinTouchIcon("spell", R.string.icon_spell, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("blessing", R.string.icon_blessing, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("whistle", R.string.icon_whistle, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("brace", R.string.icon_brace, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("shield_bash", R.string.icon_shield_bash, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("warcry", R.string.icon_warcry, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("formation", R.string.icon_formation, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("sprint", R.string.icon_sprint, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("volley", R.string.icon_volley, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("naval", R.string.icon_naval, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("tactical_map", R.string.icon_tactical_map, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("heal", R.string.icon_heal, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("potion", R.string.icon_potion, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("necro", R.string.icon_necro, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("grimoire", R.string.icon_grimoire, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("hero_skill", R.string.icon_hero_skill, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("aura", R.string.icon_aura, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("insight", R.string.icon_insight, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("martial", R.string.icon_martial, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("rear_horse", R.string.icon_rear_horse, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("star", R.string.icon_star, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("crown", R.string.icon_crown, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("tower", R.string.icon_tower, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("torch", R.string.icon_torch, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("purse", R.string.icon_purse, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("scroll", R.string.icon_scroll, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("tent", R.string.icon_tent, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("key", R.string.icon_key, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("heart", R.string.icon_heart, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("bell", R.string.icon_bell, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("lightning", R.string.icon_lightning, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("bag", R.string.icon_bag, TouchIconCategory.MODS_RPG),
        BuiltinTouchIcon("flag", R.string.icon_flag, TouchIconCategory.MODS_RPG),
        // Cheat icons (12)
        BuiltinTouchIcon("cheats", R.string.icon_cheats, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("heal_self", R.string.icon_heal_self, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("heal_horse", R.string.icon_heal_horse, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("ko_enemy", R.string.icon_ko_enemy, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("ko_all", R.string.icon_ko_all, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("slowmo", R.string.icon_slowmo, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("ai_ctrl", R.string.icon_ai_ctrl, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("teleport", R.string.icon_teleport, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("reveal_map", R.string.icon_reveal_map, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("gold", R.string.icon_gold, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("xp", R.string.icon_xp, TouchIconCategory.CHEATS),
        BuiltinTouchIcon("console", R.string.icon_console, TouchIconCategory.CHEATS)
    ) + TouchIconExtras.ICONS

    private val LEGACY_ALIASES: Map<String, String> = mapOf(
        "jump_arrow" to "jump",
        "boot_kick" to "kick",
        "hand_use" to "use",
        "horse_mount" to "mount",
        "horse_dismount" to "dismount",
        "crosshair" to "zoom",
        "switch_weapon" to "weapon",
        "drop_item" to "drop",
        "eye_cam" to "camera",
        "door_exit" to "leave",
        "banner_orders" to "orders",
        "pause_bars" to "pause",
        "hourglass" to "rest",
        "fast_forward" to "fast_travel",
        "compass_look" to "map_look",
        "ten_badge" to "ten",
        "cancel_x" to "cancel",
        "chat_bubble" to "chat",
        "spell_spark" to "spell",
        "sun_blessing" to "blessing",
        "horse_whistle" to "whistle",
        "spear_brace" to "brace",
        "war_horn" to "warcry",
        "formation_wall" to "formation",
        "sprint_dash" to "sprint",
        "volley_arrows" to "volley",
        "helm_anchor" to "naval",
        "heal_cross" to "heal",
        "flask_potion" to "potion",
        "skull_necro" to "necro",
        "book_grimoire" to "grimoire",
        "yin_yang" to "hero_skill",
        "flame_aura" to "aura",
        "eye_insight" to "insight",
        "fist_martial" to "martial",
        "horse_rear" to "rear_horse",
        "key_item" to "key",
        "target_flag" to "flag"
    )

    fun canonicalKey(name: String): String = LEGACY_ALIASES[name] ?: name
}

@Composable
fun TouchIconGlyph(
    iconName: String,
    tint: Color,
    modifier: Modifier = Modifier
) {
    Canvas(modifier = modifier) {
        val r = (size.minDimension * 0.44f).coerceAtLeast(1f)
        drawTouchIcon(
            iconName = iconName,
            cx = size.width * 0.5f,
            cy = size.height * 0.5f,
            radius = r,
            color = tint
        )
    }
}

private class ComposeIconPen(
    private val scope: DrawScope,
    private val cx: Float,
    private val cy: Float,
    private val r: Float,
    private val stroke: Float,
    private val color: Color
) {
    fun tri(x0: Float, y0: Float, x1: Float, y1: Float, x2: Float, y2: Float) {
        val p = Path().apply {
            moveTo(cx + x0 * r, cy + y0 * r)
            lineTo(cx + x1 * r, cy + y1 * r)
            lineTo(cx + x2 * r, cy + y2 * r)
            close()
        }
        scope.drawPath(p, color = color)
    }

    fun rect(x0: Float, y0: Float, x1: Float, y1: Float) {
        val left = cx + minOf(x0, x1) * r
        val top = cy + minOf(y0, y1) * r
        val w = kotlin.math.abs(x1 - x0) * r
        val h = kotlin.math.abs(y1 - y0) * r
        scope.drawRect(color = color, topLeft = Offset(left, top), size = Size(w, h))
    }

    fun line(x0: Float, y0: Float, x1: Float, y1: Float, widthScale: Float = 1f) {
        scope.drawLine(
            color = color,
            start = Offset(cx + x0 * r, cy + y0 * r),
            end = Offset(cx + x1 * r, cy + y1 * r),
            strokeWidth = stroke * widthScale,
            cap = StrokeCap.Butt
        )
    }

    fun dot(nx: Float, ny: Float, radNorm: Float) {
        scope.drawCircle(
            color = color,
            radius = (radNorm * r).coerceAtLeast(0.75f),
            center = Offset(cx + nx * r, cy + ny * r)
        )
    }

    fun ring(nx: Float, ny: Float, radNorm: Float, widthScale: Float = 1f) {
        scope.drawCircle(
            color = color,
            radius = (radNorm * r).coerceAtLeast(1f),
            center = Offset(cx + nx * r, cy + ny * r),
            style = Stroke(width = stroke * widthScale)
        )
    }

    fun shieldOutline(scale: Float = 1f) {
        val s = scale
        line(-0.58f * s, -0.65f * s, 0.58f * s, -0.65f * s)
        line(-0.58f * s, -0.65f * s, -0.52f * s, 0.12f * s)
        line(0.58f * s, -0.65f * s, 0.52f * s, 0.12f * s)
        line(-0.52f * s, 0.12f * s, 0f, 0.78f * s)
        line(0.52f * s, 0.12f * s, 0f, 0.78f * s)
    }

    // Degrees clockwise from 3 o'clock, as the in-game overlay draws it.
    fun arc(nx: Float, ny: Float, radNorm: Float, deg0: Float, deg1: Float, widthScale: Float = 1f) {
        val rr = (radNorm * r).coerceAtLeast(1f)
        scope.drawArc(
            color = color,
            startAngle = deg0,
            sweepAngle = deg1 - deg0,
            useCenter = false,
            topLeft = Offset(cx + nx * r - rr, cy + ny * r - rr),
            size = Size(rr * 2f, rr * 2f),
            style = Stroke(width = stroke * widthScale)
        )
    }

    // The generated steps of an extra icon (TouchIconsExtra.kt): an op code, then six numbers.
    fun steps(s: FloatArray) {
        var i = 0
        while (i + 6 < s.size) {
            val v0 = s[i + 1]; val v1 = s[i + 2]; val v2 = s[i + 3]
            val v3 = s[i + 4]; val v4 = s[i + 5]; val v5 = s[i + 6]
            when (s[i].toInt().toChar()) {
                'L' -> line(v0, v1, v2, v3, v4)
                'T' -> tri(v0, v1, v2, v3, v4, v5)
                'R' -> rect(v0, v1, v2, v3)
                'D' -> dot(v0, v1, v2)
                'O' -> ring(v0, v1, v2, v3)
                'A' -> arc(v0, v1, v2, v3, v4, v5)
                'C' -> chevron(v0, v1, v2, v3, v4)
            }
            i += 7
        }
    }

    fun chevron(cxN: Float, cyN: Float, dirX: Float, dirY: Float, sizeN: Float) {
        val px = -dirY
        val py = dirX
        val tipX = cxN + dirX * sizeN
        val tipY = cyN + dirY * sizeN
        val bx = cxN - dirX * sizeN * 0.45f
        val by = cyN - dirY * sizeN * 0.45f
        line(bx + px * sizeN * 0.85f, by + py * sizeN * 0.85f, tipX, tipY)
        line(bx - px * sizeN * 0.85f, by - py * sizeN * 0.85f, tipX, tipY)
    }
}

fun DrawScope.drawTouchIcon(
    iconName: String,
    cx: Float,
    cy: Float,
    radius: Float,
    color: Color
) {
    if (radius <= 1f || color.alpha <= 0.01f) return
    val stroke = (radius * 0.15f).coerceIn(1.3f, 4.5f)
    val p = ComposeIconPen(this, cx, cy, radius, stroke, color)
    val key = TouchIconCatalog.canonicalKey(iconName)

    when (key) {
        "sword" -> {
            p.line(-0.55f, 0.55f, 0.62f, -0.62f, 1.25f)
            p.tri(0.48f, -0.68f, 0.74f, -0.74f, 0.68f, -0.48f)
            p.line(-0.42f, 0.08f, -0.08f, 0.42f, 1.15f)
            p.dot(-0.62f, 0.62f, 0.12f)
        }
        "shield" -> {
            p.shieldOutline(1f)
            p.line(0f, -0.45f, 0f, 0.50f, 0.8f)
        }
        "kick" -> {
            p.line(-0.50f, -0.55f, -0.22f, 0.25f, 1.25f)
            p.line(-0.22f, 0.25f, 0.42f, 0.32f, 1.35f)
            p.line(0.45f, -0.15f, 0.78f, -0.25f, 0.85f)
            p.line(0.50f, 0.10f, 0.82f, 0.10f, 0.85f)
        }
        "jump" -> {
            p.line(0f, 0.58f, 0f, -0.58f, 1.15f)
            p.chevron(0f, -0.35f, 0f, -1f, 0.42f)
            p.line(-0.48f, 0.68f, 0.48f, 0.68f, 0.9f)
        }
        "use" -> {
            p.ring(0f, 0.22f, 0.36f, 1f)
            p.line(-0.30f, -0.12f, -0.34f, -0.52f, 0.95f)
            p.line(-0.10f, -0.18f, -0.10f, -0.68f, 0.95f)
            p.line(0.12f, -0.18f, 0.14f, -0.65f, 0.95f)
            p.line(0.32f, -0.06f, 0.40f, -0.46f, 0.95f)
        }
        "mount" -> {
            p.line(-0.55f, 0.45f, 0.55f, 0.45f, 1.1f)
            p.line(-0.45f, 0.45f, -0.35f, -0.05f, 1f)
            p.line(0.45f, 0.45f, 0.35f, -0.05f, 1f)
            p.line(0f, 0.15f, 0f, -0.62f, 1.05f)
            p.chevron(0f, -0.45f, 0f, -1f, 0.34f)
        }
        "dismount" -> {
            p.line(-0.55f, -0.48f, 0.55f, -0.48f, 1.1f)
            p.line(0f, -0.22f, 0f, 0.58f, 1.05f)
            p.chevron(0f, 0.40f, 0f, 1f, 0.36f)
        }
        "zoom" -> {
            p.ring(0f, 0f, 0.56f, 0.95f)
            p.line(0f, -0.82f, 0f, -0.34f, 0.9f)
            p.line(0f, 0.34f, 0f, 0.82f, 0.9f)
            p.line(-0.82f, 0f, -0.34f, 0f, 0.9f)
            p.line(0.34f, 0f, 0.82f, 0f, 0.9f)
            p.dot(0f, 0f, 0.10f)
        }
        "weapon" -> {
            p.line(-0.45f, -0.42f, 0.45f, -0.42f, 1f)
            p.chevron(0.35f, -0.42f, 1f, 0f, 0.25f)
            p.line(0.45f, 0.42f, -0.45f, 0.42f, 1f)
            p.chevron(-0.35f, 0.42f, -1f, 0f, 0.25f)
            p.line(-0.22f, 0.18f, 0.22f, -0.18f, 0.95f)
        }
        "next_shield" -> {
            p.shieldOutline(0.75f)
            p.chevron(0.55f, 0f, 1f, 0f, 0.28f)
        }
        "weapon_mode" -> {
            p.line(-0.60f, 0.60f, 0.60f, -0.60f, 1.1f)
            p.chevron(0.45f, -0.45f, 0.707f, -0.707f, 0.30f)
            p.chevron(-0.45f, 0.45f, -0.707f, 0.707f, 0.30f)
        }
        "crouch" -> {
            p.dot(0f, -0.48f, 0.18f)
            p.line(0f, -0.22f, -0.28f, 0.22f, 1.15f)
            p.line(-0.28f, 0.22f, 0.38f, 0.22f, 1.15f)
            p.line(0.38f, 0.22f, 0.38f, 0.62f, 1.15f)
            p.line(-0.55f, 0.68f, 0.55f, 0.68f, 0.85f)
        }
        "drop" -> {
            p.line(0f, -0.62f, 0f, 0.26f, 1.05f)
            p.chevron(0f, 0.14f, 0f, 1f, 0.34f)
            p.line(-0.56f, 0.58f, 0.56f, 0.58f, 1.05f)
            p.line(-0.56f, 0.36f, -0.56f, 0.58f, 1f)
            p.line(0.56f, 0.36f, 0.56f, 0.58f, 1f)
        }
        "camera" -> {
            p.line(-0.72f, 0f, 0f, -0.46f, 1f)
            p.line(0f, -0.46f, 0.72f, 0f, 1f)
            p.line(-0.72f, 0f, 0f, 0.46f, 1f)
            p.line(0f, 0.46f, 0.72f, 0f, 1f)
            p.dot(0f, 0f, 0.22f)
        }
        "leave" -> {
            p.line(-0.48f, -0.62f, 0.18f, -0.62f, 1f)
            p.line(-0.48f, -0.62f, -0.48f, 0.62f, 1f)
            p.line(-0.48f, 0.62f, 0.18f, 0.62f, 1f)
            p.line(-0.08f, 0f, 0.68f, 0f, 1.1f)
            p.chevron(0.52f, 0f, 1f, 0f, 0.32f)
        }
        "pause" -> {
            p.rect(-0.38f, -0.52f, -0.12f, 0.52f)
            p.rect(0.12f, -0.52f, 0.38f, 0.52f)
        }
        "orders" -> {
            p.line(-0.45f, -0.68f, -0.45f, 0.70f, 1.1f)
            p.line(-0.45f, -0.60f, 0.55f, -0.32f, 1.05f)
            p.line(0.55f, -0.32f, -0.45f, 0.05f, 1.05f)
        }
        "orders_more" -> {
            p.dot(-0.48f, 0f, 0.15f)
            p.dot(0f, 0f, 0.15f)
            p.dot(0.48f, 0f, 0.15f)
        }
        "up" -> p.chevron(0f, -0.08f, 0f, -1f, 0.52f)
        "down" -> p.chevron(0f, 0.08f, 0f, 1f, 0.52f)
        "left" -> p.chevron(-0.08f, 0f, -1f, 0f, 0.52f)
        "right" -> p.chevron(0.08f, 0f, 1f, 0f, 0.52f)
        "select" -> {
            p.line(-0.52f, 0.06f, -0.14f, 0.48f, 1.2f)
            p.line(-0.14f, 0.48f, 0.60f, -0.45f, 1.2f)
        }
        "map_look" -> {
            p.ring(0f, 0f, 0.62f, 0.95f)
            p.tri(0f, -0.48f, -0.18f, 0.04f, 0.18f, 0.04f)
            p.line(-0.14f, 0.06f, 0f, 0.46f, 0.85f)
            p.line(0.14f, 0.06f, 0f, 0.46f, 0.85f)
        }
        "fast_travel" -> {
            p.tri(-0.62f, -0.45f, 0.04f, 0f, -0.62f, 0.45f)
            p.tri(0.02f, -0.45f, 0.68f, 0f, 0.02f, 0.45f)
        }
        "map_home" -> {
            p.line(-0.60f, 0.02f, 0f, -0.58f, 1.1f)
            p.line(0f, -0.58f, 0.60f, 0.02f, 1.1f)
            p.line(-0.42f, 0.02f, -0.42f, 0.58f, 1f)
            p.line(0.42f, 0.02f, 0.42f, 0.58f, 1f)
            p.line(-0.42f, 0.58f, 0.42f, 0.58f, 1f)
        }
        "map_follow" -> {
            p.ring(0f, 0f, 0.45f, 1f)
            p.dot(0f, 0f, 0.16f)
            p.chevron(0f, -0.68f, 0f, -1f, 0.22f)
        }
        "rest" -> {
            p.line(-0.46f, -0.60f, 0.46f, -0.60f, 1.1f)
            p.line(-0.46f, 0.60f, 0.46f, 0.60f, 1.1f)
            p.line(-0.38f, -0.60f, 0.38f, 0.60f, 0.95f)
            p.line(0.38f, -0.60f, -0.38f, 0.60f, 0.95f)
        }
        "stack_all" -> {
            p.line(-0.55f, -0.38f, 0.55f, -0.38f, 1.05f)
            p.line(-0.55f, 0f, 0.55f, 0f, 1.05f)
            p.line(-0.55f, 0.38f, 0.55f, 0.38f, 1.05f)
            p.chevron(0.45f, 0f, 1f, 0f, 0.28f)
        }
        "give_all" -> {
            p.line(-0.55f, -0.38f, 0.55f, -0.38f, 1.05f)
            p.line(-0.55f, 0f, 0.55f, 0f, 1.05f)
            p.line(-0.55f, 0.38f, 0.55f, 0.38f, 1.05f)
            p.chevron(-0.45f, 0f, -1f, 0f, 0.28f)
        }
        "ten" -> {
            p.line(-0.42f, -0.45f, -0.42f, 0.48f, 1.15f)
            p.line(-0.56f, -0.28f, -0.42f, -0.45f, 0.95f)
            p.ring(0.24f, 0f, 0.38f, 1.05f)
        }
        "cancel" -> {
            p.line(-0.48f, -0.48f, 0.48f, 0.48f, 1.2f)
            p.line(0.48f, -0.48f, -0.48f, 0.48f, 1.2f)
        }
        "keyboard" -> {
            p.line(-0.68f, -0.38f, 0.68f, -0.38f, 0.95f)
            p.line(-0.68f, 0.40f, 0.68f, 0.40f, 0.95f)
            p.line(-0.68f, -0.38f, -0.68f, 0.40f, 0.95f)
            p.line(0.68f, -0.38f, 0.68f, 0.40f, 0.95f)
            p.dot(-0.38f, -0.10f, 0.08f)
            p.dot(0f, -0.10f, 0.08f)
            p.dot(0.38f, -0.10f, 0.08f)
            p.line(-0.34f, 0.18f, 0.34f, 0.18f, 0.9f)
        }
        "chat" -> {
            p.line(-0.60f, -0.45f, 0.60f, -0.45f, 0.95f)
            p.line(0.60f, -0.45f, 0.60f, 0.28f, 0.95f)
            p.line(0.60f, 0.28f, -0.10f, 0.28f, 0.95f)
            p.line(-0.10f, 0.28f, -0.48f, 0.60f, 0.95f)
            p.line(-0.48f, 0.60f, -0.40f, 0.28f, 0.95f)
            p.line(-0.40f, 0.28f, -0.60f, 0.28f, 0.95f)
            p.line(-0.60f, 0.28f, -0.60f, -0.45f, 0.95f)
        }
        "spell" -> {
            p.tri(0f, -0.78f, -0.16f, 0f, 0.16f, 0f)
            p.tri(0f, 0.78f, -0.16f, 0f, 0.16f, 0f)
            p.tri(-0.78f, 0f, 0f, -0.16f, 0f, 0.16f)
            p.tri(0.78f, 0f, 0f, -0.16f, 0f, 0.16f)
        }
        "blessing" -> {
            p.ring(0f, 0f, 0.32f, 1f)
            for (i in 0 until 8) {
                val a = i * (PI / 4.0)
                val ca = cos(a).toFloat()
                val sa = sin(a).toFloat()
                p.line(ca * 0.48f, sa * 0.48f, ca * 0.76f, sa * 0.76f, 0.9f)
            }
        }
        "whistle" -> {
            p.line(-0.45f, 0.55f, -0.25f, -0.35f, 1.25f)
            p.line(-0.25f, -0.35f, 0.15f, -0.10f, 1.2f)
            p.line(-0.25f, -0.35f, -0.35f, -0.62f, 1f)
            p.line(0.32f, -0.38f, 0.56f, -0.52f, 0.85f)
            p.line(0.38f, -0.08f, 0.68f, -0.10f, 0.85f)
            p.line(0.34f, 0.20f, 0.58f, 0.30f, 0.85f)
        }
        "brace" -> {
            p.line(-0.55f, 0.58f, 0.58f, -0.55f, 1.15f)
            p.tri(0.38f, -0.62f, 0.72f, -0.72f, 0.62f, -0.38f)
            p.line(-0.70f, 0.62f, 0.18f, 0.62f, 1f)
        }
        "shield_bash" -> {
            p.shieldOutline(0.72f)
            p.line(0.46f, -0.30f, 0.76f, -0.45f, 0.95f)
            p.line(0.50f, 0f, 0.82f, 0f, 0.95f)
            p.line(0.46f, 0.30f, 0.76f, 0.45f, 0.95f)
        }
        "warcry" -> {
            p.line(-0.62f, 0.32f, 0.15f, -0.15f, 1f)
            p.tri(0.05f, -0.18f, 0.58f, -0.58f, 0.58f, 0.22f)
            p.line(-0.62f, 0.32f, -0.40f, 0.54f, 1f)
        }
        "formation" -> {
            p.rect(-0.68f, -0.38f, -0.28f, 0.42f)
            p.rect(-0.18f, -0.48f, 0.18f, 0.48f)
            p.rect(0.28f, -0.38f, 0.68f, 0.42f)
        }
        "sprint" -> {
            p.chevron(-0.15f, 0f, 1f, 0f, 0.42f)
            p.chevron(0.32f, 0f, 1f, 0f, 0.42f)
            p.line(-0.72f, -0.28f, -0.38f, -0.28f, 0.9f)
            p.line(-0.72f, 0.28f, -0.38f, 0.28f, 0.9f)
        }
        "volley" -> {
            for (off in floatArrayOf(-0.34f, 0f, 0.34f)) {
                val d = off * 0.5f
                p.line(-0.48f + d, 0.48f + d, 0.48f + d, -0.48f + d, 0.85f)
                p.chevron(0.36f + d, -0.36f + d, 0.707f, -0.707f, 0.18f)
            }
        }
        "naval" -> {
            p.ring(0f, -0.46f, 0.16f, 0.9f)
            p.line(0f, -0.28f, 0f, 0.62f, 1.1f)
            p.line(-0.40f, -0.08f, 0.40f, -0.08f, 1f)
            p.line(-0.52f, 0.28f, 0f, 0.65f, 1.05f)
            p.line(0.52f, 0.28f, 0f, 0.65f, 1.05f)
        }
        "tactical_map" -> {
            p.line(-0.62f, -0.46f, -0.20f, -0.58f, 0.95f)
            p.line(-0.20f, -0.58f, 0.22f, -0.42f, 0.95f)
            p.line(0.22f, -0.42f, 0.62f, -0.56f, 0.95f)
            p.line(-0.62f, 0.54f, -0.20f, 0.42f, 0.95f)
            p.line(-0.20f, 0.42f, 0.22f, 0.58f, 0.95f)
            p.line(0.22f, 0.58f, 0.62f, 0.44f, 0.95f)
            p.line(-0.62f, -0.46f, -0.62f, 0.54f, 0.95f)
            p.line(-0.20f, -0.58f, -0.20f, 0.42f, 0.8f)
            p.line(0.22f, -0.42f, 0.22f, 0.58f, 0.8f)
            p.line(0.62f, -0.56f, 0.62f, 0.44f, 0.95f)
        }
        "heal" -> {
            p.rect(-0.18f, -0.60f, 0.18f, 0.60f)
            p.rect(-0.60f, -0.18f, 0.60f, 0.18f)
        }
        "potion" -> {
            p.line(-0.20f, -0.64f, 0.20f, -0.64f, 1.05f)
            p.line(-0.14f, -0.64f, -0.14f, -0.26f, 0.95f)
            p.line(0.14f, -0.64f, 0.14f, -0.26f, 0.95f)
            p.line(-0.14f, -0.26f, -0.52f, 0.42f, 1f)
            p.line(0.14f, -0.26f, 0.52f, 0.42f, 1f)
            p.line(-0.52f, 0.42f, -0.38f, 0.62f, 1f)
            p.line(0.52f, 0.42f, 0.38f, 0.62f, 1f)
            p.line(-0.38f, 0.62f, 0.38f, 0.62f, 1f)
        }
        "necro" -> {
            p.ring(0f, -0.14f, 0.46f, 1f)
            p.dot(-0.18f, -0.16f, 0.11f)
            p.dot(0.18f, -0.16f, 0.11f)
            p.line(-0.22f, 0.34f, -0.22f, 0.60f, 0.95f)
            p.line(0f, 0.34f, 0f, 0.60f, 0.95f)
            p.line(0.22f, 0.34f, 0.22f, 0.60f, 0.95f)
        }
        "grimoire" -> {
            p.line(-0.58f, -0.52f, 0f, -0.38f, 1f)
            p.line(0.58f, -0.52f, 0f, -0.38f, 1f)
            p.line(-0.58f, 0.48f, 0f, 0.62f, 1f)
            p.line(0.58f, 0.48f, 0f, 0.62f, 1f)
            p.line(-0.58f, -0.52f, -0.58f, 0.48f, 1f)
            p.line(0.58f, -0.52f, 0.58f, 0.48f, 1f)
            p.line(0f, -0.38f, 0f, 0.62f, 0.9f)
        }
        "hero_skill" -> {
            p.ring(0f, 0f, 0.62f, 1f)
            p.line(0f, -0.60f, 0.16f, -0.18f, 0.9f)
            p.line(0.16f, -0.18f, -0.16f, 0.18f, 0.9f)
            p.line(-0.16f, 0.18f, 0f, 0.60f, 0.9f)
            p.dot(0f, -0.30f, 0.10f)
            p.dot(0f, 0.30f, 0.10f)
        }
        "aura" -> {
            p.tri(0f, -0.74f, -0.46f, 0.22f, 0.46f, 0.22f)
            p.tri(-0.46f, 0.22f, 0.46f, 0.22f, 0f, 0.68f)
        }
        "insight" -> {
            p.line(-0.70f, 0f, 0f, -0.44f, 0.95f)
            p.line(0f, -0.44f, 0.70f, 0f, 0.95f)
            p.line(-0.70f, 0f, 0f, 0.44f, 0.95f)
            p.line(0f, 0.44f, 0.70f, 0f, 0.95f)
            p.ring(0f, 0f, 0.20f, 0.9f)
            p.line(0f, -0.74f, 0f, -0.54f, 0.85f)
        }
        "martial" -> {
            p.rect(-0.46f, -0.40f, 0.46f, 0.28f)
            p.rect(-0.28f, 0.28f, 0.28f, 0.62f)
        }
        "rear_horse" -> {
            p.line(-0.45f, 0.52f, 0.15f, -0.48f, 1.2f)
            p.line(0.15f, -0.48f, 0.55f, -0.22f, 1.1f)
            p.line(-0.62f, 0.62f, 0.62f, 0.62f, 1f)
        }
        "star" -> {
            for (i in 0 until 5) {
                val a0 = -PI * 0.5 + i * (2.0 * PI / 5.0)
                val a1 = a0 + (2.0 * PI / 5.0) * 2.0
                p.line(
                    cos(a0).toFloat() * 0.68f,
                    sin(a0).toFloat() * 0.68f,
                    cos(a1).toFloat() * 0.68f,
                    sin(a1).toFloat() * 0.68f,
                    0.95f
                )
            }
        }
        "crown" -> {
            p.line(-0.60f, 0.44f, 0.60f, 0.44f, 1.1f)
            p.line(-0.60f, 0.44f, -0.60f, -0.34f, 1f)
            p.line(0.60f, 0.44f, 0.60f, -0.34f, 1f)
            p.line(-0.60f, -0.34f, -0.22f, 0.04f, 1f)
            p.line(-0.22f, 0.04f, 0f, -0.50f, 1f)
            p.line(0f, -0.50f, 0.22f, 0.04f, 1f)
            p.line(0.22f, 0.04f, 0.60f, -0.34f, 1f)
        }
        "tower" -> {
            p.line(-0.38f, -0.56f, -0.38f, 0.62f, 1.05f)
            p.line(0.38f, -0.56f, 0.38f, 0.62f, 1.05f)
            p.line(-0.46f, 0.62f, 0.46f, 0.62f, 1.1f)
            p.line(-0.44f, -0.56f, 0.44f, -0.56f, 1.05f)
            p.rect(-0.14f, 0.16f, 0.14f, 0.62f)
        }
        "torch" -> {
            p.line(0f, -0.10f, 0f, 0.68f, 1.15f)
            p.tri(0f, -0.72f, -0.28f, -0.14f, 0.28f, -0.14f)
        }
        "purse" -> {
            p.ring(0f, 0.20f, 0.42f, 1.05f)
            p.line(-0.24f, -0.26f, 0.24f, -0.26f, 1.05f)
            p.line(-0.18f, -0.26f, -0.28f, -0.54f, 0.95f)
            p.line(0.18f, -0.26f, 0.28f, -0.54f, 0.95f)
        }
        "scroll" -> {
            p.line(-0.44f, -0.56f, 0.44f, -0.56f, 1.05f)
            p.line(-0.44f, 0.56f, 0.44f, 0.56f, 1.05f)
            p.line(-0.44f, -0.56f, -0.44f, 0.56f, 0.95f)
            p.line(0.44f, -0.56f, 0.44f, 0.56f, 0.95f)
            p.line(-0.24f, -0.20f, 0.24f, -0.20f, 0.85f)
            p.line(-0.24f, 0.14f, 0.24f, 0.14f, 0.85f)
        }
        "tent" -> {
            p.line(-0.64f, 0.54f, 0f, -0.56f, 1.1f)
            p.line(0f, -0.56f, 0.64f, 0.54f, 1.1f)
            p.line(-0.64f, 0.54f, 0.64f, 0.54f, 1.05f)
            p.line(0f, -0.02f, 0f, 0.54f, 0.95f)
        }
        "key" -> {
            p.ring(-0.34f, 0f, 0.28f, 1f)
            p.line(-0.04f, 0f, 0.64f, 0f, 1.05f)
            p.line(0.38f, 0f, 0.38f, 0.26f, 1f)
            p.line(0.58f, 0f, 0.58f, 0.26f, 1f)
        }
        "heart" -> {
            p.tri(-0.56f, -0.10f, 0.56f, -0.10f, 0f, 0.64f)
            p.dot(-0.28f, -0.20f, 0.30f)
            p.dot(0.28f, -0.20f, 0.30f)
        }
        "bell" -> {
            p.line(-0.50f, 0.34f, 0.50f, 0.34f, 1.1f)
            p.line(-0.42f, 0.34f, -0.26f, -0.44f, 1f)
            p.line(0.42f, 0.34f, 0.26f, -0.44f, 1f)
            p.line(-0.26f, -0.44f, 0.26f, -0.44f, 1f)
            p.dot(0f, 0.56f, 0.12f)
        }
        "lightning" -> {
            p.line(0.18f, -0.68f, -0.28f, 0.04f, 1.15f)
            p.line(-0.28f, 0.04f, 0.22f, 0.04f, 1.15f)
            p.line(0.22f, 0.04f, -0.18f, 0.68f, 1.15f)
        }
        "bag" -> {
            p.line(-0.46f, -0.24f, 0.46f, -0.24f, 1f)
            p.line(-0.52f, 0.56f, 0.52f, 0.56f, 1f)
            p.line(-0.46f, -0.24f, -0.52f, 0.56f, 1f)
            p.line(0.46f, -0.24f, 0.52f, 0.56f, 1f)
            p.line(-0.24f, -0.24f, -0.24f, -0.52f, 0.95f)
            p.line(0.24f, -0.24f, 0.24f, -0.52f, 0.95f)
            p.line(-0.24f, -0.52f, 0.24f, -0.52f, 0.95f)
        }
        "flag" -> {
            p.line(-0.34f, -0.64f, -0.34f, 0.64f, 1.1f)
            p.tri(-0.34f, -0.60f, 0.56f, -0.28f, -0.34f, 0.04f)
            p.line(-0.56f, 0.64f, 0.08f, 0.64f, 0.95f)
        }
        "cheats" -> {
            p.line(-0.56f, 0.44f, 0.56f, 0.44f, 1.05f)
            p.line(-0.56f, 0.44f, -0.48f, -0.22f, 1f)
            p.line(0.56f, 0.44f, 0.48f, -0.22f, 1f)
            p.line(-0.48f, -0.22f, -0.18f, 0.08f, 1f)
            p.line(-0.18f, 0.08f, 0f, -0.44f, 1f)
            p.line(0f, -0.44f, 0.18f, 0.08f, 1f)
            p.line(0.18f, 0.08f, 0.48f, -0.22f, 1f)
            p.dot(0f, -0.66f, 0.10f)
        }
        "heal_self" -> {
            p.ring(0f, 0f, 0.62f, 0.9f)
            p.rect(-0.14f, -0.38f, 0.14f, 0.38f)
            p.rect(-0.38f, -0.14f, 0.38f, 0.14f)
        }
        "heal_horse" -> {
            p.line(-0.54f, 0.50f, -0.34f, -0.34f, 1.2f)
            p.line(-0.34f, -0.34f, 0.02f, -0.12f, 1.15f)
            p.line(-0.34f, -0.34f, -0.42f, -0.60f, 0.95f)
            p.rect(0.28f, -0.34f, 0.46f, 0.26f)
            p.rect(0.08f, -0.14f, 0.66f, 0.06f)
        }
        "ko_enemy" -> {
            p.ring(0f, 0f, 0.58f, 0.9f)
            p.line(0.14f, -0.42f, -0.16f, 0.04f, 1.05f)
            p.line(-0.16f, 0.04f, 0.14f, 0.04f, 1.05f)
            p.line(0.14f, 0.04f, -0.14f, 0.44f, 1.05f)
        }
        "ko_all" -> {
            p.line(-0.14f, -0.64f, -0.46f, 0.02f, 1.05f)
            p.line(-0.46f, 0.02f, -0.14f, 0.02f, 1.05f)
            p.line(-0.14f, 0.02f, -0.44f, 0.64f, 1.05f)
            p.line(0.46f, -0.64f, 0.14f, 0.02f, 1.05f)
            p.line(0.14f, 0.02f, 0.46f, 0.02f, 1.05f)
            p.line(0.46f, 0.02f, 0.16f, 0.64f, 1.05f)
        }
        "slowmo" -> {
            p.ring(0f, 0f, 0.62f, 0.95f)
            p.line(0f, 0f, 0f, -0.42f, 1.05f)
            p.line(0f, 0f, 0.34f, 0.22f, 1.05f)
            p.dot(0f, 0f, 0.10f)
        }
        "ai_ctrl" -> {
            p.line(-0.48f, -0.34f, 0.48f, -0.34f, 1f)
            p.line(-0.48f, 0.44f, 0.48f, 0.44f, 1f)
            p.line(-0.48f, -0.34f, -0.48f, 0.44f, 1f)
            p.line(0.48f, -0.34f, 0.48f, 0.44f, 1f)
            p.line(0f, -0.34f, 0f, -0.62f, 0.95f)
            p.dot(0f, -0.66f, 0.10f)
            p.dot(-0.20f, 0.04f, 0.10f)
            p.dot(0.20f, 0.04f, 0.10f)
        }
        "teleport" -> {
            p.ring(0f, -0.22f, 0.30f, 1f)
            p.tri(-0.26f, -0.02f, 0.26f, -0.02f, 0f, 0.48f)
            p.line(-0.56f, 0.60f, 0.56f, 0.60f, 0.95f)
        }
        "reveal_map" -> {
            p.line(-0.62f, 0f, 0f, -0.36f, 0.95f)
            p.line(0f, -0.36f, 0.62f, 0f, 0.95f)
            p.line(-0.62f, 0f, 0f, 0.36f, 0.95f)
            p.line(0f, 0.36f, 0.62f, 0f, 0.95f)
            p.dot(0f, 0f, 0.16f)
            p.line(0f, -0.72f, 0f, -0.50f, 0.9f)
            p.line(0f, 0.50f, 0f, 0.72f, 0.9f)
        }
        "gold" -> {
            p.ring(-0.14f, 0.06f, 0.46f, 1f)
            p.line(-0.14f, -0.18f, -0.14f, 0.30f, 0.95f)
            p.rect(0.42f, -0.62f, 0.56f, -0.22f)
            p.rect(0.29f, -0.49f, 0.69f, -0.35f)
        }
        "xp" -> {
            p.chevron(-0.14f, -0.24f, 0f, -1f, 0.34f)
            p.chevron(-0.14f, 0.24f, 0f, -1f, 0.34f)
            p.rect(0.44f, -0.46f, 0.58f, -0.06f)
            p.rect(0.31f, -0.33f, 0.71f, -0.19f)
        }
        "console" -> {
            p.chevron(-0.22f, 0f, 1f, 0f, 0.36f)
            p.line(0.10f, 0.34f, 0.62f, 0.34f, 1.15f)
        }
        else -> {
            val extra = TouchIconExtras.STEPS[key]
            if (extra != null) {
                p.steps(extra)
            } else {
                // Fallback minimalist star for any unknown icon key
                p.ring(0f, 0f, 0.48f, 1f)
                p.dot(0f, 0f, 0.14f)
            }
        }
    }
}
