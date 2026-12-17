package org.wse2.android.launcher

import android.view.KeyEvent as AndroidKeyEvent
import androidx.annotation.StringRes
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.ui.LauncherFocusBridge
import org.wse2.android.launcher.ui.WseListRow
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseSegmented
import org.wse2.android.launcher.ui.WseStatusDot
import org.wse2.android.launcher.ui.WseStatusTone
import org.wse2.android.launcher.ui.WseTextButton
import org.wse2.android.launcher.ui.wseFocusRing
import kotlin.math.roundToInt

enum class PadGlyphStyle(@StringRes val labelRes: Int) {
    XBOX(R.string.pad_visual_glyph_xbox),
    PLAYSTATION(R.string.pad_visual_glyph_ps),
    BOTH(R.string.pad_visual_glyph_both)
}

internal fun PadButton.glyph(style: PadGlyphStyle): String = when (style) {
    PadGlyphStyle.XBOX -> when (this) {
        PadButton.UP -> "↑"
        PadButton.DOWN -> "↓"
        PadButton.LEFT -> "←"
        PadButton.RIGHT -> "→"
        else -> xboxLabel
    }
    PadGlyphStyle.PLAYSTATION -> when (this) {
        PadButton.UP -> "↑"
        PadButton.DOWN -> "↓"
        PadButton.LEFT -> "←"
        PadButton.RIGHT -> "→"
        else -> psLabel
    }
    PadGlyphStyle.BOTH -> when (this) {
        PadButton.UP -> "↑"
        PadButton.DOWN -> "↓"
        PadButton.LEFT -> "←"
        PadButton.RIGHT -> "→"
        else -> if (xboxLabel == psLabel) xboxLabel else "$xboxLabel/$psLabel"
    }
}

internal fun androidKeyCodeToPadButton(keyCode: Int): PadButton? = when (keyCode) {
    AndroidKeyEvent.KEYCODE_BUTTON_A -> PadButton.A
    AndroidKeyEvent.KEYCODE_BUTTON_B -> PadButton.B
    AndroidKeyEvent.KEYCODE_BUTTON_X -> PadButton.X
    AndroidKeyEvent.KEYCODE_BUTTON_Y -> PadButton.Y
    AndroidKeyEvent.KEYCODE_BUTTON_L1 -> PadButton.LB
    AndroidKeyEvent.KEYCODE_BUTTON_R1 -> PadButton.RB
    AndroidKeyEvent.KEYCODE_BUTTON_L2 -> PadButton.LT
    AndroidKeyEvent.KEYCODE_BUTTON_R2 -> PadButton.RT
    AndroidKeyEvent.KEYCODE_BUTTON_THUMBL -> PadButton.L3
    AndroidKeyEvent.KEYCODE_BUTTON_THUMBR -> PadButton.R3
    AndroidKeyEvent.KEYCODE_DPAD_UP -> PadButton.UP
    AndroidKeyEvent.KEYCODE_DPAD_DOWN -> PadButton.DOWN
    AndroidKeyEvent.KEYCODE_DPAD_LEFT -> PadButton.LEFT
    AndroidKeyEvent.KEYCODE_DPAD_RIGHT -> PadButton.RIGHT
    else -> null
}

internal enum class FixedPadButton { SELECT, START }

