package org.wse2.android.launcher

import androidx.compose.ui.focus.focusProperties
import org.wse2.android.launcher.ui.WseLeftToRight
import org.wse2.android.launcher.ui.wseFocusRing
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.widget.Toast
import android.hardware.input.InputManager
import android.view.InputDevice
import android.view.KeyEvent
import androidx.activity.compose.BackHandler
import androidx.annotation.StringRes
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import org.wse2.android.NativeKeyboardMapper
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.json.JSONArray
import org.json.JSONObject
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseCategoryStrip
import org.wse2.android.launcher.ui.WseCategoryTab
import org.wse2.android.launcher.ui.WseContentDialog
import org.wse2.android.launcher.ui.WseDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WsePrimaryButton
import org.wse2.android.launcher.ui.WseScreenHeader
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseStatusDot
import org.wse2.android.launcher.ui.WseStatusTone
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.wse2.android.launcher.ui.WseTextButton
import java.util.Locale
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

enum class ControlsInputTab(@StringRes val labelRes: Int) {
    TOUCH(R.string.controls_tab_touch),
    CONTROLLER(R.string.controls_tab_controller),
    KEYBOARD(R.string.controls_tab_keyboard)
}

enum class EditorScene(@StringRes val labelRes: Int) {
    BATTLE(R.string.controls_scene_battle),
    ORDERS(R.string.controls_scene_orders),
    CAMPAIGN_MAP(R.string.controls_scene_world_map),
    TRADE(R.string.controls_scene_inventory),
    PARTY(R.string.controls_scene_party),
    CHEATS(R.string.controls_scene_cheats),
    MODS(R.string.controls_scene_mods)
}

data class EditableTouchButton(
    val id: String,
    val defaultLabel: String,
    val label: String,
    val scene: EditorScene,
    val defaultIcon: String,
    val icon: String,
    val nx: Float,
    val ny: Float,
    val sizeShort: Float,
    val visible: Boolean = true,
    val customIcon: Boolean = false,
    val customFillHex: String? = null,
    val customRimHex: String? = null,
    // Only for buttons the player added: the key (DirectInput code) and its modifiers.
    val dikCode: Int = 0,
    val needCtrl: Boolean = false,
    val needShift: Boolean = false,
    val needAlt: Boolean = false
) {
    val isUserButton: Boolean get() = dikCode != 0

    val keyDescription: String
        get() = buildString {
            if (needCtrl) append("Ctrl+")
            if (needShift) append("Shift+")
            if (needAlt) append("Alt+")
            append(ModKeybindCatalog.dikKeyName(dikCode))
        }
}

data class TouchThemeSpec(
    val name: String = "Iron & Gold",
    val fill: String = "#1A1C21",
    val rim: String = "#BDB3A3",
    val activeFill: String = "#3D301C",
    val activeRim: String = "#EBBD4D",
    val icon: String = "#EBE6D6",
    val activeIcon: String = "#FAE094",
    val wheelFill: String = "#14171C",
    val wheelActive: String = "#4D3D21",
    val wheelRim: String = "#C7A35C"
)

object ControlsEditorCodec {
    val THEME_PRESETS: List<TouchThemeSpec> = listOf(
        TouchThemeSpec(
            name = "Iron & Gold",
            fill = "#1A1C21", rim = "#BDB3A3", activeFill = "#3D301C", activeRim = "#EBBD4D",
            icon = "#EBE6D6", activeIcon = "#FAE094", wheelFill = "#14171C", wheelActive = "#4D3D21", wheelRim = "#C7A35C"
        ),
        TouchThemeSpec(
            name = "Midnight",
            fill = "#101826", rim = "#6EA4D8", activeFill = "#1C3554", activeRim = "#66C2FF",
            icon = "#DCEBFF", activeIcon = "#A8E0FF", wheelFill = "#0D1522", wheelActive = "#1B3B61", wheelRim = "#6EA4D8"
        ),
        TouchThemeSpec(
            name = "Crimson",
            fill = "#211214", rim = "#D47C7C", activeFill = "#4F1B1F", activeRim = "#FF6B6B",
            icon = "#F5E1E1", activeIcon = "#FFB3B3", wheelFill = "#1C0F11", wheelActive = "#5C1E23", wheelRim = "#D96666"
        ),
        TouchThemeSpec(
            name = "Emerald",
            fill = "#111F18", rim = "#78C29B", activeFill = "#1C402D", activeRim = "#5CE09B",
            icon = "#DFF5E8", activeIcon = "#9EF5C8", wheelFill = "#0E1A14", wheelActive = "#1F4A33", wheelRim = "#6BC495"
        ),
        TouchThemeSpec(
            name = "Minimal",
            fill = "#121212", rim = "#8A8A8A", activeFill = "#2E2E2E", activeRim = "#FFFFFF",
            icon = "#E0E0E0", activeIcon = "#FFFFFF", wheelFill = "#101010", wheelActive = "#363636", wheelRim = "#9E9E9E"
        )
    )

    val BUILTIN_ICON_CHOICES: List<Pair<String, Int>> =
        TouchIconCatalog.ALL.map { it.key to it.labelRes }

    val QUICK_COLOR_SWATCHES: List<String> = listOf(
        "#1A1C21", "#101826", "#211214", "#111F18", "#2B2114", "#281C33",
        "#BDB3A3", "#EBBD4D", "#66C2FF", "#FF6B6B", "#5CE09B", "#D18CFF", "#FFFFFF"
    )

