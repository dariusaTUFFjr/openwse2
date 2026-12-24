package org.wse2.android.launcher

import org.json.JSONArray
import org.json.JSONObject
import org.wse2.android.R
import java.io.File

/** Controller buttons an action can be bound to (Start and Back/Select are fixed: pause and the app menu). */
enum class PadButton(
    val id: String,
    val xboxLabel: String,
    val psLabel: String,
    val comboOrder: Int
) {
    A("A", "A", "✕", 10),
    B("B", "B", "○", 11),
    X("X", "X", "□", 12),
    Y("Y", "Y", "△", 13),
    LB("LB", "LB", "L1", 4),
    RB("RB", "RB", "R1", 5),
    LT("LT", "LT", "L2", 6),
    RT("RT", "RT", "R2", 7),
    L3("L3", "L3", "L3", 8),
    R3("R3", "R3", "R3", 9),
    UP("UP", "D-pad ↑", "D-pad ↑", 0),
    DOWN("DOWN", "D-pad ↓", "D-pad ↓", 1),
    LEFT("LEFT", "D-pad ←", "D-pad ←", 2),
    RIGHT("RIGHT", "D-pad →", "D-pad →", 3);

    /** "A / ✕": both names, so it reads right on any controller. */
    val label: String get() = if (xboxLabel == psLabel) xboxLabel else "$xboxLabel / $psLabel"

    companion object {
        fun fromId(id: String): PadButton? = entries.firstOrNull { it.id == id }
    }
}

/**
 * A single controller button (`A`, `RT`) or a 2-button combination (`UP+X`, `LB+A`).
 * Combinations always place modifier-like buttons (D-pad, bumpers, triggers, sticks) before face
 * buttons so `X` + `D-pad ↑` and `D-pad ↑` + `X` produce the same canonical binding.
 */
data class PadChord(val first: PadButton, val second: PadButton? = null) {
    val isCombo: Boolean get() = second != null
    val buttons: Set<PadButton> get() = if (second != null) setOf(first, second) else setOf(first)
    val id: String get() = if (second != null) "${first.id}+${second.id}" else first.id
    val label: String get() = if (second != null) "${first.label} + ${second.label}" else first.label

    fun glyph(style: PadGlyphStyle): String =
        if (second != null) "${first.glyph(style)} + ${second.glyph(style)}" else first.glyph(style)

