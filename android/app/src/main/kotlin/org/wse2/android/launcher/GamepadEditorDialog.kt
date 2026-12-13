package org.wse2.android.launcher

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
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseContentDialog
import org.wse2.android.launcher.ui.WseListRow
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseSegmented
import org.wse2.android.launcher.ui.WseTextButton

/**
 * Controller editor: what each controller button does in battle, on the world map and in menus,
 * saved per module like the touch layout. Works with touch and with the controller itself.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun GamepadEditorDialog(moduleName: String, onClose: () -> Unit) {
    val filesDir = LocalContext.current.filesDir
    val colors = LocalWseColors.current
    var bindings by remember(moduleName) { mutableStateOf(GamepadBindings.load(filesDir, moduleName)) }
    var context by remember { mutableStateOf(PadContext.BATTLE) }
    var picking by remember { mutableStateOf<PadAction?>(null) }

    WseContentDialog(
        title = stringResource(R.string.pad_editor_title),
        confirm = WseDialogAction(stringResource(R.string.common_save)) {
            GamepadBindings.save(filesDir, moduleName, bindings)
            onClose()
        },
        dismiss = WseDialogAction(stringResource(R.string.common_cancel), onClose)
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().verticalScroll(rememberScrollState()),
            verticalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            WseSegmented(
                options = PadContext.entries.map { stringResource(it.titleRes) },
                selectedIndex = context.ordinal,
                onSelected = { context = PadContext.entries[it]; picking = null }
            )
            PadAction.entries.filter { it.context == context }.forEach { action ->
                val label = stringResource(action.labelRes)
                WseListRow(
                    title = label,
                    trailing = {
                        Text(
                            text = bindings.buttonFor(action)?.label ?: stringResource(R.string.pad_button_none),
                            style = MaterialTheme.typography.labelLarge,
                            color = colors.primary
                        )
                    },
                    onClick = { picking = if (picking == action) null else action },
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
                onClick = { bindings = GamepadBindings(); picking = null }
            )
        }
    }
}