    fun defaultButtons(): List<EditableTouchButton> = listOf(
        // Battle
        EditableTouchButton("game_esc", "Esc", "Esc", EditorScene.BATTLE, "pause", "pause", 0.045f, 0.095f, 0.092f, true),
        EditableTouchButton("camera", "Camera", "Camera", EditorScene.BATTLE, "camera", "camera", 0.112f, 0.095f, 0.090f, true),
        EditableTouchButton("orders", "Orders", "Orders", EditorScene.BATTLE, "orders", "orders", 0.179f, 0.155f, 0.095f, true),
        EditableTouchButton("battle_tab", "Tab", "Tab", EditorScene.BATTLE, "tactical_map", "tactical_map", 0.945f, 0.095f, 0.092f, true),
        EditableTouchButton("attack", "Attack", "Attack", EditorScene.BATTLE, "sword", "sword", 0.905f, 0.710f, 0.165f, true),
        EditableTouchButton("defend", "Defend", "Defend", EditorScene.BATTLE, "shield", "shield", 0.785f, 0.740f, 0.130f, true),
        EditableTouchButton("jump", "Jump", "Jump", EditorScene.BATTLE, "jump", "jump", 0.910f, 0.490f, 0.110f, true),
        EditableTouchButton("use", "Use", "Use", EditorScene.BATTLE, "use", "use", 0.910f, 0.300f, 0.108f, true),
        EditableTouchButton("zoom", "Zoom", "Zoom", EditorScene.BATTLE, "zoom", "zoom", 0.805f, 0.540f, 0.104f, true),
        EditableTouchButton("switch_weapon", "Weapon", "Weapon", EditorScene.BATTLE, "weapon", "weapon", 0.695f, 0.780f, 0.100f, true),
        EditableTouchButton("crouch", "Crouch", "Crouch", EditorScene.BATTLE, "crouch", "crouch", 0.065f, 0.440f, 0.098f, true),
        EditableTouchButton("kick", "Kick", "Kick", EditorScene.BATTLE, "kick", "kick", 0.815f, 0.490f, 0.102f, false),
        EditableTouchButton("next_shield", "Shield", "Shield", EditorScene.BATTLE, "next_shield", "next_shield", 0.765f, 0.820f, 0.092f, false),
        EditableTouchButton("weapon_mode", "Mode", "Mode", EditorScene.BATTLE, "weapon_mode", "weapon_mode", 0.690f, 0.590f, 0.094f, false),
        EditableTouchButton("drop", "Drop", "Drop", EditorScene.BATTLE, "drop", "drop", 0.610f, 0.800f, 0.088f, false),
        EditableTouchButton("mod_menu", "Mods", "Mods", EditorScene.BATTLE, "star", "star", 0.246f, 0.095f, 0.090f, true),
        EditableTouchButton("chat", "Chat", "Chat", EditorScene.BATTLE, "chat", "chat", 0.315f, 0.095f, 0.088f, true),
        EditableTouchButton("orders_more", "More", "More", EditorScene.BATTLE, "orders_more", "orders_more", 0.325f, 0.095f, 0.088f, false),
        EditableTouchButton("cheat_menu", "Cheats", "Cheats", EditorScene.BATTLE, "cheats", "cheats", 0.045f, 0.340f, 0.092f, true),
        // Orders sub-pad (secondary menu)
        EditableTouchButton("orders_up", "Up", "Up", EditorScene.ORDERS, "up", "up", 0.840f, 0.420f, 0.112f, true),
        EditableTouchButton("orders_choose", "Choose", "Choose", EditorScene.ORDERS, "right", "right", 0.920f, 0.580f, 0.112f, true),
        EditableTouchButton("orders_down", "Down", "Down", EditorScene.ORDERS, "down", "down", 0.840f, 0.740f, 0.112f, true),
        EditableTouchButton("orders_back", "Back", "Back", EditorScene.ORDERS, "left", "left", 0.760f, 0.580f, 0.112f, true),
        EditableTouchButton("cheat_console_o", "Console", "Console", EditorScene.ORDERS, "console", "console", 0.105f, 0.340f, 0.092f, true),
        // World Map
        EditableTouchButton("stop_rest", "Rest", "Rest", EditorScene.CAMPAIGN_MAP, "rest", "rest", 0.065f, 0.720f, 0.108f, true),
        EditableTouchButton("fast_travel", "Fast", "Fast", EditorScene.CAMPAIGN_MAP, "fast_travel", "fast_travel", 0.145f, 0.720f, 0.108f, true),
        EditableTouchButton("map_camera", "Follow", "Follow", EditorScene.CAMPAIGN_MAP, "map_follow", "map_follow", 0.855f, 0.720f, 0.108f, true),
        EditableTouchButton("map_look", "Look", "Look", EditorScene.CAMPAIGN_MAP, "map_look", "map_look", 0.935f, 0.720f, 0.108f, true),
        EditableTouchButton("cheat_console_m", "Console", "Console", EditorScene.CAMPAIGN_MAP, "console", "console", 0.045f, 0.220f, 0.092f, true),
        EditableTouchButton("cheat_teleport", "Teleport", "Teleport", EditorScene.CAMPAIGN_MAP, "teleport", "teleport", 0.045f, 0.460f, 0.092f, true),
        EditableTouchButton("cheat_reveal_map", "Reveal Map", "Reveal Map", EditorScene.CAMPAIGN_MAP, "reveal_map", "reveal_map", 0.045f, 0.580f, 0.092f, true),
        // Inventory / Trade / Loot
        EditableTouchButton("trade_ctrl", "Ctrl", "Ctrl", EditorScene.TRADE, "stack_all", "stack_all", 0.935f, 0.560f, 0.108f, true),
        EditableTouchButton("cheat_gold", "+1000 Gold", "+1000 Gold", EditorScene.TRADE, "gold", "gold", 0.045f, 0.460f, 0.092f, true),
        EditableTouchButton("cheat_console_t", "Console", "Console", EditorScene.TRADE, "console", "console", 0.045f, 0.580f, 0.092f, true),
        // Party
        EditableTouchButton("party_stack", "Stack", "Stack", EditorScene.PARTY, "stack_all", "stack_all", 0.935f, 0.420f, 0.108f, true),
        EditableTouchButton("party_ten", "10", "10", EditorScene.PARTY, "ten", "ten", 0.935f, 0.580f, 0.108f, true),
        EditableTouchButton("cheat_party_xp", "+1000 XP", "+1000 XP", EditorScene.PARTY, "xp", "xp", 0.045f, 0.460f, 0.092f, true),
        EditableTouchButton("cheat_console_p", "Console", "Console", EditorScene.PARTY, "console", "console", 0.045f, 0.580f, 0.092f, true),
        // Cheats drawer & Utility
        EditableTouchButton("cheat_console_b", "Console", "Console", EditorScene.CHEATS, "console", "console", 0.105f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_heal", "Heal", "Heal", EditorScene.CHEATS, "heal_self", "heal_self", 0.165f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_heal_horse", "Heal Horse", "Heal Horse", EditorScene.CHEATS, "heal_horse", "heal_horse", 0.225f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_ko_one", "KO Enemy", "KO Enemy", EditorScene.CHEATS, "ko_enemy", "ko_enemy", 0.285f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_ko_all", "KO All", "KO All", EditorScene.CHEATS, "ko_all", "ko_all", 0.345f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_slowmo", "Slow-Mo", "Slow-Mo", EditorScene.CHEATS, "slowmo", "slowmo", 0.405f, 0.340f, 0.092f, true),
        EditableTouchButton("cheat_ai_ctrl", "AI Control", "AI Control", EditorScene.CHEATS, "ai_ctrl", "ai_ctrl", 0.465f, 0.340f, 0.092f, true),
        EditableTouchButton("soft_keyboard", "Keyboard", "Keyboard", EditorScene.CHEATS, "keyboard", "keyboard", 0.945f, 0.095f, 0.095f, true)
    )

    val ORDERS_WHEEL_KEYS: List<String> = listOf(
        "wheel_orders_0", "wheel_orders_1", "wheel_orders_2",
        "wheel_orders_3", "wheel_orders_4", "wheel_orders_5"
    )
    const val ORDERS_WHEEL_CANCEL_KEY: String = "wheel_orders_cancel"
    val WEAPON_WHEEL_KEYS: List<String> = listOf(
        "wheel_weapon_0", "wheel_weapon_1", "wheel_weapon_2", "wheel_weapon_3"
    )
    const val WEAPON_WHEEL_NEXT_KEY: String = "wheel_weapon_next"

    val DEFAULT_WHEEL_LABELS: Map<String, String> = mapOf(
        "wheel_orders_0" to "CHARGE",
        "wheel_orders_1" to "FOLLOW",
        "wheel_orders_2" to "HOLD",
        "wheel_orders_3" to "CAV",
        "wheel_orders_4" to "ARCH",
        "wheel_orders_5" to "INF",
        "wheel_orders_cancel" to "CANCEL",
        "wheel_weapon_0" to "MODE",
        "wheel_weapon_1" to "KICK",
        "wheel_weapon_2" to "DROP",
        "wheel_weapon_3" to "SHIELD",
        "wheel_weapon_next" to "NEXT"
    )

    fun parseWheelLabels(rawJson: String?): Map<String, String> {
        val out = LinkedHashMap<String, String>()
        if (rawJson.isNullOrBlank()) return out
        return try {
            val meta = JSONObject(rawJson).optJSONObject("meta") ?: return out
            for (k in DEFAULT_WHEEL_LABELS.keys) {
                val lbl = meta.optJSONObject(k)?.optString("label", "")?.trim().orEmpty()
                // The engine's own English name is no choice of the player's: it shows translated.
                if (lbl.isNotEmpty() && lbl != DEFAULT_WHEEL_LABELS[k]) out[k] = lbl.take(18)
            }
            out
        } catch (_: Throwable) {
            out
        }
    }

    fun modButtonsFromCatalog(items: List<ModKeybindDef>): List<EditableTouchButton> =
        items.take(10).mapIndexed { i, item ->
            val ex = if (i < 5) (0.045f + i * 0.068f) else (0.560f + (i - 5) * 0.068f)
            val ey = if (i < 5) 0.235f else 0.095f
            EditableTouchButton(
                id = item.id,
                defaultLabel = item.label,
                label = item.label,
                scene = EditorScene.MODS,
                defaultIcon = "star",
                icon = "star",
                nx = ex,
                ny = ey,
                sizeShort = 0.090f,
                visible = true
            )
        }

    // Buttons the player adds, each with a key of their choice. The engine reads them from the same
    // JSON (`sync_user_buttons_locked` in `input_hub.h`): ids start with this prefix.
    const val USER_BUTTON_PREFIX: String = "user_key_"
    const val MAX_USER_BUTTONS: Int = 12
    private val USER_BUTTON_SCENES: Map<EditorScene, String> = mapOf(
        EditorScene.BATTLE to "battle",
        EditorScene.ORDERS to "orders",
        EditorScene.CAMPAIGN_MAP to "campaign_map",
        EditorScene.TRADE to "trade",
        EditorScene.PARTY to "party"
    )

    fun canAddUserButton(buttons: List<EditableTouchButton>, scene: EditorScene): Boolean =
        scene in USER_BUTTON_SCENES && buttons.count { it.isUserButton } < MAX_USER_BUTTONS

    fun newUserButton(
        buttons: List<EditableTouchButton>,
        scene: EditorScene,
        name: String,
        dikCode: Int,
        needCtrl: Boolean = false,
        needShift: Boolean = false,
        needAlt: Boolean = false
    ): EditableTouchButton {
        val used = buttons.map { it.id }.toSet()
        val n = generateSequence(1) { it + 1 }.first { "$USER_BUTTON_PREFIX$it" !in used }
        return userButton(n, scene, dikCode, needCtrl, needShift, needAlt).let { b ->
            val label = name.trim().take(18).ifEmpty { b.defaultLabel }
            b.copy(label = label)
        }
    }

    private fun userButton(
        n: Int,
        scene: EditorScene,
        dikCode: Int,
        needCtrl: Boolean,
        needShift: Boolean,
        needAlt: Boolean
    ): EditableTouchButton {
        val b = EditableTouchButton(
            id = "$USER_BUTTON_PREFIX$n",
            defaultLabel = "",
            label = "",
            scene = scene,
            defaultIcon = "star",
            icon = "star",
            nx = 0.36f + ((n - 1) % 5) * 0.07f,
            ny = 0.30f + ((n - 1) / 5 % 3) * 0.16f,
            sizeShort = 0.100f,
            dikCode = dikCode,
            needCtrl = needCtrl,
            needShift = needShift,
            needAlt = needAlt
        )
        val key = b.keyDescription.take(18)
        return b.copy(defaultLabel = key, label = key)
    }

    private fun userButtonsFromJson(rawJson: String?): List<EditableTouchButton> {
        if (rawJson.isNullOrBlank()) return emptyList()
        return try {
            val meta = JSONObject(rawJson).optJSONObject("meta") ?: return emptyList()
            val out = ArrayList<EditableTouchButton>()
            for (id in meta.keys()) {
                val n = id.removePrefix(USER_BUTTON_PREFIX).toIntOrNull() ?: continue
                if (!id.startsWith(USER_BUTTON_PREFIX) || n < 1) continue
                val m = meta.optJSONObject(id) ?: continue
                val dik = m.optInt("dik", 0)
                if (dik !in 1..255) continue
                val scene = USER_BUTTON_SCENES.entries.firstOrNull { it.value == m.optString("scene") }?.key
                    ?: EditorScene.BATTLE
                out.add(
                    userButton(
                        n, scene, dik,
                        m.optInt("ctrl", 0) != 0, m.optInt("shift", 0) != 0, m.optInt("alt", 0) != 0
                    )
                )
            }
            out.sortedBy { it.id.removePrefix(USER_BUTTON_PREFIX).toInt() }.take(MAX_USER_BUTTONS)
        } catch (_: Throwable) {
            emptyList()
        }
    }

    fun parseLayout(
        rawJson: String?,
        detectedModItems: List<ModKeybindDef> = emptyList()
    ): Pair<List<EditableTouchButton>, TouchThemeSpec> {
        val base = (defaultButtons() + modButtonsFromCatalog(detectedModItems) + userButtonsFromJson(rawJson)).toMutableList()
        var theme = TouchThemeSpec()
        if (rawJson.isNullOrBlank()) return base to theme
        return try {
            val root = JSONObject(rawJson)
            val buttonsObj = root.optJSONObject("buttons")
            val metaObj = root.optJSONObject("meta")
            for (i in base.indices) {
                val b = base[i]
                var cur = b
                val arr = buttonsObj?.optJSONArray(b.id)
                    ?: (if (b.id == "battle_tab") buttonsObj?.optJSONArray("leave") else null)
                    ?: (if (b.id == "game_esc") buttonsObj?.optJSONArray("pause_drawer") else null)
                if (arr != null && arr.length() >= 3) {
                    val nx = arr.optDouble(0, cur.nx.toDouble()).toFloat().coerceIn(0.03f, 0.97f)
                    val ny = arr.optDouble(1, cur.ny.toDouble()).toFloat().coerceIn(0.04f, 0.96f)
                    val sz = arr.optDouble(2, cur.sizeShort.toDouble()).toFloat().coerceIn(0.06f, 0.24f)
                    val vis = if (arr.length() >= 4) arr.optInt(3, if (cur.visible) 1 else 0) != 0 else cur.visible
                    cur = cur.copy(nx = nx, ny = ny, sizeShort = sz, visible = vis)
                }
                val m = metaObj?.optJSONObject(b.id)
                if (m != null) {
                    val lbl = m.optString("label", "").trim().ifEmpty { cur.label }
                    val ic = m.optString("icon", "").trim().ifEmpty { cur.icon }
                    val custIc = m.optInt("custom_icon", 0) != 0
                    val fill = m.optString("fill", "").trim().takeIf { it.startsWith("#") && it.length == 7 }
                    val rim = m.optString("rim", "").trim().takeIf { it.startsWith("#") && it.length == 7 }
                    cur = cur.copy(label = lbl, icon = ic, customIcon = custIc, customFillHex = fill, customRimHex = rim)
                }
                base[i] = cur
            }
            val t = root.optJSONObject("theme")
            if (t != null) {
                fun pick(k: String, def: String) =
                    t.optString(k, "").trim().takeIf { it.startsWith("#") && it.length == 7 } ?: def
                theme = TouchThemeSpec(
                    name = "Custom",
                    fill = pick("fill", theme.fill),
                    rim = pick("rim", theme.rim),
                    activeFill = pick("active_fill", theme.activeFill),
                    activeRim = pick("active_rim", theme.activeRim),
                    icon = pick("icon", theme.icon),
                    activeIcon = pick("active_icon", theme.activeIcon),
                    wheelFill = pick("wheel_fill", theme.wheelFill),
                    wheelActive = pick("wheel_active", theme.wheelActive),
                    wheelRim = pick("wheel_rim", theme.wheelRim)
                )
            }
            base to theme
        } catch (_: Throwable) {
            base to theme
        }
    }

    fun serializeLayout(
        buttons: List<EditableTouchButton>,
        theme: TouchThemeSpec,
        existingJson: String? = null,
        wheelLabels: Map<String, String> = emptyMap()
    ): String {
        val btns = JSONObject()
        val meta = JSONObject()
        if (!existingJson.isNullOrBlank()) {
            try {
                val prev = JSONObject(existingJson)
                prev.optJSONObject("buttons")?.let { prevBtns ->
                    val keys = prevBtns.keys()
                    while (keys.hasNext()) {
                        val k = keys.next()
                        // The player's own buttons all come from `buttons`; a deleted one stays deleted.
                        if (!k.startsWith(USER_BUTTON_PREFIX)) btns.put(k, prevBtns.get(k))
                    }
                }
                prev.optJSONObject("meta")?.let { prevMeta ->
                    val keys = prevMeta.keys()
                    while (keys.hasNext()) {
                        val k = keys.next()
                        if (!k.startsWith(USER_BUTTON_PREFIX)) meta.put(k, prevMeta.get(k))
                    }
                }
            } catch (_: Throwable) {
            }
        }
        for (b in buttons) {
            btns.put(
                b.id,
                JSONArray()
                    .put(b.nx.toDouble())
                    .put(b.ny.toDouble())
                    .put(b.sizeShort.toDouble())
                    .put(if (b.visible) 1 else 0)
            )
            val m = JSONObject()
                .put("label", b.label.ifBlank { b.defaultLabel })
                .put("icon", b.icon.ifBlank { b.defaultIcon })
            if (b.isUserButton) {
                m.put("dik", b.dikCode).put("scene", USER_BUTTON_SCENES[b.scene] ?: "battle")
                if (b.needCtrl) m.put("ctrl", 1)
                if (b.needShift) m.put("shift", 1)
                if (b.needAlt) m.put("alt", 1)
            }
            if (b.customIcon) m.put("custom_icon", 1)
            if (!b.customFillHex.isNullOrBlank()) m.put("fill", b.customFillHex)
            if (!b.customRimHex.isNullOrBlank()) m.put("rim", b.customRimHex)
            meta.put(b.id, m)
        }
        for ((wk, rawLbl) in wheelLabels) {
            if (wk !in DEFAULT_WHEEL_LABELS) continue
            val clean = rawLbl.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ').trim().take(18)
            if (clean.isNotEmpty()) {
                meta.put(wk, JSONObject().put("label", clean))
            } else {
                meta.remove(wk)
            }
        }
        val th = JSONObject()
            .put("fill", theme.fill)
            .put("rim", theme.rim)
            .put("active_fill", theme.activeFill)
            .put("active_rim", theme.activeRim)
            .put("icon", theme.icon)
            .put("active_icon", theme.activeIcon)
            .put("wheel_fill", theme.wheelFill)
            .put("wheel_active", theme.wheelActive)
            .put("wheel_rim", theme.wheelRim)
        return JSONObject()
            .put("version", 2)
            .put("buttons", btns)
            .put("meta", meta)
            .put("theme", th)
            .toString()
    }

    /** A layout taken from another module: `copiedIds` are the buttons that came from it. */
    class CopiedLayout(
        val buttons: List<EditableTouchButton>,
        val theme: TouchThemeSpec,
        val wheelLabels: Map<String, String>,
        val copiedIds: List<String>
    )

    /**
     * What a save after [copyLayout] keeps of keys the editor does not know: this module's own.
     * The other module's stay out (both number their mod keys alike), and so do this one's wheel
     * names, which the copy replaced.
     */
    fun baseAfterCopy(ownJson: String?): String? = try {
        ownJson?.takeIf { it.isNotBlank() }?.let { raw ->
            JSONObject(raw).apply {
                optJSONObject("meta")?.let { meta -> DEFAULT_WHEEL_LABELS.keys.forEach { meta.remove(it) } }
            }.toString()
        }
    } catch (_: Throwable) {
        null
    }

    /**
     * Another module's layout for this one: every button of the game and the player's own ones as
     * they are there. `current`'s buttons for this module's own keys (the Mods page) stay, since
     * the other module's keys do something else. Null when `sourceJson` is not a layout.
     */
    fun copyLayout(sourceJson: String, current: List<EditableTouchButton>): CopiedLayout? {
        try {
            if (JSONObject(sourceJson).optJSONObject("buttons") == null) return null
        } catch (_: Throwable) {
            return null
        }
        val (parsed, theme) = parseLayout(sourceJson)
        val ownKeys = current.filter { it.scene == EditorScene.MODS }
        val ownIds = ownKeys.map { it.id }.toSet()
        val copied = parsed.filter { it.id !in ownIds }
        return CopiedLayout(copied + ownKeys, theme, parseWheelLabels(sourceJson), copied.map { it.id })
    }

    fun parseHexColor(hex: String, fallback: Color = Color(0xFF1A1C21)): Color {
        return try {
            val clean = hex.removePrefix("#")
            if (clean.length != 6) fallback else Color(0xFF000000L or clean.toLong(16))
        } catch (_: Throwable) {
            fallback
        }
    }

    fun rgbToHex(r: Int, g: Int, b: Int): String =
        String.format(Locale.US, "#%02X%02X%02X", r.coerceIn(0, 255), g.coerceIn(0, 255), b.coerceIn(0, 255))
}

internal data class ConnectedInputDevices(
    val hasController: Boolean = false,
    val hasKeyboard: Boolean = false,
    val hasMouse: Boolean = false
)

internal fun classifyInputDevice(
    isVirtual: Boolean,
    isExternal: Boolean,
    sources: Int,
    keyboardType: Int,
    hasAlphaKeys: Boolean
): ConnectedInputDevices {
    if (isVirtual) return ConnectedInputDevices()
    val hasPad = (sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
        (sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
    // Exclude Android's built-in Virtual / internal gpio-keys / sensor nodes by requiring
    // an external alphabetic hardware keyboard with real letter/space keys.
    val hasKbd = isExternal &&
        (sources and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD &&
        keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC &&
        hasAlphaKeys
    val hasMouse = isExternal && (sources and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE
    return ConnectedInputDevices(hasController = hasPad, hasKeyboard = hasKbd, hasMouse = hasMouse)
}

internal fun detectConnectedInputDevices(): ConnectedInputDevices {
    var hasPad = false
    var hasKbd = false
    var hasMouse = false
    for (id in InputDevice.getDeviceIds()) {
        val d = InputDevice.getDevice(id) ?: continue
        if (d.isVirtual) continue
        val isExternalAlphaKbd = d.isExternal &&
            (d.sources and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD &&
            d.keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC
        val hasAlphaKeys = if (isExternalAlphaKbd) {
            try {
                d.hasKeys(KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_W, KeyEvent.KEYCODE_SPACE).all { it }
            } catch (_: Throwable) {
                false
            }
        } else {
            false
        }
        val c = classifyInputDevice(
            isVirtual = d.isVirtual,
            isExternal = d.isExternal,
            sources = d.sources,
            keyboardType = d.keyboardType,
            hasAlphaKeys = hasAlphaKeys
        )
        if (c.hasController) hasPad = true
        if (c.hasKeyboard) hasKbd = true
        if (c.hasMouse) hasMouse = true
    }
    return ConnectedInputDevices(hasController = hasPad, hasKeyboard = hasKbd, hasMouse = hasMouse)
}

private enum class WheelPreviewMode(@StringRes val labelRes: Int) {
    OFF(R.string.controls_wheel_mode_off),
    ORDERS(R.string.controls_wheel_mode_orders),
    WEAPON(R.string.controls_wheel_mode_weapon)
}

private val ORDERS_WHEEL_ITEMS: List<Pair<String, Int>> = listOf(
    "sword" to R.string.controls_wheel_charge,
    "right" to R.string.controls_wheel_follow,
    "shield" to R.string.controls_wheel_hold,
    "mount" to R.string.controls_wheel_cav,
    "zoom" to R.string.controls_wheel_arch,
    "formation" to R.string.controls_wheel_inf
)

private val WEAPON_WHEEL_ITEMS: List<Pair<String, Int>> = listOf(
    "weapon_mode" to R.string.controls_wheel_mode,
    "kick" to R.string.controls_wheel_kick,
    "drop" to R.string.controls_wheel_drop,
    "next_shield" to R.string.controls_wheel_shield
)

@Composable
private fun themePresetDisplayName(name: String): String = when (name) {
    "Iron & Gold" -> stringResource(R.string.controls_theme_iron_gold)
    "Midnight" -> stringResource(R.string.controls_theme_midnight)
    "Crimson" -> stringResource(R.string.controls_theme_crimson)
    "Emerald" -> stringResource(R.string.controls_theme_emerald)
    "Minimal" -> stringResource(R.string.controls_theme_minimal)
    "Custom" -> stringResource(R.string.controls_theme_custom)
    else -> name
}

@Composable
fun ControlsEditorScreen(
    moduleName: String,
    iconRefreshVersion: Int,
    onRequestPickExternalIcon: (buttonId: String) -> Unit,
    onClose: () -> Unit,
    initialTab: ControlsInputTab = ControlsInputTab.TOUCH,
    knownModules: List<String> = emptyList()
) {
    val context = LocalContext.current
    val filesDir = context.filesDir
    val colors = LocalWseColors.current

    var prefs by remember(moduleName) {
        mutableStateOf(ModuleProfileStore.loadControlsPrefs(filesDir, moduleName))
    }
    var gamepadBindings by remember(moduleName) {
        mutableStateOf(GamepadBindings.load(filesDir, moduleName))
    }
    val detectedModCatalog = remember(moduleName) {
        DetectedModCatalog.load(filesDir, moduleName)
    }
    val initialLayoutJson = remember(moduleName) {
        ModuleProfileStore.loadTouchLayoutJson(filesDir, moduleName)
    }
    val initialParsed = remember(moduleName, initialLayoutJson, detectedModCatalog) {
        ControlsEditorCodec.parseLayout(initialLayoutJson, detectedModCatalog.items)
    }
    // What a save keeps of keys the editor does not know (`baseAfterCopy`).
    var baseLayoutJson by remember(moduleName) { mutableStateOf(initialLayoutJson) }
    var buttons by remember(moduleName) { mutableStateOf(initialParsed.first) }
    var theme by remember(moduleName) { mutableStateOf(initialParsed.second) }
    var wheelLabels by remember(moduleName) {
        mutableStateOf(ControlsEditorCodec.parseWheelLabels(initialLayoutJson))
    }
    var activeInputTab by rememberSaveable(initialTab) { mutableStateOf(initialTab) }
    var selectedScene by rememberSaveable { mutableStateOf(EditorScene.BATTLE) }
    var selectedButtonId by rememberSaveable { mutableStateOf<String?>(null) }
    var wheelPreviewMode by rememberSaveable { mutableStateOf(WheelPreviewMode.OFF) }
    var wheelPreviewWedge by rememberSaveable { mutableIntStateOf(0) }
    var showResetDialog by remember { mutableStateOf(false) }
    var showAddButtonDialog by remember { mutableStateOf(false) }
    var showChangeKeyDialog by remember { mutableStateOf(false) }
    // Other modules with a saved touch layout, whose layout can be copied to this one.
    var layoutSources by remember(moduleName) { mutableStateOf<List<ModuleProfileStore.LayoutSource>>(emptyList()) }
    LaunchedEffect(moduleName, knownModules) {
        layoutSources = withContext(Dispatchers.IO) {
            ModuleProfileStore.touchLayoutSources(filesDir, moduleName, knownModules)
        }
    }
    var showCopyLayoutDialog by remember { mutableStateOf(false) }
    var copyLayoutFrom by remember { mutableStateOf<ModuleProfileStore.LayoutSource?>(null) }
    // Pictures of a copied layout: shown at once, copied when the player saves (Cancel changes nothing).
    var pendingIcons by remember(moduleName) {
        mutableStateOf<Pair<ModuleProfileStore.LayoutSource, List<String>>?>(null)
    }
    var customIconBitmaps by remember { mutableStateOf<Map<String, ImageBitmap>>(emptyMap()) }

    // Reload custom button PNG bitmaps off the UI thread whenever user picks a new external image.
    LaunchedEffect(iconRefreshVersion) {
        // A picture picked after the copy is the player's own.
        val sid = selectedButtonId
        if (iconRefreshVersion > 0 && sid != null) pendingIcons = pendingIcons?.let { (from, ids) -> from to (ids - sid) }
    }
    LaunchedEffect(moduleName, iconRefreshVersion, pendingIcons) {
        val pending = pendingIcons
        val loaded = withContext(Dispatchers.IO) {
            val map = HashMap<String, ImageBitmap>()
            val copied = pending?.second.orEmpty().map { ModuleProfileStore.buttonIconFile(filesDir, moduleName, it).name }.toSet()
            val own = ModuleProfileStore.buttonIconsDir(filesDir, moduleName).listFiles().orEmpty().filter { it.name !in copied }
            val others = pending?.let { ModuleProfileStore.sourceIconsDir(it.first).listFiles() }.orEmpty().filter { it.name in copied }
            (own + others).forEach { f ->
                if (f.isFile && f.name.endsWith(".png")) {
                    try {
                        val bmp: Bitmap? = BitmapFactory.decodeFile(f.absolutePath)
                        if (bmp != null) map[f.name.removeSuffix(".png")] = bmp.asImageBitmap()
                    } catch (_: Throwable) {
                    }
                }
            }
            map
        }
        customIconBitmaps = loaded
        // Mark any button whose external PNG now exists as customIcon = true if it was just picked.
        if (iconRefreshVersion > 0 && selectedButtonId != null) {
            val sid = selectedButtonId!!
            if (loaded.containsKey(sid)) {
                buttons = buttons.map { if (it.id == sid) it.copy(customIcon = true) else it }
            }
        }
    }

    fun persistAll() {
        ModuleProfileStore.saveControlsPrefs(filesDir, moduleName, prefs)
        GamepadBindings.save(filesDir, moduleName, gamepadBindings)
        val saved = ModuleProfileStore.saveTouchLayoutJson(
            filesDir,
            moduleName,
            ControlsEditorCodec.serializeLayout(buttons, theme, existingJson = baseLayoutJson,
                wheelLabels = TouchNames.withoutBuiltInWedges(context, wheelLabels))
        )
        pendingIcons?.let { (from, ids) ->
            // After the layout, so that a full storage never leaves the pictures without it.
            if (!saved || !ModuleProfileStore.copyButtonIcons(filesDir, from, moduleName, ids)) {
                Toast.makeText(context, R.string.controls_copy_layout_failed, Toast.LENGTH_LONG).show()
            }
            pendingIcons = null
        }
    }

    BackHandler {
        onClose()
    }

    val sceneList = remember(detectedModCatalog) { if (detectedModCatalog.items.isNotEmpty()) EditorScene.entries else EditorScene.entries.filter { it != EditorScene.MODS } }
    val sceneTabs = sceneList.map { WseCategoryTab(stringResource(it.labelRes)) }
    val visibleInScene = remember(buttons, selectedScene, prefs.reduceMapButtonsToGestures, prefs.tradeCtrlMode) {
        buttons.filter { b ->
            if (b.scene != selectedScene) return@filter false
            if (selectedScene == EditorScene.CAMPAIGN_MAP && prefs.reduceMapButtonsToGestures &&
                (b.id == "map_look" || b.id == "map_camera")
            ) return@filter false
            if (selectedScene == EditorScene.TRADE && b.id == "trade_ctrl" && prefs.tradeCtrlMode == 2) {
                return@filter false
            }
            true
        }
    }
    val selectedButton = remember(buttons, selectedButtonId) {
        buttons.firstOrNull { it.id == selectedButtonId }
    }

    var connectedDevices by remember { mutableStateOf(detectConnectedInputDevices()) }
    DisposableEffect(context) {
        val im = context.getSystemService(Context.INPUT_SERVICE) as? InputManager
        val listener = object : InputManager.InputDeviceListener {
            override fun onInputDeviceAdded(deviceId: Int) {
                connectedDevices = detectConnectedInputDevices()
            }
            override fun onInputDeviceRemoved(deviceId: Int) {
                connectedDevices = detectConnectedInputDevices()
            }
            override fun onInputDeviceChanged(deviceId: Int) {
                connectedDevices = detectConnectedInputDevices()
            }
        }
        im?.registerInputDeviceListener(listener, null)
        onDispose { im?.unregisterInputDeviceListener(listener) }
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .wseBackdrop(colors.accent)
            .windowInsetsPadding(WindowInsets.safeDrawing)
            .focusProperties { canFocus = false }  // a tap on the background only; a controller skips it
            .clickable(
                indication = null,
                interactionSource = remember { MutableInteractionSource() }
            ) {}
            .verticalScroll(rememberScrollState()),
        contentAlignment = Alignment.TopCenter
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .widthIn(max = 860.dp)
                .padding(horizontal = 16.dp, vertical = 18.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            BoxWithConstraints(modifier = Modifier.fillMaxWidth()) {
                val compactHeader = maxWidth < 500.dp
                if (compactHeader) {
                    Column(
                        modifier = Modifier.fillMaxWidth(),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Text(
                            text = stringResource(R.string.controls_editor_title),
                            style = MaterialTheme.typography.headlineMedium,
                            color = colors.onSurface,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.End),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            WseTextButton(text = stringResource(R.string.common_cancel), onClick = onClose)
                            WseTextButton(text = stringResource(R.string.common_reset), onClick = { showResetDialog = true })
                            WsePrimaryButton(
                                text = stringResource(R.string.common_save),
                                onClick = {
                                    persistAll()
                                    onClose()
                                }
                            )
                        }
                    }
                } else {
                    WseScreenHeader(
                        title = stringResource(R.string.controls_editor_title),
                        trailing = {
                            Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                                WseTextButton(text = stringResource(R.string.common_cancel), onClick = onClose)
                                WseTextButton(text = stringResource(R.string.common_reset), onClick = { showResetDialog = true })
                                WsePrimaryButton(
                                    text = stringResource(R.string.common_save),
                                    onClick = {
                                        persistAll()
                                        onClose()
                                    }
                                )
                            }
                        }
                    )
                }
            }

            // Primary Input Mode Selector: Touch | Controller | Keyboard & Mouse
            val inputModeTabs = ControlsInputTab.entries.map { WseCategoryTab(stringResource(it.labelRes)) }
            WseCategoryStrip(
                tabs = inputModeTabs,
                selectedIndex = activeInputTab.ordinal,
                onSelect = { idx ->
                    activeInputTab = ControlsInputTab.entries[idx]
                    selectedButtonId = null
                }
            )

            when (activeInputTab) {
                ControlsInputTab.TOUCH -> {
                    WseStatusDot(
                        text = stringResource(R.string.controls_editor_subtitle, moduleName),
                        tone = WseStatusTone.Ready
                    )

                    WseCategoryStrip(
                        tabs = sceneTabs,
                        selectedIndex = sceneList.indexOf(selectedScene).coerceAtLeast(0),
                        onSelect = { idx ->
                            selectedScene = sceneList[idx]
                            selectedButtonId = null
                        }
                    )

                    // Interactive Touch Layout Preview Canvas (adapts to device aspect ratio: 4:3..21:9)
                    val effectiveWheelMode = when {
                        wheelPreviewMode != WheelPreviewMode.OFF -> wheelPreviewMode
                        selectedScene == EditorScene.BATTLE && selectedButtonId == "orders" -> WheelPreviewMode.ORDERS
                        selectedScene == EditorScene.BATTLE && selectedButtonId == "switch_weapon" -> WheelPreviewMode.WEAPON
                        else -> WheelPreviewMode.OFF
                    }
                    WseLeftToRight {
                        ControlsPreviewCanvas(
                            scene = selectedScene,
                            buttons = visibleInScene,
                            selectedButtonId = selectedButtonId,
                            wheelPreviewMode = effectiveWheelMode,
                            wheelPreviewWedge = wheelPreviewWedge,
                            wheelLabels = wheelLabels,
                            prefs = prefs,
                            theme = theme,
                            customIcons = customIconBitmaps,
                            onSelectButton = { id -> selectedButtonId = if (selectedButtonId == id) null else id },
                            onDragStartButton = { id -> selectedButtonId = id },
                            onDragDelta = { id, dxNorm, dyNorm ->
                                buttons = buttons.map { b ->
                                    if (b.id == id) {
                                        b.copy(
                                            nx = (b.nx + dxNorm).coerceIn(0.03f, 0.97f),
                                            ny = (b.ny + dyNorm).coerceIn(0.04f, 0.96f)
                                        )
                                    } else {
                                        b
                                    }
                                }
                            }
                        )
                    }

                    // Quick button selector strip so every button in this scene (including hidden or closely spaced secondary buttons) is 1-tap selectable.
                    if (visibleInScene.isNotEmpty()) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .horizontalScroll(rememberScrollState()),
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            for (btn in visibleInScene) {
                                val isSel = btn.id == selectedButtonId
                                Box(
                                    modifier = Modifier
                                        .clip(RoundedCornerShape(8.dp))
                                        .background(if (isSel) colors.primary.copy(alpha = 0.18f) else colors.surfaceContainer)
                                        .border(1.dp, if (isSel) colors.primary else colors.outline, RoundedCornerShape(8.dp))
                                        .wseFocusRing()
                                        .clickable { selectedButtonId = if (isSel) null else btn.id }
                                        .padding(horizontal = 9.dp, vertical = 4.dp)
                                ) {
                                    Text(
                                        text = TouchNames.shown(btn),
                                        style = MaterialTheme.typography.labelSmall,
                                        color = if (isSel) colors.primary else colors.onSurfaceVariant
                                    )
                                }
                            }
                        }
                    }

                    if (ControlsEditorCodec.canAddUserButton(buttons, selectedScene)) {
                        WseSecondaryButton(
                            text = stringResource(R.string.controls_add_button),
                            onClick = { showAddButtonDialog = true }
                        )
                    }

                    if (layoutSources.isNotEmpty()) {
                        WseSecondaryButton(
                            text = stringResource(R.string.controls_copy_layout),
                            onClick = { showCopyLayoutDialog = true }
                        )
                    }

                    // Progressive disclosure: Per-button inspector appears when any button on the canvas is tapped!
                    if (selectedButton != null) {
                        ButtonInspectorCard(
                            button = selectedButton,
                            hasExternalImage = customIconBitmaps.containsKey(selectedButton.id),
                            onUpdate = { updated ->
                                buttons = buttons.map { if (it.id == updated.id) updated else it }
                            },
                            onPickExternalImage = { onRequestPickExternalIcon(selectedButton.id) },
                            onClearExternalImage = {
                                ModuleProfileStore.deleteButtonIcon(filesDir, moduleName, selectedButton.id)
                                pendingIcons = pendingIcons?.let { (from, ids) -> from to (ids - selectedButton.id) }
                                customIconBitmaps = customIconBitmaps - selectedButton.id
                                buttons = buttons.map {
                                    if (it.id == selectedButton.id) it.copy(customIcon = false) else it
                                }
                            },
                            onChangeKey = { showChangeKeyDialog = true },
                            onDelete = {
                                ModuleProfileStore.deleteButtonIcon(filesDir, moduleName, selectedButton.id)
                                pendingIcons = pendingIcons?.let { (from, ids) -> from to (ids - selectedButton.id) }
                                customIconBitmaps = customIconBitmaps - selectedButton.id
                                buttons = buttons.filter { it.id != selectedButton.id }
                                selectedButtonId = null
                            },
                            onClose = { selectedButtonId = null }
                        )
                    }

                    // Core controls & gesture preferences
                    LauncherSectionHeader(title = stringResource(R.string.controls_section_buttons_gestures))
                    LauncherGroupedCard {
                        SwitchListItem(
                            headline = stringResource(R.string.controls_show_button_names),
                            supporting = stringResource(R.string.controls_show_button_names_supporting),
                            checked = prefs.showButtonLabels,
                            enabled = true,
                            onCheckedChange = { v -> prefs = prefs.copy(showButtonLabels = v) }
                        )
                        LauncherSectionDivider()
                        SwitchListItem(
                            headline = stringResource(R.string.controls_map_gestures),
                            supporting = stringResource(R.string.controls_map_gestures_supporting),
                            checked = prefs.reduceMapButtonsToGestures,
                            enabled = true,
                            onCheckedChange = { v -> prefs = prefs.copy(reduceMapButtonsToGestures = v) }
                        )
                        LauncherSectionDivider()
                        val ctrlOptions = listOf(
                            stringResource(R.string.controls_inventory_ctrl_toggle),
                            stringResource(R.string.controls_inventory_ctrl_hold),
                            stringResource(R.string.controls_inventory_ctrl_none)
                        )
                        TileGridListItem(
                            headline = stringResource(R.string.controls_inventory_ctrl_title),
                            supporting = stringResource(R.string.controls_inventory_ctrl_supporting),
                            options = ctrlOptions,
                            selectedIndex = prefs.tradeCtrlMode.coerceIn(0, 2),
                            columns = 3,
                            enabled = true,
                            onSelected = { idx -> prefs = prefs.copy(tradeCtrlMode = idx) }
                        )
                        LauncherSectionDivider()
                        FloatSliderListItem(
                            headline = stringResource(R.string.controls_touch_opacity),
                            persistedValue = prefs.touchOpacity,
                            minValue = 0.20f,
                            maxValue = 1.0f,
                            step = 0.05f,
                            enabled = true,
                            formatValue = { "${(it * 100f).roundToInt()}%" },
                            onCommitValue = { v -> prefs = prefs.copy(touchOpacity = v) }
                        )
                        LauncherSectionDivider()
                        FloatSliderListItem(
                            headline = stringResource(R.string.controls_overall_button_size),
                            persistedValue = prefs.buttonScale,
                            minValue = 0.70f,
                            maxValue = 1.45f,
                            step = 0.05f,
                            enabled = true,
                            formatValue = { "${(it * 100f).roundToInt()}%" },
                            onCommitValue = { v -> prefs = prefs.copy(buttonScale = v) }
                        )
                    }

                    // Theme presets + progressive custom colors for buttons & radial scroll wheels
                    LauncherSectionHeader(title = stringResource(R.string.controls_section_theme_colors))
                    LauncherGroupedCard {
                        Column(
                            modifier = Modifier.fillMaxWidth().padding(14.dp),
                            verticalArrangement = Arrangement.spacedBy(10.dp)
                        ) {
                            Text(
                                text = stringResource(R.string.controls_theme_style_title),
                                style = MaterialTheme.typography.titleSmall,
                                color = colors.onSurface
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                                horizontalArrangement = Arrangement.spacedBy(8.dp)
                            ) {
                                for (preset in ControlsEditorCodec.THEME_PRESETS) {
                                    val selected = preset.fill == theme.fill && preset.activeRim == theme.activeRim
                                    Row(
                                        modifier = Modifier
                                            .clip(RoundedCornerShape(10.dp))
                                            .background(if (selected) colors.primary.copy(alpha = 0.18f) else colors.surfaceContainer)
                                            .border(
                                                1.dp,
                                                if (selected) colors.primary else colors.outline,
                                                RoundedCornerShape(10.dp)
                                            )
                                            .wseFocusRing()
                                            .clickable { theme = preset }
                                            .padding(horizontal = 10.dp, vertical = 8.dp),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                                    ) {
                                        Box(
                                            modifier = Modifier
                                                .size(16.dp)
                                                .clip(CircleShape)
                                                .background(ControlsEditorCodec.parseHexColor(preset.fill))
                                                .border(2.dp, ControlsEditorCodec.parseHexColor(preset.activeRim), CircleShape)
                                        )
                                        Text(
                                            text = themePresetDisplayName(preset.name),
                                            style = MaterialTheme.typography.labelMedium,
                                            color = if (selected) colors.primary else colors.onSurface
                                        )
                                    }
                                }
                            }
                        }
                    }

                    ProgressiveDisclosureCard(
                        title = stringResource(R.string.controls_customize_colors_title),
                        subtitle = stringResource(R.string.controls_customize_colors_subtitle)
                    ) {
                        Column(
                            modifier = Modifier.fillMaxWidth().padding(14.dp),
                            verticalArrangement = Arrangement.spacedBy(12.dp)
                        ) {
                            // Interactive live radial scroll-wheel preview: toggle Orders / Weapon / Off
                            // and tap wedges directly to test highlight & icon colors live.
                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(10.dp))
                                    .background(Color(0xFF0E1117))
                                    .border(1.dp, colors.outline, RoundedCornerShape(10.dp))
                                    .padding(12.dp),
                                verticalArrangement = Arrangement.spacedBy(10.dp)
                            ) {
                                Row(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .wseFocusRing()
                                        .clickable {
                                            wheelPreviewMode = when (wheelPreviewMode) {
                                                WheelPreviewMode.OFF -> WheelPreviewMode.ORDERS
                                                WheelPreviewMode.ORDERS -> WheelPreviewMode.WEAPON
                                                WheelPreviewMode.WEAPON -> WheelPreviewMode.OFF
                                            }
                                            wheelPreviewWedge = 0
                                        },
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = Arrangement.SpaceBetween
                                ) {
                                    Column(
                                        modifier = Modifier.weight(1f),
                                        verticalArrangement = Arrangement.spacedBy(2.dp)
                                    ) {
                                        Text(
                                            text = stringResource(R.string.controls_wheel_preview_title),
                                            style = MaterialTheme.typography.labelMedium,
                                            color = colors.onSurface
                                        )
                                        Text(
                                            text = if (wheelPreviewMode == WheelPreviewMode.OFF) {
                                                stringResource(R.string.controls_wheel_preview_idle)
                                            } else {
                                                stringResource(R.string.controls_wheel_preview_active)
                                            },
                                            style = MaterialTheme.typography.bodySmall,
                                            color = colors.onSurfaceVariant
                                        )
                                    }
                                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                        for (mode in WheelPreviewMode.entries) {
                                            val active = wheelPreviewMode == mode
                                            Box(
                                                modifier = Modifier
                                                    .clip(RoundedCornerShape(8.dp))
                                                    .background(if (active) colors.primary.copy(alpha = 0.22f) else colors.surfaceContainer)
                                                    .border(1.dp, if (active) colors.primary else colors.outline, RoundedCornerShape(8.dp))
                                                    .wseFocusRing()
                                                    .clickable {
                                                        wheelPreviewMode = mode
                                                        wheelPreviewWedge = 0
                                                    }
                                                    .padding(horizontal = 9.dp, vertical = 5.dp)
                                            ) {
                                                Text(
                                                    text = stringResource(mode.labelRes),
                                                    style = MaterialTheme.typography.labelSmall,
                                                    color = if (active) colors.primary else colors.onSurface
                                                )
                                            }
                                        }
                                    }
                                }

                                if (wheelPreviewMode != WheelPreviewMode.OFF) {
                                    WseLeftToRight {
                                        InteractiveRadialWheelPreview(
                                            mode = wheelPreviewMode,
                                            selectedWedge = wheelPreviewWedge,
                                            wheelLabels = wheelLabels,
                                            theme = theme,
                                            onSelectWedge = { wheelPreviewWedge = it }
                                        )
                                    }
                                    val wKeys = if (wheelPreviewMode == WheelPreviewMode.ORDERS) {
                                        ControlsEditorCodec.ORDERS_WHEEL_KEYS
                                    } else {
                                        ControlsEditorCodec.WEAPON_WHEEL_KEYS
                                    }
                                    val wItems = if (wheelPreviewMode == WheelPreviewMode.ORDERS) {
                                        ORDERS_WHEEL_ITEMS
                                    } else {
                                        WEAPON_WHEEL_ITEMS
                                    }
                                    val selKey = wKeys[wheelPreviewWedge.coerceIn(0, wKeys.lastIndex)]
                                    val selDefault = stringResource(wItems[wheelPreviewWedge.coerceIn(0, wItems.lastIndex)].second)
                                    val centerKey = if (wheelPreviewMode == WheelPreviewMode.ORDERS) {
                                        ControlsEditorCodec.ORDERS_WHEEL_CANCEL_KEY
                                    } else {
                                        ControlsEditorCodec.WEAPON_WHEEL_NEXT_KEY
                                    }
                                    val centerDefault = stringResource(
                                        if (wheelPreviewMode == WheelPreviewMode.ORDERS) {
                                            R.string.controls_wheel_cancel
                                        } else {
                                            R.string.controls_wheel_next
                                        }
                                    )
                                    Row(
                                        modifier = Modifier.fillMaxWidth(),
                                        horizontalArrangement = Arrangement.spacedBy(8.dp)
                                    ) {
                                        OutlinedTextField(
                                            value = wheelLabels[selKey] ?: selDefault,
                                            onValueChange = { txt ->
                                                val clean = txt.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ').take(18)
                                                wheelLabels = wheelLabels + (selKey to clean)
                                            },
                                            label = { Text(selDefault) },
                                            singleLine = true,
                                            modifier = Modifier.weight(1f)
                                        )
                                        OutlinedTextField(
                                            value = wheelLabels[centerKey] ?: centerDefault,
                                            onValueChange = { txt ->
                                                val clean = txt.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ').take(18)
                                                wheelLabels = wheelLabels + (centerKey to clean)
                                            },
                                            label = { Text(centerDefault) },
                                            singleLine = true,
                                            modifier = Modifier.weight(1f)
                                        )
                                    }
                                }
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_button_fill), theme.fill) {
                                theme = theme.copy(name = "Custom", fill = it)
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_button_border), theme.rim) {
                                theme = theme.copy(name = "Custom", rim = it)
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_active_highlight), theme.activeRim) {
                                theme = theme.copy(name = "Custom", activeRim = it, wheelRim = it)
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_icon_name), theme.icon) {
                                theme = theme.copy(name = "Custom", icon = it)
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_wheel_bg), theme.wheelFill) {
                                theme = theme.copy(name = "Custom", wheelFill = it)
                            }
                            ColorSwatchPickerRow(stringResource(R.string.controls_color_wheel_active), theme.wheelActive) {
                                theme = theme.copy(name = "Custom", wheelActive = it)
                            }
                        }
                    }
                }

                ControlsInputTab.CONTROLLER -> {
                    VisualGamepadPanel(
                        bindings = gamepadBindings,
                        onBindingsChange = { gamepadBindings = it },
                        prefs = prefs,
                        onPrefsChange = { prefs = it },
                        controllerConnected = connectedDevices.hasController,
                        detectedModCatalog = detectedModCatalog
                    )
                }

                ControlsInputTab.KEYBOARD -> {
                    VisualKeyboardPanel(
                        prefs = prefs,
                        onPrefsChange = { prefs = it },
                        keyboardConnected = connectedDevices.hasKeyboard,
                        mouseConnected = connectedDevices.hasMouse
                    )
                }
            }

            Spacer(modifier = Modifier.height(12.dp))
        }
    }

    if (showAddButtonDialog) {
        AddModKeybindDialog(
            title = stringResource(R.string.controls_add_button),
            keys = ModKeybindCatalog.ALL_KEYS,
            initial = ModKeybindDef(id = "", label = "", dikCode = 0x0E),
            unnamedLabel = { "" }, // the button is then named after its key and modifiers
            onAdd = { def ->
                showAddButtonDialog = false
                val added = ControlsEditorCodec.newUserButton(
                    buttons, selectedScene, def.label, def.dikCode, def.needCtrl, def.needShift, def.needAlt
                )
                buttons = buttons + added
                selectedButtonId = added.id
            },
            onDismiss = { showAddButtonDialog = false }
        )
    }

    val keyButton = selectedButton
    if (showChangeKeyDialog && keyButton != null && keyButton.isUserButton) {
        AddModKeybindDialog(
            title = keyButton.label.ifBlank { keyButton.defaultLabel },
            keys = ModKeybindCatalog.ALL_KEYS,
            initial = ModKeybindDef(
                id = "",
                label = "",
                dikCode = keyButton.dikCode,
                needCtrl = keyButton.needCtrl,
                needShift = keyButton.needShift,
                needAlt = keyButton.needAlt
            ),
            askName = false,
            onAdd = { def ->
                showChangeKeyDialog = false
                val changed = keyButton.copy(
                    dikCode = def.dikCode,
                    needCtrl = def.needCtrl,
                    needShift = def.needShift,
                    needAlt = def.needAlt
                )
                val key = changed.keyDescription.take(18)
                // A button still named after its key follows the new key.
                val label = if (keyButton.label == keyButton.defaultLabel) key else keyButton.label
                buttons = buttons.map {
                    if (it.id == keyButton.id) changed.copy(defaultLabel = key, label = label) else it
                }
            },
            onDismiss = { showChangeKeyDialog = false }
        )
    }

    if (showCopyLayoutDialog) {
        WseContentDialog(
            title = stringResource(R.string.controls_copy_layout),
            confirm = WseDialogAction(stringResource(R.string.common_cancel)) { showCopyLayoutDialog = false }
        ) {
            Column(
                modifier = Modifier.fillMaxWidth().verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                for (source in layoutSources) {
                    WseSecondaryButton(
                        text = source.name,
                        onClick = {
                            showCopyLayoutDialog = false
                            copyLayoutFrom = source
                        },
                        modifier = Modifier.fillMaxWidth()
                    )
                }
            }
        }
    }

    copyLayoutFrom?.let { source ->
        WseDialog(
            title = stringResource(R.string.controls_copy_layout_title, source.name),
            text = stringResource(R.string.controls_copy_layout_text, source.name, moduleName),
            confirm = WseDialogAction(stringResource(R.string.controls_copy_layout_confirm)) {
                copyLayoutFrom = null
                val json = ModuleProfileStore.readTouchLayout(source)
                val copied = json?.let { ControlsEditorCodec.copyLayout(it, buttons) }
                if (copied == null) {
                    Toast.makeText(context, R.string.controls_copy_layout_failed, Toast.LENGTH_LONG).show()
                } else {
                    buttons = copied.buttons
                    theme = copied.theme
                    wheelLabels = copied.wheelLabels
                    ModuleProfileStore.readControlsPrefs(source)?.let { p ->
                        prefs = prefs.copy(
                            touchOpacity = p.touchOpacity,
                            buttonScale = p.buttonScale,
                            showButtonLabels = p.showButtonLabels,
                            reduceMapButtonsToGestures = p.reduceMapButtonsToGestures,
                            tradeCtrlMode = p.tradeCtrlMode
                        )
                    }
                    selectedButtonId = null
                    pendingIcons = source to copied.copiedIds
                    baseLayoutJson = ControlsEditorCodec.baseAfterCopy(initialLayoutJson)
                }
            },
            dismiss = WseDialogAction(stringResource(R.string.common_cancel)) { copyLayoutFrom = null },
            onDismissRequest = { copyLayoutFrom = null }
        )
    }

    if (showResetDialog) {
        WseDialog(
            title = stringResource(R.string.controls_reset_dialog_title, moduleName),
            text = stringResource(R.string.controls_reset_dialog_text, moduleName),
            confirm = WseDialogAction(stringResource(R.string.common_reset)) {
                showResetDialog = false
                buttons = ControlsEditorCodec.defaultButtons() + ControlsEditorCodec.modButtonsFromCatalog(detectedModCatalog.items)
                theme = TouchThemeSpec()
                wheelLabels = emptyMap()
                prefs = ModuleControlsPrefs()
                gamepadBindings = GamepadBindings()
                selectedButtonId = null
                ModuleProfileStore.buttonIconsDir(filesDir, moduleName).deleteRecursively()
                pendingIcons = null
                baseLayoutJson = null  // a Save now must not bring the old wheel names back
                customIconBitmaps = emptyMap()
                ModuleProfileStore.clearTouchLayout(filesDir, moduleName)
                ModuleProfileStore.saveControlsPrefs(filesDir, moduleName, prefs)
                GamepadBindings.save(filesDir, moduleName, gamepadBindings)
            },
            dismiss = WseDialogAction(stringResource(R.string.common_cancel)) { showResetDialog = false },
            onDismissRequest = { showResetDialog = false }
        )
    }
}