    companion object {
        fun of(a: PadButton, b: PadButton? = null): PadChord {
            if (b == null || a == b) return PadChord(a, null)
            return if (a.comboOrder <= b.comboOrder) PadChord(a, b) else PadChord(b, a)
        }

        fun parse(raw: String?): PadChord? {
            if (raw.isNullOrBlank() || raw == "NONE") return null
            val parts = raw.split('+').mapNotNull { PadButton.fromId(it.trim()) }.distinct()
            return when (parts.size) {
                1 -> PadChord(parts[0], null)
                2 -> of(parts[0], parts[1])
                else -> null
            }
        }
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
    CROUCH("crouch", PadContext.BATTLE, R.string.pad_action_crouch, null),
    DROP_WEAPON("drop_weapon", PadContext.BATTLE, R.string.pad_action_drop_weapon, null),
    BATTLE_MAP("battle_map", PadContext.BATTLE, R.string.pad_action_battle_map, null),
    ORDERS_DISMOUNT("orders_dismount", PadContext.BATTLE, R.string.pad_action_orders_dismount, null),
    MAP_SELECT("map_select", PadContext.MAP, R.string.pad_action_select, PadButton.A),
    MAP_BACK("map_back", PadContext.MAP, R.string.pad_action_back, PadButton.B),
    MAP_WAIT("map_wait", PadContext.MAP, R.string.pad_action_map_wait, PadButton.Y),
    MAP_FAST_WAIT("map_fast_wait", PadContext.MAP, R.string.pad_action_map_fast_wait, PadButton.X),
    MAP_CENTER("map_center", PadContext.MAP, R.string.pad_action_map_center, PadButton.RB),
    MAP_PAN("map_pan", PadContext.MAP, R.string.pad_action_map_pan, PadButton.LB),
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

/** Definition of a detected or player-added mod PC keybind that can be bound to a controller button or combo. */
data class ModKeybindDef(
    val id: String,
    val label: String,
    val dikCode: Int,
    val needCtrl: Boolean = false,
    val needShift: Boolean = false,
    val needAlt: Boolean = false,
    val toggleMode: Boolean = false,
    val reason: String = "",
    val userAdded: Boolean = false
) {
    val pcKeyLabel: String
        get() = buildString {
            if (needCtrl) append("Ctrl+")
            if (needShift) append("Shift+")
            if (needAlt) append("Alt+")
            append(ModKeybindCatalog.dikKeyName(dikCode))
        }

    val displayTitle: String
        get() = if (label.contains("($pcKeyLabel)")) label else "$label ($pcKeyLabel)"

    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("label", label)
        .put("dik", dikCode)
        .put("ctrl", needCtrl)
        .put("shift", needShift)
        .put("alt", needAlt)
        .put("toggle", toggleMode)
        .put("reason", reason)
        .put("userAdded", userAdded)

    companion object {
        fun fromJson(obj: JSONObject): ModKeybindDef? {
            val id = obj.optString("id", "").trim()
            val dik = obj.optInt("dik", 0)
            if (id.isEmpty() || dik !in 1..255) return null
            val label = obj.optString("label", "").trim().ifEmpty { ModKeybindCatalog.dikKeyName(dik) }
            return ModKeybindDef(
                id = id,
                label = label,
                dikCode = dik,
                needCtrl = obj.optBoolean("ctrl", false),
                needShift = obj.optBoolean("shift", false),
                needAlt = obj.optBoolean("alt", false),
                toggleMode = obj.optBoolean("toggle", false),
                reason = obj.optString("reason", ""),
                userAdded = obj.optBoolean("userAdded", false)
            )
        }
    }
}

/** A mod/custom PC keybind paired with its optional controller button or 2-button combo. */
data class PadModBinding(
    val def: ModKeybindDef,
    val chord: PadChord? = null
)

/** Snapshot of auto-detected mod keybinds discovered when the module launched. */
data class DetectedModCatalog(
    val moduleName: String = "",
    val crouchSupported: Boolean = false,
    val items: List<ModKeybindDef> = emptyList()
) {
    val isEmpty: Boolean get() = !crouchSupported && items.isEmpty()

    companion object {
        private const val FILE = "detected_mod_keys.json"

        fun fromJsonString(raw: String?): DetectedModCatalog {
            if (raw.isNullOrBlank()) return DetectedModCatalog()
            return try {
                val obj = JSONObject(raw)
                val arr = obj.optJSONArray("items") ?: JSONArray()
                val list = ArrayList<ModKeybindDef>(arr.length())
                for (i in 0 until arr.length()) {
                    val item = arr.optJSONObject(i)?.let { ModKeybindDef.fromJson(it) }
                    if (item != null) list.add(item)
                }
                DetectedModCatalog(
                    moduleName = obj.optString("module", ""),
                    crouchSupported = obj.optBoolean("crouch", false),
                    items = list
                )
            } catch (_: Throwable) {
                DetectedModCatalog()
            }
        }

        fun load(filesDir: File, moduleName: String): DetectedModCatalog {
            val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), FILE)
            return try {
                if (file.isFile) fromJsonString(file.readText(Charsets.UTF_8)) else DetectedModCatalog()
            } catch (_: Throwable) {
                DetectedModCatalog()
            }
        }

        fun saveRaw(filesDir: File, moduleName: String, rawJson: String): Boolean {
            if (rawJson.isBlank()) return false
            val dir = UserStorage.moduleProfileDir(filesDir, moduleName)
            return ModuleProfileStore.writeAtomicText(File(dir, FILE), rawJson)
        }
    }
}

