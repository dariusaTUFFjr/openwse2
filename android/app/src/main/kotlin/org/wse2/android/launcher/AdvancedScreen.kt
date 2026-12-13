package org.wse2.android.launcher

import android.app.Application
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.Wse2Theme
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseListRow
import org.wse2.android.launcher.ui.WseScreenHeader

@Composable
fun AdvancedScreen(
    state: AdvancedUiState,
    onVerifyScripts: () -> Unit,
    onSelectDriver: (Int) -> Unit,
    onImportDriver: () -> Unit,
    onAllowMockFallbackChange: (Boolean) -> Unit,
    onProbeVulkan: () -> Unit,
    onShowFpsOverlayChange: (Boolean) -> Unit,
    onLaunchSelfTest: () -> Unit,
    modifier: Modifier = Modifier,
    topContentPadding: Dp = 0.dp,
    r0State: R0UiState = R0UiState(),
    onRunR0Spikes: () -> Unit = {},
    onDismissR0Report: () -> Unit = {},
    r4State: R4UiState = R4UiState(),
    onRunR4Startup: () -> Unit = {},
    onLaunchRecompVulkan: () -> Unit = {},
    onR4UseCopyChange: (Boolean) -> Unit = {},
    onClearInstallCache: () -> Unit = {},
    onClearTextureCache: () -> Unit = {},
    onClearSoCache: () -> Unit = {},
    onClearShaderCache: () -> Unit = {},
    onClearSaveBackups: () -> Unit = {},
    onOpenSaveManager: () -> Unit = {},
    onCustomDriverSharedBuffersChange: (Boolean) -> Unit = {},
    onStrictTsoChange: (Boolean) -> Unit = {},
    onRecordPgoProfileChange: (Boolean) -> Unit = {},
    onClearPgoProfile: () -> Unit = {},
    onClearCrashReport: () -> Unit = {},
    onDismissR4Report: () -> Unit = {},
    onPictureSharpenChange: (Boolean) -> Unit = {},
    onPictureFxaaChange: (Boolean) -> Unit = {}
) {
    val colors = LocalWseColors.current
    val treeUri = state.installFolder.treeUri
    val selectedModule = state.selectedModule
    val verifyEnabled = selectedModule?.hasScriptsTxt == true &&
        treeUri != null &&
        !state.scanState.inProgress
    var showLicencesDialog by remember { mutableStateOf(false) }
    var showClearPgoConfirm by remember { mutableStateOf(false) }
    var showCrashReportDialog by remember { mutableStateOf(false) }
    var confirmClear by remember { mutableStateOf<ConfirmClear?>(null) }
    var showDevTools by rememberSaveable { mutableStateOf(false) }
    val devToolsVisible = showDevTools || r0State.running || r4State.running

    val clearCacheEnabled = !r4State.running && !r0State.running
    val soMb = r4State.soCacheBytes / (1024L * 1024L)
    val texCacheMb = r4State.textureCacheBytes / (1024L * 1024L)
    val shaderMb = r4State.shaderCacheBytes / (1024L * 1024L)
    val cacheMb = r4State.installCacheBytes / (1024L * 1024L)
    val backupsMb = r4State.saveBackupsBytes / (1024L * 1024L)
    val totalMb = soMb + texCacheMb + shaderMb + cacheMb + backupsMb

    Box(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState()),
        contentAlignment = Alignment.TopCenter
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .widthIn(max = 720.dp)
                .padding(
                    start = 16.dp,
                    end = 16.dp,
                    top = topContentPadding + 16.dp,
                    bottom = 24.dp
                ),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            WseScreenHeader(title = stringResource(R.string.tab_advanced))

            val driverOptionLabels = state.driverState.modeKeys.map { key ->
                when (key) {
                    "system" -> stringResource(R.string.driver_option_system)
                    "turnip" -> stringResource(R.string.driver_option_turnip)
                    "panvk" -> stringResource(R.string.driver_option_panvk)
                    else -> key
                }
            }
            LauncherSectionHeader(title = stringResource(R.string.advanced_section_gpu_driver))
            LauncherGroupedCard {
                ExposedDropdownListItem(
                    headline = stringResource(R.string.advanced_vulkan_driver),
                    options = driverOptionLabels,
                    selectedIndex = state.driverState.selectedIndex,
                    enabled = true,
                    onSelected = onSelectDriver,
                    supporting = state.driverState.statusText
                )
                LauncherSectionDivider()

                WseListRow(
                    title = stringResource(R.string.advanced_import_driver_title),
                    supporting = stringResource(R.string.advanced_import_driver_supporting),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_import),
                            style = MaterialTheme.typography.labelLarge,
                            color = colors.primary
                        )
                    },
                    showDivider = true,
                    onClick = onImportDriver
                )

                WseListRow(
                    title = stringResource(R.string.advanced_probe_vulkan_title),
                    supporting = stringResource(R.string.advanced_probe_vulkan_supporting),
                    trailing = {
                        if (state.driverState.isProbeInProgress) {
                            CircularProgressIndicator(
                                color = colors.accent,
                                modifier = Modifier.size(18.dp),
                                strokeWidth = 2.dp
                            )
                        } else {
                            Text(
                                text = stringResource(R.string.advanced_probe_action),
                                style = MaterialTheme.typography.labelLarge,
                                color = colors.primary
                            )
                        }
                    },
                    enabled = !state.driverState.isProbeInProgress,
                    showDivider = false,
                    onClick = onProbeVulkan
                )
            }

            LauncherSectionHeader(
                title = stringResource(R.string.advanced_section_saves_storage),
                badge = if (totalMb > 0L) stringResource(R.string.common_size_mb, totalMb) else null
            )
            LauncherGroupedCard {
                WseListRow(
                    title = stringResource(R.string.advanced_manage_saves_title),
                    supporting = stringResource(R.string.advanced_manage_saves_supporting),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_open),
                            style = MaterialTheme.typography.labelLarge,
                            color = colors.primary
                        )
                    },
                    showDivider = true,
                    onClick = onOpenSaveManager
                )
                WseListRow(
                    title = stringResource(R.string.advanced_translated_code_title),
                    supporting = stringResource(R.string.advanced_translated_code_supporting, soMb),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_free_up),
                            style = MaterialTheme.typography.labelLarge,
                            color = if (clearCacheEnabled) colors.primary else colors.onSurfaceVariant.copy(alpha = 0.45f)
                        )
                    },
                    showDivider = true,
                    enabled = clearCacheEnabled,
                    onClick = { confirmClear = ConfirmClear.TRANSLATED_CODE }
                )
                WseListRow(
                    title = stringResource(R.string.advanced_converted_textures_title),
                    supporting = stringResource(R.string.advanced_converted_textures_supporting, texCacheMb),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_free_up),
                            style = MaterialTheme.typography.labelLarge,
                            color = if (clearCacheEnabled) colors.primary else colors.onSurfaceVariant.copy(alpha = 0.45f)
                        )
                    },
                    showDivider = true,
                    enabled = clearCacheEnabled,
                    onClick = onClearTextureCache
                )
                WseListRow(
                    title = stringResource(R.string.advanced_shader_cache_title),
                    supporting = stringResource(R.string.advanced_shader_cache_supporting, shaderMb),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_free_up),
                            style = MaterialTheme.typography.labelLarge,
                            color = if (clearCacheEnabled) colors.primary else colors.onSurfaceVariant.copy(alpha = 0.45f)
                        )
                    },
                    showDivider = true,
                    enabled = clearCacheEnabled,
                    onClick = onClearShaderCache
                )
                WseListRow(
                    title = stringResource(R.string.advanced_copied_files_title),
                    supporting = stringResource(R.string.advanced_copied_files_supporting, cacheMb),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_free_up),
                            style = MaterialTheme.typography.labelLarge,
                            color = if (clearCacheEnabled) colors.primary else colors.onSurfaceVariant.copy(alpha = 0.45f)
                        )
                    },
                    showDivider = true,
                    enabled = clearCacheEnabled,
                    onClick = onClearInstallCache
                )
                WseListRow(
                    title = stringResource(R.string.advanced_save_backups_title),
                    supporting = stringResource(R.string.advanced_save_backups_supporting, backupsMb),
                    trailing = {
                        Text(
                            text = stringResource(R.string.common_free_up),
                            style = MaterialTheme.typography.labelLarge,
                            color = if (clearCacheEnabled) colors.primary else colors.onSurfaceVariant.copy(alpha = 0.45f)
                        )
                    },
                    showDivider = false,
                    enabled = clearCacheEnabled,
                    onClick = { confirmClear = ConfirmClear.SAVE_BACKUPS }
                )
            }

            LauncherSectionHeader(title = stringResource(R.string.advanced_section_runtime))
            LauncherGroupedCard {
                SwitchListItem(
                    headline = stringResource(R.string.advanced_show_fps_title),
                    supporting = stringResource(R.string.advanced_show_fps_supporting),
                    checked = state.showFpsOverlay,
                    enabled = true,
                    onCheckedChange = onShowFpsOverlayChange
                )
            }

            state.crashReportText?.let { crashText ->
                LauncherSectionHeader(title = stringResource(R.string.advanced_section_diagnostics))
                LauncherGroupedCard {
                    WseListRow(
                        title = stringResource(R.string.advanced_last_crash_report),
                        supporting = crashText.lineSequence().firstOrNull { it.isNotBlank() }
                            ?: stringResource(R.string.advanced_crash_report_available),
                        trailing = {
                            Text(
                                text = stringResource(R.string.common_view),
                                style = MaterialTheme.typography.labelLarge,
                                color = colors.primary
                            )
                        },
                        showDivider = true,
                        onClick = { showCrashReportDialog = true }
                    )
                    WseListRow(
                        title = stringResource(R.string.advanced_clear_crash_report_title),
                        supporting = stringResource(R.string.advanced_clear_crash_report_supporting),
                        enabled = !r4State.running,
                        trailing = {
                            Text(
                                text = stringResource(R.string.common_clear),
                                style = MaterialTheme.typography.labelLarge,
                                color = colors.primary
                            )
                        },
                        showDivider = false,
                        onClick = onClearCrashReport
                    )
                }
            }

            // Reports stay out of the collapsed developer tools: players are asked to send them.
            val saveContext = LocalContext.current
            val saveReport = rememberLauncherForActivityResult(
                ActivityResultContracts.CreateDocument("text/plain")
            ) { uri ->
                if (uri != null) {
                    val runner = R4StartupRunner.get(saveContext.applicationContext as Application)
                    val text = runner.reportToSave()
                    val saved = text != null && runner.saveReport(uri, text)
                    Toast.makeText(
                        saveContext,
                        saveContext.getString(
                            if (saved) R.string.advanced_toast_report_saved else R.string.advanced_toast_no_report
                        ),
                        Toast.LENGTH_SHORT
                    ).show()
                }
            }
            val runnerForPrev = remember(saveContext) {
                R4StartupRunner.get(saveContext.applicationContext as Application)
            }
            val hasPrevCrashReport = remember(r4State) { runnerForPrev.hasPreviousCrashReport() }
            val savePrevReport = rememberLauncherForActivityResult(
                ActivityResultContracts.CreateDocument("text/plain")
            ) { uri ->
                if (uri != null) {
                    val text = runnerForPrev.previousCrashReportToSave()
                    val saved = text != null && runnerForPrev.saveReport(uri, text)
                    Toast.makeText(
                        saveContext,
                        saveContext.getString(
                            if (saved) R.string.advanced_toast_prev_report_saved else R.string.advanced_toast_no_prev_report
                        ),
                        Toast.LENGTH_SHORT
                    ).show()
                }
            }
            LauncherSectionHeader(title = stringResource(R.string.advanced_section_reports))
            LauncherGroupedCard {
                WseListRow(
                    title = stringResource(R.string.advanced_save_report_title),
                    supporting = stringResource(R.string.advanced_save_report_supporting),
                    showDivider = hasPrevCrashReport,
                    onClick = { saveReport.launch("wse2-game-test-report.txt") }
                )
                if (hasPrevCrashReport) {
                    WseListRow(
                        title = stringResource(R.string.advanced_save_prev_report_title),
                        supporting = stringResource(R.string.advanced_save_prev_report_supporting),
                        showDivider = false,
                        onClick = { savePrevReport.launch("wse2-previous-report.txt") }
                    )
                }
            }

            LauncherSectionHeader(title = stringResource(R.string.advanced_section_dev_tools))
            LauncherGroupedCard {
                WseListRow(
                    title = if (devToolsVisible) {
                        stringResource(R.string.advanced_hide_dev_tools)
                    } else {
                        stringResource(R.string.advanced_show_dev_tools)
                    },
                    supporting = stringResource(R.string.advanced_dev_tools_supporting),
                    trailing = {
                        Text(
                            text = if (devToolsVisible) {
                                stringResource(R.string.common_hide)
                            } else {
                                stringResource(R.string.common_show)
                            },
                            style = MaterialTheme.typography.labelLarge,
                            color = colors.primary
                        )
                    },
                    showDivider = devToolsVisible,
                    onClick = { showDevTools = !showDevTools }
                )

                if (devToolsVisible) {
                    WseListRow(
                        title = stringResource(R.string.advanced_tree_uri),
                        supporting = treeUri?.toString() ?: stringResource(R.string.advanced_no_folder_period)
                    )
                    WseListRow(
                        title = stringResource(R.string.advanced_saf_tree_index),
                        supporting = state.scanState.indexStatsText
                    )
                    WseListRow(
                        title = stringResource(R.string.advanced_verify_scripts_title),
                        supporting = stringResource(R.string.advanced_verify_scripts_supporting),
                        trailing = {
                            Text(
                                text = stringResource(R.string.common_run),
                                style = MaterialTheme.typography.labelLarge,
                                color = if (verifyEnabled) {
                                    colors.primary
                                } else {
                                    colors.onSurfaceVariant.copy(alpha = 0.45f)
                                }
                            )
                        },
                        enabled = verifyEnabled,
                        showDivider = true,
                        onClick = onVerifyScripts
                    )
                    SwitchListItem(
                        headline = stringResource(R.string.advanced_mock_icd_title),
                        supporting = stringResource(R.string.advanced_mock_icd_supporting),
                        checked = state.driverState.allowMockFallback,
                        enabled = true,
                        onCheckedChange = onAllowMockFallbackChange
                    )
                    LauncherSectionDivider()
                    SwitchListItem(
                        headline = stringResource(R.string.advanced_zero_copy_title),
                        supporting = stringResource(R.string.advanced_zero_copy_supporting),
                        checked = state.customDriverSharedBuffers,
                        enabled = true,
                        onCheckedChange = onCustomDriverSharedBuffersChange
                    )
                    LauncherSectionDivider()
                    WseListRow(
                        title = stringResource(R.string.advanced_sdl_selftest_title),
                        supporting = stringResource(R.string.advanced_sdl_selftest_supporting),
                        trailing = {
                            Text(
                                text = stringResource(R.string.common_launch),
                                style = MaterialTheme.typography.labelLarge,
                                color = colors.primary
                            )
                        },
                        showDivider = true,
                        onClick = onLaunchSelfTest
                    )
                    WseListRow(
                        title = stringResource(R.string.advanced_phone_check_title),
                        supporting = if (r0State.running) {
                            stringResource(R.string.advanced_phone_check_running)
                        } else {
                            stringResource(R.string.advanced_phone_check_idle)
                        },
                        trailing = if (r0State.running) {
                            {
                                CircularProgressIndicator(
                                    color = colors.accent,
                                    modifier = Modifier.size(20.dp),
                                    strokeWidth = 2.dp
                                )
                            }
                        } else {
                            null
                        },
                        showDivider = true,
                        enabled = !r0State.running && !r4State.running,
                        onClick = onRunR0Spikes
                    )
                    WseListRow(
                        title = stringResource(R.string.advanced_game_test_title),
                        supporting = if (r4State.running) {
                            stringResource(
                                R.string.advanced_game_test_running,
                                r4State.status.ifEmpty { stringResource(R.string.common_working) }
                            )
                        } else {
                            stringResource(R.string.advanced_game_test_idle)
                        },
                        trailing = if (r4State.running) {
                            {
                                CircularProgressIndicator(
                                    color = colors.accent,
                                    modifier = Modifier.size(20.dp),
                                    strokeWidth = 2.dp
                                )
                            }
                        } else {
                            null
                        },
                        showDivider = true,
                        enabled = !r4State.running && !r0State.running,
                        onClick = onRunR4Startup
                    )
                    val liveVulkanEnabled = !r4State.running && !r0State.running && treeUri != null
                    val activeDriverLabel = driverOptionLabels.getOrElse(state.driverState.selectedIndex) {
                        "Vulkan"
                    }
                    WseListRow(
                        title = stringResource(R.string.advanced_play_on_screen_title),
                        supporting = stringResource(R.string.advanced_play_on_screen_supporting, activeDriverLabel),
                        trailing = {
                            Text(
                                text = stringResource(R.string.common_launch),
                                style = MaterialTheme.typography.labelLarge,
                                color = if (liveVulkanEnabled) {
                                    colors.primary
                                } else {
                                    colors.onSurfaceVariant.copy(alpha = 0.45f)
                                }
                            )
                        },
                        showDivider = true,
                        enabled = liveVulkanEnabled,
                        onClick = onLaunchRecompVulkan
                    )
                    SwitchListItem(
                        headline = stringResource(R.string.advanced_work_from_copy_title),
                        supporting = stringResource(R.string.advanced_work_from_copy_supporting),
                        checked = r4State.useCopy,
                        enabled = !r4State.running,
                        onCheckedChange = onR4UseCopyChange
                    )
                    LauncherSectionDivider()
                    SwitchListItem(
                        headline = stringResource(R.string.advanced_strict_tso_title),
                        supporting = stringResource(R.string.advanced_strict_tso_supporting),
                        checked = state.strictTso,
                        enabled = !r4State.running,
                        onCheckedChange = onStrictTsoChange
                    )
                    LauncherSectionDivider()
                    val pgoSummaryDisplay = state.pgoProfileSummary.ifBlank { stringResource(R.string.common_none) }
                    SwitchListItem(
                        headline = stringResource(R.string.advanced_record_pgo_title),
                        supporting = stringResource(R.string.advanced_record_pgo_supporting, pgoSummaryDisplay),
                        checked = state.recordPgoProfile,
                        enabled = !r4State.running,
                        onCheckedChange = onRecordPgoProfileChange
                    )
                    if (state.hasPgoProfile) {
                        LauncherSectionDivider()
                        WseListRow(
                            title = stringResource(R.string.advanced_clear_pgo_title),
                            supporting = pgoSummaryDisplay,
                            trailing = {
                                Text(
                                    text = stringResource(R.string.common_clear),
                                    style = MaterialTheme.typography.labelLarge,
                                    color = colors.primary
                                )
                            },
                            showDivider = true,
                            enabled = !r4State.running,
                            onClick = { showClearPgoConfirm = true }
                        )
                        val saveProfile = rememberLauncherForActivityResult(
                            ActivityResultContracts.CreateDocument("text/plain")
                        ) { uri ->
                            if (uri != null) {
                                val text = runnerForPrev.pgoProfileToSave()
                                val saved = text != null && runnerForPrev.saveReport(uri, text)
                                Toast.makeText(
                                    saveContext,
                                    saveContext.getString(
                                        if (saved) R.string.advanced_toast_profile_saved else R.string.advanced_toast_no_profile
                                    ),
                                    Toast.LENGTH_SHORT
                                ).show()
                            }
                        }
                        WseListRow(
                            title = stringResource(R.string.advanced_save_pgo_title),
                            supporting = stringResource(R.string.advanced_save_pgo_supporting),
                            showDivider = true,
                            enabled = !r4State.running,
                            onClick = { saveProfile.launch("wse_pgo.txt") }
                        )
                    }
                    LauncherSectionDivider()
                    Text(
                        text = state.statusLog.ifBlank { stringResource(R.string.common_ready_period) },
                        style = MaterialTheme.typography.bodySmall.copy(
                            fontFamily = FontFamily.Monospace
                        ),
                        color = colors.onSurfaceVariant,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(16.dp)
                    )
                }
            }

            LauncherSectionHeader(title = stringResource(R.string.advanced_section_about))
            LauncherGroupedCard {
                WseListRow(
                    title = stringResource(R.string.advanced_licences_title),
                    supporting = stringResource(R.string.advanced_licences_supporting),
                    showDivider = false,
                    onClick = { showLicencesDialog = true }
                )
            }
        }
    }

    r0State.report?.let { report ->
        val context = LocalContext.current
        WseDialog(
            title = stringResource(R.string.advanced_phone_check_title),
            text = report,
            confirm = WseDialogAction(stringResource(R.string.common_copy)) {
                val clipboard =
                    context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                clipboard?.setPrimaryClip(
                    ClipData.newPlainText(context.getString(R.string.advanced_share_phone_check_subject), report)
                )
                onDismissR0Report()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_share)) {
                val send = Intent(Intent.ACTION_SEND).apply {
                    type = "text/plain"
                    putExtra(Intent.EXTRA_SUBJECT, context.getString(R.string.advanced_share_phone_check_subject))
                    putExtra(Intent.EXTRA_TEXT, report)
                }
                context.startActivity(
                    Intent.createChooser(send, context.getString(R.string.advanced_share_phone_check_chooser))
                )
                onDismissR0Report()
            },
            onDismissRequest = onDismissR0Report
        )
    }

    r4State.report?.let { report ->
        val context = LocalContext.current
        WseDialog(
            title = stringResource(R.string.advanced_game_test_title),
            text = report,
            confirm = WseDialogAction(stringResource(R.string.common_copy)) {
                val clipboard =
                    context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                clipboard?.setPrimaryClip(
                    ClipData.newPlainText(context.getString(R.string.advanced_share_game_test_subject), report)
                )
                onDismissR4Report()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_share)) {
                val send = Intent(Intent.ACTION_SEND).apply {
                    type = "text/plain"
                    putExtra(Intent.EXTRA_SUBJECT, context.getString(R.string.advanced_share_game_test_subject))
                    putExtra(Intent.EXTRA_TEXT, report)
                }
                context.startActivity(
                    Intent.createChooser(send, context.getString(R.string.advanced_share_game_test_chooser))
                )
                onDismissR4Report()
            },
            onDismissRequest = onDismissR4Report
        )
    }

    if (showClearPgoConfirm) {
        WseDialog(
            title = stringResource(R.string.advanced_clear_pgo_confirm_title),
            text = stringResource(R.string.advanced_clear_pgo_confirm_text),
            confirm = WseDialogAction(stringResource(R.string.common_clear)) {
                showClearPgoConfirm = false
                onClearPgoProfile()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_cancel)) { showClearPgoConfirm = false },
            onDismissRequest = { showClearPgoConfirm = false }
        )
    }

    if (showLicencesDialog) {
        val licenceText = rememberFontLicencesText()
        WseDialog(
            title = stringResource(R.string.advanced_licences_title),
            text = licenceText,
            confirm = WseDialogAction(stringResource(R.string.common_close)) { showLicencesDialog = false },
            onDismissRequest = { showLicencesDialog = false }
        )
    }

    if (showCrashReportDialog && state.crashReportText != null) {
        val context = LocalContext.current
        WseDialog(
            title = stringResource(R.string.advanced_last_crash_report),
            text = state.crashReportText,
            confirm = WseDialogAction(stringResource(R.string.common_copy)) {
                val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
                cm.setPrimaryClip(
                    ClipData.newPlainText(context.getString(R.string.advanced_crash_clip_label), state.crashReportText)
                )
                Toast.makeText(
                    context,
                    context.getString(R.string.advanced_toast_crash_copied),
                    Toast.LENGTH_SHORT
                ).show()
                showCrashReportDialog = false
            },
            dismiss = WseDialogAction(stringResource(R.string.common_close)) { showCrashReportDialog = false },
            onDismissRequest = { showCrashReportDialog = false }
        )
    }

    when (confirmClear) {
        ConfirmClear.TRANSLATED_CODE -> WseDialog(
            title = stringResource(R.string.advanced_confirm_free_code_title),
            text = stringResource(R.string.advanced_confirm_free_code_text),
            confirm = WseDialogAction(stringResource(R.string.common_free_up)) {
                confirmClear = null
                onClearSoCache()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_keep)) { confirmClear = null },
            onDismissRequest = { confirmClear = null }
        )
        ConfirmClear.SAVE_BACKUPS -> WseDialog(
            title = stringResource(R.string.advanced_confirm_delete_backups_title),
            text = stringResource(R.string.advanced_confirm_delete_backups_text),
            confirm = WseDialogAction(stringResource(R.string.advanced_confirm_delete_backups_button)) {
                confirmClear = null
                onClearSaveBackups()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_keep)) { confirmClear = null },
            onDismissRequest = { confirmClear = null }
        )
        null -> Unit
    }
}