@Composable
private fun InteractiveRadialWheelPreview(
    mode: WheelPreviewMode,
    selectedWedge: Int,
    wheelLabels: Map<String, String>,
    theme: TouchThemeSpec,
    onSelectWedge: (Int) -> Unit
) {
    val items = if (mode == WheelPreviewMode.ORDERS) ORDERS_WHEEL_ITEMS else WEAPON_WHEEL_ITEMS
    val count = items.size
    val activeIdx = selectedWedge.coerceIn(0, count - 1)
    val wf = ControlsEditorCodec.parseHexColor(theme.wheelFill)
    val wa = ControlsEditorCodec.parseHexColor(theme.wheelActive)
    val wr = ControlsEditorCodec.parseHexColor(theme.wheelRim)
    val bf = ControlsEditorCodec.parseHexColor(theme.fill)
    val ar = ControlsEditorCodec.parseHexColor(theme.activeRim)
    val ic = ControlsEditorCodec.parseHexColor(theme.icon)
    val aic = ControlsEditorCodec.parseHexColor(theme.activeIcon)
    val stepDeg = 360f / count.toFloat()

    val currentActiveIdx by rememberUpdatedState(activeIdx)
    val currentOnSelectWedge by rememberUpdatedState(onSelectWedge)

    Column(
        modifier = Modifier.fillMaxWidth(),
        horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        BoxWithConstraints(
            modifier = Modifier
                .size(184.dp)
                .pointerInput(mode, count) {
                    detectTapGestures { pos ->
                        val cx = size.width * 0.5f
                        val cy = size.height * 0.5f
                        val dx = pos.x - cx
                        val dy = pos.y - cy
                        val dist = hypot(dx, dy)
                        if (dist > size.width * 0.16f) {
                            var deg = (atan2(dy.toDouble(), dx.toDouble()) * 180.0 / PI).toFloat() + 90f
                            if (deg < 0f) deg += 360f
                            val idx = (((deg + stepDeg * 0.5f) % 360f) / stepDeg).toInt().coerceIn(0, count - 1)
                            currentOnSelectWedge(idx)
                        } else {
                            currentOnSelectWedge((currentActiveIdx + 1) % count)
                        }
                    }
                }
        ) {
            val density = LocalDensity.current
            val boxPx = with(density) { maxWidth.toPx() }
            val rOutPx = boxPx * 0.47f
            val rInPx = rOutPx * 0.36f
            val rMidPx = (rInPx + rOutPx) * 0.52f
            val ringThickPx = rOutPx - rInPx
            val labelW = 48.dp
            val labelWPx = with(density) { labelW.toPx() }
            val labelHPx = with(density) { 11.dp.toPx() }
            Canvas(modifier = Modifier.fillMaxSize()) {
                val rOut = size.minDimension * 0.47f
                val rIn = rOut * 0.36f
                val ringThick = rOut - rIn
                val c = Offset(size.width * 0.5f, size.height * 0.5f)
                drawCircle(wf.copy(alpha = 0.92f), rOut, c)
                val startAngle = -90f + activeIdx * stepDeg - stepDeg * 0.5f
                drawArc(
                    color = wa.copy(alpha = 0.95f),
                    startAngle = startAngle,
                    sweepAngle = stepDeg,
                    useCenter = true,
                    topLeft = Offset(c.x - rOut, c.y - rOut),
                    size = androidx.compose.ui.geometry.Size(rOut * 2f, rOut * 2f)
                )
                for (i in 0 until count) {
                    val divRad = ((-90f + i * stepDeg - stepDeg * 0.5f) * PI / 180.0)
                    drawLine(
                        color = wr.copy(alpha = 0.45f),
                        start = Offset(c.x + cos(divRad).toFloat() * rIn, c.y + sin(divRad).toFloat() * rIn),
                        end = Offset(c.x + cos(divRad).toFloat() * rOut, c.y + sin(divRad).toFloat() * rOut),
                        strokeWidth = 1.4f
                    )
                    val midRad = ((-90f + i * stepDeg) * PI / 180.0)
                    val rMid = (rIn + rOut) * 0.52f
                    val ix = c.x + cos(midRad).toFloat() * rMid
                    val iy = c.y + sin(midRad).toFloat() * rMid - ringThick * 0.14f
                    drawTouchIcon(
                        iconName = items[i].first,
                        cx = ix,
                        cy = iy,
                        radius = ringThick * 0.24f,
                        color = if (i == activeIdx) aic else ic
                    )
                }
                drawCircle(wr, rOut, c, style = Stroke(2.2f))
                drawCircle(bf, rIn, c)
                drawCircle(ar, rIn, c, style = Stroke(2.0f))
                drawTouchIcon(
                    iconName = if (mode == WheelPreviewMode.ORDERS) "orders" else "weapon",
                    cx = c.x,
                    cy = c.y - rIn * 0.20f,
                    radius = rIn * 0.36f,
                    color = aic
                )
            }
            // Crisp uniform wedge labels positioned in each sector + center action
            for (i in 0 until count) {
                val midRad = ((-90f + i * stepDeg) * PI / 180.0)
                val lx = boxPx * 0.5f + cos(midRad).toFloat() * rMidPx
                val ly = boxPx * 0.5f + sin(midRad).toFloat() * rMidPx + ringThickPx * 0.22f
                Box(
                    contentAlignment = Alignment.Center,
                    modifier = Modifier
                        .offset {
                            IntOffset(
                                (lx - labelWPx * 0.5f).roundToInt(),
                                (ly - labelHPx * 0.5f).roundToInt()
                            )
                        }
                        .width(labelW)
                        .height(11.dp)
                ) {
                    Text(
                        text = wheelLabels[(if (mode == WheelPreviewMode.ORDERS) ControlsEditorCodec.ORDERS_WHEEL_KEYS else ControlsEditorCodec.WEAPON_WHEEL_KEYS)[i]]?.ifBlank { null } ?: stringResource(items[i].second),
                        color = if (i == activeIdx) aic else ic,
                        fontSize = 8.sp,
                        lineHeight = 9.5.sp,
                        fontWeight = if (i == activeIdx) FontWeight.Bold else FontWeight.Medium,
                        maxLines = 1,
                        textAlign = TextAlign.Center
                    )
                }
            }
            Box(
                contentAlignment = Alignment.Center,
                modifier = Modifier
                    .offset {
                        IntOffset(
                            (boxPx * 0.5f - labelWPx * 0.5f).roundToInt(),
                            (boxPx * 0.5f + rInPx * 0.34f - labelHPx * 0.5f).roundToInt()
                        )
                    }
                    .width(labelW)
                    .height(11.dp)
            ) {
                Text(
                    text = if (mode == WheelPreviewMode.ORDERS) {
                        wheelLabels[ControlsEditorCodec.ORDERS_WHEEL_CANCEL_KEY]?.ifBlank { null }
                            ?: stringResource(R.string.controls_wheel_cancel)
                    } else {
                        wheelLabels[ControlsEditorCodec.WEAPON_WHEEL_NEXT_KEY]?.ifBlank { null }
                            ?: stringResource(R.string.controls_wheel_next)
                    },
                    color = aic,
                    fontSize = 7.5.sp,
                    lineHeight = 9.sp,
                    fontWeight = FontWeight.Bold,
                    maxLines = 1,
                    textAlign = TextAlign.Center
                )
            }
        }
        Text(
            text = stringResource(R.string.controls_wheel_selected, stringResource(items[activeIdx].second)),
            style = MaterialTheme.typography.labelSmall,
            color = aic
        )
    }
}

