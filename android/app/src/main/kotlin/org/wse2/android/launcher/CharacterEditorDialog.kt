package org.wse2.android.launcher

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextAlign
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
import org.wse2.android.launcher.ui.wseFocusRing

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
    var showAllFields by remember(document) { mutableStateOf(false) }

    // Canonical gameplay order: Profile & Points -> Attributes -> Skills -> Proficiencies -> Face & Other.
    val orderedFields = remember(document) {
        document.fields.sortedBy { it.section.ordinal }
    }
    val hasOtherFields = remember(orderedFields) {
        orderedFields.any { it.section == CharacterSection.OTHER }
    }
    val visibleSections = remember(orderedFields, showAllFields) {
        CharacterSection.entries.filter { sec ->
            (showAllFields || sec != CharacterSection.OTHER) &&
                orderedFields.any { it.section == sec }
        }
    }
    val activeSection = selectedSection?.takeIf { it in visibleSections }

    val allLabel = stringResource(R.string.chars_editor_all)
    val categoryTabs = remember(visibleSections, allLabel) {
        buildList {
            add(WseCategoryTab(allLabel))
            for (sec in visibleSections) {
                add(WseCategoryTab(sec.label))
            }
        }
    }
    val selectedTabIndex = activeSection?.let { sec ->
        val idx = visibleSections.indexOf(sec)
        if (idx >= 0) idx + 1 else 0
    } ?: 0

    val sectionCounts = remember(orderedFields) {
        orderedFields.groupingBy { it.section }.eachCount()
    }
    val q = search.trim().lowercase()
    val filteredFields = orderedFields.filter { f ->
        val inScope = showAllFields || q.isNotEmpty() || f.section != CharacterSection.OTHER
        val inSection = q.isNotEmpty() || activeSection == null || f.section == activeSection
        inScope && inSection &&
            (q.isEmpty() || f.label.lowercase().contains(q) || f.key.lowercase().contains(q))
    }
    val changedCount = document.fields.count {
        (edits[it.lineIndex] ?: it.value).replace("\r", "").replace("\n", "") != it.value
    }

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
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    CompactWseField(
                        value = search,
                        onValueChange = { search = it.replace("\r", "").replace("\n", "") },
                        placeholder = stringResource(R.string.chars_editor_search),
                        modifier = Modifier.weight(1f)
                    )
                    if (hasOtherFields) {
                        WseSecondaryButton(
                            text = if (showAllFields) {
                                stringResource(R.string.chars_editor_core_only)
                            } else {
                                stringResource(R.string.chars_editor_edit_all)
                            },
                            onClick = {
                                showAllFields = !showAllFields
                                if (!showAllFields && selectedSection == CharacterSection.OTHER) {
                                    selectedSection = null
                                }
                            }
                        )
                    }
                }

                if (changedCount > 0) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        WseStatusChip(
                            text = stringResource(R.string.chars_editor_edited_count, changedCount),
                            tone = WseStatusTone.Warning
                        )
                        WseTextButton(
                            text = stringResource(R.string.common_reset),
                            onClick = {
                                for (f in document.fields) {
                                    edits[f.lineIndex] = f.value
                                }
                            }
                        )
                    }
                }

                WseCategoryStrip(
                    tabs = categoryTabs,
                    selectedIndex = selectedTabIndex,
                    onSelect = { idx ->
                        selectedSection = if (idx == 0) null else visibleSections.getOrNull(idx - 1)
                    },
                    fadeColor = colors.surfaceContainerHigh
                )

                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .heightIn(max = 360.dp)
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(4.dp)
                ) {
                    if (filteredFields.isEmpty()) {
                        Text(
                            text = stringResource(R.string.chars_editor_no_matches),
                            style = MaterialTheme.typography.bodySmall,
                            color = colors.onSurfaceVariant,
                            modifier = Modifier.padding(vertical = 12.dp)
                        )
                    } else {
                        var lastSection: CharacterSection? = null
                        for ((index, field) in filteredFields.withIndex()) {
                            if (activeSection == null && field.section != lastSection) {
                                lastSection = field.section
                                WseSectionHeader(
                                    title = field.section.label,
                                    badge = sectionCounts[field.section]?.toString(),
                                    modifier = Modifier.padding(
                                        top = if (index == 0) 2.dp else 10.dp,
                                        bottom = 2.dp
                                    )
                                )
                            }
                            val currentValue = edits[field.lineIndex] ?: field.value
                            val modified = currentValue.replace("\r", "").replace("\n", "") != field.value
                            if (field.isNumeric) {
                                Row(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .padding(vertical = 5.dp),
                                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                                    verticalAlignment = Alignment.CenterVertically
                                ) {
                                    Column(modifier = Modifier.weight(1f)) {
                                        Row(
                                            verticalAlignment = Alignment.CenterVertically,
                                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                                        ) {
                                            Text(
                                                text = field.label,
                                                style = MaterialTheme.typography.bodyMedium,
                                                color = if (modified) colors.primary else colors.onSurface,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis,
                                                modifier = Modifier.weight(1f, fill = false)
                                            )
                                            if (modified) {
                                                val resetDesc = stringResource(R.string.common_reset)
                                                Text(
                                                    text = "↺",
                                                    style = MaterialTheme.typography.labelLarge,
                                                    color = colors.warningText,
                                                    modifier = Modifier
                                                        .clip(WseShapes.small)
                                                        .semantics { contentDescription = resetDesc }
                                                        .clickable(role = Role.Button) {
                                                            edits[field.lineIndex] = field.value
                                                        }
                                                        .padding(horizontal = 4.dp)
                                                )
                                            }
                                        }
                                        if (showAllFields || q.isNotEmpty()) {
                                            Text(
                                                text = field.key,
                                                style = MaterialTheme.typography.labelSmall,
                                                color = colors.onSurfaceVariant,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis
                                            )
                                        }
                                    }
                                    CompactStepButton(
                                        label = "−",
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
                                    CompactWseField(
                                        value = currentValue,
                                        onValueChange = { raw ->
                                            val clean = raw.replace("\r", "").replace("\n", "")
                                            edits[field.lineIndex] = clean.filterIndexed { idx, ch ->
                                                ch.isDigit() || (idx == 0 && ch == '-')
                                            }
                                        },
                                        numeric = true,
                                        textAlign = TextAlign.Center,
                                        modifier = Modifier.widthIn(min = 64.dp, max = 88.dp)
                                    )
                                    CompactStepButton(
                                        label = "+",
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
                            } else {
                                Column(
                                    modifier = Modifier
                                        .fillMaxWidth()
                                        .padding(vertical = 5.dp),
                                    verticalArrangement = Arrangement.spacedBy(4.dp)
                                ) {
                                    Row(
                                        modifier = Modifier.fillMaxWidth(),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(6.dp)
                                    ) {
                                        Column(modifier = Modifier.weight(1f)) {
                                            Text(
                                                text = field.label,
                                                style = MaterialTheme.typography.bodyMedium,
                                                color = if (modified) colors.primary else colors.onSurface,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis
                                            )
                                            if (showAllFields || q.isNotEmpty()) {
                                                Text(
                                                    text = field.key,
                                                    style = MaterialTheme.typography.labelSmall,
                                                    color = colors.onSurfaceVariant,
                                                    maxLines = 1,
                                                    overflow = TextOverflow.Ellipsis
                                                )
                                            }
                                        }
                                        if (modified) {
                                            Text(
                                                text = stringResource(R.string.common_reset),
                                                style = MaterialTheme.typography.labelSmall,
                                                color = colors.warningText,
                                                modifier = Modifier
                                                    .clip(WseShapes.small)
                                                    .clickable(role = Role.Button) {
                                                        edits[field.lineIndex] = field.value
                                                    }
                                                    .padding(horizontal = 4.dp, vertical = 2.dp)
                                            )
                                        }
                                    }
                                    CompactWseField(
                                        value = currentValue,
                                        onValueChange = { raw ->
                                            edits[field.lineIndex] = raw.replace("\r", "").replace("\n", "")
                                        },
                                        modifier = Modifier.fillMaxWidth()
                                    )
                                }
                            }
                            if (index < filteredFields.lastIndex) {
                                HorizontalDivider(
                                    thickness = 1.dp,
                                    color = colors.hairline.copy(alpha = 0.65f)
                                )
                            }
                        }
                    }
                }
            }
        }
    )
}

