package org.wse2.android.launcher

import android.content.Intent
import android.content.res.Configuration
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.AnimatedVisibilityScope
import androidx.compose.animation.EnterTransition
import androidx.compose.animation.ExitTransition
import androidx.compose.animation.ExperimentalSharedTransitionApi
import androidx.compose.animation.SharedTransitionLayout
import androidx.compose.animation.SharedTransitionScope
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.WindowInsetsSides
import androidx.compose.foundation.layout.calculateEndPadding
import androidx.compose.foundation.layout.calculateStartPadding
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.only
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.material3.Scaffold
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.path
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.focus.FocusDirection
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.wse2.android.AppLanguage
import org.wse2.android.BuildConfig
import org.wse2.android.R
import org.wse2.android.launcher.art.ModuleArt
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.LauncherFocusBridge
import org.wse2.android.launcher.ui.WseNavItem
import org.wse2.android.launcher.ui.WseNavigationBar
import org.wse2.android.launcher.ui.WseNavigationRail
import org.wse2.android.launcher.ui.rememberWseAnimationsEnabled
import org.wse2.android.launcher.ui.wsePageTransition
import java.text.DateFormat
import java.util.Date

private sealed interface LauncherDialogState {
    data class ScanError(val reason: String) : LauncherDialogState

    data class MissingFiles(
        val module: ModuleChoice,
        val missingFiles: List<String>
    ) : LauncherDialogState

    data class WarbandFilesNotFound(val reason: String) : LauncherDialogState
}

private const val EMPTY_FILE_NOTE = " (empty: copy it again)"