@Composable
private fun ControlsPreviewCanvas(
    scene: EditorScene,
    buttons: List<EditableTouchButton>,
    selectedButtonId: String?,
    wheelPreviewMode: WheelPreviewMode,
    wheelPreviewWedge: Int,
    wheelLabels: Map<String, String> = emptyMap(),
    prefs: ModuleControlsPrefs,
    theme: TouchThemeSpec,
    customIcons: Map<String, ImageBitmap>,
    onSelectButton: (String) -> Unit,
    onDragStartButton: (String) -> Unit,
    onDragDelta: (String, Float, Float) -> Unit
) {
    val colors = LocalWseColors.current
    val fillCol = ControlsEditorCodec.parseHexColor(theme.fill)
    val rimCol = ControlsEditorCodec.parseHexColor(theme.rim)
    val activeFillCol = ControlsEditorCodec.parseHexColor(theme.activeFill)
    val activeRimCol = ControlsEditorCodec.parseHexColor(theme.activeRim)
    val iconCol = ControlsEditorCodec.parseHexColor(theme.icon)
    val activeIconCol = ControlsEditorCodec.parseHexColor(theme.activeIcon)
    val wheelFillCol = ControlsEditorCodec.parseHexColor(theme.wheelFill)
    val wheelActiveCol = ControlsEditorCodec.parseHexColor(theme.wheelActive)
    val wheelRimCol = ControlsEditorCodec.parseHexColor(theme.wheelRim)

    val cfg = LocalConfiguration.current
    val previewAspect = remember(cfg.screenWidthDp, cfg.screenHeightDp) {
        val landW = maxOf(cfg.screenWidthDp, cfg.screenHeightDp).coerceAtLeast(1).toFloat()
        val landH = minOf(cfg.screenWidthDp, cfg.screenHeightDp).coerceAtLeast(1).toFloat()
        (landW / landH).coerceIn(4f / 3f, 21f / 9f)
    }

    BoxWithConstraints(
        modifier = Modifier
            .fillMaxWidth()
            .aspectRatio(previewAspect)
            .clip(RoundedCornerShape(14.dp))
            .background(Color(0xFF0E1117))
            .border(1.dp, colors.outline, RoundedCornerShape(14.dp))
    ) {
        val density = LocalDensity.current
        val widthPx = with(density) { maxWidth.toPx() }.coerceAtLeast(1f)
        val heightPx = with(density) { maxHeight.toPx() }.coerceAtLeast(1f)
        val shortPx = min(widthPx, heightPx)
        val aspectScale = NativeKeyboardMapper.aspectButtonScale(widthPx, heightPx)

        // Subtle battlefield / map grid backdrop + Battle virtual stick preview + radial wheel preview
        Canvas(modifier = Modifier.fillMaxSize()) {
            val grid = Color.White.copy(alpha = 0.04f)
            for (i in 1..5) {
                val x = size.width * (i / 6f)
                drawLine(grid, Offset(x, 0f), Offset(x, size.height), strokeWidth = 1f)
            }
            for (j in 1..3) {
                val y = size.height * (j / 4f)
                drawLine(grid, Offset(0f, y), Offset(size.width, y), strokeWidth = 1f)
            }
            if (scene == EditorScene.BATTLE || scene == EditorScene.ORDERS) {
                val sx = size.width * 0.135f
                val sy = size.height * 0.72f
                val sr = shortPx * 0.135f * prefs.buttonScale * aspectScale
                drawCircle(fillCol.copy(alpha = prefs.touchOpacity * 0.6f), sr, Offset(sx, sy))
                drawCircle(rimCol.copy(alpha = prefs.touchOpacity), sr, Offset(sx, sy), style = Stroke(2f))
                drawCircle(iconCol.copy(alpha = prefs.touchOpacity), sr * 0.35f, Offset(sx, sy))

                // Live radial wheel preview in center when Orders/Weapon is selected or toggled in theme card
                if (wheelPreviewMode != WheelPreviewMode.OFF) {
                    val items = if (wheelPreviewMode == WheelPreviewMode.ORDERS) ORDERS_WHEEL_ITEMS else WEAPON_WHEEL_ITEMS
                    val count = items.size
                    val stepDeg = 360f / count.toFloat()
                    val activeIdx = wheelPreviewWedge.coerceIn(0, count - 1)
                    val wx = size.width * 0.50f
                    val wy = size.height * 0.45f
                    val wr = shortPx * 0.24f * aspectScale
                    val rIn = wr * 0.35f
                    drawCircle(wheelFillCol.copy(alpha = 0.88f), wr, Offset(wx, wy))
                    drawArc(
                        color = wheelActiveCol.copy(alpha = 0.94f),
                        startAngle = -90f + activeIdx * stepDeg - stepDeg * 0.5f,
                        sweepAngle = stepDeg,
                        useCenter = true,
                        topLeft = Offset(wx - wr, wy - wr),
                        size = androidx.compose.ui.geometry.Size(wr * 2f, wr * 2f)
                    )
                    for (i in 0 until count) {
                        val midRad = ((-90f + i * stepDeg) * PI / 180.0)
                        val rMid = (rIn + wr) * 0.54f
                        drawTouchIcon(
                            iconName = items[i].first,
                            cx = wx + cos(midRad).toFloat() * rMid,
                            cy = wy + sin(midRad).toFloat() * rMid,
                            radius = (wr - rIn) * 0.28f,
                            color = if (i == activeIdx) activeIconCol else iconCol
                        )
                    }
                    drawCircle(wheelRimCol.copy(alpha = 0.9f), wr, Offset(wx, wy), style = Stroke(2.2f))
                    drawCircle(fillCol.copy(alpha = 0.92f), rIn, Offset(wx, wy))
                    drawCircle(activeRimCol, rIn, Offset(wx, wy), style = Stroke(2f))
                    drawTouchIcon(
                        iconName = if (wheelPreviewMode == WheelPreviewMode.ORDERS) "orders" else "weapon",
                        cx = wx,
                        cy = wy,
                        radius = rIn * 0.48f,
                        color = activeIconCol
                    )
                }
            }
        }

        // Draggable, tappable touch buttons with actual vector icons (matching in-game Vulkan overlay)
        val canvasPadPx = with(density) { 2.dp.toPx() }
        val btnLabelW = 68.dp
        val btnLabelWPx = with(density) { btnLabelW.toPx() }
        val btnLabelHPx = with(density) { 12.dp.toPx() }
        for (btn in buttons) {
            val isSelected = btn.id == selectedButtonId
            val rPx = (0.5f * shortPx * btn.sizeShort * prefs.buttonScale * aspectScale).coerceAtLeast(14f)
            val dDp = with(density) { (rPx * 2f).toDp() }
            val cxPx = (btn.nx * widthPx).coerceIn(rPx + canvasPadPx, (widthPx - rPx - canvasPadPx).coerceAtLeast(rPx + canvasPadPx))
            val cyPx = (btn.ny * heightPx).coerceIn(rPx + canvasPadPx, (heightPx - rPx - canvasPadPx).coerceAtLeast(rPx + canvasPadPx))
            val bFill = btn.customFillHex?.let { ControlsEditorCodec.parseHexColor(it) } ?: if (isSelected) activeFillCol else fillCol
            val bRim = btn.customRimHex?.let { ControlsEditorCodec.parseHexColor(it) } ?: if (isSelected) activeRimCol else rimCol
            val bIconTint = if (isSelected) activeIconCol else iconCol
            val alpha = if (!btn.visible) 0.25f else (if (isSelected) 0.95f else prefs.touchOpacity.coerceIn(0.35f, 1f))
            val extBmp = if (btn.customIcon) customIcons[btn.id] else null

            Box(
                modifier = Modifier
                    .offset { IntOffset((cxPx - rPx).roundToInt(), (cyPx - rPx).roundToInt()) }
                    .size(dDp)
                    .pointerInput(btn.id, widthPx, heightPx) {
                        detectTapGestures { onSelectButton(btn.id) }
                    }
                    .pointerInput(btn.id, widthPx, heightPx) {
                        detectDragGestures(
                            onDragStart = { onDragStartButton(btn.id) },
                            onDrag = { change, dragAmount ->
                                change.consume()
                                onDragDelta(btn.id, dragAmount.x / widthPx, dragAmount.y / heightPx)
                            }
                        )
                    }
            ) {
                Box(
                    contentAlignment = Alignment.Center,
                    modifier = Modifier
                        .fillMaxSize()
                        .clip(CircleShape)
                        .background(bFill.copy(alpha = alpha * 0.80f))
                        .border(if (isSelected) 2.5.dp else 1.5.dp, bRim.copy(alpha = alpha), CircleShape)
                ) {
                    if (extBmp != null) {
                        Image(
                            bitmap = extBmp,
                            contentDescription = TouchNames.shown(btn),
                            contentScale = ContentScale.Crop,
                            modifier = Modifier
                                .fillMaxSize()
                                .padding(3.dp)
                                .clip(CircleShape)
                        )
                    } else {
                        Canvas(modifier = Modifier.fillMaxSize()) {
                            drawTouchIcon(
                                iconName = btn.icon,
                                cx = size.width * 0.5f,
                                cy = size.height * 0.5f,
                                radius = size.minDimension * 0.28f,
                                color = bIconTint.copy(alpha = (alpha + 0.22f).coerceAtMost(1f))
                            )
                        }
                    }
                }
            }

            if (prefs.showButtonLabels && btn.label.isNotBlank()) {
                val placeBelow = cyPx + rPx + canvasPadPx + btnLabelHPx < heightPx - canvasPadPx
                val labelY = if (placeBelow) {
                    cyPx + rPx + canvasPadPx
                } else {
                    (cyPx - rPx - canvasPadPx - btnLabelHPx).coerceAtLeast(canvasPadPx)
                }
                val labelX = (cxPx - btnLabelWPx * 0.5f)
                    .coerceIn(canvasPadPx, (widthPx - btnLabelWPx - canvasPadPx).coerceAtLeast(canvasPadPx))
                Text(
                    text = TouchNames.shown(btn),
                    color = bIconTint.copy(alpha = if (!btn.visible) 0.35f else 0.94f),
                    fontSize = 8.5.sp,
                    lineHeight = 10.5.sp,
                    fontWeight = FontWeight.Medium,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    textAlign = TextAlign.Center,
                    modifier = Modifier
                        .offset { IntOffset(labelX.roundToInt(), labelY.roundToInt()) }
                        .width(btnLabelW)
                )
            }
        }
    }
}