/**
 * Full interactive Iron & Gold Controller editor tab embedded inside [ControlsEditorScreen].
 * Lets players tap any button directly on the sculpted controller visual OR pick from the action
 * list below, live-press a physical controller button to bind, toggle Xbox/PlayStation glyphs,
 * and tune stick speed, deadzone, swap, and inversion.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun VisualGamepadPanel(
    bindings: GamepadBindings,
    onBindingsChange: (GamepadBindings) -> Unit,
    prefs: ModuleControlsPrefs,
    onPrefsChange: (ModuleControlsPrefs) -> Unit,
    controllerConnected: Boolean
) {
    val colors = LocalWseColors.current
    var padContext by rememberSaveable { mutableStateOf(PadContext.BATTLE) }
    var glyphStyle by rememberSaveable { mutableStateOf(PadGlyphStyle.XBOX) }
    var selectedButton by remember { mutableStateOf<PadButton?>(null) }
    var selectedFixed by remember { mutableStateOf<FixedPadButton?>(null) }
    var pickingAction by remember { mutableStateOf<PadAction?>(null) }
    var swallowKeyUpCode by remember { mutableStateOf<Int?>(null) }
    val captureFocus = remember { FocusRequester() }

    DisposableEffect(pickingAction, swallowKeyUpCode) {
        LauncherFocusBridge.capturingRawInput = (pickingAction != null || swallowKeyUpCode != null)
        onDispose { LauncherFocusBridge.capturingRawInput = false }
    }
    LaunchedEffect(pickingAction) {
        if (pickingAction != null) {
            runCatching { captureFocus.requestFocus() }
        }
    }

    val contextActions = remember(padContext) {
        PadAction.entries.filter { it.context == padContext }
    }
    val contextName = stringResource(padContext.titleRes)

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .focusRequester(captureFocus)
            .focusable()
            .onPreviewKeyEvent { e ->
                val code = e.nativeKeyEvent.keyCode
                if (e.type == KeyEventType.KeyUp && swallowKeyUpCode == code) {
                    swallowKeyUpCode = null
                    return@onPreviewKeyEvent true
                }
                val target = pickingAction ?: return@onPreviewKeyEvent false
                if (e.type == KeyEventType.KeyDown) {
                    val pressed = androidKeyCodeToPadButton(code)
                    if (pressed != null) {
                        swallowKeyUpCode = code
                        onBindingsChange(bindings.assign(target, pressed))
                        selectedButton = pressed
                        pickingAction = null
                        return@onPreviewKeyEvent true
                    }
                }
                false
            },
        verticalArrangement = Arrangement.spacedBy(14.dp)
    ) {
        // Status & glyph style header row
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            WseStatusDot(
                text = if (controllerConnected) {
                    stringResource(R.string.controls_hw_controller_connected)
                } else {
                    stringResource(R.string.controls_hw_none_connected)
                },
                tone = if (controllerConnected) WseStatusTone.Ready else WseStatusTone.Neutral,
                modifier = Modifier.weight(1f)
            )
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                PadGlyphStyle.entries.forEach { style ->
                    val active = glyphStyle == style
                    Box(
                        modifier = Modifier
                            .clip(RoundedCornerShape(8.dp))
                            .background(if (active) colors.primaryContainer else colors.surfaceContainer)
                            .border(1.dp, if (active) colors.primary else colors.hairline, RoundedCornerShape(8.dp))
                            .wseFocusRing(RoundedCornerShape(8.dp))
                            .clickable { glyphStyle = style }
                            .padding(horizontal = 9.dp, vertical = 5.dp)
                    ) {
                        Text(
                            text = stringResource(style.labelRes),
                            style = MaterialTheme.typography.labelSmall,
                            color = if (active) colors.onPrimaryContainer else colors.onSurfaceVariant
                        )
                    }
                }
            }
        }

        WseSegmented(
            options = PadContext.entries.map { stringResource(it.titleRes) },
            selectedIndex = padContext.ordinal,
            onSelected = {
                padContext = PadContext.entries[it]
                pickingAction = null
            }
        )

        // Picking mode callout banner (forged gold highlight)
        if (pickingAction != null) {
            val act = pickingAction!!
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clip(RoundedCornerShape(12.dp))
                    .background(colors.primaryContainer)
                    .border(1.dp, colors.primary, RoundedCornerShape(12.dp))
                    .padding(horizontal = 14.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Text(
                    text = stringResource(R.string.pad_visual_pick_banner, stringResource(act.labelRes)),
                    style = MaterialTheme.typography.labelMedium,
                    color = colors.onPrimaryContainer,
                    modifier = Modifier.weight(1f)
                )
                Spacer(modifier = Modifier.width(8.dp))
                WseTextButton(
                    text = stringResource(R.string.pad_button_none),
                    onClick = {
                        onBindingsChange(bindings.assign(act, null))
                        pickingAction = null
                    }
                )
                WseTextButton(
                    text = stringResource(R.string.common_cancel),
                    onClick = { pickingAction = null }
                )
            }
        }

        // Sculpted Interactive Controller Visual Card
        LauncherGroupedCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 12.dp, vertical = 14.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                InteractiveGamepadDiagram(
                    bindings = bindings,
                    context = padContext,
                    glyphStyle = glyphStyle,
                    selectedButton = pickingAction?.let { bindings.buttonFor(it) } ?: selectedButton,
                    selectedFixed = selectedFixed,
                    isPicking = pickingAction != null,
                    onTapButton = { btn ->
                        selectedFixed = null
                        val pick = pickingAction
                        if (pick != null) {
                            onBindingsChange(bindings.assign(pick, btn))
                            selectedButton = btn
                            pickingAction = null
                        } else {
                            selectedButton = if (selectedButton == btn) null else btn
                        }
                    },
                    onTapFixed = { fixed ->
                        pickingAction = null
                        selectedButton = null
                        selectedFixed = if (selectedFixed == fixed) null else fixed
                    }
                )

                Text(
                    text = stringResource(R.string.pad_visual_tap_hint),
                    style = MaterialTheme.typography.bodySmall,
                    color = colors.onSurfaceVariant,
                    textAlign = TextAlign.Center
                )
            }
        }

        // Progressive Button Inspector when a controller button or fixed system button is tapped
        if (selectedFixed != null) {
            LauncherGroupedCard {
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(14.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Text(
                            text = if (selectedFixed == FixedPadButton.START) "Start / Options" else "Select / Share",
                            style = MaterialTheme.typography.titleSmall,
                            color = colors.secondary
                        )
                        Text(
                            text = stringResource(
                                if (selectedFixed == FixedPadButton.START) {
                                    R.string.pad_visual_fixed_start
                                } else {
                                    R.string.pad_visual_fixed_select
                                }
                            ),
                            style = MaterialTheme.typography.bodySmall,
                            color = colors.onSurfaceVariant
                        )
                    }
                    WseTextButton(text = stringResource(R.string.common_done), onClick = { selectedFixed = null })
                }
            }
        } else if (selectedButton != null && pickingAction == null) {
            val btn = selectedButton!!
            val boundAction = contextActions.firstOrNull { bindings.buttonFor(it) == btn }
            LauncherGroupedCard {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(14.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                            Text(
                                text = stringResource(R.string.pad_visual_button_inspector_title, btn.label),
                                style = MaterialTheme.typography.titleSmall,
                                color = colors.primary
                            )
                            Text(
                                text = if (boundAction != null) {
                                    stringResource(R.string.pad_visual_currently_bound, stringResource(boundAction.labelRes))
                                } else {
                                    stringResource(R.string.pad_visual_unbound, contextName)
                                },
                                style = MaterialTheme.typography.bodySmall,
                                color = colors.onSurfaceVariant
                            )
                        }
                        if (boundAction != null) {
                            WseTextButton(
                                text = stringResource(R.string.pad_visual_clear_button),
                                onClick = { onBindingsChange(bindings.assign(boundAction, null)) }
                            )
                        }
                        WseTextButton(text = stringResource(R.string.common_done), onClick = { selectedButton = null })
                    }

                    Text(
                        text = stringResource(R.string.pad_visual_assign_action, contextName),
                        style = MaterialTheme.typography.labelMedium,
                        color = colors.onSurfaceVariant
                    )
                    FlowRow(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        contextActions.forEach { act ->
                            val isCurrent = boundAction == act
                            Box(
                                modifier = Modifier
                                    .clip(RoundedCornerShape(9.dp))
                                    .background(if (isCurrent) colors.primaryContainer else colors.surfaceContainer)
                                    .border(
                                        1.dp,
                                        if (isCurrent) colors.primary else colors.outline,
                                        RoundedCornerShape(9.dp)
                                    )
                                    .wseFocusRing(RoundedCornerShape(9.dp))
                                    .clickable { onBindingsChange(bindings.assign(act, btn)) }
                                    .padding(horizontal = 10.dp, vertical = 6.dp)
                            ) {
                                Text(
                                    text = stringResource(act.labelRes),
                                    style = MaterialTheme.typography.labelSmall,
                                    color = if (isCurrent) colors.onPrimaryContainer else colors.onSurface
                                )
                            }
                        }
                    }
                }
            }
        }

        // Complete bindings list for active context
        LauncherSectionHeader(title = stringResource(R.string.pad_visual_section_actions))
        LauncherGroupedCard {
            contextActions.forEachIndexed { idx, action ->
                val bound = bindings.buttonFor(action)
                val isPickingThis = pickingAction == action
                val isHighlighted = isPickingThis || (bound != null && bound == selectedButton)
                WseListRow(
                    title = stringResource(action.labelRes),
                    trailing = {
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(8.dp))
                                .background(
                                    when {
                                        isPickingThis -> colors.primary
                                        bound != null -> colors.primaryContainer
                                        else -> colors.surfaceContainer
                                    }
                                )
                                .border(
                                    1.dp,
                                    when {
                                        isHighlighted -> colors.primary
                                        bound != null -> colors.primary.copy(alpha = 0.45f)
                                        else -> colors.hairline
                                    },
                                    RoundedCornerShape(8.dp)
                                )
                                .padding(horizontal = 10.dp, vertical = 4.dp)
                        ) {
                            Text(
                                text = bound?.glyph(glyphStyle) ?: stringResource(R.string.pad_button_none),
                                style = MaterialTheme.typography.labelMedium,
                                color = when {
                                    isPickingThis -> colors.onPrimary
                                    bound != null -> colors.onPrimaryContainer
                                    else -> colors.onSurfaceVariant
                                }
                            )
                        }
                    },
                    onClick = {
                        selectedFixed = null
                        if (isPickingThis) {
                            pickingAction = null
                        } else {
                            pickingAction = action
                            selectedButton = bound
                        }
                    },
                    showDivider = idx < contextActions.lastIndex
                )
            }
        }

        // Sticks & sensitivity settings
        LauncherSectionHeader(title = stringResource(R.string.pad_visual_section_sticks))
        LauncherGroupedCard {
            FloatSliderListItem(
                headline = stringResource(R.string.controls_hw_controller_speed),
                persistedValue = prefs.gamepadSensitivity,
                minValue = 0.25f,
                maxValue = 2.5f,
                step = 0.05f,
                enabled = true,
                formatValue = { "${(it * 100f).roundToInt()}%" },
                onCommitValue = { v -> onPrefsChange(prefs.copy(gamepadSensitivity = v)) }
            )
            LauncherSectionDivider()
            FloatSliderListItem(
                headline = stringResource(R.string.controls_hw_stick_deadzone),
                persistedValue = prefs.gamepadDeadzone,
                minValue = 0.05f,
                maxValue = 0.40f,
                step = 0.01f,
                enabled = true,
                formatValue = { "${(it * 100f).roundToInt()}%" },
                onCommitValue = { v -> onPrefsChange(prefs.copy(gamepadDeadzone = v)) }
            )
            if (padContext == PadContext.BATTLE) {
                LauncherSectionDivider()
                SwitchListItem(
                    headline = stringResource(R.string.pad_editor_invert_look),
                    supporting = null,
                    checked = bindings.invertLookY,
                    enabled = true,
                    onCheckedChange = { onBindingsChange(bindings.copy(invertLookY = it)) }
                )
            }
            LauncherSectionDivider()
            SwitchListItem(
                headline = stringResource(R.string.pad_editor_swap_sticks),
                supporting = stringResource(R.string.pad_editor_swap_sticks_supporting),
                checked = bindings.swapSticks,
                enabled = true,
                onCheckedChange = { onBindingsChange(bindings.copy(swapSticks = it)) }
            )
            LauncherSectionDivider()
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Text(
                    text = stringResource(R.string.pad_editor_fixed_note),
                    style = MaterialTheme.typography.bodySmall,
                    color = colors.onSurfaceVariant
                )
                WseSecondaryButton(
                    text = stringResource(R.string.pad_editor_reset),
                    onClick = {
                        onBindingsChange(GamepadBindings())
                        selectedButton = null
                        selectedFixed = null
                        pickingAction = null
                    }
                )
            }
        }
    }
}

/**
 * Sculpted dark-iron & forged-gold interactive gamepad diagram. Reusable in both
 * [VisualGamepadPanel] and [GamepadEditorDialog].
 */
