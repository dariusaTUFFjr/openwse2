package org.wse2.android.launcher

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.WseShapes
import org.wse2.android.launcher.ui.WseCategoryStrip
import org.wse2.android.launcher.ui.WseCategoryTab
import org.wse2.android.launcher.ui.WseContentDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseSectionHeader
import org.wse2.android.launcher.ui.WseStatusChip
import org.wse2.android.launcher.ui.WseStatusTone
import org.wse2.android.launcher.ui.WseTextButton

@Composable
fun CharacterEditorDialog(
    fileName: String,
    document: CharacterDocument,
    onSave: (Map<Int, String>) -> Unit,
    onDismiss: () -> Unit
) {
    val colors = LocalWseColors.current
    val edits = remember(document) {
        mutableStateMapOf<Int, String>().apply {
            for (f in document.fields) put(f.lineIndex, f.value)
        }
    }
    var search by remember(document) { mutableStateOf("") }
    var selectedSection by remember(document) { mutableStateOf<CharacterSection?>(null) }

    val availableSections = remember(document) {
        CharacterSection.entries.filter { sec -> document.fields.any { it.section == sec } }
    }
    val allLabel = stringResource(R.string.chars_editor_all)
    val categoryTabs = remember(availableSections, allLabel) {
        buildList {
            add(WseCategoryTab(allLabel))
            for (sec in availableSections) {
                add(WseCategoryTab(sec.label))
            }
        }
    }
    val selectedTabIndex = selectedSection?.let { sec ->
        val idx = availableSections.indexOf(sec)
        if (idx >= 0) idx + 1 else 0
    } ?: 0

    val sectionCounts = remember(document) {
        document.fields.groupingBy { it.section }.eachCount()
    }
    val q = search.trim().lowercase()
    val filteredFields = document.fields.filter { f ->
        (selectedSection == null || f.section == selectedSection) &&
            (q.isEmpty() || f.label.lowercase().contains(q) || f.key.lowercase().contains(q))
    }
    val changedCount = document.fields.count {
        (edits[it.lineIndex] ?: it.value).replace("\r", "").replace("\n", "") != it.value
    }

    val fieldColors = OutlinedTextFieldDefaults.colors(
        focusedTextColor = colors.onSurface,
        unfocusedTextColor = colors.onSurface,
        focusedContainerColor = colors.surfaceContainerLow,
        unfocusedContainerColor = colors.surfaceContainerLow,
        focusedBorderColor = colors.primary,
        unfocusedBorderColor = colors.hairline,
        focusedPlaceholderColor = colors.onSurfaceVariant,
        unfocusedPlaceholderColor = colors.onSurfaceVariant,
        cursorColor = colors.primary
    )

    WseContentDialog(
        title = stringResource(R.string.chars_editor_title, fileName),
        confirm = WseDialogAction(
            label = if (changedCount > 0) {
                stringResource(R.string.chars_editor_save_count, changedCount)
            } else {
                stringResource(R.string.common_save)
            },
            onClick = {
                if (changedCount == 0) {
                    onDismiss()
                } else {
                    onSave(edits.toMap())
                }
            }
        ),
        dismiss = WseDialogAction(stringResource(R.string.common_cancel), onClick = onDismiss),
        onDismissRequest = onDismiss,
        content = {
            Column(
                modifier = Modifier.fillMaxWidth(),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    OutlinedTextField(
                        value = search,
                        onValueChange = { search = it.replace("\r", "").replace("\n", "") },
                        placeholder = {
                            Text(
                                text = stringResource(R.string.chars_editor_search),
                                style = MaterialTheme.typography.bodySmall,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis
                            )
                        },
                        textStyle = MaterialTheme.typography.bodyMedium,
                        shape = WseShapes.small,
                        colors = fieldColors,
                        singleLine = true,
                        modifier = Modifier.weight(1f)
                    )
                    if (changedCount > 0) {
                        WseStatusChip(
                            text = stringResource(R.string.chars_editor_edited_count, changedCount),
                            tone = WseStatusTone.Warning
                        )
                    }
                }

                WseCategoryStrip(
                    tabs = categoryTabs,
                    selectedIndex = selectedTabIndex,
                    onSelect = { idx ->
                        selectedSection = if (idx == 0) null else availableSections.getOrNull(idx - 1)
                    }
                )

                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .heightIn(max = 320.dp)
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    if (filteredFields.isEmpty()) {
                        Text(
                            text = stringResource(R.string.chars_editor_no_matches),
                            style = MaterialTheme.typography.bodySmall,
                            color = colors.onSurfaceVariant,
                            modifier = Modifier.padding(vertical = 8.dp)
                        )
                    } else {
                        var lastSection: CharacterSection? = null
                        for ((index, field) in filteredFields.withIndex()) {
                            if (selectedSection == null && field.section != lastSection) {
                                lastSection = field.section
                                WseSectionHeader(
                                    title = field.section.label,
                                    badge = sectionCounts[field.section]?.toString(),
                                    modifier = Modifier.padding(top = if (index == 0) 0.dp else 4.dp)
                                )
                            }
                            val currentValue = edits[field.lineIndex] ?: field.value
                            val modified = currentValue.replace("\r", "").replace("\n", "") != field.value
                            Column(
                                modifier = Modifier.fillMaxWidth(),
                                verticalArrangement = Arrangement.spacedBy(6.dp)
                            ) {
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Column(modifier = Modifier.weight(1f)) {
                                        Text(
                                            text = field.label,
                                            style = MaterialTheme.typography.titleSmall,
                                            color = if (modified) colors.primary else colors.onSurface,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis
                                        )
                                        Text(
                                            text = field.key,
                                            style = MaterialTheme.typography.labelSmall,
                                            color = colors.onSurfaceVariant,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis
                                        )
                                    }
                                    if (modified) {
                                        WseStatusChip(
                                            text = stringResource(R.string.chars_editor_edited),
                                            tone = WseStatusTone.Warning
                                        )
                                        WseTextButton(
                                            text = stringResource(R.string.common_reset),
                                            onClick = { edits[field.lineIndex] = field.value }
                                        )
                                    }
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    if (field.isNumeric) {
                                        WseSecondaryButton(
                                            text = "-${field.step}",
                                            onClick = {
                                                val v = currentValue.toLongOrNull() ?: field.value.toLongOrNull() ?: 0L
                                                val next = if (v >= 0L) {
                                                    maxOf(0L, v - field.step)
                                                } else if (v < Long.MIN_VALUE + field.step) {
                                                    Long.MIN_VALUE
                                                } else {
                                                    v - field.step
                                                }
                                                edits[field.lineIndex] = next.toString()
                                            }
                                        )
                                    }
                                    OutlinedTextField(
                                        value = currentValue,
                                        onValueChange = { raw ->
                                            val clean = raw.replace("\r", "").replace("\n", "")
                                            edits[field.lineIndex] = if (field.isNumeric) {
                                                clean.filterIndexed { idx, ch ->
                                                    ch.isDigit() || (idx == 0 && ch == '-')
                                                }
                                            } else {
                                                clean
                                            }
                                        },
                                        textStyle = MaterialTheme.typography.bodyMedium,
                                        shape = WseShapes.small,
                                        colors = fieldColors,
                                        singleLine = true,
                                        keyboardOptions = if (field.isNumeric) {
                                            KeyboardOptions(keyboardType = KeyboardType.Number)
                                        } else {
                                            KeyboardOptions.Default
                                        },
                                        modifier = Modifier
                                            .weight(1f)
                                            .widthIn(min = 96.dp)
                                    )
                                    if (field.isNumeric) {
                                        WseSecondaryButton(
                                            text = "+${field.step}",
                                            onClick = {
                                                val v = currentValue.toLongOrNull() ?: field.value.toLongOrNull() ?: 0L
                                                val next = if (v > Long.MAX_VALUE - field.step) {
                                                    Long.MAX_VALUE
                                                } else {
                                                    v + field.step
                                                }
                                                edits[field.lineIndex] = next.toString()
                                            }
                                        )
                                    }
                                }
                            }
                            if (index < filteredFields.lastIndex) {
                                HorizontalDivider(
                                    thickness = 1.dp,
                                    color = colors.hairline
                                )
                            }
                        }
                    }
                }
            }
        }
    )
}