@Composable
private fun ButtonInspectorCard(
    button: EditableTouchButton,
    hasExternalImage: Boolean,
    onUpdate: (EditableTouchButton) -> Unit,
    onPickExternalImage: () -> Unit,
    onClearExternalImage: () -> Unit,
    onChangeKey: () -> Unit,
    onDelete: () -> Unit,
    onClose: () -> Unit
) {
    val colors = LocalWseColors.current
    LauncherGroupedCard {
        Column(
            modifier = Modifier.fillMaxWidth().padding(14.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = stringResource(R.string.controls_inspector_title, TouchNames.shown(button)),
                    style = MaterialTheme.typography.titleSmall,
                    color = colors.primary
                )
                WseTextButton(text = stringResource(R.string.common_done), onClick = onClose)
            }

            // The typed text is kept while the button still has it, so a name that passes through a
            // built-in English one while the player types is not replaced under their fingers.
            val builtInName = TouchNames.builtIn(button)
            val shownName = TouchNames.shown(button)
            var typed by remember(button.id) { mutableStateOf<Pair<String, String>?>(null) } // text, label it became
            OutlinedTextField(
                value = typed?.takeIf { it.second == button.label }?.first ?: shownName,
                onValueChange = { txt ->
                    val clean = txt.replace('\t', ' ').replace('\n', ' ').replace('\r', ' ').take(18)
                    val label = if (clean == builtInName) button.defaultLabel else clean
                    typed = clean to label
                    onUpdate(button.copy(label = label))
                },
                label = { Text(stringResource(R.string.controls_inspector_button_name)) },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )

            if (button.isUserButton) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    WseSecondaryButton(
                        text = stringResource(R.string.controls_inspector_key, button.keyDescription),
                        onClick = onChangeKey,
                        modifier = Modifier.weight(1f)
                    )
                    WseTextButton(text = stringResource(R.string.common_delete), onClick = onDelete)
                }
            }

            SwitchListItem(
                headline = stringResource(R.string.controls_inspector_visible),
                checked = button.visible,
                enabled = true,
                onCheckedChange = { v -> onUpdate(button.copy(visible = v)) }
            )

            val defaultSize = remember(button.id) {
                ControlsEditorCodec.defaultButtons().firstOrNull { it.id == button.id }?.sizeShort ?: 0.10f
            }
            FloatSliderListItem(
                headline = stringResource(R.string.controls_inspector_size),
                persistedValue = button.sizeShort,
                minValue = 0.06f,
                maxValue = 0.22f,
                step = 0.005f,
                enabled = true,
                formatValue = { "${((it / defaultSize) * 100f).roundToInt()}%" },
                onCommitValue = { v -> onUpdate(button.copy(sizeShort = v)) }
            )

            // Icon picker: all built-in vector icons (categorized, with live previews) OR external gallery image!
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = stringResource(R.string.controls_inspector_icon_header, TouchIconCatalog.ALL.size),
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.onSurfaceVariant
                )
                if (button.icon != button.defaultIcon || button.customIcon) {
                    WseTextButton(
                        text = stringResource(R.string.controls_inspector_default_icon),
                        onClick = { onUpdate(button.copy(icon = button.defaultIcon, customIcon = false)) }
                    )
                }
            }
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                WseSecondaryButton(
                    text = if (button.customIcon && hasExternalImage) {
                        stringResource(R.string.controls_inspector_change_image)
                    } else {
                        stringResource(R.string.controls_inspector_pick_image)
                    },
                    onClick = onPickExternalImage,
                    modifier = Modifier.weight(1f)
                )
                if (button.customIcon || hasExternalImage) {
                    WseTextButton(
                        text = stringResource(R.string.controls_inspector_use_builtin),
                        onClick = onClearExternalImage
                    )
                }
            }
            var iconCategory by rememberSaveable(button.id) { mutableStateOf(TouchIconCategory.ALL) }
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                for (cat in TouchIconCategory.entries) {
                    val sel = iconCategory == cat
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .background(if (sel) colors.primary.copy(alpha = 0.18f) else colors.surfaceContainer)
                            .border(1.dp, if (sel) colors.primary else colors.outline, RoundedCornerShape(8.dp))
                            .wseFocusRing()
                            .clickable { iconCategory = cat }
                            .padding(horizontal = 9.dp, vertical = 4.dp)
                    ) {
                        Text(
                            text = stringResource(cat.labelRes),
                            style = MaterialTheme.typography.labelSmall,
                            color = if (sel) colors.primary else colors.onSurfaceVariant
                        )
                    }
                }
            }
            val filteredIcons = remember(iconCategory) {
                if (iconCategory == TouchIconCategory.ALL) {
                    TouchIconCatalog.ALL
                } else {
                    TouchIconCatalog.ALL.filter { it.category == iconCategory }
                }
            }
            val currentIconKey = TouchIconCatalog.canonicalKey(button.icon)
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                for (item in filteredIcons) {
                    val active = !button.customIcon && currentIconKey == item.key
                    Column(
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(3.dp),
                        modifier = Modifier
                            .width(66.dp)
                            .clip(RoundedCornerShape(10.dp))
                            .background(if (active) colors.primary.copy(alpha = 0.20f) else colors.surfaceContainer)
                            .border(1.dp, if (active) colors.primary else colors.outline, RoundedCornerShape(10.dp))
                            .wseFocusRing()
                            .clickable { onUpdate(button.copy(icon = item.key, customIcon = false)) }
                            .padding(horizontal = 4.dp, vertical = 6.dp)
                    ) {
                        TouchIconGlyph(
                            iconName = item.key,
                            tint = if (active) colors.primary else colors.onSurface,
                            modifier = Modifier.size(22.dp)
                        )
                        Text(
                            text = stringResource(item.labelRes),
                            style = MaterialTheme.typography.labelSmall,
                            fontSize = 9.sp,
                            color = if (active) colors.primary else colors.onSurface,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            textAlign = TextAlign.Center
                        )
                    }
                }
            }

            // Progressive disclosure for per-button color override
            var showCustomColor by rememberSaveable(button.id) { mutableStateOf(button.customFillHex != null) }
            Row(
                modifier = Modifier.fillMaxWidth().wseFocusRing().clickable { showCustomColor = !showCustomColor }.padding(vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = stringResource(R.string.controls_inspector_custom_color),
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.onSurface
                )
                Text(
                    text = if (showCustomColor) {
                        stringResource(R.string.common_hide_chevron)
                    } else {
                        stringResource(R.string.common_customize_chevron)
                    },
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.accent
                )
            }
            if (showCustomColor) {
                ColorSwatchPickerRow(
                    label = stringResource(R.string.controls_inspector_fill_color),
                    selectedHex = button.customFillHex ?: "#1A1C21",
                    onPick = { hex -> onUpdate(button.copy(customFillHex = hex, customRimHex = button.customRimHex ?: "#EBBD4D")) }
                )
                ColorSwatchPickerRow(
                    label = stringResource(R.string.controls_inspector_border_color),
                    selectedHex = button.customRimHex ?: "#EBBD4D",
                    onPick = { hex -> onUpdate(button.copy(customFillHex = button.customFillHex ?: "#1A1C21", customRimHex = hex)) }
                )
                if (button.customFillHex != null || button.customRimHex != null) {
                    WseTextButton(
                        text = stringResource(R.string.controls_inspector_follow_theme),
                        onClick = { onUpdate(button.copy(customFillHex = null, customRimHex = null)) }
                    )
                }
            }
        }
    }
}