@Composable
internal fun InteractiveGamepadDiagram(
    bindings: GamepadBindings,
    context: PadContext,
    glyphStyle: PadGlyphStyle,
    selectedButton: PadButton?,
    selectedFixed: FixedPadButton?,
    isPicking: Boolean,
    onTapButton: (PadButton) -> Unit,
    onTapFixed: (FixedPadButton) -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWseColors.current
    val boundButtons = remember(bindings, context) {
        PadAction.entries
            .filter { it.context == context }
            .mapNotNull { bindings.buttonFor(it) }
            .toSet()
    }
    val leftStickRole = when (context) {
        PadContext.BATTLE -> if (bindings.swapSticks) R.string.pad_visual_stick_look else R.string.pad_visual_stick_move
        PadContext.MAP -> if (bindings.swapSticks) R.string.pad_visual_stick_orbit else R.string.pad_visual_stick_pan
        PadContext.MENUS -> if (bindings.swapSticks) R.string.pad_visual_stick_scroll else R.string.pad_visual_stick_cursor
    }
    val rightStickRole = when (context) {
        PadContext.BATTLE -> if (bindings.swapSticks) R.string.pad_visual_stick_move else R.string.pad_visual_stick_look
        PadContext.MAP -> if (bindings.swapSticks) R.string.pad_visual_stick_pan else R.string.pad_visual_stick_orbit
        PadContext.MENUS -> if (bindings.swapSticks) R.string.pad_visual_stick_cursor else R.string.pad_visual_stick_scroll
    }

    BoxWithConstraints(
        modifier = modifier
            .fillMaxWidth()
            .widthIn(max = 560.dp)
            .aspectRatio(1.62f)
    ) {
        val density = LocalDensity.current
        val wPx = with(density) { maxWidth.toPx() }.coerceAtLeast(1f)
        val hPx = with(density) { maxHeight.toPx() }.coerceAtLeast(1f)

        // Background matte iron controller silhouette
        Canvas(modifier = Modifier.fillMaxSize()) {
            val w = size.width
            val h = size.height

            // Subtle ambient gold forge glow behind controller when picking or selected
            if (isPicking || selectedButton != null) {
                drawOval(
                    brush = Brush.radialGradient(
                        colors = listOf(
                            colors.accent.copy(alpha = if (isPicking) 0.16f else 0.10f),
                            Color.Transparent
                        ),
                        center = Offset(w * 0.5f, h * 0.52f),
                        radius = w * 0.44f
                    ),
                    topLeft = Offset(w * 0.06f, h * 0.10f),
                    size = Size(w * 0.88f, h * 0.84f)
                )
            }

            // Sculpted ergonomic controller body path (symmetric swept grips)
            val body = Path().apply {
                moveTo(w * 0.25f, h * 0.25f)
                // Top bridge across shoulder & center
                cubicTo(w * 0.34f, h * 0.21f, w * 0.66f, h * 0.21f, w * 0.75f, h * 0.25f)
                // Right shoulder curve down into right grip
                cubicTo(w * 0.86f, h * 0.29f, w * 0.93f, h * 0.48f, w * 0.91f, h * 0.72f)
                cubicTo(w * 0.90f, h * 0.87f, w * 0.82f, h * 0.94f, w * 0.74f, h * 0.90f)
                // Right inner grip curve up to center belly
                cubicTo(w * 0.67f, h * 0.86f, w * 0.64f, h * 0.74f, w * 0.58f, h * 0.72f)
                lineTo(w * 0.42f, h * 0.72f)
                // Left inner grip curve down to left grip tip
                cubicTo(w * 0.36f, h * 0.74f, w * 0.33f, h * 0.86f, w * 0.26f, h * 0.90f)
                cubicTo(w * 0.18f, h * 0.94f, w * 0.10f, h * 0.87f, w * 0.09f, h * 0.72f)
                // Left outer shoulder curve back up
                cubicTo(w * 0.07f, h * 0.48f, w * 0.14f, h * 0.29f, w * 0.25f, h * 0.25f)
                close()
            }

            // Deep cast shadow
            drawPath(
                path = body,
                color = Color.Black.copy(alpha = 0.45f),
                style = Stroke(width = w * 0.012f, join = StrokeJoin.Round)
            )
            // Matte gunmetal body fill
            drawPath(
                path = body,
                brush = Brush.verticalGradient(
                    colors = listOf(
                        colors.surfaceContainerHigh,
                        colors.surfaceContainer,
                        colors.surfaceContainerLow
                    ),
                    startY = h * 0.20f,
                    endY = h * 0.94f
                )
            )
            // Subtle inner grip contour accents
            val leftGripSeam = Path().apply {
                moveTo(w * 0.21f, h * 0.57f)
                cubicTo(w * 0.17f, h * 0.67f, w * 0.17f, h * 0.79f, w * 0.22f, h * 0.88f)
            }
            val rightGripSeam = Path().apply {
                moveTo(w * 0.79f, h * 0.57f)
                cubicTo(w * 0.83f, h * 0.67f, w * 0.83f, h * 0.79f, w * 0.78f, h * 0.88f)
            }
            drawPath(leftGripSeam, color = colors.hairline.copy(alpha = 0.7f), style = Stroke(width = 1.4f, cap = StrokeCap.Round))
            drawPath(rightGripSeam, color = colors.hairline.copy(alpha = 0.7f), style = Stroke(width = 1.4f, cap = StrokeCap.Round))

            // Chassis structural outline
            drawPath(
                path = body,
                color = if (isPicking) colors.primary.copy(alpha = 0.65f) else colors.outline,
                style = Stroke(width = 2.0f, join = StrokeJoin.Round)
            )

            // Recessed central emblem ring (WSE iron-and-gold crest dot)
            val emblemCenter = Offset(w * 0.50f, h * 0.355f)
            val emblemR = h * 0.040f
            drawCircle(colors.surfaceContainerLow, emblemR, emblemCenter)
            drawCircle(colors.primary.copy(alpha = 0.45f), emblemR, emblemCenter, style = Stroke(1.6f))
            drawCircle(colors.primary.copy(alpha = 0.85f), emblemR * 0.38f, emblemCenter)

            // Recessed D-pad housing disc
            val dpadCenter = Offset(w * 0.365f, h * 0.59f)
            val dpadWellR = h * 0.135f
            drawCircle(colors.surfaceContainerLow.copy(alpha = 0.85f), dpadWellR, dpadCenter)
            drawCircle(colors.hairline, dpadWellR, dpadCenter, style = Stroke(1.2f))

            // Recessed thumbstick wells (L3 upper-left, R3 lower-right — classic ergonomic layout)
            val lStickCenter = Offset(w * 0.245f, h * 0.44f)
            val rStickCenter = Offset(w * 0.635f, h * 0.59f)
            val stickWellR = h * 0.125f
            for (sc in listOf(lStickCenter, rStickCenter)) {
                drawCircle(colors.surfaceContainerLow, stickWellR, sc)
                drawCircle(colors.outline.copy(alpha = 0.65f), stickWellR, sc, style = Stroke(1.5f))
            }

            // Recessed face-button cluster backdrop
            val faceCenter = Offset(w * 0.755f, h * 0.44f)
            val faceWellR = h * 0.155f
            drawCircle(colors.surfaceContainerLow.copy(alpha = 0.55f), faceWellR, faceCenter)
            drawCircle(colors.hairline.copy(alpha = 0.7f), faceWellR, faceCenter, style = Stroke(1.1f))
        }

        // Top Triggers (LT / RT) and Shoulder Bumpers (LB / RB)
        GamepadCapButton(PadButton.LT, wPx, hPx, nx = 0.21f, ny = 0.068f, wFrac = 0.145f, hFrac = 0.10f, glyphStyle, selectedButton == PadButton.LT, PadButton.LT in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.RT, wPx, hPx, nx = 0.79f, ny = 0.068f, wFrac = 0.145f, hFrac = 0.10f, glyphStyle, selectedButton == PadButton.RT, PadButton.RT in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.LB, wPx, hPx, nx = 0.24f, ny = 0.178f, wFrac = 0.165f, hFrac = 0.095f, glyphStyle, selectedButton == PadButton.LB, PadButton.LB in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.RB, wPx, hPx, nx = 0.76f, ny = 0.178f, wFrac = 0.165f, hFrac = 0.095f, glyphStyle, selectedButton == PadButton.RB, PadButton.RB in boundButtons, isPicking, onTapButton, isCircle = false)

        // Analog Thumbsticks (L3 / R3) with live role sub-label (Move/Look or Cursor/Scroll)
        GamepadCapButton(
            PadButton.L3,
            wPx,
            hPx,
            nx = 0.245f,
            ny = 0.44f,
            wFrac = 0.132f,
            hFrac = 0.214f,
            glyphStyle = glyphStyle,
            selected = selectedButton == PadButton.L3,
            bound = PadButton.L3 in boundButtons,
            isPicking = isPicking,
            onTap = onTapButton,
            isCircle = true,
            subLabel = stringResource(leftStickRole)
        )
        GamepadCapButton(
            PadButton.R3,
            wPx,
            hPx,
            nx = 0.635f,
            ny = 0.59f,
            wFrac = 0.132f,
            hFrac = 0.214f,
            glyphStyle = glyphStyle,
            selected = selectedButton == PadButton.R3,
            bound = PadButton.R3 in boundButtons,
            isPicking = isPicking,
            onTap = onTapButton,
            isCircle = true,
            subLabel = stringResource(rightStickRole)
        )

        // 4-way D-pad (UP / DOWN / LEFT / RIGHT)
        GamepadCapButton(PadButton.UP, wPx, hPx, nx = 0.365f, ny = 0.505f, wFrac = 0.066f, hFrac = 0.092f, glyphStyle, selectedButton == PadButton.UP, PadButton.UP in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.DOWN, wPx, hPx, nx = 0.365f, ny = 0.675f, wFrac = 0.066f, hFrac = 0.092f, glyphStyle, selectedButton == PadButton.DOWN, PadButton.DOWN in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.LEFT, wPx, hPx, nx = 0.310f, ny = 0.590f, wFrac = 0.066f, hFrac = 0.092f, glyphStyle, selectedButton == PadButton.LEFT, PadButton.LEFT in boundButtons, isPicking, onTapButton, isCircle = false)
        GamepadCapButton(PadButton.RIGHT, wPx, hPx, nx = 0.420f, ny = 0.590f, wFrac = 0.066f, hFrac = 0.092f, glyphStyle, selectedButton == PadButton.RIGHT, PadButton.RIGHT in boundButtons, isPicking, onTapButton, isCircle = false)

        // 4 Face Buttons (Y / B / A / X diamond)
        GamepadCapButton(PadButton.Y, wPx, hPx, nx = 0.755f, ny = 0.335f, wFrac = 0.078f, hFrac = 0.126f, glyphStyle, selectedButton == PadButton.Y, PadButton.Y in boundButtons, isPicking, onTapButton, isCircle = true)
        GamepadCapButton(PadButton.B, wPx, hPx, nx = 0.822f, ny = 0.440f, wFrac = 0.078f, hFrac = 0.126f, glyphStyle, selectedButton == PadButton.B, PadButton.B in boundButtons, isPicking, onTapButton, isCircle = true)
        GamepadCapButton(PadButton.A, wPx, hPx, nx = 0.755f, ny = 0.545f, wFrac = 0.078f, hFrac = 0.126f, glyphStyle, selectedButton == PadButton.A, PadButton.A in boundButtons, isPicking, onTapButton, isCircle = true)
        GamepadCapButton(PadButton.X, wPx, hPx, nx = 0.688f, ny = 0.440f, wFrac = 0.078f, hFrac = 0.126f, glyphStyle, selectedButton == PadButton.X, PadButton.X in boundButtons, isPicking, onTapButton, isCircle = true)

        // Center Fixed System Buttons (Select / Start), aligned with central emblem well above D-pad & R3
        GamepadFixedPill(FixedPadButton.SELECT, "Menu", wPx, hPx, nx = 0.402f, ny = 0.355f, selectedFixed == FixedPadButton.SELECT, onTapFixed)
        GamepadFixedPill(FixedPadButton.START, "Pause", wPx, hPx, nx = 0.598f, ny = 0.355f, selectedFixed == FixedPadButton.START, onTapFixed)
    }
}