@Composable
fun LauncherApp(
    viewModel: LauncherViewModel,
    onChooseFolder: () -> Unit,
    onImportDriver: () -> Unit,
    onLaunchGame: (LauncherEvent.LaunchGame) -> Unit,
    // The activity asks for the notification permission first (the run's progress and result).
    onRunR4Startup: () -> Unit = viewModel::runR4Startup,
    onLaunchRecompVulkan: (LauncherEvent.LaunchRecompVulkan) -> Unit = {},
    onImportSave: () -> Unit = {},
    onExportSave: (SaveSlotEntry) -> Unit = {},
    onImportCharacter: () -> Unit = {},
    onExportCharacter: (CharacterFileEntry) -> Unit = {},
    onPickSaveMirror: () -> Unit = {},
    onPickButtonIcon: () -> Unit = {}
) {
    val selectedTab by viewModel.selectedTab.collectAsStateWithLifecycle()
    val installFolder by viewModel.installFolder.collectAsStateWithLifecycle()
    val scanState by viewModel.scanState.collectAsStateWithLifecycle()
    val gameLaunch by viewModel.gameLaunch.collectAsStateWithLifecycle()
    val modulesState by viewModel.modulesState.collectAsStateWithLifecycle()
    val settingsState by viewModel.settingsState.collectAsStateWithLifecycle()
    val driverState by viewModel.driverState.collectAsStateWithLifecycle()
    val showFpsOverlay by viewModel.showFpsOverlay.collectAsStateWithLifecycle()
    val pictureSharpen by viewModel.pictureSharpen.collectAsStateWithLifecycle()
    val pictureFxaa by viewModel.pictureFxaa.collectAsStateWithLifecycle()
    val customDriverSharedBuffers by viewModel.customDriverSharedBuffers.collectAsStateWithLifecycle()
    val strictTso by viewModel.strictTso.collectAsStateWithLifecycle()
    val recordPgoProfile by viewModel.recordPgoProfile.collectAsStateWithLifecycle()
    val hasPgoProfile by viewModel.hasPgoProfile.collectAsStateWithLifecycle()
    val pgoProfileSummary by viewModel.pgoProfileSummary.collectAsStateWithLifecycle()
    val crashReportText by viewModel.crashReportText.collectAsStateWithLifecycle()
    val saveManagerState by viewModel.saveManagerState.collectAsStateWithLifecycle()
    val controlsEditorOpen by viewModel.controlsEditorOpen.collectAsStateWithLifecycle()
    val controlsIconRefreshVersion by viewModel.controlsIconRefreshVersion.collectAsStateWithLifecycle()
    val pendingPreparedZip by viewModel.pendingPreparedZip.collectAsStateWithLifecycle()
    val safeModeOffer by viewModel.safeModeOffer.collectAsStateWithLifecycle()
    val preparedZipStatus by viewModel.preparedZipStatus.collectAsStateWithLifecycle()
    val availableUpdate by viewModel.availableUpdate.collectAsStateWithLifecycle()
    val statusLog by viewModel.statusLog.collectAsStateWithLifecycle()
    val moduleArt by viewModel.moduleArt.collectAsStateWithLifecycle()
    val heroArt by viewModel.heroArt.collectAsStateWithLifecycle()
    val r0State by viewModel.r0State.collectAsStateWithLifecycle()
    val r4State by viewModel.r4State.collectAsStateWithLifecycle()

    val context = LocalContext.current
    var activeDialog by remember { mutableStateOf<LauncherDialogState?>(null) }

    // While the R4 run goes on, the screen stays on (on every tab): the launcher stays the top app,
    // which gets the big cores; it still goes on in the background (R4ForegroundService).
    val view = LocalView.current
    val focusManager = LocalFocusManager.current
    DisposableEffect(focusManager) {
        LauncherFocusBridge.onEnter = { focusManager.moveFocus(FocusDirection.Next) }
        onDispose { LauncherFocusBridge.onEnter = null }
    }
    DisposableEffect(r4State.running) {
        view.keepScreenOn = r4State.running
        onDispose { view.keepScreenOn = false }
    }

    LaunchedEffect(viewModel) {
        viewModel.events.collect { event ->
            when (event) {
                is LauncherEvent.ShowScanError -> {
                    activeDialog = LauncherDialogState.ScanError(event.reason)
                }
                is LauncherEvent.ShowMissingFiles -> {
                    activeDialog = LauncherDialogState.MissingFiles(event.module, event.missingFiles)
                }
                is LauncherEvent.ShowWarbandFilesNotFound -> {
                    activeDialog = LauncherDialogState.WarbandFilesNotFound(event.reason)
                }
                is LauncherEvent.ShowToast -> {
                    Toast.makeText(context, event.message, Toast.LENGTH_SHORT).show()
                }
                is LauncherEvent.LaunchGame -> {
                    onLaunchGame(event)
                }
                is LauncherEvent.LaunchRecompVulkan -> {
                    onLaunchRecompVulkan(event)
                }
                is LauncherEvent.ImportSaveRequested -> {
                    onImportSave()
                }
                is LauncherEvent.ExportSaveRequested -> {
                    onExportSave(event.slot)
                }
                is LauncherEvent.ImportCharacterRequested -> {
                    onImportCharacter()
                }
                is LauncherEvent.ExportCharacterRequested -> {
                    onExportCharacter(event.character)
                }
                is LauncherEvent.PickSaveMirrorRequested -> {
                    onPickSaveMirror()
                }
                is LauncherEvent.PickButtonIconRequested -> {
                    onPickButtonIcon()
                }
            }
        }
    }

    LauncherAppContent(
        selectedTab = selectedTab,
        installFolder = installFolder,
        scanState = scanState,
        gameLaunch = gameLaunch,
        modulesState = modulesState,
        settingsState = settingsState,
        driverState = driverState,
        showFpsOverlay = showFpsOverlay,
        statusLog = statusLog,
        moduleArt = moduleArt,
        heroArt = heroArt,
        onSelectTab = viewModel::selectTab,
        onChooseFolder = onChooseFolder,
        onRescan = viewModel::rescanSelectedFolder,
        onCancelScan = viewModel::cancelScan,
        onSelectModule = viewModel::selectModule,
        onShowMissingFiles = viewModel::showMissingFiles,
        onPlay = viewModel::onPlayClicked,
        onQualityPresetChange = viewModel::setQualityPreset,
        onFrameRateCapChange = viewModel::setFrameRateCap,
        onPresentModeChange = viewModel::setPresentMode,
        onMaxTextureSizeChange = viewModel::setMaxTextureSize,
        onThermalThrottlingChange = viewModel::setThermalThrottling,
        onLodBiasScalingChange = viewModel::setLodBiasScaling,
        onBaseFontsChange = viewModel::setBaseFonts,
        onUiAspectChange = viewModel::setUiAspect,
        onUiScaleChange = viewModel::setUiScalePercent,
        onGyroAimChange = viewModel::setGyroAim,
        onPinchZoomChange = viewModel::setPinchZoom,
        onLanguageChange = viewModel::setLanguage,
        onUpdateRglConfig = viewModel::updateRglConfig,
        onResetRglConfig = viewModel::resetRglConfigToDefaults,
        onVerifyScripts = viewModel::verifySelectedModuleScripts,
        onSelectDriver = viewModel::selectDriver,
        onImportDriver = onImportDriver,
        onAllowMockFallbackChange = viewModel::setAllowMockFallback,
        onProbeVulkan = viewModel::probeVulkanDriver,
        onShowFpsOverlayChange = viewModel::setShowFpsOverlay,
        onLaunchSelfTest = viewModel::onLaunchSelfTestClicked,
        r0State = r0State,
        onRunR0Spikes = viewModel::runR0Spikes,
        onDismissR0Report = viewModel::dismissR0Report,
        r4State = r4State,
        onRunR4Startup = onRunR4Startup,
        onLaunchRecompVulkan = { viewModel.launchRecompVulkan(fromAdvanced = true) },
        onR4UseCopyChange = viewModel::setR4UseCopy,
        onClearInstallCache = viewModel::clearInstallCache,
        onClearTextureCache = viewModel::clearTextureCache,
        onClearSoCache = viewModel::clearSoCache,
        onClearShaderCache = viewModel::clearShaderCache,
        onClearSaveBackups = viewModel::clearSaveBackups,
        onOpenSaveManager = viewModel::openSaveManager,
        onOpenControlsEditor = viewModel::openControlsEditor,
        customDriverSharedBuffers = customDriverSharedBuffers,
        onCustomDriverSharedBuffersChange = viewModel::setCustomDriverSharedBuffers,
        strictTso = strictTso,
        onStrictTsoChange = viewModel::setStrictTso,
        recordPgoProfile = recordPgoProfile,
        onRecordPgoProfileChange = viewModel::setRecordPgoProfile,
        hasPgoProfile = hasPgoProfile,
        pgoProfileSummary = pgoProfileSummary,
        onClearPgoProfile = viewModel::clearPgoProfile,
        crashReportText = crashReportText,
        onClearCrashReport = viewModel::clearCrashReport,
        onDismissR4Report = viewModel::dismissR4Report,
        pictureSharpen = pictureSharpen,
        pictureFxaa = pictureFxaa,
        onPictureSharpenChange = viewModel::setPictureSharpen,
        onPictureFxaaChange = viewModel::setPictureFxaa
    )

    val editorAnimations = rememberWseAnimationsEnabled()
    AnimatedVisibility(
        visible = controlsEditorOpen,
        enter = if (editorAnimations) {
            fadeIn(tween(durationMillis = 200)) + slideInVertically(tween(durationMillis = 280)) { it / 14 }
        } else {
            EnterTransition.None
        },
        exit = if (editorAnimations) {
            fadeOut(tween(durationMillis = 160)) + slideOutVertically(tween(durationMillis = 200)) { it / 14 }
        } else {
            ExitTransition.None
        },
        label = "controls-editor"
    ) {
        val activeMod = modulesState.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        ControlsEditorScreen(
            moduleName = activeMod,
            iconRefreshVersion = controlsIconRefreshVersion,
            onRequestPickExternalIcon = viewModel::requestPickButtonIcon,
            onClose = viewModel::dismissControlsEditor,
            knownModules = modulesState.modules.map { it.folderName }
        )
    }

    if (saveManagerState.visible) {
        SaveManagerDialog(
            moduleName = saveManagerState.moduleName,
            saves = saveManagerState.saves,
            characters = saveManagerState.characters,
            mirrorFolderLabel = saveManagerState.mirrorFolderLabel,
            statusMessage = saveManagerState.statusMessage,
            onImportSave = viewModel::requestImportSave,
            onExportSave = viewModel::requestExportSave,
            onRestoreBackup = viewModel::restoreSaveBackup,
            onDeleteSave = viewModel::deleteSaveSlot,
            onImportCharacter = viewModel::requestImportCharacter,
            onEditCharacter = viewModel::openCharacterEditor,
            onExportCharacter = viewModel::requestExportCharacter,
            onPickMirrorFolder = viewModel::requestPickSaveMirror,
            onClearMirrorFolder = viewModel::clearSaveMirror,
            onSyncMirrorNow = { viewModel.syncSaveMirrorNow(silentIfUnset = false) },
            onDismiss = viewModel::dismissSaveManager
        )
    }

    saveManagerState.editingCharacter?.let { editing ->
        CharacterEditorDialog(
            fileName = editing.entry.fileName,
            document = editing.document,
            onSave = viewModel::saveCharacterEdits,
            onDismiss = viewModel::dismissCharacterEditor
        )
    }

    if (safeModeOffer && pendingPreparedZip == null) {
        WseDialog(
            title = stringResource(R.string.dialog_safe_mode_title),
            text = stringResource(R.string.dialog_safe_mode_text),
            confirm = WseDialogAction(stringResource(R.string.dialog_safe_mode_confirm)) { viewModel.acceptSafeMode() },
            dismiss = WseDialogAction(stringResource(R.string.dialog_safe_mode_dismiss)) { viewModel.declineSafeMode() },
            onDismissRequest = { viewModel.declineSafeMode() }
        )
    }

    pendingPreparedZip?.let { zip ->
        val sizeMb = if (zip.sizeBytes > 0) {
            stringResource(R.string.common_size_mb, zip.sizeBytes / (1024L * 1024L))
        } else {
            stringResource(R.string.dialog_prepared_zip_unknown_size)
        }
        val modified = if (zip.lastModifiedMs > 0) {
            DateFormat.getDateTimeInstance(
                DateFormat.MEDIUM,
                DateFormat.SHORT,
                AppLanguage.currentLocale(context)
            ).format(Date(zip.lastModifiedMs))
        } else {
            stringResource(R.string.dialog_prepared_zip_unknown_date)
        }
        WseDialog(
            title = stringResource(R.string.dialog_prepared_zip_title),
            text = stringResource(R.string.dialog_prepared_zip_text, zip.fileName, sizeMb, modified),
            confirm = WseDialogAction(stringResource(R.string.dialog_prepared_zip_confirm)) {
                viewModel.confirmPreparedZipImport()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_skip)) { viewModel.declinePreparedZipImport() },
            onDismissRequest = { viewModel.declinePreparedZipImport() }
        )
    }

    preparedZipStatus?.let { status ->
        WseDialog(
            title = stringResource(R.string.dialog_verifying_zip_title),
            text = status,
            confirm = WseDialogAction(stringResource(R.string.common_working)) {},
            onDismissRequest = {}
        )
    }

    val updateToShow = availableUpdate
    if (updateToShow != null &&
        !safeModeOffer &&
        pendingPreparedZip == null &&
        preparedZipStatus == null &&
        activeDialog == null &&
        !controlsEditorOpen &&
        !saveManagerState.visible
    ) {
        val installedLabel = if (BuildConfig.VERSION_NAME.startsWith("v", ignoreCase = true)) {
            BuildConfig.VERSION_NAME
        } else {
            "v${BuildConfig.VERSION_NAME}"
        }
        val bodyText = if (updateToShow.notes.isNotEmpty()) {
            stringResource(R.string.dialog_update_text_with_notes, installedLabel, updateToShow.notes)
        } else {
            stringResource(R.string.dialog_update_text, installedLabel)
        }
        WseDialog(
            title = stringResource(R.string.dialog_update_title, updateToShow.versionLabel),
            text = bodyText,
            confirm = WseDialogAction(stringResource(R.string.dialog_update_confirm)) {
                viewModel.dismissAvailableUpdate()
                runCatching {
                    context.startActivity(
                        Intent(Intent.ACTION_VIEW, Uri.parse(updateToShow.releaseUrl)).apply {
                            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        }
                    )
                }
            },
            dismiss = WseDialogAction(stringResource(R.string.dialog_update_dismiss)) {
                viewModel.dismissAvailableUpdate()
            },
            onDismissRequest = { viewModel.dismissAvailableUpdate() }
        )
    }

    when (val dialog = activeDialog) {
        is LauncherDialogState.ScanError -> {
            WseDialog(
                title = stringResource(R.string.dialog_scan_error_title),
                text = dialog.reason,
                confirm = WseDialogAction(stringResource(R.string.dialog_scan_error_confirm)) {
                    activeDialog = null
                    onChooseFolder()
                },
                dismiss = WseDialogAction(stringResource(R.string.common_ok)) { activeDialog = null },
                onDismissRequest = { activeDialog = null }
            )
        }
        is LauncherDialogState.MissingFiles -> {
            val modName = dialog.module.displayName.ifBlank { dialog.module.folderName }
            // `kEmptyFileNote` (ui_game_shell.h): the right folder, with a file that was not copied whole.
            val emptyFile = dialog.missingFiles.singleOrNull()
                ?.takeIf { it.endsWith(EMPTY_FILE_NOTE) }?.removeSuffix(EMPTY_FILE_NOTE)
            val message = if (emptyFile != null) {
                stringResource(R.string.ingame_shader_unreadable_text, emptyFile)
            } else if (dialog.missingFiles.isEmpty()) {
                stringResource(R.string.common_required_files_unverified)
            } else {
                val header = stringResource(R.string.dialog_missing_files_header)
                val footer = stringResource(R.string.dialog_missing_files_footer)
                buildString {
                    append(header).append('\n')
                    for (path in dialog.missingFiles) {
                        append("  - ").append(path).append('\n')
                    }
                    append('\n').append(footer)
                }
            }
            WseDialog(
                title = if (emptyFile != null) {
                    stringResource(R.string.ingame_shader_unreadable_title)
                } else {
                    stringResource(R.string.dialog_missing_files_title, modName)
                },
                text = message,
                confirm = WseDialogAction(stringResource(R.string.common_choose_folder)) {
                    activeDialog = null
                    onChooseFolder()
                },
                dismiss = WseDialogAction(stringResource(R.string.common_ok)) { activeDialog = null },
                onDismissRequest = { activeDialog = null }
            )
        }
        is LauncherDialogState.WarbandFilesNotFound -> {
            WseDialog(
                title = stringResource(R.string.dialog_warband_not_found_title),
                text = stringResource(R.string.dialog_warband_not_found_text, dialog.reason),
                confirm = WseDialogAction(stringResource(R.string.common_ok)) {
                    activeDialog = null
                },
                onDismissRequest = { activeDialog = null }
            )
        }
        null -> Unit
    }
}

