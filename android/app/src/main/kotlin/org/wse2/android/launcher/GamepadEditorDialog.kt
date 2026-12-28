package org.wse2.android.launcher

import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.ui.LauncherFocusBridge
import org.wse2.android.launcher.ui.WseContentDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseLeftToRight
import org.wse2.android.launcher.ui.WseListRow
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseSegmented
import org.wse2.android.launcher.ui.WseTextButton

/**
 * Standalone controller dialog embedding the interactive Iron & Gold controller visual, saved per
 * module like the touch layout. Works with touch and with the controller itself.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun GamepadEditorDialog(moduleName: String, onClose: () -> Unit) {
    val filesDir = LocalContext.current.filesDir
    val colors = LocalWseColors.current
    var bindings by remember(moduleName) { mutableStateOf(GamepadBindings.load(filesDir, moduleName)) }
    var context by remember { mutableStateOf(PadContext.BATTLE) }
    var picking by remember { mutableStateOf<PadAction?>(null) }
    var selectedButton by remember { mutableStateOf<PadButton?>(null) }
    var swallowKeyUpCode by remember { mutableStateOf<Int?>(null) }
    val captureFocus = remember { FocusRequester() }

    DisposableEffect(picking, swallowKeyUpCode) {
        LauncherFocusBridge.capturingRawInput = (picking != null || swallowKeyUpCode != null)
        onDispose { LauncherFocusBridge.capturingRawInput = false }
    }
    LaunchedEffect(picking) {
        if (picking != null) {
            runCatching { captureFocus.requestFocus() }
        }
    }

    WseContentDialog(
        title = stringResource(R.string.pad_editor_title),
        confirm = WseDialogAction(stringResource(R.string.common_save)) {
            GamepadBindings.save(filesDir, moduleName, bindings)
            onClose()
        },
        dismiss = WseDialogAction(stringResource(R.string.common_cancel), onClose)
    ) {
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
                    val target = picking ?: return@onPreviewKeyEvent false
                    if (e.type == KeyEventType.KeyDown) {
                        val pressed = androidKeyCodeToPadButton(code)
                        if (pressed != null) {
                            swallowKeyUpCode = code
                            bindings = bindings.assign(target, pressed)
                            selectedButton = pressed
                            picking = null
                            return@onPreviewKeyEvent true
                        }
                    }
                    false
                }
                .verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            WseSegmented(
                options = PadContext.entries.map { stringResource(it.titleRes) },
                selectedIndex = context.ordinal,
                onSelected = { context = PadContext.entries[it]; picking = null; selectedButton = null }
            )
            WseLeftToRight {
                InteractiveGamepadDiagram(
                    bindings = bindings,
                    context = context,
                    glyphStyle = PadGlyphStyle.XBOX,
                    selectedButtons = picking?.let { bindings.chordFor(it)?.buttons }
                        ?: selectedButton?.let { setOf(it) }.orEmpty(),
                    selectedFixed = null,
                    isPicking = picking != null,
                    onTapButton = { btn ->
                        val pick = picking
                        if (pick != null) {
                            bindings = bindings.assign(pick, btn)
                            selectedButton = btn
                            picking = null
                        } else {
                            selectedButton = if (selectedButton == btn) null else btn
                        }
                    },
                    onTapFixed = {}
                )
            }
            PadAction.entries.filter { it.context == context }.forEach { action ->
                val label = stringResource(action.labelRes)
                WseListRow(
                    title = label,
                    trailing = {
                        Text(
                            text = bindings.chordFor(action)?.label ?: stringResource(R.string.pad_button_none),
                            style = MaterialTheme.typography.labelLarge,
                            color = colors.primary
                        )
                    },
                    onClick = {
                        picking = if (picking == action) null else action
                        selectedButton = bindings.chordFor(action)?.first
                    },
                    showDivider = picking != action
                )
                if (picking == action) {
                    Text(
                        text = stringResource(R.string.pad_editor_pick, label),
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 16.dp)
                    )
                    FlowRow(
                        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 4.dp),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        PadButton.entries.forEach { b ->
                            WseTextButton(text = b.label, onClick = {
                                bindings = bindings.assign(action, b)
                                selectedButton = b
                                picking = null
                            })
                        }
                        WseTextButton(text = stringResource(R.string.pad_button_none), onClick = {
                            bindings = bindings.assign(action, null)
                            picking = null
                        })
                    }
                }
            }
            if (context == PadContext.BATTLE) {
                SwitchListItem(
                    headline = stringResource(R.string.pad_editor_invert_look),
                    supporting = null,
                    checked = bindings.invertLookY,
                    enabled = true,
                    onCheckedChange = { bindings = bindings.copy(invertLookY = it) }
                )
            }
            SwitchListItem(
                headline = stringResource(R.string.pad_editor_swap_sticks),
                supporting = stringResource(R.string.pad_editor_swap_sticks_supporting),
                checked = bindings.swapSticks,
                enabled = true,
                onCheckedChange = { bindings = bindings.copy(swapSticks = it) }
            )
            Text(
                text = stringResource(R.string.pad_editor_fixed_note),
                style = MaterialTheme.typography.bodySmall,
                color = colors.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 16.dp)
            )
            WseSecondaryButton(
                text = stringResource(R.string.pad_editor_reset),
                onClick = { bindings = GamepadBindings(); picking = null; selectedButton = null }
            )
        }
    }
}