@Composable
private fun PlaceDiagramControl(
    wPx: Float,
    hPx: Float,
    nx: Float,
    ny: Float,
    widthFrac: Float,
    heightFrac: Float,
    content: @Composable (Dp, Dp) -> Unit
) {
    val density = LocalDensity.current
    val cw = wPx * widthFrac
    val ch = hPx * heightFrac
    val wDp = with(density) { cw.toDp() }
    val hDp = with(density) { ch.toDp() }
    Box(
        modifier = Modifier
            .offset {
                IntOffset(
                    (nx * wPx - cw * 0.5f).roundToInt(),
                    (ny * hPx - ch * 0.5f).roundToInt()
                )
            }
            .size(wDp, hDp),
        contentAlignment = Alignment.Center
    ) {
        content(wDp, hDp)
    }
}

@Composable
private fun GamepadCapButton(
    btn: PadButton,
    wPx: Float,
    hPx: Float,
    nx: Float,
    ny: Float,
    wFrac: Float,
    hFrac: Float,
    glyphStyle: PadGlyphStyle,
    selected: Boolean,
    bound: Boolean,
    isPicking: Boolean,
    onTap: (PadButton) -> Unit,
    isCircle: Boolean = true,
    subLabel: String? = null
) {
    val colors = LocalWseColors.current
    val shape = if (isCircle) CircleShape else RoundedCornerShape(9.dp)
    val bgColor = when {
        selected -> colors.primary
        bound -> colors.primaryContainer
        else -> colors.surfaceContainerHigh
    }
    val borderColor = when {
        selected -> colors.primaryGradientTop
        isPicking -> colors.primary.copy(alpha = 0.55f)
        bound -> colors.primary.copy(alpha = 0.75f)
        else -> colors.outline
    }
    val textColor = when {
        selected -> colors.onPrimary
        bound -> colors.onPrimaryContainer
        else -> colors.onSurfaceVariant
    }
    PlaceDiagramControl(wPx, hPx, nx, ny, wFrac, hFrac) { wDp, hDp ->
        val minSide = minOf(wDp, hDp)
        val fontSp = (minSide.value * 0.34f).coerceIn(8.5f, 13f).sp
        Box(
            contentAlignment = Alignment.Center,
            modifier = Modifier
                .fillMaxSize()
                .testTag("pad_cap_${btn.id}")
                .clip(shape)
                .background(bgColor)
                .border(if (selected) 2.dp else 1.2.dp, borderColor, shape)
                .wseFocusRing(shape)
                .clickable { onTap(btn) }
        ) {
            Column(horizontalAlignment = Alignment.CenterHorizontally) {
                Text(
                    text = btn.glyph(glyphStyle),
                    fontSize = fontSp,
                    lineHeight = fontSp,
                    fontWeight = FontWeight.Bold,
                    color = textColor,
                    maxLines = 1,
                    textAlign = TextAlign.Center
                )
                if (subLabel != null) {
                    Text(
                        text = subLabel,
                        fontSize = (minSide.value * 0.21f).coerceIn(6.5f, 8.5f).sp,
                        lineHeight = 8.5.sp,
                        fontWeight = FontWeight.Medium,
                        color = if (selected) colors.onPrimary.copy(alpha = 0.85f) else colors.onSurfaceVariant,
                        maxLines = 1,
                        textAlign = TextAlign.Center
                    )
                }
            }
        }
    }
}

@Composable
private fun GamepadFixedPill(
    fixed: FixedPadButton,
    label: String,
    wPx: Float,
    hPx: Float,
    nx: Float,
    ny: Float,
    selected: Boolean,
    onTap: (FixedPadButton) -> Unit
) {
    val colors = LocalWseColors.current
    PlaceDiagramControl(wPx, hPx, nx, ny, 0.084f, 0.068f) { _, hDp ->
        Box(
            contentAlignment = Alignment.Center,
            modifier = Modifier
                .fillMaxSize()
                .clip(RoundedCornerShape(10.dp))
                .background(if (selected) colors.secondary else colors.surfaceContainerLow)
                .border(
                    1.dp,
                    if (selected) colors.secondary else colors.secondary.copy(alpha = 0.55f),
                    RoundedCornerShape(10.dp)
                )
                .wseFocusRing(RoundedCornerShape(10.dp))
                .clickable { onTap(fixed) }
        ) {
            Text(
                text = label,
                fontSize = (hDp.value * 0.42f).coerceIn(7f, 9.5f).sp,
                fontWeight = FontWeight.SemiBold,
                color = if (selected) colors.onSecondary else colors.onSurfaceVariant,
                maxLines = 1
            )
        }
    }
}

// =================================================================================================
// Interactive PC Keyboard & 5-Button Mouse Visual Editor / Reference
// =================================================================================================

enum class KeyboardContext(@StringRes val labelRes: Int) {
    BATTLE(R.string.kbd_context_battle),
    MAP(R.string.kbd_context_map),
    ORDERS(R.string.kbd_context_orders),
    MENUS(R.string.kbd_context_menus)
}

internal data class VisualKeySpec(
    val id: String,
    val label: String,
    val widthUnits: Float = 1f,
    val keyCodes: Set<Int> = emptySet(),
    val bindings: Map<KeyboardContext, String> = emptyMap(),
    val extraNote: String? = null
)

internal data class VisualMouseSpec(
    val id: String,
    @StringRes val nameRes: Int,
    val bindings: Map<KeyboardContext, String>
)

