package org.wse2.android.launcher

import org.json.JSONObject
import org.wse2.android.R
import java.io.File

/** Controller buttons an action can be bound to (Start and Back/Select are fixed: pause and the app menu). */
enum class PadButton(val id: String, val xboxLabel: String, val psLabel: String) {
    A("A", "A", "✕"),
    B("B", "B", "○"),
    X("X", "X", "□"),
    Y("Y", "Y", "△"),
    LB("LB", "LB", "L1"),
    RB("RB", "RB", "R1"),
    LT("LT", "LT", "L2"),
    RT("RT", "RT", "R2"),
    L3("L3", "L3", "L3"),
    R3("R3", "R3", "R3"),
    UP("UP", "D-pad ↑", "D-pad ↑"),
    DOWN("DOWN", "D-pad ↓", "D-pad ↓"),
    LEFT("LEFT", "D-pad ←", "D-pad ←"),
    RIGHT("RIGHT", "D-pad →", "D-pad →");

    /** "A / ✕": both names, so it reads right on any controller. */
    val label: String get() = if (xboxLabel == psLabel) xboxLabel else "$xboxLabel / $psLabel"

    companion object {
        fun fromId(id: String): PadButton? = entries.firstOrNull { it.id == id }
    }
}

enum class PadContext(val titleRes: Int) {
    BATTLE(R.string.pad_context_battle),
    MAP(R.string.pad_context_map),
    MENUS(R.string.pad_context_menus)
}

/**
 * One row of the controller editor. `id` and the order match the game's table
 * (`kPadActionNames` in engine/include/wse/recomp/input_hub.h); `default` matches `default_pad_bindings`.
 */
enum class PadAction(val id: String, val context: PadContext, val labelRes: Int, val default: PadButton?) {
    ATTACK("attack", PadContext.BATTLE, R.string.pad_action_attack, PadButton.RT),
    BLOCK("block", PadContext.BATTLE, R.string.pad_action_block, PadButton.LT),
    JUMP("jump", PadContext.BATTLE, R.string.pad_action_jump, PadButton.A),
    USE("use", PadContext.BATTLE, R.string.pad_action_use, PadButton.Y),
    KICK("kick", PadContext.BATTLE, R.string.pad_action_kick, PadButton.X),
    WEAPON_MODE("weapon_mode", PadContext.BATTLE, R.string.pad_action_weapon_mode, PadButton.B),
    NEXT_WEAPON("next_weapon", PadContext.BATTLE, R.string.pad_action_next_weapon, PadButton.RB),
    PREV_WEAPON("prev_weapon", PadContext.BATTLE, R.string.pad_action_prev_weapon, null),
    ORDERS_WHEEL("orders_wheel", PadContext.BATTLE, R.string.pad_action_orders_wheel, PadButton.LB),
    ZOOM("zoom", PadContext.BATTLE, R.string.pad_action_zoom, PadButton.R3),
    CAMERA("camera", PadContext.BATTLE, R.string.pad_action_camera, PadButton.L3),
    ORDERS_MOVE("orders_move", PadContext.BATTLE, R.string.pad_action_orders_move, PadButton.UP),
    ORDERS_FORMATION("orders_formation", PadContext.BATTLE, R.string.pad_action_orders_formation, PadButton.LEFT),
    ORDERS_FIRE("orders_fire", PadContext.BATTLE, R.string.pad_action_orders_fire, PadButton.RIGHT),
    SELECT_ALL("select_all", PadContext.BATTLE, R.string.pad_action_select_all, null),
    LEAVE("leave", PadContext.BATTLE, R.string.pad_action_leave, PadButton.DOWN),
    MAP_SELECT("map_select", PadContext.MAP, R.string.pad_action_select, PadButton.A),
    MAP_BACK("map_back", PadContext.MAP, R.string.pad_action_back, PadButton.B),
    MAP_WAIT("map_wait", PadContext.MAP, R.string.pad_action_map_wait, PadButton.Y),
    MAP_FAST_WAIT("map_fast_wait", PadContext.MAP, R.string.pad_action_map_fast_wait, PadButton.X),
    MAP_CENTER("map_center", PadContext.MAP, R.string.pad_action_map_center, PadButton.RB),
    MAP_ZOOM_IN("map_zoom_in", PadContext.MAP, R.string.pad_action_map_zoom_in, PadButton.RT),
    MAP_ZOOM_OUT("map_zoom_out", PadContext.MAP, R.string.pad_action_map_zoom_out, PadButton.LT),
    MAP_CHARACTER("map_character", PadContext.MAP, R.string.pad_action_map_character, PadButton.UP),
    MAP_INVENTORY("map_inventory", PadContext.MAP, R.string.pad_action_map_inventory, PadButton.DOWN),
    MAP_PARTY("map_party", PadContext.MAP, R.string.pad_action_map_party, PadButton.LEFT),
    MAP_QUESTS("map_quests", PadContext.MAP, R.string.pad_action_map_quests, PadButton.RIGHT),
    MENU_CLICK("menu_click", PadContext.MENUS, R.string.pad_action_select, PadButton.A),
    MENU_RIGHT_CLICK("menu_right_click", PadContext.MENUS, R.string.pad_action_menu_details, PadButton.X),
    MENU_BACK("menu_back", PadContext.MENUS, R.string.pad_action_back, PadButton.B),
    MENU_CONFIRM("menu_confirm", PadContext.MENUS, R.string.pad_action_menu_confirm, PadButton.Y),
    MENU_STACK("menu_stack", PadContext.MENUS, R.string.pad_action_menu_stack, PadButton.LB),
    MENU_TEN("menu_ten", PadContext.MENUS, R.string.pad_action_menu_ten, PadButton.RB);
}