@Composable
private fun ColorSwatchPickerRow(
    label: String,
    selectedHex: String,
    onPick: (String) -> Unit
) {
    val colors = LocalWseColors.current
    var showRgb by remember(label) { mutableStateOf(false) }
    val curColor = ControlsEditorCodec.parseHexColor(selectedHex)
    var rVal by remember(selectedHex) { mutableIntStateOf((curColor.red * 255f).roundToInt()) }
    var gVal by remember(selectedHex) { mutableIntStateOf((curColor.green * 255f).roundToInt()) }
    var bVal by remember(selectedHex) { mutableIntStateOf((curColor.blue * 255f).roundToInt()) }

    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Text(text = label, style = MaterialTheme.typography.bodySmall, color = colors.onSurface)
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                modifier = Modifier.wseFocusRing().clickable { showRgb = !showRgb }
            ) {
                Box(
                    modifier = Modifier
                        .size(16.dp)
                        .clip(CircleShape)
                        .background(curColor)
                        .border(1.dp, colors.outline, CircleShape)
                )
                Text(
                    text = if (showRgb) "$selectedHex ▴" else "$selectedHex · RGB ▾",
                    style = MaterialTheme.typography.labelSmall,
                    color = colors.accent
                )
            }
        }
        Row(
            modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            for (hex in ControlsEditorCodec.QUICK_COLOR_SWATCHES) {
                val sel = hex.equals(selectedHex, ignoreCase = true)
                Box(
                    modifier = Modifier
                        .size(26.dp)
                        .clip(CircleShape)
                        .background(ControlsEditorCodec.parseHexColor(hex))
                        .border(if (sel) 2.5.dp else 1.dp, if (sel) colors.primary else colors.outline, CircleShape)
                        .wseFocusRing()
                        .clickable { onPick(hex) }
                )
            }
        }
        if (showRgb) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("R", style = MaterialTheme.typography.labelSmall, color = Color(0xFFFF7777), modifier = Modifier.width(18.dp))
                Slider(
                    value = rVal.toFloat(),
                    onValueChange = { rVal = it.roundToInt(); onPick(ControlsEditorCodec.rgbToHex(rVal, gVal, bVal)) },
                    valueRange = 0f..255f,
                    modifier = Modifier.weight(1f)
                )
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("G", style = MaterialTheme.typography.labelSmall, color = Color(0xFF77DD88), modifier = Modifier.width(18.dp))
                Slider(
                    value = gVal.toFloat(),
                    onValueChange = { gVal = it.roundToInt(); onPick(ControlsEditorCodec.rgbToHex(rVal, gVal, bVal)) },
                    valueRange = 0f..255f,
                    modifier = Modifier.weight(1f)
                )
            }
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("B", style = MaterialTheme.typography.labelSmall, color = Color(0xFF77AAFF), modifier = Modifier.width(18.dp))
                Slider(
                    value = bVal.toFloat(),
                    onValueChange = { bVal = it.roundToInt(); onPick(ControlsEditorCodec.rgbToHex(rVal, gVal, bVal)) },
                    valueRange = 0f..255f,
                    modifier = Modifier.weight(1f)
                )
            }
        }
    }
}