internal object PcKeyboardCatalog {
    val ROWS: List<List<VisualKeySpec>> = listOf(
        // Row 0: Function bar (15u)
        listOf(
            VisualKeySpec(
                id = "esc", label = "Esc", widthUnits = 1.38f,
                keyCodes = setOf(AndroidKeyEvent.KEYCODE_ESCAPE),
                bindings = mapOf(
                    KeyboardContext.BATTLE to "Pause / Game Menu",
                    KeyboardContext.MAP to "Pause / Game Menu",
                    KeyboardContext.MENUS to "Close / Back"
                ),
                extraNote = "Shift + Esc opens Launcher Quick Options"
            ),
            VisualKeySpec("f1", "F1", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F1), mapOf(KeyboardContext.ORDERS to "Movement orders (Hold / Follow / Charge)")),
            VisualKeySpec("f2", "F2", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F2), mapOf(KeyboardContext.ORDERS to "Formation orders (Advance / Spread / Stand Closer)")),
            VisualKeySpec("f3", "F3", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F3), mapOf(KeyboardContext.ORDERS to "Fire / Weapon orders (Hold Fire / Fire at Will)")),
            VisualKeySpec("f4", "F4", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F4), mapOf(KeyboardContext.ORDERS to "Dismount / Mount order")),
            VisualKeySpec("f5", "F5", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F5), mapOf(KeyboardContext.ORDERS to "Order slot 5 / AI Control (with Ctrl in cheats)")),
            VisualKeySpec("f6", "F6", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F6), mapOf(KeyboardContext.ORDERS to "Order slot 6")),
            VisualKeySpec("f7", "F7", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F7), mapOf(KeyboardContext.ORDERS to "Order slot 7")),
            VisualKeySpec("f8", "F8", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F8), mapOf(KeyboardContext.ORDERS to "Order slot 8")),
            VisualKeySpec("f9", "F9", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F9), mapOf(KeyboardContext.ORDERS to "Slow Motion (with Ctrl in cheat mode)")),
            VisualKeySpec("f10", "F10", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F10)),
            VisualKeySpec(
                "f11", "F11", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F11),
                bindings = mapOf(KeyboardContext.MENUS to "Launcher Quick Options"),
                extraNote = "Ctrl + F11 passes directly to Warband (Edit Mode Stop Time)"
            ),
            VisualKeySpec(
                "f12", "F12", 1.02f, setOf(AndroidKeyEvent.KEYCODE_F12),
                bindings = mapOf(KeyboardContext.MAP to "Quick Save", KeyboardContext.MENUS to "Quick Save")
            ),
            VisualKeySpec("del", "Del", 1.38f, setOf(AndroidKeyEvent.KEYCODE_FORWARD_DEL), mapOf(KeyboardContext.MENUS to "Delete character forward"))
        ),
        // Row 1: Number row (15u)
        listOf(
            VisualKeySpec(
                "grave", "`", 1f, setOf(AndroidKeyEvent.KEYCODE_GRAVE),
                bindings = mapOf(KeyboardContext.BATTLE to "Free-look camera (hold)"),
                extraNote = "Ctrl + ` opens the Warband / WSE2 command console"
            ),
            VisualKeySpec("1", "1", 1f, setOf(AndroidKeyEvent.KEYCODE_1), mapOf(KeyboardContext.ORDERS to "Select Infantry")),
            VisualKeySpec("2", "2", 1f, setOf(AndroidKeyEvent.KEYCODE_2), mapOf(KeyboardContext.ORDERS to "Select Archers")),
            VisualKeySpec("3", "3", 1f, setOf(AndroidKeyEvent.KEYCODE_3), mapOf(KeyboardContext.ORDERS to "Select Cavalry")),
            VisualKeySpec("4", "4", 1f, setOf(AndroidKeyEvent.KEYCODE_4), mapOf(KeyboardContext.ORDERS to "Select Division 4")),
            VisualKeySpec("5", "5", 1f, setOf(AndroidKeyEvent.KEYCODE_5), mapOf(KeyboardContext.ORDERS to "Select Division 5")),
            VisualKeySpec("6", "6", 1f, setOf(AndroidKeyEvent.KEYCODE_6), mapOf(KeyboardContext.ORDERS to "Select Division 6")),
            VisualKeySpec("7", "7", 1f, setOf(AndroidKeyEvent.KEYCODE_7), mapOf(KeyboardContext.ORDERS to "Select Division 7")),
            VisualKeySpec("8", "8", 1f, setOf(AndroidKeyEvent.KEYCODE_8), mapOf(KeyboardContext.ORDERS to "Select Division 8")),
            VisualKeySpec("9", "9", 1f, setOf(AndroidKeyEvent.KEYCODE_9), mapOf(KeyboardContext.ORDERS to "Select Division 9")),
            VisualKeySpec("0", "0", 1f, setOf(AndroidKeyEvent.KEYCODE_0), mapOf(KeyboardContext.ORDERS to "Select Everyone")),
            VisualKeySpec("minus", "-", 1f, setOf(AndroidKeyEvent.KEYCODE_MINUS), mapOf(KeyboardContext.ORDERS to "Select Others (unselected)")),
            VisualKeySpec("equals", "=", 1f, setOf(AndroidKeyEvent.KEYCODE_EQUALS), mapOf(KeyboardContext.ORDERS to "Select Nearby Soldiers")),
            VisualKeySpec("bksp", "⌫", 2f, setOf(AndroidKeyEvent.KEYCODE_DEL), mapOf(KeyboardContext.ORDERS to "Tactical Battle Map / Minimap", KeyboardContext.MENUS to "Backspace"))
        ),
        // Row 2: QWERTY (15u)
        listOf(
            VisualKeySpec("tab", "Tab", 1.5f, setOf(AndroidKeyEvent.KEYCODE_TAB), mapOf(KeyboardContext.BATTLE to "Retreat / Leave Scene")),
            VisualKeySpec("q", "Q", 1f, setOf(AndroidKeyEvent.KEYCODE_Q), mapOf(KeyboardContext.MAP to "Quests & Notes", KeyboardContext.MENUS to "Quests")),
            VisualKeySpec("w", "W", 1f, setOf(AndroidKeyEvent.KEYCODE_W), mapOf(KeyboardContext.BATTLE to "Move Forward", KeyboardContext.MAP to "Pan Map Up")),
            VisualKeySpec("e", "E", 1f, setOf(AndroidKeyEvent.KEYCODE_E), mapOf(KeyboardContext.BATTLE to "Kick", KeyboardContext.MAP to "Rotate Map Right")),
            VisualKeySpec("r", "R", 1f, setOf(AndroidKeyEvent.KEYCODE_R), mapOf(KeyboardContext.BATTLE to "Toggle 1st / 3rd Person Camera")),
            VisualKeySpec("t", "T", 1f, setOf(AndroidKeyEvent.KEYCODE_T), mapOf(KeyboardContext.BATTLE to "All Chat (Multiplayer)"), extraNote = "Ctrl + T reveals the map in cheat mode"),
            VisualKeySpec("y", "Y", 1f, setOf(AndroidKeyEvent.KEYCODE_Y), mapOf(KeyboardContext.BATTLE to "Team Chat (Multiplayer)")),
            VisualKeySpec("u", "U", 1f, setOf(AndroidKeyEvent.KEYCODE_U)),
            VisualKeySpec("i", "I", 1f, setOf(AndroidKeyEvent.KEYCODE_I), mapOf(KeyboardContext.MAP to "Inventory", KeyboardContext.MENUS to "Inventory")),
            VisualKeySpec("o", "O", 1f, setOf(AndroidKeyEvent.KEYCODE_O)),
            VisualKeySpec("p", "P", 1f, setOf(AndroidKeyEvent.KEYCODE_P), mapOf(KeyboardContext.MAP to "Party Screen", KeyboardContext.MENUS to "Party")),
            VisualKeySpec("lbrack", "[", 1f, setOf(AndroidKeyEvent.KEYCODE_LEFT_BRACKET), mapOf(KeyboardContext.BATTLE to "Previous Weapon")),
            VisualKeySpec("rbrack", "]", 1f, setOf(AndroidKeyEvent.KEYCODE_RIGHT_BRACKET), mapOf(KeyboardContext.BATTLE to "Next Weapon")),
            VisualKeySpec("bslash", "\\", 1.5f, setOf(AndroidKeyEvent.KEYCODE_BACKSLASH), mapOf(KeyboardContext.BATTLE to "Sheath Weapon"))
        ),
        // Row 3: ASDF (15u)
        listOf(
            VisualKeySpec("caps", "Caps", 1.75f, setOf(AndroidKeyEvent.KEYCODE_CAPS_LOCK)),
            VisualKeySpec("a", "A", 1f, setOf(AndroidKeyEvent.KEYCODE_A), mapOf(KeyboardContext.BATTLE to "Strafe Left", KeyboardContext.MAP to "Pan Map Left")),
            VisualKeySpec("s", "S", 1f, setOf(AndroidKeyEvent.KEYCODE_S), mapOf(KeyboardContext.BATTLE to "Move Backward", KeyboardContext.MAP to "Pan Map Down")),
            VisualKeySpec("d", "D", 1f, setOf(AndroidKeyEvent.KEYCODE_D), mapOf(KeyboardContext.BATTLE to "Strafe Right", KeyboardContext.MAP to "Pan Map Right")),
            VisualKeySpec("f", "F", 1f, setOf(AndroidKeyEvent.KEYCODE_F), mapOf(KeyboardContext.BATTLE to "Use / Interact / Mount & Dismount")),
            VisualKeySpec("g", "G", 1f, setOf(AndroidKeyEvent.KEYCODE_G), mapOf(KeyboardContext.BATTLE to "Drop Equipped Weapon")),
            VisualKeySpec("h", "H", 1f, setOf(AndroidKeyEvent.KEYCODE_H), extraNote = "Ctrl + H heals player in cheat mode"),
            VisualKeySpec("j", "J", 1f, setOf(AndroidKeyEvent.KEYCODE_J)),
            VisualKeySpec("k", "K", 1f, setOf(AndroidKeyEvent.KEYCODE_K)),
            VisualKeySpec("l", "L", 1f, setOf(AndroidKeyEvent.KEYCODE_L), mapOf(KeyboardContext.BATTLE to "Battle Log", KeyboardContext.MAP to "Game Log", KeyboardContext.MENUS to "Game Log")),
            VisualKeySpec("semi", ";", 1f, setOf(AndroidKeyEvent.KEYCODE_SEMICOLON)),
            VisualKeySpec("apos", "'", 1f, setOf(AndroidKeyEvent.KEYCODE_APOSTROPHE)),
            VisualKeySpec("enter", "Enter", 2.25f, setOf(AndroidKeyEvent.KEYCODE_ENTER, AndroidKeyEvent.KEYCODE_NUMPAD_ENTER), mapOf(KeyboardContext.MENUS to "Confirm / Send Chat"))
        ),
        // Row 4: ZXCV (15u)
        listOf(
            VisualKeySpec(
                "lshift", "Shift", 2.25f, setOf(AndroidKeyEvent.KEYCODE_SHIFT_LEFT),
                bindings = mapOf(
                    KeyboardContext.BATTLE to "Zoom Camera (hold)",
                    KeyboardContext.MENUS to "Move 10 troops (hold + click)"
                ),
                extraNote = "Shift + Esc opens Launcher Quick Options"
            ),
            VisualKeySpec("z", "Z", 1f, setOf(AndroidKeyEvent.KEYCODE_Z), mapOf(KeyboardContext.BATTLE to "Crouch (supported mods)")),
            VisualKeySpec("x", "X", 1f, setOf(AndroidKeyEvent.KEYCODE_X), mapOf(KeyboardContext.BATTLE to "Toggle Weapon Mode (1H/2H / Throw)"), extraNote = "Ctrl + X adds Gold / XP in cheat mode"),
            VisualKeySpec("c", "C", 1f, setOf(AndroidKeyEvent.KEYCODE_C), mapOf(KeyboardContext.MAP to "Character Sheet", KeyboardContext.MENUS to "Character")),
            VisualKeySpec("v", "V", 1f, setOf(AndroidKeyEvent.KEYCODE_V)),
            VisualKeySpec("b", "B", 1f, setOf(AndroidKeyEvent.KEYCODE_B)),
            VisualKeySpec("n", "N", 1f, setOf(AndroidKeyEvent.KEYCODE_N), mapOf(KeyboardContext.MAP to "Notes / Encyclopedia", KeyboardContext.MENUS to "Notes")),
            VisualKeySpec("m", "M", 1f, setOf(AndroidKeyEvent.KEYCODE_M)),
            VisualKeySpec("comma", ",", 1f, setOf(AndroidKeyEvent.KEYCODE_COMMA)),
            VisualKeySpec("period", ".", 1f, setOf(AndroidKeyEvent.KEYCODE_PERIOD)),
            VisualKeySpec("slash", "/", 1f, setOf(AndroidKeyEvent.KEYCODE_SLASH)),
            VisualKeySpec("rshift", "Shift", 2.75f, setOf(AndroidKeyEvent.KEYCODE_SHIFT_RIGHT), mapOf(KeyboardContext.BATTLE to "Zoom Camera (hold)"))
        ),
        // Row 5: Modifiers, Space, and compact Arrow cluster (15u)
        listOf(
            VisualKeySpec(
                "lctrl", "Ctrl", 1.5f, setOf(AndroidKeyEvent.KEYCODE_CTRL_LEFT),
                bindings = mapOf(
                    KeyboardContext.MAP to "Fast-forward (hold + Space)",
                    KeyboardContext.MENUS to "Quick-transfer / Move whole stack (hold + click)"
                )
            ),
            VisualKeySpec("lalt", "Alt", 1.25f, setOf(AndroidKeyEvent.KEYCODE_ALT_LEFT)),
            VisualKeySpec(
                "space", "Space", 5.5f, setOf(AndroidKeyEvent.KEYCODE_SPACE),
                bindings = mapOf(
                    KeyboardContext.BATTLE to "Jump / Rear Horse",
                    KeyboardContext.MAP to "Wait / Pause Time (hold)",
                    KeyboardContext.MENUS to "Continue Dialog"
                ),
                extraNote = "Ctrl + Space fast-forwards time on the World Map"
            ),
            VisualKeySpec("ralt", "Alt", 1.25f, setOf(AndroidKeyEvent.KEYCODE_ALT_RIGHT)),
            VisualKeySpec("rctrl", "Ctrl", 1.5f, setOf(AndroidKeyEvent.KEYCODE_CTRL_RIGHT), mapOf(KeyboardContext.MENUS to "Quick-transfer (hold + click)")),
            VisualKeySpec("left", "←", 1f, setOf(AndroidKeyEvent.KEYCODE_DPAD_LEFT), mapOf(KeyboardContext.MAP to "Pan Map Left", KeyboardContext.MENUS to "Cursor Left")),
            VisualKeySpec("up", "↑", 1f, setOf(AndroidKeyEvent.KEYCODE_DPAD_UP), mapOf(KeyboardContext.MAP to "Pan Map Up", KeyboardContext.MENUS to "Cursor Up")),
            VisualKeySpec("down", "↓", 1f, setOf(AndroidKeyEvent.KEYCODE_DPAD_DOWN), mapOf(KeyboardContext.MAP to "Pan Map Down", KeyboardContext.MENUS to "Cursor Down")),
            VisualKeySpec("right", "→", 1f, setOf(AndroidKeyEvent.KEYCODE_DPAD_RIGHT), mapOf(KeyboardContext.MAP to "Pan Map Right", KeyboardContext.MENUS to "Cursor Right"))
        )
    )

    val ALL_KEYS: List<VisualKeySpec> = ROWS.flatten()

    fun findByKeyCode(keyCode: Int): VisualKeySpec? =
        ALL_KEYS.firstOrNull { keyCode in it.keyCodes }

    val MOUSE_BUTTONS: List<VisualMouseSpec> = listOf(
        VisualMouseSpec(
            id = "lmb",
            nameRes = R.string.kbd_visual_mouse_lmb,
            bindings = mapOf(
                KeyboardContext.BATTLE to "Attack (directional swing / fire ranged)",
                KeyboardContext.MAP to "Move Party / Enter Town",
                KeyboardContext.MENUS to "Click / Drag Item"
            )
        ),
        VisualMouseSpec(
            id = "rmb",
            nameRes = R.string.kbd_visual_mouse_rmb,
            bindings = mapOf(
                KeyboardContext.BATTLE to "Block / Defend / Ready Shield",
                KeyboardContext.MAP to "Rotate Camera (drag) / Inspect Party",
                KeyboardContext.MENUS to "Context / Cancel"
            )
        ),
        VisualMouseSpec(
            id = "wheel",
            nameRes = R.string.kbd_visual_mouse_wheel,
            bindings = mapOf(
                KeyboardContext.BATTLE to "Scroll Up: Next Weapon · Scroll Down: Next Shield",
                KeyboardContext.MAP to "Zoom Camera In / Out",
                KeyboardContext.MENUS to "Scroll Lists"
            )
        ),
        VisualMouseSpec(
            id = "side4",
            nameRes = R.string.kbd_visual_mouse_side4,
            bindings = mapOf(KeyboardContext.BATTLE to "Native Mouse Button 4 (bindable in Warband)")
        ),
        VisualMouseSpec(
            id = "side5",
            nameRes = R.string.kbd_visual_mouse_side5,
            bindings = mapOf(KeyboardContext.BATTLE to "Native Mouse Button 5 (bindable in Warband)")
        )
    )
}