/** Common DirectInput scan-code labels and choices for mod controller keybinds. */
object ModKeybindCatalog {
    val COMMON_MOD_KEYS: List<Pair<Int, String>> = listOf(
        0x30 to "B",
        0x2E to "C",
        0x22 to "G",
        0x23 to "H",
        0x24 to "J",
        0x25 to "K",
        0x26 to "L",
        0x32 to "M",
        0x31 to "N",
        0x18 to "O",
        0x19 to "P",
        0x10 to "Q",
        0x14 to "T",
        0x16 to "U",
        0x2F to "V",
        0x15 to "Y",
        0x2C to "Z",
        0x0E to "Backspace",
        0x3E to "F4",
        0x3F to "F5",
        0x40 to "F6",
        0x41 to "F7",
        0x42 to "F8",
        0x43 to "F9",
        0x44 to "F10",
        0x27 to ";",
        0x1A to "[",
        0x1B to "]",
        0x2B to "\\",
        0xC7 to "Home",
        0xCF to "End"
    )

    private val DIK_NAMES: Map<Int, String> = mapOf(
        0x01 to "Esc",
        0x02 to "1", 0x03 to "2", 0x04 to "3", 0x05 to "4", 0x06 to "5",
        0x07 to "6", 0x08 to "7", 0x09 to "8", 0x0A to "9", 0x0B to "0",
        0x0C to "-", 0x0D to "=", 0x0E to "Backspace", 0x0F to "Tab",
        0x10 to "Q", 0x11 to "W", 0x12 to "E", 0x13 to "R", 0x14 to "T",
        0x15 to "Y", 0x16 to "U", 0x17 to "I", 0x18 to "O", 0x19 to "P",
        0x1A to "[", 0x1B to "]", 0x1C to "Enter",
        0x1E to "A", 0x1F to "S", 0x20 to "D", 0x21 to "F", 0x22 to "G",
        0x23 to "H", 0x24 to "J", 0x25 to "K", 0x26 to "L", 0x27 to ";",
        0x28 to "'", 0x29 to "`", 0x2B to "\\",
        0x2C to "Z", 0x2D to "X", 0x2E to "C", 0x2F to "V", 0x30 to "B",
        0x31 to "N", 0x32 to "M", 0x33 to ",", 0x34 to ".", 0x35 to "/",
        0x39 to "Space",
        0x3B to "F1", 0x3C to "F2", 0x3D to "F3", 0x3E to "F4",
        0x3F to "F5", 0x40 to "F6", 0x41 to "F7", 0x42 to "F8",
        0x43 to "F9", 0x44 to "F10", 0x57 to "F11", 0x58 to "F12",
        0xC7 to "Home", 0xCF to "End", 0xD2 to "Insert", 0xD3 to "Del",
        0xC9 to "Page Up", 0xD1 to "Page Down",
        0xC8 to "↑", 0xD0 to "↓", 0xCB to "←", 0xCD to "→",
        0x1D to "Ctrl", 0x2A to "Shift", 0x38 to "Alt", 0x3A to "Caps Lock",
        0x52 to "Num 0", 0x4F to "Num 1", 0x50 to "Num 2", 0x51 to "Num 3", 0x4B to "Num 4",
        0x4C to "Num 5", 0x4D to "Num 6", 0x47 to "Num 7", 0x48 to "Num 8", 0x49 to "Num 9",
        0x4E to "Num +", 0x4A to "Num -", 0x37 to "Num *", 0xB5 to "Num /", 0x53 to "Num .",
        0x9C to "Num Enter"
    )

    /** Every key a touch button can press. */
    val ALL_KEYS: List<Pair<Int, String>> = DIK_NAMES.toList()

    fun dikKeyName(dik: Int): String = DIK_NAMES[dik] ?: "Key 0x${dik.toString(16).uppercase()}"
}