/** A module's controller buttons. Actions missing from the map use their defaults. */
data class GamepadBindings(
    val buttons: Map<PadAction, PadButton?> = PadAction.entries.associateWith { it.default },
    val swapSticks: Boolean = false,
    val invertLookY: Boolean = false
) {
    fun buttonFor(action: PadAction): PadButton? = if (buttons.containsKey(action)) buttons[action] else action.default

    /**
     * Binds [button] to [action]. An action of the same screen that had [button] takes the
     * action's old button, so no press ever does two things.
     */
    fun assign(action: PadAction, button: PadButton?): GamepadBindings {
        val old = buttonFor(action)
        val next = PadAction.entries.associateWith { buttonFor(it) }.toMutableMap()
        if (button != null) {
            PadAction.entries
                .filter { it != action && it.context == action.context && next[it] == button }
                .forEach { next[it] = old }
        }
        next[action] = button
        return copy(buttons = next)
    }

    /** The game's form, read by `parse_pad_bindings` (input_hub.h). */
    fun toNativeSpec(): String = buildString {
        PadAction.entries.forEach { a -> append(a.id).append('=').append(buttonFor(a)?.id ?: "NONE").append(';') }
        append("swap_sticks=").append(if (swapSticks) 1 else 0).append(';')
        append("invert_look_y=").append(if (invertLookY) 1 else 0)
    }

    fun toJson(): JSONObject {
        val b = JSONObject()
        PadAction.entries.forEach { a -> b.put(a.id, buttonFor(a)?.id ?: "NONE") }
        return JSONObject().put("version", 1).put("buttons", b)
            .put("swapSticks", swapSticks).put("invertLookY", invertLookY)
    }

    companion object {
        fun fromJson(obj: JSONObject): GamepadBindings {
            val b = obj.optJSONObject("buttons") ?: JSONObject()
            val map = PadAction.entries.associateWith { a ->
                if (b.has(a.id)) PadButton.fromId(b.optString(a.id)) else a.default
            }
            return GamepadBindings(map, obj.optBoolean("swapSticks", false), obj.optBoolean("invertLookY", false))
        }

        private const val FILE = "gamepad_bindings.json"

        fun load(filesDir: File, moduleName: String): GamepadBindings {
            val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), FILE)
            return try {
                if (file.isFile) fromJson(JSONObject(file.readText(Charsets.UTF_8))) else GamepadBindings()
            } catch (_: Throwable) {
                GamepadBindings()
            }
        }

        fun save(filesDir: File, moduleName: String, bindings: GamepadBindings): Boolean {
            val dir = UserStorage.moduleProfileDir(filesDir, moduleName)
            return ModuleProfileStore.writeAtomicText(File(dir, FILE), bindings.toJson().toString(2))
        }
    }
}