/**
 * Full interactive PC Keyboard + 5-Button Mouse visual panel inside [ControlsEditorScreen].
 */
@Composable
fun VisualKeyboardPanel(
    prefs: ModuleControlsPrefs,
    onPrefsChange: (ModuleControlsPrefs) -> Unit,
    keyboardConnected: Boolean,
    mouseConnected: Boolean
) {
    val colors = LocalWseColors.current
    var kbdContext by rememberSaveable { mutableStateOf(KeyboardContext.BATTLE) }
    var selectedKeyId by remember { mutableStateOf<String?>("w") }
    var selectedMouseId by remember { mutableStateOf<String?>(null) }
    var livePressedKeyId by remember { mutableStateOf<String?>(null) }
    var livePressedLabel by remember { mutableStateOf<String?>(null) }
    val kbdFocus = remember { FocusRequester() }

    LaunchedEffect(Unit) {
        runCatching { kbdFocus.requestFocus() }
    }

    val selectedKey = remember(selectedKeyId) {
        PcKeyboardCatalog.ALL_KEYS.firstOrNull { it.id == selectedKeyId }
    }
    val selectedMouse = remember(selectedMouseId) {
        PcKeyboardCatalog.MOUSE_BUTTONS.firstOrNull { it.id == selectedMouseId }
    }
    val contextBoundKeys = remember(kbdContext) {
        PcKeyboardCatalog.ALL_KEYS.filter { it.bindings.containsKey(kbdContext) }
    }

    val statusText = buildList {
        if (keyboardConnected) add(stringResource(R.string.controls_hw_keyboard_connected))
        if (mouseConnected) add(stringResource(R.string.controls_hw_mouse_connected))
    }.let { list ->
        if (list.isEmpty()) stringResource(R.string.controls_hw_none_connected) else list.joinToString(" · ")
    }

    Column(
        modifier = Modifier
            .fillMaxWidth()
            .focusRequester(kbdFocus)
            .focusable()
            .onPreviewKeyEvent { e ->
                val found = PcKeyboardCatalog.findByKeyCode(e.nativeKeyEvent.keyCode)
                if (found != null) {
                    if (e.type == KeyEventType.KeyDown) {
                        livePressedKeyId = found.id
                        livePressedLabel = found.label
                        selectedKeyId = found.id
                        selectedMouseId = null
                    } else if (e.type == KeyEventType.KeyUp && livePressedKeyId == found.id) {
                        livePressedKeyId = null
                    }
                }
                false
            },
        verticalArrangement = Arrangement.spacedBy(14.dp)
    ) {
        WseStatusDot(
            text = statusText,
            tone = if (keyboardConnected || mouseConnected) WseStatusTone.Ready else WseStatusTone.Neutral
        )

        WseSegmented(
            options = KeyboardContext.entries.map { stringResource(it.labelRes) },
            selectedIndex = kbdContext.ordinal,
            onSelected = { kbdContext = KeyboardContext.entries[it] }
        )

        // Full Interactive PC Keyboard + 5-Button Mouse Card
        LauncherGroupedCard {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(12.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                BoxWithConstraints(modifier = Modifier.fillMaxWidth()) {
                    val sideBySide = maxWidth >= 560.dp
                    if (sideBySide) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(12.dp),
                            verticalAlignment = Alignment.CenterVertically
                        ) {
                            InteractiveKeyboardDiagram(
                                context = kbdContext,
                                selectedKeyId = selectedKeyId,
                                livePressedKeyId = livePressedKeyId,
                                onTapKey = { id ->
                                    selectedMouseId = null
                                    selectedKeyId = id
                                    runCatching { kbdFocus.requestFocus() }
                                },
                                modifier = Modifier.weight(0.79f)
                            )
                            InteractiveMouseDiagram(
                                context = kbdContext,
                                selectedMouseId = selectedMouseId,
                                onTapMouse = { id ->
                                    selectedKeyId = null
                                    selectedMouseId = id
                                },
                                modifier = Modifier.weight(0.21f)
                            )
                        }
                    } else {
                        Column(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalAlignment = Alignment.CenterHorizontally,
                            verticalArrangement = Arrangement.spacedBy(12.dp)
                        ) {
                            InteractiveKeyboardDiagram(
                                context = kbdContext,
                                selectedKeyId = selectedKeyId,
                                livePressedKeyId = livePressedKeyId,
                                onTapKey = { id ->
                                    selectedMouseId = null
                                    selectedKeyId = id
                                    runCatching { kbdFocus.requestFocus() }
                                },
                                modifier = Modifier.fillMaxWidth()
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                horizontalArrangement = Arrangement.spacedBy(12.dp),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                InteractiveMouseDiagram(
                                    context = kbdContext,
                                    selectedMouseId = selectedMouseId,
                                    onTapMouse = { id ->
                                        selectedKeyId = null
                                        selectedMouseId = id
                                    },
                                    modifier = Modifier.width(124.dp)
                                )
                                Column(
                                    modifier = Modifier.weight(1f),
                                    verticalArrangement = Arrangement.spacedBy(6.dp)
                                ) {
                                    Text(
                                        text = stringResource(R.string.kbd_visual_mouse_title),
                                        style = MaterialTheme.typography.titleSmall,
                                        color = colors.onSurface
                                    )
                                    PcKeyboardCatalog.MOUSE_BUTTONS.take(3).forEach { m ->
                                        val desc = m.bindings[kbdContext]
                                        if (desc != null) {
                                            val sel = selectedMouseId == m.id
                                            Row(
                                                modifier = Modifier
                                                    .fillMaxWidth()
                                                    .clip(RoundedCornerShape(8.dp))
                                                    .background(if (sel) colors.primaryContainer else colors.surfaceContainerLow)
                                                    .border(
                                                        1.dp,
                                                        if (sel) colors.primary else colors.hairline,
                                                        RoundedCornerShape(8.dp)
                                                    )
                                                    .clickable {
                                                        selectedKeyId = null
                                                        selectedMouseId = m.id
                                                    }
                                                    .padding(horizontal = 8.dp, vertical = 5.dp),
                                                verticalAlignment = Alignment.CenterVertically,
                                                horizontalArrangement = Arrangement.spacedBy(6.dp)
                                            ) {
                                                Text(
                                                    text = stringResource(m.nameRes),
                                                    style = MaterialTheme.typography.labelSmall,
                                                    color = colors.primary,
                                                    fontWeight = FontWeight.SemiBold
                                                )
                                                Text(
                                                    text = desc,
                                                    style = MaterialTheme.typography.bodySmall,
                                                    color = colors.onSurfaceVariant,
                                                    maxLines = 1,
                                                    overflow = TextOverflow.Ellipsis
                                                )
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // Live key / selection inspector strip inside the keyboard card
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clip(RoundedCornerShape(10.dp))
                        .background(colors.surfaceContainerLow)
                        .border(
                            1.dp,
                            if (livePressedKeyId != null) colors.primary else colors.hairline,
                            RoundedCornerShape(10.dp)
                        )
                        .padding(horizontal = 12.dp, vertical = 10.dp)
                ) {
                    when {
                        selectedMouse != null -> {
                            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                                Text(
                                    text = stringResource(selectedMouse.nameRes),
                                    style = MaterialTheme.typography.titleSmall,
                                    color = colors.primary
                                )
                                selectedMouse.bindings.forEach { (ctx, desc) ->
                                    Text(
                                        text = "${stringResource(ctx.labelRes)}: $desc",
                                        style = MaterialTheme.typography.bodySmall,
                                        color = if (ctx == kbdContext) colors.onSurface else colors.onSurfaceVariant
                                    )
                                }
                            }
                        }
                        selectedKey != null -> {
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(12.dp)
                            ) {
                                // Keycap badge
                                Box(
                                    contentAlignment = Alignment.Center,
                                    modifier = Modifier
                                        .widthIn(min = 42.dp)
                                        .height(38.dp)
                                        .clip(RoundedCornerShape(8.dp))
                                        .background(colors.primaryContainer)
                                        .border(1.5.dp, colors.primary, RoundedCornerShape(8.dp))
                                        .padding(horizontal = 10.dp)
                                ) {
                                    Text(
                                        text = selectedKey.label,
                                        style = MaterialTheme.typography.labelLarge,
                                        color = colors.onPrimaryContainer,
                                        fontWeight = FontWeight.Bold
                                    )
                                }
                                Column(
                                    modifier = Modifier.weight(1f),
                                    verticalArrangement = Arrangement.spacedBy(2.dp)
                                ) {
                                    if (livePressedLabel != null && livePressedKeyId == selectedKey.id) {
                                        Text(
                                            text = stringResource(R.string.kbd_visual_live_pressed, livePressedLabel!!),
                                            style = MaterialTheme.typography.labelSmall,
                                            color = colors.readyText
                                        )
                                    }
                                    if (selectedKey.bindings.isEmpty()) {
                                        Text(
                                            text = stringResource(R.string.kbd_visual_no_default_binding),
                                            style = MaterialTheme.typography.bodySmall,
                                            color = colors.onSurfaceVariant
                                        )
                                    } else {
                                        selectedKey.bindings.forEach { (ctx, desc) ->
                                            Text(
                                                text = "${stringResource(ctx.labelRes)}: $desc",
                                                style = MaterialTheme.typography.bodySmall,
                                                color = if (ctx == kbdContext) colors.onSurface else colors.onSurfaceVariant
                                            )
                                        }
                                    }
                                    if (selectedKey.extraNote != null) {
                                        Text(
                                            text = selectedKey.extraNote,
                                            style = MaterialTheme.typography.labelSmall,
                                            color = colors.primary
                                        )
                                    }
                                }
                            }
                        }
                        else -> {
                            Text(
                                text = stringResource(R.string.kbd_visual_tap_hint),
                                style = MaterialTheme.typography.bodySmall,
                                color = colors.onSurfaceVariant
                            )
                        }
                    }
                }
            }
        }

        // Typing keyboard setting (phone vs external)
        LauncherSectionHeader(title = stringResource(R.string.controls_section_typing))
        LauncherGroupedCard {
            TileGridListItem(
                headline = stringResource(R.string.controls_typing_keyboard_title),
                supporting = if (prefs.externalKeyboard) {
                    stringResource(R.string.controls_typing_external_supporting)
                } else {
                    stringResource(R.string.controls_typing_phone_supporting)
                },
                options = listOf(
                    stringResource(R.string.controls_typing_option_phone),
                    stringResource(R.string.controls_typing_option_external)
                ),
                selectedIndex = if (prefs.externalKeyboard) 1 else 0,
                columns = 2,
                enabled = true,
                onSelected = { idx -> onPrefsChange(prefs.copy(externalKeyboard = idx == 1)) }
            )
            LauncherSectionDivider()
            Text(
                text = stringResource(R.string.kbd_visual_typing_auto_note),
                style = MaterialTheme.typography.bodySmall,
                color = colors.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 12.dp)
            )
        }

        // Context keybindings list (tapping any row highlights that key on the keyboard above)
        LauncherSectionHeader(
            title = stringResource(R.string.kbd_visual_section_bindings, stringResource(kbdContext.labelRes))
        )
        LauncherGroupedCard {
            contextBoundKeys.forEachIndexed { idx, key ->
                val isSel = selectedKeyId == key.id
                WseListRow(
                    title = key.bindings[kbdContext].orEmpty(),
                    supporting = key.extraNote,
                    trailing = {
                        Box(
                            modifier = Modifier
                                .clip(RoundedCornerShape(7.dp))
                                .background(if (isSel) colors.primary else colors.primaryContainer)
                                .border(
                                    1.dp,
                                    if (isSel) colors.primaryGradientTop else colors.primary.copy(alpha = 0.5f),
                                    RoundedCornerShape(7.dp)
                                )
                                .padding(horizontal = 10.dp, vertical = 4.dp)
                        ) {
                            Text(
                                text = key.label,
                                style = MaterialTheme.typography.labelMedium,
                                color = if (isSel) colors.onPrimary else colors.onPrimaryContainer,
                                fontWeight = FontWeight.SemiBold
                            )
                        }
                    },
                    onClick = {
                        selectedMouseId = null
                        selectedKeyId = key.id
                    },
                    showDivider = idx < contextBoundKeys.lastIndex
                )
            }
            LauncherSectionDivider()
            Text(
                text = stringResource(R.string.kbd_visual_native_note),
                style = MaterialTheme.typography.bodySmall,
                color = colors.onSurfaceVariant,
                modifier = Modifier.padding(14.dp)
            )
        }
    }
}

/**
 * Full 6-row ANSI machined-iron PC keyboard visual with tactile keycap depth, forged-gold
 * bound key highlights, and live physical keypress illumination.
 */
@Composable
internal fun InteractiveKeyboardDiagram(
    context: KeyboardContext,
    selectedKeyId: String?,
    livePressedKeyId: String?,
    onTapKey: (String) -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWseColors.current
    BoxWithConstraints(
        modifier = modifier
            .clip(RoundedCornerShape(12.dp))
            .background(colors.background.copy(alpha = 0.85f))
            .border(1.dp, colors.hairline, RoundedCornerShape(12.dp))
            .padding(6.dp)
    ) {
        val compact = maxWidth < 430.dp
        val keyGap = if (compact) 2.dp else 3.dp
        val fnRowHeight = if (compact) 23.dp else 28.dp
        val stdRowHeight = if (compact) 28.dp else 36.dp
        val legendSp = if (compact) 8.5.sp else 10.5.sp

        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(if (compact) 3.dp else 4.dp)
        ) {
            PcKeyboardCatalog.ROWS.forEachIndexed { rowIdx, rowKeys ->
                val rowH = if (rowIdx == 0) fnRowHeight else stdRowHeight
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(rowH),
                    horizontalArrangement = Arrangement.spacedBy(keyGap)
                ) {
                    rowKeys.forEach { key ->
                        val isLive = livePressedKeyId == key.id
                        val isSelected = selectedKeyId == key.id
                        val isBoundInCtx = key.bindings.containsKey(context)
                        val isBoundAny = key.bindings.isNotEmpty()
                        val shape = RoundedCornerShape(if (compact) 4.dp else 6.dp)

                        val capBg = when {
                            isLive -> colors.ready
                            isSelected -> colors.primary
                            isBoundInCtx -> colors.primaryContainer
                            isBoundAny -> colors.surfaceContainerHigh
                            else -> colors.surfaceContainer
                        }
                        val capBorder = when {
                            isLive -> colors.readyText
                            isSelected -> colors.primaryGradientTop
                            isBoundInCtx -> colors.primary.copy(alpha = 0.72f)
                            else -> colors.outlineVariant
                        }
                        val textCol = when {
                            isLive -> colors.onPrimary
                            isSelected -> colors.onPrimary
                            isBoundInCtx -> colors.onPrimaryContainer
                            isBoundAny -> colors.onSurface
                            else -> colors.onSurfaceVariant.copy(alpha = 0.72f)
                        }

                        Box(
                            modifier = Modifier
                                .weight(key.widthUnits)
                                .fillMaxHeight()
                                .testTag("kbd_key_${key.id}")
                                .clip(shape)
                                .background(colors.background) // subtle bottom keycap bevel shadow
                                .padding(bottom = if (isLive || isSelected) 0.5.dp else 2.dp)
                                .clip(shape)
                                .background(capBg)
                                .border(if (isSelected || isLive) 1.4.dp else 0.8.dp, capBorder, shape)
                                .clickable { onTapKey(key.id) },
                            contentAlignment = Alignment.Center
                        ) {
                            val keyFontSp = when {
                                key.label.length >= 4 && compact -> 6.5.sp
                                key.label.length >= 3 && compact -> 7.sp
                                else -> legendSp
                            }
                            Text(
                                text = key.label,
                                fontSize = keyFontSp,
                                lineHeight = 10.sp,
                                fontWeight = if (isBoundInCtx || isSelected || isLive) FontWeight.Bold else FontWeight.Medium,
                                color = textCol,
                                maxLines = 1,
                                softWrap = false,
                                textAlign = TextAlign.Center
                            )
                            // Subtle forged-gold bound pip in top-right corner of mapped keys
                            if (isBoundInCtx && !isSelected && !isLive) {
                                Box(
                                    modifier = Modifier
                                        .align(Alignment.TopEnd)
                                        .padding(top = 2.dp, end = 2.dp)
                                        .size(if (compact) 3.dp else 4.dp)
                                        .clip(CircleShape)
                                        .background(colors.primary)
                                )
                            }
                        }
                    }
                }
            }
        }
    }
}