/** A module's controller buttons and combos. Actions missing from the map use their defaults. */
data class GamepadBindings(
    val chords: Map<PadAction, PadChord?> = PadAction.entries.associateWith { it.default?.let { b -> PadChord(b) } },
    val customBinds: List<PadModBinding> = emptyList(),
    val acknowledgedModKeyIds: Set<String> = emptySet(),
    val swapSticks: Boolean = false,
    val invertLookY: Boolean = false
) {
    fun chordFor(action: PadAction): PadChord? =
        if (chords.containsKey(action)) chords[action] else action.default?.let { PadChord(it) }

    /** Single-button accessor (returns null for unbound actions or 2-button combos). */
    fun buttonFor(action: PadAction): PadButton? = chordFor(action)?.takeIf { !it.isCombo }?.first

    fun chordForMod(id: String): PadChord? = customBinds.firstOrNull { it.def.id == id }?.chord

    /**
     * Binds [button] to [action] (single button). Swaps within the same screen if taken.
     */
    fun assign(action: PadAction, button: PadButton?): GamepadBindings =
        assignChord(action, button?.let { PadChord(it) })

    /**
     * Binds a single button or 2-button combo [chord] to [action]. Another action in the same
     * context with the exact same chord takes [action]'s old binding; single-button actions and
     * 2-button combos (e.g. `UP` + `UP+X`) coexist cleanly without overwriting each other.
     */
    fun assignChord(action: PadAction, chord: PadChord?): GamepadBindings {
        val old = chordFor(action)
        val next = PadAction.entries.associateWith { chordFor(it) }.toMutableMap()
        if (chord != null) {
            PadAction.entries
                .filter { it != action && it.context == action.context && next[it] == chord }
                .forEach { next[it] = old }
        }
        next[action] = chord
        val nextCustom = if (chord != null && action.context == PadContext.BATTLE) {
            customBinds.map { cb -> if (cb.chord == chord) cb.copy(chord = null) else cb }
        } else {
            customBinds
        }
        val nextAck = if (action == PadAction.CROUCH && chord != null) {
            acknowledgedModKeyIds + CROUCH_MOD_KEY_ID
        } else {
            acknowledgedModKeyIds
        }
        return copy(chords = next, customBinds = nextCustom, acknowledgedModKeyIds = nextAck)
    }

    /**
     * Assigns a single button or 2-button combo [chord] to a detected or custom mod keybind [def].
     * Clears any exact-matching chord on another Battle binding so one press never triggers two things.
     */
    fun assignModChord(def: ModKeybindDef, chord: PadChord?): GamepadBindings {
        val updated = customBinds.toMutableList()
        val existingIdx = updated.indexOfFirst { it.def.id == def.id }
        if (chord != null) {
            for (i in updated.indices) {
                if (i != existingIdx && updated[i].chord == chord) {
                    updated[i] = updated[i].copy(chord = null)
                }
            }
        }
        if (existingIdx >= 0) {
            updated[existingIdx] = PadModBinding(def = def, chord = chord)
        } else {
            updated.add(PadModBinding(def = def, chord = chord))
        }
        val nextChords = if (chord != null) {
            PadAction.entries.associateWith { act ->
                val cur = chordFor(act)
                if (act.context == PadContext.BATTLE && cur == chord) null else cur
            }
        } else {
            chords
        }
        return copy(
            chords = nextChords,
            customBinds = updated,
            acknowledgedModKeyIds = acknowledgedModKeyIds + def.id
        )
    }

    fun removeCustomBind(id: String): GamepadBindings =
        copy(customBinds = customBinds.filterNot { it.def.id == id })

    fun acknowledgeModKeys(ids: Collection<String>): GamepadBindings =
        copy(acknowledgedModKeyIds = acknowledgedModKeyIds + ids)

    /**
     * Returns newly detected mod keybind labels & IDs that are neither bound on the controller nor
     * acknowledged/dismissed yet. Used for the in-game warning banner and "New" badges.
     */
    fun unconfiguredNewModKeys(detected: DetectedModCatalog): List<Pair<String, String>> {
        val out = ArrayList<Pair<String, String>>()
        if (detected.crouchSupported &&
            chordFor(PadAction.CROUCH) == null &&
            CROUCH_MOD_KEY_ID !in acknowledgedModKeyIds
        ) {
            out.add(CROUCH_MOD_KEY_ID to "Crouch (Z)")
        }
        for (item in detected.items) {
            if (chordForMod(item.id) == null && item.id !in acknowledgedModKeyIds) {
                out.add(item.id to item.displayTitle)
            }
        }
        return out
    }

    /** The game's form, read by `parse_pad_bindings` (input_hub.h). */
    fun toNativeSpec(): String = buildString {
        PadAction.entries.forEach { a ->
            append(a.id).append('=').append(chordFor(a)?.id ?: "NONE").append(';')
        }
        for (cb in customBinds) {
            val chord = cb.chord ?: continue
            val safeId = cb.def.id.replace(':', '_').replace(';', '_').replace('=', '_')
            if (safeId.isEmpty() || cb.def.dikCode !in 1..255) continue
            var flags = 0
            if (cb.def.needCtrl) flags = flags or 1
            if (cb.def.needShift) flags = flags or 2
            if (cb.def.needAlt) flags = flags or 4
            if (cb.def.toggleMode) flags = flags or 8
            append("custom=").append(safeId).append(':')
                .append(cb.def.dikCode).append(':')
                .append(flags).append(':')
                .append(chord.id).append(';')
        }
        append("swap_sticks=").append(if (swapSticks) 1 else 0).append(';')
        append("invert_look_y=").append(if (invertLookY) 1 else 0)
    }

    fun toJson(): JSONObject {
        val b = JSONObject()
        PadAction.entries.forEach { a -> b.put(a.id, chordFor(a)?.id ?: "NONE") }
        val customArr = JSONArray()
        for (cb in customBinds) {
            val o = cb.def.toJson()
            o.put("chord", cb.chord?.id ?: "NONE")
            customArr.put(o)
        }
        val ackArr = JSONArray()
        acknowledgedModKeyIds.sorted().forEach { ackArr.put(it) }
        return JSONObject()
            .put("version", 2)
            .put("buttons", b)
            .put("customBinds", customArr)
            .put("acknowledgedModKeys", ackArr)
            .put("swapSticks", swapSticks)
            .put("invertLookY", invertLookY)
    }

    companion object {
        const val CROUCH_MOD_KEY_ID = "crouch"
        private const val FILE = "gamepad_bindings.json"

        fun fromJson(obj: JSONObject): GamepadBindings {
            val b = obj.optJSONObject("buttons") ?: JSONObject()
            val map = PadAction.entries.associateWith { a ->
                if (b.has(a.id)) PadChord.parse(b.optString(a.id)) else a.default?.let { PadChord(it) }
            }
            val customList = ArrayList<PadModBinding>()
            val customArr = obj.optJSONArray("customBinds")
            if (customArr != null) {
                for (i in 0 until customArr.length()) {
                    val co = customArr.optJSONObject(i) ?: continue
                    val def = ModKeybindDef.fromJson(co) ?: continue
                    val chord = PadChord.parse(co.optString("chord", "NONE"))
                    customList.add(PadModBinding(def = def, chord = chord))
                }
            }
            val ackSet = LinkedHashSet<String>()
            val ackArr = obj.optJSONArray("acknowledgedModKeys")
            if (ackArr != null) {
                for (i in 0 until ackArr.length()) {
                    val s = ackArr.optString(i, "").trim()
                    if (s.isNotEmpty()) ackSet.add(s)
                }
            }
            return GamepadBindings(
                chords = map,
                customBinds = customList,
                acknowledgedModKeyIds = ackSet,
                swapSticks = obj.optBoolean("swapSticks", false),
                invertLookY = obj.optBoolean("invertLookY", false)
            )
        }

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
