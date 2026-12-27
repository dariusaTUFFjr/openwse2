package org.wse2.android.launcher

import android.content.Context
import androidx.annotation.StringRes
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import org.wse2.android.R

/**
 * The built-in names of the on-screen buttons and wheel wedges in the app's language. A layout keeps
 * the English built-in name (the engine's own, `init_default_buttons` in `input_hub.h`), and only what
 * is shown is translated: saved layouts follow a change of language, and names the player typed stay.
 */
internal object TouchNames {
    private class Name(val english: String, @StringRes val res: Int)

    private val CONSOLE = Name("Console", R.string.touch_name_console)
    private val XP = Name("+1000 XP", R.string.touch_name_xp)

    // Esc, Tab, Ctrl and 10 are the same everywhere.
    private val BUTTONS: Map<String, Name> = mapOf(
        "attack" to Name("Attack", R.string.touch_name_attack),
        "defend" to Name("Defend", R.string.touch_name_defend),
        "jump" to Name("Jump", R.string.touch_name_jump),
        "kick" to Name("Kick", R.string.touch_name_kick),
        "use" to Name("Use", R.string.touch_name_use),
        "zoom" to Name("Zoom", R.string.touch_name_zoom),
        "switch_weapon" to Name("Weapon", R.string.touch_name_weapon),
        "next_shield" to Name("Shield", R.string.touch_name_shield),
        "weapon_mode" to Name("Mode", R.string.touch_name_mode),
        "drop" to Name("Drop", R.string.touch_name_drop),
        "crouch" to Name("Crouch", R.string.touch_name_crouch),
        "camera" to Name("Camera", R.string.touch_name_camera),
        "orders" to Name("Orders", R.string.touch_name_orders),
        "mod_menu" to Name("Mods", R.string.touch_name_mods),
        "orders_more" to Name("More", R.string.touch_name_more),
        "chat" to Name("Chat", R.string.touch_name_chat),
        "cheat_menu" to Name("Cheats", R.string.touch_name_cheats),
        "soft_keyboard" to Name("Keyboard", R.string.touch_name_keyboard),
        "orders_up" to Name("Up", R.string.touch_name_up),
        "orders_choose" to Name("Choose", R.string.touch_name_choose),
        "orders_down" to Name("Down", R.string.touch_name_down),
        "orders_back" to Name("Back", R.string.touch_name_back),
        "stop_rest" to Name("Rest", R.string.touch_name_rest),
        "fast_travel" to Name("Fast", R.string.touch_name_fast),
        "map_camera" to Name("Follow", R.string.touch_name_follow),
        "map_look" to Name("Look", R.string.touch_name_look),
        "party_stack" to Name("Stack", R.string.touch_name_stack),
        "cheat_console_b" to CONSOLE,
        "cheat_console_o" to CONSOLE,
        "cheat_console_m" to CONSOLE,
        "cheat_console_t" to CONSOLE,
        "cheat_console_p" to CONSOLE,
        "cheat_console_d" to CONSOLE,
        "cheat_console_s" to CONSOLE,
        "cheat_console_mm" to CONSOLE,
        "cheat_heal" to Name("Heal", R.string.touch_name_heal),
        "cheat_heal_horse" to Name("Heal Horse", R.string.touch_name_heal_horse),
        "cheat_ko_one" to Name("KO Enemy", R.string.touch_name_ko_enemy),
        "cheat_ko_all" to Name("KO All", R.string.touch_name_ko_all),
        "cheat_slowmo" to Name("Slow-Mo", R.string.touch_name_slowmo),
        "cheat_ai_ctrl" to Name("AI Control", R.string.touch_name_ai_ctrl),
        "cheat_teleport" to Name("Teleport", R.string.touch_name_teleport),
        "cheat_reveal_map" to Name("Reveal Map", R.string.touch_name_reveal_map),
        "cheat_gold" to Name("+1000 Gold", R.string.touch_name_gold),
        "cheat_party_xp" to XP,
        "cheat_screen_xp" to XP,
        "cheat_dialog_xp" to XP
    )

    private val WEDGE_RES: Map<String, Int> = mapOf(
        "wheel_orders_0" to R.string.controls_wheel_charge,
        "wheel_orders_1" to R.string.controls_wheel_follow,
        "wheel_orders_2" to R.string.controls_wheel_hold,
        "wheel_orders_3" to R.string.controls_wheel_cav,
        "wheel_orders_4" to R.string.controls_wheel_arch,
        "wheel_orders_5" to R.string.controls_wheel_inf,
        "wheel_orders_cancel" to R.string.controls_wheel_cancel,
        "wheel_weapon_0" to R.string.controls_wheel_mode,
        "wheel_weapon_1" to R.string.controls_wheel_kick,
        "wheel_weapon_2" to R.string.controls_wheel_drop,
        "wheel_weapon_3" to R.string.controls_wheel_shield,
        "wheel_weapon_next" to R.string.controls_wheel_next
    )

    /** What `nativeSetBuiltInButtonNames` takes: `id TAB English name TAB name to show` per line. */
    fun nativeSpec(context: Context): String = buildString {
        // Capitals, as the engine draws its own letters.
        val locale = context.resources.configuration.locales[0]
        fun line(id: String, english: String, res: Int) {
            val shown = context.getString(res).uppercase(locale)
            if (!shown.equals(english, ignoreCase = true)) append(id).append('\t').append(english).append('\t').append(shown).append('\n')
        }
        for ((id, name) in BUTTONS) line(id, name.english, name.res)
        for ((id, res) in WEDGE_RES) line(id, ControlsEditorCodec.DEFAULT_WHEEL_LABELS.getValue(id), res)
    }

    /**
     * Whether a wheel wedge has a name the engine's own letters cannot draw, so that the Android
     * overlay must: wedge names show even while button names are off.
     */
    fun wheelNeedsOverlay(context: Context, layoutJson: String?): Boolean {
        val typed = ControlsEditorCodec.parseWheelLabels(layoutJson)
        return WEDGE_RES.any { (id, res) -> (typed[id] ?: context.getString(res)).any { it.code >= 0x80 } }
    }

    /** [labels] with a wedge's own translated name taken as no choice of the player's (""). */
    fun withoutBuiltInWedges(context: Context, labels: Map<String, String>): Map<String, String> =
        labels.mapValues { (id, text) ->
            if (text.trim() == WEDGE_RES[id]?.let { context.getString(it) }) "" else text
        }

    /** The built-in name's translation, or null when the button has none. */
    @Composable
    fun builtIn(button: EditableTouchButton): String? = BUTTONS[button.id]?.let { stringResource(it.res) }

    /** The name to show for the button. */
    @Composable
    fun shown(button: EditableTouchButton): String {
        val label = button.label.ifBlank { button.defaultLabel }
        return if (BUTTONS[button.id]?.english == label) builtIn(button) ?: label else label
    }

    internal val englishNames: Map<String, String> get() = BUTTONS.mapValues { it.value.english }
}