/**
 * Sculpted dark-iron 5-button PC mouse visual (LMB, RMB, Scroll Wheel, Side 4 & Side 5)
 * matching the Iron & Gold launcher palette.
 */
@Composable
internal fun InteractiveMouseDiagram(
    context: KeyboardContext,
    selectedMouseId: String?,
    onTapMouse: (String) -> Unit,
    modifier: Modifier = Modifier
) {
    val colors = LocalWseColors.current
    val lmbBound = PcKeyboardCatalog.MOUSE_BUTTONS[0].bindings.containsKey(context)
    val rmbBound = PcKeyboardCatalog.MOUSE_BUTTONS[1].bindings.containsKey(context)
    val wheelBound = PcKeyboardCatalog.MOUSE_BUTTONS[2].bindings.containsKey(context)
    val side4Bound = PcKeyboardCatalog.MOUSE_BUTTONS[3].bindings.containsKey(context)
    val side5Bound = PcKeyboardCatalog.MOUSE_BUTTONS[4].bindings.containsKey(context)

    BoxWithConstraints(
        modifier = modifier
            .aspectRatio(0.68f)
            .clip(RoundedCornerShape(12.dp))
            .background(colors.background.copy(alpha = 0.85f))
            .border(1.dp, colors.hairline, RoundedCornerShape(12.dp))
            .padding(8.dp)
    ) {
        val density = LocalDensity.current
        val wPx = with(density) { maxWidth.toPx() }.coerceAtLeast(1f)
        val hPx = with(density) { maxHeight.toPx() }.coerceAtLeast(1f)

        Canvas(modifier = Modifier.fillMaxSize()) {
            val w = size.width
            val h = size.height
            val padX = w * 0.14f
            val bodyW = w - padX * 2f
            val bodyH = h * 0.90f
            val topY = h * 0.05f
            val cornerR = bodyW * 0.48f

            // Mouse body silhouette
            drawRoundRect(
                brush = Brush.verticalGradient(
                    colors = listOf(colors.surfaceContainerHigh, colors.surfaceContainerLow),
                    startY = topY,
                    endY = topY + bodyH
                ),
                topLeft = Offset(padX, topY),
                size = Size(bodyW, bodyH),
                cornerRadius = CornerRadius(cornerR, cornerR)
            )
            // LMB / RMB split seam
            drawLine(
                color = colors.hairline,
                start = Offset(w * 0.5f, topY + 2f),
                end = Offset(w * 0.5f, topY + bodyH * 0.44f),
                strokeWidth = 1.5f
            )
            drawLine(
                color = colors.hairline,
                start = Offset(padX + 2f, topY + bodyH * 0.44f),
                end = Offset(padX + bodyW - 2f, topY + bodyH * 0.44f),
                strokeWidth = 1.5f
            )
            // Outer rim
            drawRoundRect(
                color = if (selectedMouseId != null) colors.primary.copy(alpha = 0.75f) else colors.outline,
                topLeft = Offset(padX, topY),
                size = Size(bodyW, bodyH),
                cornerRadius = CornerRadius(cornerR, cornerR),
                style = Stroke(width = 1.8f)
            )
            // Subtle palm crest emblem
            drawCircle(
                color = colors.primary.copy(alpha = 0.35f),
                radius = bodyW * 0.08f,
                center = Offset(w * 0.5f, topY + bodyH * 0.72f)
            )
        }

        // LMB, RMB, Scroll wheel, and Left-side M4 / M5 thumb buttons (non-overlapping hit zones)
        MouseDiagramZone("lmb", "L", lmbBound, selectedMouseId == "lmb", wPx, hPx, nx = 0.295f, ny = 0.25f, wFrac = 0.22f, hFrac = 0.26f, onTap = onTapMouse)
        MouseDiagramZone("rmb", "R", rmbBound, selectedMouseId == "rmb", wPx, hPx, nx = 0.705f, ny = 0.25f, wFrac = 0.22f, hFrac = 0.26f, onTap = onTapMouse)
        MouseDiagramZone("wheel", "↕", wheelBound, selectedMouseId == "wheel", wPx, hPx, nx = 0.500f, ny = 0.25f, wFrac = 0.15f, hFrac = 0.22f, onTap = onTapMouse, shape = RoundedCornerShape(99.dp))
        MouseDiagramZone("side5", "5", side5Bound, selectedMouseId == "side5", wPx, hPx, nx = 0.095f, ny = 0.48f, wFrac = 0.14f, hFrac = 0.13f, onTap = onTapMouse, shape = RoundedCornerShape(4.dp))
        MouseDiagramZone("side4", "4", side4Bound, selectedMouseId == "side4", wPx, hPx, nx = 0.095f, ny = 0.64f, wFrac = 0.14f, hFrac = 0.13f, onTap = onTapMouse, shape = RoundedCornerShape(4.dp))
    }
}