@OptIn(ExperimentalSharedTransitionApi::class)
@Composable
fun LauncherAppContent(
    selectedTab: LauncherTab,
    installFolder: InstallFolderState,
    scanState: ScanState,
    modulesState: ModulesUiState,
    settingsState: SettingsUiState,
    driverState: DriverUiState,
    showFpsOverlay: Boolean,
    statusLog: String,
    moduleArt: Map<String, ModuleArt>,
    heroArt: ModuleArt?,
    onSelectTab: (LauncherTab) -> Unit,
    onChooseFolder: () -> Unit,
    onRescan: () -> Unit,
    onCancelScan: () -> Unit,
    onSelectModule: (Int) -> Unit,
    onShowMissingFiles: (ModuleChoice, List<String>) -> Unit,
    onPlay: () -> Unit,
    onQualityPresetChange: (String) -> Unit,
    onFrameRateCapChange: (Int) -> Unit,
    onPresentModeChange: (String) -> Unit,
    onMaxTextureSizeChange: (Int) -> Unit,
    onThermalThrottlingChange: (Boolean) -> Unit,
    onLodBiasScalingChange: (Boolean) -> Unit,
    onBaseFontsChange: (Boolean) -> Unit,
    onUiAspectChange: (String) -> Unit,
    onUiScaleChange: (Int) -> Unit,
    onGyroAimChange: (Boolean) -> Unit,
    onPinchZoomChange: (Boolean) -> Unit,
    onLanguageChange: (String) -> Unit,
    onVerifyScripts: () -> Unit,
    onSelectDriver: (Int) -> Unit,
    onImportDriver: () -> Unit,
    onAllowMockFallbackChange: (Boolean) -> Unit,
    onProbeVulkan: () -> Unit,
    onShowFpsOverlayChange: (Boolean) -> Unit,
    onLaunchSelfTest: () -> Unit,
    onUpdateRglConfig: ((RglConfigState) -> RglConfigState) -> Unit = {},
    onResetRglConfig: () -> Unit = {},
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
    onOpenSaveManager: (() -> Unit)? = null,
    onOpenControlsEditor: (() -> Unit)? = null,
    customDriverSharedBuffers: Boolean = false,
    onCustomDriverSharedBuffersChange: (Boolean) -> Unit = {},
    strictTso: Boolean = false,
    onStrictTsoChange: (Boolean) -> Unit = {},
    recordPgoProfile: Boolean = false,
    onRecordPgoProfileChange: (Boolean) -> Unit = {},
    hasPgoProfile: Boolean = false,
    pgoProfileSummary: String = "",
    onClearPgoProfile: () -> Unit = {},
    crashReportText: String? = null,
    onClearCrashReport: () -> Unit = {},
    onDismissR4Report: () -> Unit = {},
    pictureSharpen: Boolean = true,
    pictureFxaa: Boolean = false,
    gameLaunch: GameLaunchState = GameLaunchState.IDLE,
    onPictureSharpenChange: (Boolean) -> Unit = {},
    onPictureFxaaChange: (Boolean) -> Unit = {}
) {
    val context = LocalContext.current
    val layoutDirection = LocalLayoutDirection.current
    val isLandscape = LocalConfiguration.current.orientation == Configuration.ORIENTATION_LANDSCAPE
    val colors = LocalWseColors.current
    val animationsEnabled = rememberWseAnimationsEnabled()

    BackHandler(enabled = selectedTab != LauncherTab.HOME) {
        onSelectTab(LauncherTab.HOME)
    }

    val selectedModule = modulesState.selectedModule
    val resolvedHeroArt = heroArt
        ?: selectedModule?.let { moduleArt[it.modulePath] }
        ?: moduleArt[""]

    val homeState = HomeUiState(
        installFolder = installFolder,
        scanState = scanState,
        selectedModule = selectedModule,
        installStatus = modulesState.selectedInstallStatus,
        heroArt = resolvedHeroArt,
        statusLog = statusLog,
        gameLaunch = gameLaunch
    )

    val advancedState = AdvancedUiState(
        installFolder = installFolder,
        scanState = scanState,
        selectedModule = selectedModule,
        driverState = driverState,
        showFpsOverlay = showFpsOverlay,
        pictureSharpen = pictureSharpen,
        pictureFxaa = pictureFxaa,
        customDriverSharedBuffers = customDriverSharedBuffers,
        strictTso = strictTso,
        recordPgoProfile = recordPgoProfile,
        hasPgoProfile = hasPgoProfile,
        pgoProfileSummary = pgoProfileSummary,
        crashReportText = crashReportText,
        statusLog = statusLog
    )

    val navTabs = LauncherTab.entries
    val navItems = navTabs.map { tab ->
        WseNavItem(
            label = stringResource(tab.labelRes),
            icon = navIconFor(tab)
        )
    }
    val selectedTabIndex = navTabs.indexOf(selectedTab).coerceAtLeast(0)

    val renderRoute: @Composable (
        LauncherTab,
        Dp,
        SharedTransitionScope,
        AnimatedVisibilityScope
    ) -> Unit = { tab, topPadding, sharedScope, animScope ->
        when (tab) {
            LauncherTab.HOME -> HomeScreen(
                state = homeState,
                onChooseFolder = onChooseFolder,
                onChangeModule = { onSelectTab(LauncherTab.MODULES) },
                onShowMissingFiles = onShowMissingFiles,
                onPlay = onPlay,
                topContentPadding = topPadding,
                sharedTransitionScope = sharedScope,
                animatedVisibilityScope = animScope,
                modules = modulesState.modules,
                selectedIndex = modulesState.selectedIndex,
                moduleArt = moduleArt,
                onSelectModule = onSelectModule,
                onOpenSaveManager = onOpenSaveManager,
                onOpenControlsEditor = onOpenControlsEditor
            )
            LauncherTab.MODULES -> ModulesScreen(
                state = modulesState,
                installFolder = installFolder,
                scanState = scanState,
                moduleArt = moduleArt,
                onChooseFolder = onChooseFolder,
                onRescan = onRescan,
                onCancelScan = onCancelScan,
                onSelectModule = onSelectModule,
                onShowMissingFiles = onShowMissingFiles,
                onPlay = onPlay,
                topContentPadding = topPadding,
                sharedTransitionScope = sharedScope,
                animatedVisibilityScope = animScope
            )
            LauncherTab.SETTINGS -> SettingsScreen(
                state = settingsState,
                onQualityPresetChange = onQualityPresetChange,
                onFrameRateCapChange = onFrameRateCapChange,
                onPresentModeChange = onPresentModeChange,
                onMaxTextureSizeChange = onMaxTextureSizeChange,
                onThermalThrottlingChange = onThermalThrottlingChange,
                onLodBiasScalingChange = onLodBiasScalingChange,
                onBaseFontsChange = onBaseFontsChange,
                onUiAspectChange = onUiAspectChange,
                onUiScaleChange = onUiScaleChange,
                onGyroAimChange = onGyroAimChange,
                onPinchZoomChange = onPinchZoomChange,
                onLanguageChange = onLanguageChange,
                topContentPadding = topPadding,
                onUpdateRglConfig = onUpdateRglConfig,
                onResetRglConfig = onResetRglConfig,
                selectedModule = modulesState.selectedModule,
                pictureSharpen = pictureSharpen,
                pictureFxaa = pictureFxaa,
                onPictureSharpenChange = onPictureSharpenChange,
                onPictureFxaaChange = onPictureFxaaChange,
                onOpenControlsEditor = onOpenControlsEditor
            )
            LauncherTab.ADVANCED -> AdvancedScreen(
                state = advancedState,
                onVerifyScripts = onVerifyScripts,
                onSelectDriver = onSelectDriver,
                onImportDriver = onImportDriver,
                onAllowMockFallbackChange = onAllowMockFallbackChange,
                onProbeVulkan = onProbeVulkan,
                onShowFpsOverlayChange = onShowFpsOverlayChange,
                onLaunchSelfTest = onLaunchSelfTest,
                topContentPadding = topPadding,
                r0State = r0State,
                onRunR0Spikes = onRunR0Spikes,
                onDismissR0Report = onDismissR0Report,
                r4State = r4State,
                onRunR4Startup = onRunR4Startup,
                onLaunchRecompVulkan = onLaunchRecompVulkan,
                onR4UseCopyChange = onR4UseCopyChange,
                onClearInstallCache = onClearInstallCache,
                onClearTextureCache = onClearTextureCache,
                onClearSoCache = onClearSoCache,
                onClearShaderCache = onClearShaderCache,
                onClearSaveBackups = onClearSaveBackups,
                onOpenSaveManager = onOpenSaveManager ?: {},
                onCustomDriverSharedBuffersChange = onCustomDriverSharedBuffersChange,
                onStrictTsoChange = onStrictTsoChange,
                onRecordPgoProfileChange = onRecordPgoProfileChange,
                onClearPgoProfile = onClearPgoProfile,
                onClearCrashReport = onClearCrashReport,
                onDismissR4Report = onDismissR4Report,
                onPictureSharpenChange = onPictureSharpenChange,
                onPictureFxaaChange = onPictureFxaaChange
            )
        }
    }

    SharedTransitionLayout(
        modifier = Modifier
            .fillMaxSize()
            .wseBackdrop(colors.accent)
    ) {
        val sharedScope = this
        if (isLandscape) {
            Row(modifier = Modifier.fillMaxSize()) {
                WseNavigationRail(
                    items = navItems,
                    selectedIndex = selectedTabIndex,
                    onSelect = { index -> onSelectTab(navTabs[index]) },
                    windowInsets = WindowInsets.safeDrawing.only(
                        WindowInsetsSides.Vertical + WindowInsetsSides.Start
                    )
                )
                Scaffold(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxHeight(),
                    containerColor = Color.Transparent,
                    contentWindowInsets = WindowInsets.safeDrawing.only(
                        WindowInsetsSides.Vertical + WindowInsetsSides.End
                    )
                ) { innerPadding ->
                    AnimatedContent(
                        targetState = selectedTab,
                        transitionSpec = {
                            wsePageTransition(
                                animationsEnabled = animationsEnabled,
                                forward = targetState.ordinal > initialState.ordinal,
                                vertical = true
                            )
                        },
                        label = "launcher-tab-landscape",
                        modifier = Modifier
                            .fillMaxSize()
                            .padding(
                                start = innerPadding.calculateStartPadding(layoutDirection),
                                end = innerPadding.calculateEndPadding(layoutDirection),
                                bottom = innerPadding.calculateBottomPadding()
                            )
                    ) { tab ->
                        Box(modifier = Modifier.fillMaxSize()) {
                            renderRoute(
                                tab,
                                innerPadding.calculateTopPadding(),
                                sharedScope,
                                this@AnimatedContent
                            )
                        }
                    }
                }
            }
        } else {
            Scaffold(
                containerColor = Color.Transparent,
                contentWindowInsets = WindowInsets.safeDrawing,
                bottomBar = {
                    WseNavigationBar(
                        items = navItems,
                        selectedIndex = selectedTabIndex,
                        onSelect = { index -> onSelectTab(navTabs[index]) },
                        windowInsets = WindowInsets.safeDrawing.only(
                            WindowInsetsSides.Horizontal + WindowInsetsSides.Bottom
                        )
                    )
                }
            ) { innerPadding ->
                AnimatedContent(
                    targetState = selectedTab,
                    transitionSpec = {
                        wsePageTransition(
                            animationsEnabled = animationsEnabled,
                            forward = targetState.ordinal > initialState.ordinal
                        )
                    },
                    label = "launcher-tab-portrait",
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(
                            start = innerPadding.calculateStartPadding(layoutDirection),
                            end = innerPadding.calculateEndPadding(layoutDirection),
                            bottom = innerPadding.calculateBottomPadding()
                        )
                ) { tab ->
                    Box(modifier = Modifier.fillMaxSize()) {
                        renderRoute(
                            tab,
                            innerPadding.calculateTopPadding(),
                            sharedScope,
                            this@AnimatedContent
                        )
                    }
                }
            }
        }
    }
}