private enum class ConfirmClear { TRANSLATED_CODE, SAVE_BACKUPS }

@Composable
private fun rememberFontLicencesText(): String {
    val context = LocalContext.current
    return remember(context) {
        val cinzel = readRawLicence(context, R.raw.ofl_cinzel)
        val manrope = readRawLicence(context, R.raw.ofl_manrope)
        buildString {
            append("CINZEL\n\n")
            append(cinzel)
            append("\n\n-----------------------------------------------------------\n\n")
            append("MANROPE\n\n")
            append(manrope)
        }
    }
}

private fun readRawLicence(context: Context, resId: Int): String = try {
    context.resources.openRawResource(resId).bufferedReader(Charsets.UTF_8).use {
        it.readText().trim()
    }
} catch (_: Throwable) {
    "SIL Open Font License 1.1"
}

private fun previewAdvancedState(): AdvancedUiState = AdvancedUiState(
    installFolder = InstallFolderState(displayName = "Mount & Blade - Warband"),
    scanState = ScanState(indexStatsText = "SafVfs index: 4210 files, 184 dirs in 380 ms"),
    selectedModule = ModuleChoice(
        folderName = "Native",
        modulePath = "Modules/Native",
        displayName = "Native",
        hasScriptsTxt = true,
        loadResourceCount = 221,
        loadModResourceCount = 0
    ),
    driverState = DriverUiState(
        selectedIndex = 0,
        statusText = "Uses the device's built-in Vulkan driver.",
        allowMockFallback = false,
        isProbeInProgress = false
    ),
    showFpsOverlay = true,
    statusLog = "OK: 1755 scripts, 131080 statements, 65/65 mapped (cached index, parse 42 ms)"
)

@Preview(name = "Advanced Dark", showBackground = true, widthDp = 412, heightDp = 1120)
@Composable
private fun PreviewAdvancedDark() {
    Wse2Theme(darkTheme = true, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            AdvancedScreen(
                state = previewAdvancedState(),
                onVerifyScripts = {},
                onSelectDriver = {},
                onImportDriver = {},
                onAllowMockFallbackChange = {},
                onProbeVulkan = {},
                onShowFpsOverlayChange = {},
                onLaunchSelfTest = {}
            )
        }
    }
}

@Preview(name = "Advanced Light", showBackground = true, widthDp = 412, heightDp = 1120)
@Composable
private fun PreviewAdvancedLight() {
    Wse2Theme(darkTheme = false, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            AdvancedScreen(
                state = previewAdvancedState(),
                onVerifyScripts = {},
                onSelectDriver = {},
                onImportDriver = {},
                onAllowMockFallbackChange = {},
                onProbeVulkan = {},
                onShowFpsOverlayChange = {},
                onLaunchSelfTest = {}
            )
        }
    }
}