@Composable
private fun MouseDiagramZone(
    id: String,
    label: String,
    bound: Boolean,
    selected: Boolean,
    wPx: Float,
    hPx: Float,
    nx: Float,
    ny: Float,
    wFrac: Float,
    hFrac: Float,
    onTap: (String) -> Unit,
    shape: RoundedCornerShape = RoundedCornerShape(8.dp)
) {
    val colors = LocalWseColors.current
    val density = LocalDensity.current
    val cw = wPx * wFrac
    val ch = hPx * hFrac
    Box(
        contentAlignment = Alignment.Center,
        modifier = Modifier
            .offset { IntOffset((nx * wPx - cw * 0.5f).roundToInt(), (ny * hPx - ch * 0.5f).roundToInt()) }
            .size(with(density) { cw.toDp() }, with(density) { ch.toDp() })
            .testTag("mouse_btn_$id")
            .clip(shape)
            .background(
                when {
                    selected -> colors.primary
                    bound -> colors.primaryContainer.copy(alpha = 0.9f)
                    else -> colors.surfaceContainer
                }
            )
            .border(
                if (selected) 1.6.dp else 1.dp,
                when {
                    selected -> colors.primaryGradientTop
                    bound -> colors.primary.copy(alpha = 0.7f)
                    else -> colors.outlineVariant
                },
                shape
            )
            .wseFocusRing(shape)
            .clickable { onTap(id) }
    ) {
        Text(
            text = label,
            fontSize = 8.5.sp,
            fontWeight = FontWeight.Bold,
            color = when {
                selected -> colors.onPrimary
                bound -> colors.onPrimaryContainer
                else -> colors.onSurfaceVariant
            },
            maxLines = 1
        )
    }
}