private fun navIconFor(tab: LauncherTab): ImageVector = when (tab) {
    LauncherTab.HOME -> NavIcons.Home
    LauncherTab.MODULES -> NavIcons.Modules
    LauncherTab.SETTINGS -> NavIcons.Settings
    LauncherTab.ADVANCED -> NavIcons.Advanced
}

private object NavIcons {
    val Home: ImageVector by lazy {
        ImageVector.Builder(
            name = "Home",
            defaultWidth = 24.dp,
            defaultHeight = 24.dp,
            viewportWidth = 24f,
            viewportHeight = 24f
        ).apply {
            path(fill = SolidColor(Color.White)) {
                moveTo(10f, 20f)
                verticalLineTo(14f)
                horizontalLineTo(14f)
                verticalLineTo(20f)
                horizontalLineTo(19f)
                verticalLineTo(12f)
                horizontalLineTo(22f)
                lineTo(12f, 3f)
                lineTo(2f, 12f)
                horizontalLineTo(5f)
                verticalLineTo(20f)
                close()
            }
        }.build()
    }

    val Modules: ImageVector by lazy {
        ImageVector.Builder(
            name = "Modules",
            defaultWidth = 24.dp,
            defaultHeight = 24.dp,
            viewportWidth = 24f,
            viewportHeight = 24f
        ).apply {
            path(fill = SolidColor(Color.White)) {
                moveTo(3f, 3f)
                horizontalLineTo(10f)
                verticalLineTo(10f)
                horizontalLineTo(3f)
                close()
                moveTo(14f, 3f)
                horizontalLineTo(21f)
                verticalLineTo(10f)
                horizontalLineTo(14f)
                close()
                moveTo(3f, 14f)
                horizontalLineTo(10f)
                verticalLineTo(21f)
                horizontalLineTo(3f)
                close()
                moveTo(14f, 14f)
                horizontalLineTo(21f)
                verticalLineTo(21f)
                horizontalLineTo(14f)
                close()
            }
        }.build()
    }

