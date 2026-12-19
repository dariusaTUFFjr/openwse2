package org.wse2.android.launcher

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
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
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import org.wse2.android.AppLanguage
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.ui.WseContentDialog
import org.wse2.android.launcher.ui.WseDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseListRow
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseSectionHeader
import org.wse2.android.launcher.ui.WseTextButton
import java.text.DateFormat
import java.util.Date

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SaveManagerDialog(
    moduleName: String,
    saves: List<SaveSlotEntry>,
    characters: List<CharacterFileEntry> = emptyList(),
    mirrorFolderLabel: String?,
    statusMessage: String?,
    onImportSave: () -> Unit,
    onExportSave: (SaveSlotEntry) -> Unit,
    onRestoreBackup: (SaveSlotEntry, SaveBackupEntry) -> Unit,
    onDeleteSave: (SaveSlotEntry) -> Unit,
    onImportCharacter: () -> Unit = {},
    onEditCharacter: (CharacterFileEntry) -> Unit = {},
    onExportCharacter: (CharacterFileEntry) -> Unit = {},
    onPickMirrorFolder: () -> Unit,
    onClearMirrorFolder: () -> Unit,
    onSyncMirrorNow: () -> Unit,
    onDismiss: () -> Unit
) {
    val colors = LocalWseColors.current
    val context = LocalContext.current
    val dateFmt = DateFormat.getDateTimeInstance(
        DateFormat.SHORT,
        DateFormat.SHORT,
        AppLanguage.currentLocale(context)
    )
    var confirmDelete by remember { mutableStateOf<SaveSlotEntry?>(null) }

    WseContentDialog(
        title = stringResource(R.string.saves_dialog_title, moduleName),
        confirm = WseDialogAction(stringResource(R.string.saves_import_sav), onClick = onImportSave),
        dismiss = WseDialogAction(stringResource(R.string.common_close), onClick = onDismiss),
        onDismissRequest = onDismiss,
        content = {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .heightIn(max = 420.dp)
                    .verticalScroll(rememberScrollState()),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                if (!statusMessage.isNullOrBlank()) {
                    Text(
                        text = statusMessage,
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.accent
                    )
                }

                WseSectionHeader(title = stringResource(R.string.saves_mirror_title))
                Text(
                    text = if (mirrorFolderLabel.isNullOrBlank()) {
                        stringResource(R.string.saves_mirror_unconfigured)
                    } else {
                        stringResource(R.string.saves_mirror_active, mirrorFolderLabel)
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = colors.onSurfaceVariant
                )
                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    WseSecondaryButton(
                        text = if (mirrorFolderLabel.isNullOrBlank()) {
                            stringResource(R.string.saves_mirror_pick)
                        } else {
                            stringResource(R.string.common_change)
                        },
                        onClick = onPickMirrorFolder
                    )
                    if (!mirrorFolderLabel.isNullOrBlank()) {
                        WseSecondaryButton(
                            text = stringResource(R.string.saves_mirror_sync_now),
                            onClick = onSyncMirrorNow
                        )
                        WseTextButton(
                            text = stringResource(R.string.saves_mirror_turn_off),
                            onClick = onClearMirrorFolder
                        )
                    }
                }

                LauncherSectionDivider()

                WseSectionHeader(
                    title = stringResource(R.string.saves_section_title),
                    badge = if (saves.isNotEmpty()) saves.size.toString() else null
                )
                if (saves.isEmpty()) {
                    Text(
                        text = stringResource(R.string.saves_empty_for_module, moduleName),
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.onSurfaceVariant,
                        modifier = Modifier.padding(vertical = 4.dp)
                    )
                } else {
                    for ((idx, slot) in saves.withIndex()) {
                        val headline = if (slot.header.valid) {
                            val who = slot.header.playerName.ifBlank { slot.header.saveName.ifBlank { slot.fileName } }
                            stringResource(R.string.saves_slot_headline, who, slot.header.day, slot.header.playerLevel)
                        } else {
                            slot.fileName
                        }
                        val sub = if (slot.deleted) {
                            stringResource(R.string.saves_slot_sub_deleted, slot.fileName, slot.backups.size)
                        } else {
                            val kb = slot.sizeBytes / 1024
                            val formattedDate = dateFmt.format(Date(slot.lastModifiedMs))
                            if (slot.backups.isNotEmpty()) {
                                stringResource(
                                    R.string.saves_slot_sub_with_backups,
                                    slot.fileName,
                                    kb,
                                    formattedDate,
                                    slot.backups.size
                                )
                            } else {
                                stringResource(R.string.saves_slot_sub_normal, slot.fileName, kb, formattedDate)
                            }
                        }
                        WseListRow(
                            title = headline,
                            supporting = sub,
                            showDivider = false
                        )
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            if (!slot.deleted) {
                                WseSecondaryButton(
                                    text = stringResource(R.string.common_export),
                                    onClick = { onExportSave(slot) }
                                )
                                WseTextButton(
                                    text = stringResource(R.string.common_delete),
                                    onClick = { confirmDelete = slot }
                                )
                            }
                        }
                        if (slot.backups.isNotEmpty()) {
                            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                for (bak in slot.backups) {
                                    WseTextButton(
                                        text = stringResource(R.string.saves_restore_bak, bak.backupIndex),
                                        onClick = { onRestoreBackup(slot, bak) }
                                    )
                                }
                            }
                        }
                        if (idx < saves.lastIndex) {
                            LauncherSectionDivider()
                        }
                    }
                }

                LauncherSectionDivider()

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalAlignment = Alignment.CenterVertically
                ) {
                    WseSectionHeader(
                        title = stringResource(R.string.chars_section_title),
                        badge = if (characters.isNotEmpty()) characters.size.toString() else null,
                        modifier = Modifier.weight(1f)
                    )
                    WseSecondaryButton(
                        text = stringResource(R.string.chars_import_txt),
                        onClick = onImportCharacter
                    )
                }
                if (characters.isEmpty()) {
                    Text(
                        text = stringResource(R.string.chars_empty),
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.onSurfaceVariant,
                        modifier = Modifier.padding(vertical = 4.dp)
                    )
                } else {
                    for ((idx, character) in characters.withIndex()) {
                        val kb = (character.sizeBytes + 1023L) / 1024L
                        val formattedDate = dateFmt.format(Date(character.lastModifiedMs))
                        WseListRow(
                            title = character.fileName,
                            supporting = stringResource(R.string.chars_row_sub, kb, formattedDate),
                            showDivider = false
                        )
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            WseSecondaryButton(
                                text = stringResource(R.string.chars_edit),
                                onClick = { onEditCharacter(character) }
                            )
                            WseTextButton(
                                text = stringResource(R.string.common_export),
                                onClick = { onExportCharacter(character) }
                            )
                        }
                        if (idx < characters.lastIndex) {
                            LauncherSectionDivider()
                        }
                    }
                }
            }
        }
    )

    // After the Save Manager so it opens on top of it.
    confirmDelete?.let { slot ->
        WseDialog(
            title = stringResource(R.string.saves_confirm_delete_title, slot.fileName),
            text = stringResource(R.string.saves_confirm_delete_text),
            confirm = WseDialogAction(stringResource(R.string.common_delete)) {
                confirmDelete = null
                onDeleteSave(slot)
            },
            dismiss = WseDialogAction(stringResource(R.string.common_keep)) { confirmDelete = null },
            onDismissRequest = { confirmDelete = null }
        )
    }
}