@Composable
private fun CompactWseField(
    value: String,
    onValueChange: (String) -> Unit,
    modifier: Modifier = Modifier,
    placeholder: String? = null,
    numeric: Boolean = false,
    textAlign: TextAlign = TextAlign.Start
) {
    val colors = LocalWseColors.current
    var focused by remember { mutableStateOf(false) }
    val borderColor = if (focused) colors.primary else colors.hairline

    BasicTextField(
        value = value,
        onValueChange = onValueChange,
        singleLine = true,
        textStyle = MaterialTheme.typography.bodyMedium.copy(
            color = colors.onSurface,
            textAlign = textAlign
        ),
        cursorBrush = SolidColor(colors.primary),
        keyboardOptions = if (numeric) {
            KeyboardOptions(keyboardType = KeyboardType.Number)
        } else {
            KeyboardOptions.Default
        },
        modifier = modifier
            .onFocusChanged { focused = it.isFocused }
            .heightIn(min = 36.dp)
            .clip(WseShapes.small)
            .background(colors.surfaceContainerLow)
            .border(1.dp, borderColor, WseShapes.small)
            .padding(horizontal = 10.dp, vertical = 8.dp),
        decorationBox = { innerTextField ->
            Box(
                contentAlignment = when (textAlign) {
                    TextAlign.Center -> Alignment.Center
                    else -> Alignment.CenterStart
                }
            ) {
                if (value.isEmpty() && !placeholder.isNullOrEmpty()) {
                    Text(
                        text = placeholder,
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
                innerTextField()
            }
        }
    )
}

@Composable
private fun CompactStepButton(
    label: String,
    onClick: () -> Unit
) {
    val colors = LocalWseColors.current
    Box(
        modifier = Modifier
            .widthIn(min = 32.dp)
            .heightIn(min = 36.dp)
            .clip(WseShapes.small)
            .background(colors.surfaceContainer)
            .border(1.dp, colors.hairline, WseShapes.small)
            .wseFocusRing(WseShapes.small)
            .clickable(role = Role.Button, onClick = onClick)
            .padding(horizontal = 8.dp),
        contentAlignment = Alignment.Center
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold),
            color = colors.primary,
            maxLines = 1
        )
    }
}