    val Settings: ImageVector by lazy {
        ImageVector.Builder(
            name = "Settings",
            defaultWidth = 24.dp,
            defaultHeight = 24.dp,
            viewportWidth = 24f,
            viewportHeight = 24f
        ).apply {
            path(fill = SolidColor(Color.White)) {
                moveTo(3f, 5f)
                horizontalLineTo(11f)
                verticalLineTo(7f)
                horizontalLineTo(3f)
                close()
                moveTo(12f, 3f)
                horizontalLineTo(14f)
                verticalLineTo(9f)
                horizontalLineTo(12f)
                close()
                moveTo(15f, 5f)
                horizontalLineTo(21f)
                verticalLineTo(7f)
                horizontalLineTo(15f)
                close()
                moveTo(3f, 11f)
                horizontalLineTo(7f)
                verticalLineTo(13f)
                horizontalLineTo(3f)
                close()
                moveTo(8f, 9f)
                horizontalLineTo(10f)
                verticalLineTo(15f)
                horizontalLineTo(8f)
                close()
                moveTo(11f, 11f)
                horizontalLineTo(21f)
                verticalLineTo(13f)
                horizontalLineTo(11f)
                close()
                moveTo(3f, 17f)
                horizontalLineTo(15f)
                verticalLineTo(19f)
                horizontalLineTo(3f)
                close()
                moveTo(16f, 15f)
                horizontalLineTo(18f)
                verticalLineTo(21f)
                horizontalLineTo(16f)
                close()
                moveTo(19f, 17f)
                horizontalLineTo(21f)
                verticalLineTo(19f)
                horizontalLineTo(19f)
                close()
            }
        }.build()
    }

    val Advanced: ImageVector by lazy {
        ImageVector.Builder(
            name = "Advanced",
            defaultWidth = 24.dp,
            defaultHeight = 24.dp,
            viewportWidth = 24f,
            viewportHeight = 24f
        ).apply {
            path(fill = SolidColor(Color.White)) {
                moveTo(4f, 7f)
                lineTo(9f, 12f)
                lineTo(4f, 17f)
                lineTo(5.5f, 18.5f)
                lineTo(12f, 12f)
                lineTo(5.5f, 5.5f)
                close()
                moveTo(12f, 17f)
                horizontalLineTo(20f)
                verticalLineTo(19f)
                horizontalLineTo(12f)
                close()
            }
        }.build()
    }
}
