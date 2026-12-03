package org.wse2.android.launcher

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.view.InputDevice
import androidx.activity.compose.BackHandler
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
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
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
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.json.JSONArray
import org.json.JSONObject
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseCategoryStrip
import org.wse2.android.launcher.ui.WseCategoryTab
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
import kotlin.math.min
import kotlin.math.roundToInt

enum class EditorScene(val label: String) {
    BATTLE("Battle"),
    CAMPAIGN_MAP("World Map"),
    TRADE("Inventory"),
    PARTY("Party")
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
    val customRimHex: String? = null
)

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

    val BUILTIN_ICON_CHOICES: List<Pair<String, String>> = listOf(
        "sword" to "Sword",
        "shield" to "Shield",
        "jump" to "Jump",
        "kick" to "Kick",
        "use" to "Use",
        "mount" to "Mount",
        "dismount" to "Dismount",
        "zoom" to "Zoom",
        "weapon" to "Weapon",
        "next_shield" to "Next Shield",
        "weapon_mode" to "Mode",
        "drop" to "Drop",
        "crouch" to "Crouch",
        "camera" to "Camera",
        "orders" to "Orders",
        "tactical_map" to "Map",
        "pause" to "Esc/Pause",
        "rest" to "Rest",
        "fast_travel" to "Fast",
        "map_follow" to "Follow",
        "map_look" to "Look",
        "stack_all" to "Ctrl/Stack",
        "ten" to "10x",
        "star" to "Star",
        "spell" to "Spell",
        "potion" to "Potion",
        "warcry" to "Horn"
    )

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
        EditableTouchButton("weapon_mode", "Mode", "Mode", EditorScene.BATTLE, "weapon_mode", "weapon_mode", 0.690f, 0.590f, 0.094f, false),
        EditableTouchButton("drop", "Drop", "Drop", EditorScene.BATTLE, "drop", "drop", 0.610f, 0.800f, 0.088f, false),
        // World Map
        EditableTouchButton("stop_rest", "Rest", "Rest", EditorScene.CAMPAIGN_MAP, "rest", "rest", 0.065f, 0.720f, 0.108f, true),
        EditableTouchButton("fast_travel", "Fast", "Fast", EditorScene.CAMPAIGN_MAP, "fast_travel", "fast_travel", 0.145f, 0.720f, 0.108f, true),
        EditableTouchButton("map_camera", "Follow", "Follow", EditorScene.CAMPAIGN_MAP, "map_follow", "map_follow", 0.855f, 0.720f, 0.108f, true),
        EditableTouchButton("map_look", "Look", "Look", EditorScene.CAMPAIGN_MAP, "map_look", "map_look", 0.935f, 0.720f, 0.108f, true),
        // Inventory / Trade / Loot
        EditableTouchButton("trade_ctrl", "Ctrl", "Ctrl", EditorScene.TRADE, "stack_all", "stack_all", 0.935f, 0.560f, 0.108f, true),
        // Party
        EditableTouchButton("party_stack", "Stack", "Stack", EditorScene.PARTY, "stack_all", "stack_all", 0.935f, 0.420f, 0.108f, true),
        EditableTouchButton("party_ten", "10", "10", EditorScene.PARTY, "ten", "ten", 0.935f, 0.580f, 0.108f, true)
    )

    fun parseLayout(rawJson: String?): Pair<List<EditableTouchButton>, TouchThemeSpec> {
        val base = defaultButtons().toMutableList()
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
        existingJson: String? = null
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
                        btns.put(k, prevBtns.get(k))
                    }
                }
                prev.optJSONObject("meta")?.let { prevMeta ->
                    val keys = prevMeta.keys()
                    while (keys.hasNext()) {
                        val k = keys.next()
                        meta.put(k, prevMeta.get(k))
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
            if (b.customIcon) m.put("custom_icon", 1)
            if (!b.customFillHex.isNullOrBlank()) m.put("fill", b.customFillHex)
            if (!b.customRimHex.isNullOrBlank()) m.put("rim", b.customRimHex)
            meta.put(b.id, m)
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

@Composable
fun ControlsEditorScreen(
    moduleName: String,
    iconRefreshVersion: Int,
    onRequestPickExternalIcon: (buttonId: String) -> Unit,
    onClose: () -> Unit
) {
    val context = LocalContext.current
    val filesDir = context.filesDir
    val colors = LocalWseColors.current

    var prefs by remember(moduleName) {
        mutableStateOf(ModuleProfileStore.loadControlsPrefs(filesDir, moduleName))
    }
    val initialLayoutJson = remember(moduleName) {
        ModuleProfileStore.loadTouchLayoutJson(filesDir, moduleName)
    }
    val initialParsed = remember(moduleName, initialLayoutJson) {
        ControlsEditorCodec.parseLayout(initialLayoutJson)
    }
    var buttons by remember(moduleName) { mutableStateOf(initialParsed.first) }
    var theme by remember(moduleName) { mutableStateOf(initialParsed.second) }
    var selectedScene by rememberSaveable { mutableStateOf(EditorScene.BATTLE) }
    var selectedButtonId by rememberSaveable { mutableStateOf<String?>(null) }
    var showResetDialog by remember { mutableStateOf(false) }
    var customIconBitmaps by remember { mutableStateOf<Map<String, ImageBitmap>>(emptyMap()) }

    // Reload custom button PNG bitmaps off the UI thread whenever user picks a new external image.
    LaunchedEffect(moduleName, iconRefreshVersion) {
        val loaded = withContext(Dispatchers.IO) {
            val map = HashMap<String, ImageBitmap>()
            val dir = ModuleProfileStore.buttonIconsDir(filesDir, moduleName)
            dir.listFiles()?.forEach { f ->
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
        ModuleProfileStore.saveTouchLayoutJson(
            filesDir,
            moduleName,
            ControlsEditorCodec.serializeLayout(buttons, theme, existingJson = initialLayoutJson)
        )
    }

    BackHandler {
        onClose()
    }

    val sceneList = remember { EditorScene.entries }
    val sceneTabs = remember(sceneList) { sceneList.map { WseCategoryTab(it.label) } }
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

    val connectedDevices = remember {
        var hasPad = false
        var hasKbd = false
        var hasMouse = false
        for (id in InputDevice.getDeviceIds()) {
            val d = InputDevice.getDevice(id) ?: continue
            val s = d.sources
            if ((s and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (s and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK
            ) hasPad = true
            if ((s and InputDevice.SOURCE_KEYBOARD) == InputDevice.SOURCE_KEYBOARD &&
                d.keyboardType == InputDevice.KEYBOARD_TYPE_ALPHABETIC
            ) hasKbd = true
            if ((s and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE) hasMouse = true
        }
        Triple(hasPad, hasKbd, hasMouse)
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .wseBackdrop(colors.accent)
            .windowInsetsPadding(WindowInsets.safeDrawing)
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
                .widthIn(max = 760.dp)
                .padding(horizontal = 16.dp, vertical = 18.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            WseScreenHeader(
                title = "Controls Editor",
                trailing = {
                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
                        WseTextButton(text = "Cancel", onClick = onClose)
                        WseTextButton(text = "Reset", onClick = { showResetDialog = true })
                        WsePrimaryButton(
                            text = "Save",
                            onClick = {
                                persistAll()
                                onClose()
                            }
                        )
                    }
                }
            )

            WseStatusDot(
                text = "Module: $moduleName · Drag buttons to move · Tap a button to customize",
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

            // Interactive Touch Layout Preview Canvas (16:9 landscape frame)
            ControlsPreviewCanvas(
                scene = selectedScene,
                buttons = visibleInScene,
                selectedButtonId = selectedButtonId,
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
                        customIconBitmaps = customIconBitmaps - selectedButton.id
                        buttons = buttons.map {
                            if (it.id == selectedButton.id) it.copy(customIcon = false) else it
                        }
                    },
                    onClose = { selectedButtonId = null }
                )
            }

            // Core controls & gesture preferences
            LauncherSectionHeader(title = "Buttons & gestures")
            LauncherGroupedCard {
                SwitchListItem(
                    headline = "Show button names",
                    supporting = "Draws crisp small labels below every touch button",
                    checked = prefs.showButtonLabels,
                    enabled = true,
                    onCheckedChange = { v -> prefs = prefs.copy(showButtonLabels = v) }
                )
                LauncherSectionDivider()
                SwitchListItem(
                    headline = "Use map gestures (fewer map buttons)",
                    supporting = "Hides World Map camera buttons (use 2-finger rotate/pinch & double-tap right-click). Keeps all Battle buttons.",
                    checked = prefs.reduceMapButtonsToGestures,
                    enabled = true,
                    onCheckedChange = { v -> prefs = prefs.copy(reduceMapButtonsToGestures = v) }
                )
                LauncherSectionDivider()
                val ctrlOptions = listOf("Toggle button", "Hold button", "None (hold item)")
                TileGridListItem(
                    headline = "Inventory quick-transfer (Ctrl)",
                    supporting = "Automatically moves items into or out of inventory (in None mode, press & hold an item)",
                    options = ctrlOptions,
                    selectedIndex = prefs.tradeCtrlMode.coerceIn(0, 2),
                    columns = 3,
                    enabled = true,
                    onSelected = { idx -> prefs = prefs.copy(tradeCtrlMode = idx) }
                )
                LauncherSectionDivider()
                FloatSliderListItem(
                    headline = "Touch opacity",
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
                    headline = "Overall button size",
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
            LauncherSectionHeader(title = "Theme & colors")
            LauncherGroupedCard {
                Column(
                    modifier = Modifier.fillMaxWidth().padding(14.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    Text(
                        text = "Button & radial wheel style",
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
                                    text = preset.name,
                                    style = MaterialTheme.typography.labelMedium,
                                    color = if (selected) colors.primary else colors.onSurface
                                )
                            }
                        }
                    }
                }
            }

            ProgressiveDisclosureCard(
                title = "Customize button & scroll-wheel colors",
                subtitle = "Fine-tune fill, border, active highlight, icons & radial wheel"
            ) {
                Column(
                    modifier = Modifier.fillMaxWidth().padding(14.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    // Compact live radial wheel swatch preview so wheel color changes are immediately visible
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .background(Color(0xFF0E1117))
                            .border(1.dp, colors.outline, RoundedCornerShape(10.dp))
                            .padding(horizontal = 12.dp, vertical = 8.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(12.dp)
                    ) {
                        val wf = ControlsEditorCodec.parseHexColor(theme.wheelFill)
                        val wa = ControlsEditorCodec.parseHexColor(theme.wheelActive)
                        val wr = ControlsEditorCodec.parseHexColor(theme.wheelRim)
                        val bf = ControlsEditorCodec.parseHexColor(theme.fill)
                        val ar = ControlsEditorCodec.parseHexColor(theme.activeRim)
                        Canvas(modifier = Modifier.size(44.dp)) {
                            val r = size.minDimension * 0.46f
                            val c = Offset(size.width * 0.5f, size.height * 0.5f)
                            drawCircle(wf, r, c)
                            drawArc(
                                color = wa,
                                startAngle = -125f,
                                sweepAngle = 70f,
                                useCenter = true,
                                topLeft = Offset(c.x - r, c.y - r),
                                size = androidx.compose.ui.geometry.Size(r * 2f, r * 2f)
                            )
                            drawCircle(wr, r, c, style = Stroke(2f))
                            drawCircle(bf, r * 0.36f, c)
                            drawCircle(ar, r * 0.36f, c, style = Stroke(1.8f))
                        }
                        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                            Text(
                                text = "Scroll wheel preview",
                                style = MaterialTheme.typography.labelMedium,
                                color = colors.onSurface
                            )
                            Text(
                                text = "Orders & Weapon radial wheel colors update live",
                                style = MaterialTheme.typography.bodySmall,
                                color = colors.onSurfaceVariant
                            )
                        }
                    }
                    ColorSwatchPickerRow("Button fill", theme.fill) { theme = theme.copy(name = "Custom", fill = it) }
                    ColorSwatchPickerRow("Button border", theme.rim) { theme = theme.copy(name = "Custom", rim = it) }
                    ColorSwatchPickerRow("Active / pressed highlight", theme.activeRim) {
                        theme = theme.copy(name = "Custom", activeRim = it, wheelRim = it)
                    }
                    ColorSwatchPickerRow("Icon & name color", theme.icon) { theme = theme.copy(name = "Custom", icon = it) }
                    ColorSwatchPickerRow("Scroll wheel background", theme.wheelFill) {
                        theme = theme.copy(name = "Custom", wheelFill = it)
                    }
                    ColorSwatchPickerRow("Scroll wheel active wedge", theme.wheelActive) {
                        theme = theme.copy(name = "Custom", wheelActive = it)
                    }
                }
            }

            // Native Controller & Keyboard/Mouse status & settings (progressive disclosure)
            ProgressiveDisclosureCard(
                title = "Controller, keyboard & mouse",
                subtitle = buildString {
                    val active = mutableListOf<String>()
                    if (connectedDevices.first) active.add("Controller connected")
                    if (connectedDevices.second) active.add("Keyboard connected")
                    if (connectedDevices.third) active.add("Mouse connected")
                    append(if (active.isEmpty()) "Native gamepad, USB/BT keyboard & mouse ready" else active.joinToString(" · "))
                }
            ) {
                SwitchListItem(
                    headline = "Controller support",
                    supporting = "Translates sticks, triggers & face buttons for Battle, World Map & Menus",
                    checked = prefs.gamepadEnabled,
                    enabled = true,
                    onCheckedChange = { v -> prefs = prefs.copy(gamepadEnabled = v) }
                )
                LauncherSectionDivider()
                FloatSliderListItem(
                    headline = "Controller look & cursor speed",
                    persistedValue = prefs.gamepadSensitivity,
                    minValue = 0.25f,
                    maxValue = 2.5f,
                    step = 0.05f,
                    enabled = prefs.gamepadEnabled,
                    formatValue = { "${(it * 100f).roundToInt()}%" },
                    onCommitValue = { v -> prefs = prefs.copy(gamepadSensitivity = v) }
                )
                LauncherSectionDivider()
                FloatSliderListItem(
                    headline = "Stick deadzone",
                    persistedValue = prefs.gamepadDeadzone,
                    minValue = 0.05f,
                    maxValue = 0.40f,
                    step = 0.01f,
                    enabled = prefs.gamepadEnabled,
                    formatValue = { "${(it * 100f).roundToInt()}%" },
                    onCommitValue = { v -> prefs = prefs.copy(gamepadDeadzone = v) }
                )
                LauncherSectionDivider()
                Text(
                    text = "Controller: L-Stick move/cursor · R-Stick aim/map camera · RT Attack · LT Block · " +
                        "LB Zoom/Fast-Travel · RB Next Weapon · A Jump/Click · X Use/Right-Click · B Kick/Esc · " +
                        "Y Mode/Transfer · D-Pad Orders · Start Esc · Back Launcher Options.\n" +
                        "Keyboard & Mouse: Full native mouse capture in battle, 5 mouse buttons, full keyboard (Shift+Esc or F11 opens Launcher Options).",
                    style = MaterialTheme.typography.bodySmall,
                    color = colors.onSurfaceVariant,
                    modifier = Modifier.padding(14.dp)
                )
            }

            Spacer(modifier = Modifier.height(12.dp))
        }
    }

    if (showResetDialog) {
        WseDialog(
            title = "Reset $moduleName controls?",
            text = "Restores default button positions, names, icons, and Iron & Gold colors for $moduleName.",
            confirm = WseDialogAction("Reset") {
                showResetDialog = false
                buttons = ControlsEditorCodec.defaultButtons()
                theme = TouchThemeSpec()
                prefs = ModuleControlsPrefs()
                selectedButtonId = null
                ModuleProfileStore.buttonIconsDir(filesDir, moduleName).deleteRecursively()
                customIconBitmaps = emptyMap()
                ModuleProfileStore.clearTouchLayout(filesDir, moduleName)
                ModuleProfileStore.saveControlsPrefs(filesDir, moduleName, prefs)
            },
            dismiss = WseDialogAction("Cancel") { showResetDialog = false },
            onDismissRequest = { showResetDialog = false }
        )
    }
}

@Composable
private fun ControlsPreviewCanvas(
    scene: EditorScene,
    buttons: List<EditableTouchButton>,
    selectedButtonId: String?,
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
    val wheelFillCol = ControlsEditorCodec.parseHexColor(theme.wheelFill)
    val wheelActiveCol = ControlsEditorCodec.parseHexColor(theme.wheelActive)
    val wheelRimCol = ControlsEditorCodec.parseHexColor(theme.wheelRim)

    BoxWithConstraints(
        modifier = Modifier
            .fillMaxWidth()
            .aspectRatio(16f / 9f)
            .clip(RoundedCornerShape(14.dp))
            .background(Color(0xFF0E1117))
            .border(1.dp, colors.outline, RoundedCornerShape(14.dp))
    ) {
        val density = LocalDensity.current
        val widthPx = with(density) { maxWidth.toPx() }.coerceAtLeast(1f)
        val heightPx = with(density) { maxHeight.toPx() }.coerceAtLeast(1f)
        val shortPx = min(widthPx, heightPx)

        // Subtle battlefield / map grid backdrop + Battle virtual stick preview + radial wheel swatch preview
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
            if (scene == EditorScene.BATTLE) {
                val sx = size.width * 0.135f
                val sy = size.height * 0.72f
                val sr = shortPx * 0.135f * prefs.buttonScale
                drawCircle(fillCol.copy(alpha = prefs.touchOpacity * 0.6f), sr, Offset(sx, sy))
                drawCircle(rimCol.copy(alpha = prefs.touchOpacity), sr, Offset(sx, sy), style = Stroke(2f))
                drawCircle(iconCol.copy(alpha = prefs.touchOpacity), sr * 0.35f, Offset(sx, sy))

                // Small radial wheel color preview in center-top when Orders or Weapon is selected
                if (selectedButtonId == "orders" || selectedButtonId == "switch_weapon") {
                    val wx = size.width * 0.50f
                    val wy = size.height * 0.42f
                    val wr = shortPx * 0.16f
                    drawCircle(wheelFillCol.copy(alpha = 0.85f), wr, Offset(wx, wy))
                    drawArc(
                        color = wheelActiveCol.copy(alpha = 0.92f),
                        startAngle = -120f,
                        sweepAngle = 60f,
                        useCenter = true,
                        topLeft = Offset(wx - wr, wy - wr),
                        size = androidx.compose.ui.geometry.Size(wr * 2f, wr * 2f)
                    )
                    drawCircle(wheelRimCol.copy(alpha = 0.9f), wr, Offset(wx, wy), style = Stroke(2.2f))
                    drawCircle(fillCol.copy(alpha = 0.9f), wr * 0.35f, Offset(wx, wy))
                    drawCircle(activeRimCol, wr * 0.35f, Offset(wx, wy), style = Stroke(2f))
                }
            }
        }

        // Draggable, tappable touch buttons
        for (btn in buttons) {
            val isSelected = btn.id == selectedButtonId
            val rPx = (0.5f * shortPx * btn.sizeShort * prefs.buttonScale).coerceAtLeast(14f)
            val dDp = with(density) { (rPx * 2f).toDp() }
            val cxPx = (btn.nx * widthPx).coerceIn(rPx + 2f, widthPx - rPx - 2f)
            val cyPx = (btn.ny * heightPx).coerceIn(rPx + 2f, heightPx - rPx - 2f)
            val bFill = btn.customFillHex?.let { ControlsEditorCodec.parseHexColor(it) } ?: if (isSelected) activeFillCol else fillCol
            val bRim = btn.customRimHex?.let { ControlsEditorCodec.parseHexColor(it) } ?: if (isSelected) activeRimCol else rimCol
            val alpha = if (!btn.visible) 0.25f else (if (isSelected) 0.95f else prefs.touchOpacity.coerceIn(0.35f, 1f))
            val extBmp = if (btn.customIcon) customIcons[btn.id] else null

            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                modifier = Modifier
                    .offset { IntOffset((cxPx - rPx).roundToInt(), (cyPx - rPx).roundToInt()) }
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
                        .size(dDp)
                        .clip(CircleShape)
                        .background(bFill.copy(alpha = alpha * 0.80f))
                        .border(if (isSelected) 2.5.dp else 1.5.dp, bRim.copy(alpha = alpha), CircleShape)
                ) {
                    if (extBmp != null) {
                        Image(
                            bitmap = extBmp,
                            contentDescription = btn.label,
                            contentScale = ContentScale.Crop,
                            modifier = Modifier
                                .fillMaxSize()
                                .padding(3.dp)
                                .clip(CircleShape)
                        )
                    } else {
                        Text(
                            text = btn.label.take(4).uppercase(Locale.US),
                            color = iconCol.copy(alpha = (alpha + 0.2f).coerceAtMost(1f)),
                            fontSize = 8.5.sp,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            textAlign = TextAlign.Center
                        )
                    }
                }
                if (prefs.showButtonLabels) {
                    Text(
                        text = btn.label,
                        color = iconCol.copy(alpha = 0.92f),
                        fontSize = 8.sp,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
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
                    text = "Edit button: ${button.label}",
                    style = MaterialTheme.typography.titleSmall,
                    color = colors.primary
                )
                WseTextButton(text = "Done", onClick = onClose)
            }

            OutlinedTextField(
                value = button.label,
                onValueChange = { txt -> onUpdate(button.copy(label = txt.take(18))) },
                label = { Text("Button name") },
                singleLine = true,
                modifier = Modifier.fillMaxWidth()
            )

            SwitchListItem(
                headline = "Visible in game",
                checked = button.visible,
                enabled = true,
                onCheckedChange = { v -> onUpdate(button.copy(visible = v)) }
            )

            val defaultSize = remember(button.id) {
                ControlsEditorCodec.defaultButtons().firstOrNull { it.id == button.id }?.sizeShort ?: 0.10f
            }
            FloatSliderListItem(
                headline = "Individual button size",
                persistedValue = button.sizeShort,
                minValue = 0.06f,
                maxValue = 0.22f,
                step = 0.005f,
                enabled = true,
                formatValue = { "${((it / defaultSize) * 100f).roundToInt()}%" },
                onCommitValue = { v -> onUpdate(button.copy(sizeShort = v)) }
            )

            // Icon picker: Built-in vector icon OR external gallery image!
            Text(
                text = "Button icon",
                style = MaterialTheme.typography.labelMedium,
                color = colors.onSurfaceVariant
            )
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                WseSecondaryButton(
                    text = if (button.customIcon && hasExternalImage) "Change image…" else "Pick external image…",
                    onClick = onPickExternalImage,
                    modifier = Modifier.weight(1f)
                )
                if (button.customIcon || hasExternalImage) {
                    WseTextButton(text = "Use built-in", onClick = onClearExternalImage)
                }
            }
            Row(
                modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                horizontalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                for ((iconKey, iconTitle) in ControlsEditorCodec.BUILTIN_ICON_CHOICES) {
                    val active = !button.customIcon && button.icon == iconKey
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .background(if (active) colors.primary.copy(alpha = 0.20f) else colors.surfaceContainer)
                            .border(1.dp, if (active) colors.primary else colors.outline, RoundedCornerShape(8.dp))
                            .clickable { onUpdate(button.copy(icon = iconKey, customIcon = false)) }
                            .padding(horizontal = 9.dp, vertical = 6.dp)
                    ) {
                        Text(
                            text = iconTitle,
                            style = MaterialTheme.typography.labelSmall,
                            color = if (active) colors.primary else colors.onSurface
                        )
                    }
                }
            }

            // Progressive disclosure for per-button color override
            var showCustomColor by rememberSaveable(button.id) { mutableStateOf(button.customFillHex != null) }
            Row(
                modifier = Modifier.fillMaxWidth().clickable { showCustomColor = !showCustomColor }.padding(vertical = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = "Custom color for this button",
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.onSurface
                )
                Text(
                    text = if (showCustomColor) "Hide ▴" else "Customize ▾",
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.accent
                )
            }
            if (showCustomColor) {
                ColorSwatchPickerRow(
                    label = "Fill color",
                    selectedHex = button.customFillHex ?: "#1A1C21",
                    onPick = { hex -> onUpdate(button.copy(customFillHex = hex, customRimHex = button.customRimHex ?: "#EBBD4D")) }
                )
                ColorSwatchPickerRow(
                    label = "Border color",
                    selectedHex = button.customRimHex ?: "#EBBD4D",
                    onPick = { hex -> onUpdate(button.copy(customFillHex = button.customFillHex ?: "#1A1C21", customRimHex = hex)) }
                )
                if (button.customFillHex != null || button.customRimHex != null) {
                    WseTextButton(
                        text = "Follow global theme",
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
                modifier = Modifier.clickable { showRgb = !showRgb }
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
