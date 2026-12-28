package org.wse2.android.launcher

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.hardware.Sensor
import android.hardware.SensorManager
import android.hardware.display.DisplayManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.RemoteException
import android.provider.DocumentsContract
import android.util.LruCache
import android.view.Display
import androidx.lifecycle.AndroidViewModel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.receiveAsFlow
import org.json.JSONObject
import org.wse2.android.AppLanguage
import org.wse2.android.BuildConfig
import org.wse2.android.R
import org.wse2.android.WseSafBridge
import org.wse2.android.WseVulkanProbeService
import org.wse2.android.launcher.art.CARD_ART_MAX_SIDE
import org.wse2.android.launcher.art.HERO_ART_MAX_SIDE
import org.wse2.android.launcher.art.ModuleArt
import org.wse2.android.launcher.art.decodeModuleArtIntArray
import org.wse2.android.launcher.theme.DefaultSeedColorArgb
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStream
import java.util.Locale
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.ZipInputStream

class LauncherViewModel(application: Application) : AndroidViewModel(application) {

    private data class ArtCacheKey(
        val treeUri: String,
        val moduleDir: String,
        val maxSide: Int
    )

    private data class ScanSnapshot(
        val treeUri: Uri?,
        val folderDisplayName: String?,
        val modules: List<ModuleChoice>,
        val selectedModuleIndex: Int,
        val installStates: Map<String, ModuleInstallStatus>,
        val languages: List<String>,
        val partialLanguages: Set<String>,
        val indexStatsText: String
    )

    private val app: Application = application
    private val executor: ExecutorService = Executors.newSingleThreadExecutor()
    private val settingsExecutor: ExecutorService = Executors.newSingleThreadExecutor()
    // rgl_config.ini changes run on settingsExecutor against `rglOnDisk`, the state last read from
    // or written to the file (executor thread only), so a change made before the file was read
    // never writes defaults over it. The screen updates at once when the file is already read.
    // Declared before `init`, which queues the file's first read.
    private var rglOnDisk: RglConfigState? = null
    @Volatile
    private var rglLoaded = false
    private val mainHandler = Handler(Looper.getMainLooper())
    private val scanGeneration = AtomicLong(0L)
    private val isCleared = AtomicBoolean(false)

    private var probeConnection: ServiceConnection? = null
    private var settingsOpSeq = 0L
    private var settingsNeedsRefresh = false
    private var lastCommittedSettings: PerformanceUiState? = null
    private var preScanSnapshot: ScanSnapshot? = null
    private val artCache = LruCache<ArtCacheKey, ModuleArt>(ART_CACHE_MAX_ENTRIES)
    private val inFlightArtKeys = HashSet<ArtCacheKey>()

    private val _selectedTab = MutableStateFlow(LauncherTab.HOME)
    val selectedTab: StateFlow<LauncherTab> = _selectedTab.asStateFlow()

    private val _installFolder = MutableStateFlow(InstallFolderState())
    val installFolder: StateFlow<InstallFolderState> = _installFolder.asStateFlow()

    private val _scanState = MutableStateFlow(ScanState())
    val scanState: StateFlow<ScanState> = _scanState.asStateFlow()

    private val _modulesState = MutableStateFlow(ModulesUiState())
    val modulesState: StateFlow<ModulesUiState> = _modulesState.asStateFlow()

    private val _scannedLanguages = MutableStateFlow<List<String>>(emptyList())
    val scannedLanguages: StateFlow<List<String>> = _scannedLanguages.asStateFlow()

    private val _settingsState = MutableStateFlow(SettingsUiState())
    val settingsState: StateFlow<SettingsUiState> = _settingsState.asStateFlow()

    private val _driverState = MutableStateFlow(DriverUiState())
    val driverState: StateFlow<DriverUiState> = _driverState.asStateFlow()

    private val _showFpsOverlay = MutableStateFlow(false)
    val showFpsOverlay: StateFlow<Boolean> = _showFpsOverlay.asStateFlow()

    private val _pictureSharpen = MutableStateFlow(true)
    val pictureSharpen: StateFlow<Boolean> = _pictureSharpen.asStateFlow()

    private val _pictureFxaa = MutableStateFlow(false)
    val pictureFxaa: StateFlow<Boolean> = _pictureFxaa.asStateFlow()

    private val _customDriverSharedBuffers = MutableStateFlow(false)
    val customDriverSharedBuffers: StateFlow<Boolean> = _customDriverSharedBuffers.asStateFlow()

    private val _strictTso = MutableStateFlow(false)
    val strictTso: StateFlow<Boolean> = _strictTso.asStateFlow()

    private val _recordPgoProfile = MutableStateFlow(false)
    val recordPgoProfile: StateFlow<Boolean> = _recordPgoProfile.asStateFlow()

    private val _hasPgoProfile = MutableStateFlow(false)
    val hasPgoProfile: StateFlow<Boolean> = _hasPgoProfile.asStateFlow()

    private val _pgoProfileSummary = MutableStateFlow(AppLanguage.getString(application, R.string.common_none))
    val pgoProfileSummary: StateFlow<String> = _pgoProfileSummary.asStateFlow()

    private val _crashReportText = MutableStateFlow<String?>(null)
    val crashReportText: StateFlow<String?> = _crashReportText.asStateFlow()

    private val _saveManagerState = MutableStateFlow(SaveManagerUiState())
    val saveManagerState: StateFlow<SaveManagerUiState> = _saveManagerState.asStateFlow()

    private val _controlsEditorOpen = MutableStateFlow(false)
    val controlsEditorOpen: StateFlow<Boolean> = _controlsEditorOpen.asStateFlow()

    private val _controlsIconRefreshVersion = MutableStateFlow(0)
    val controlsIconRefreshVersion: StateFlow<Int> = _controlsIconRefreshVersion.asStateFlow()

    private var pendingIconButtonId: String? = null

    // After the game crashed with relaxed memory ordering (the default, fastest translation): offer
    // safe mode (strict ordering) once per crash. Some CPUs other than the ones the game was tested
    // on may need it.
    private val _safeModeOffer = MutableStateFlow(false)
    val safeModeOffer: StateFlow<Boolean> = _safeModeOffer.asStateFlow()

    private val _pendingPreparedZip = MutableStateFlow<PendingPreparedZip?>(null)
    val pendingPreparedZip: StateFlow<PendingPreparedZip?> = _pendingPreparedZip.asStateFlow()

    private val _preparedZipStatus = MutableStateFlow<String?>(null)
    val preparedZipStatus: StateFlow<String?> = _preparedZipStatus.asStateFlow()

    private val _availableUpdate = MutableStateFlow<AvailableUpdate?>(null)
    val availableUpdate: StateFlow<AvailableUpdate?> = _availableUpdate.asStateFlow()

    private var pendingExportSlot: SaveSlotEntry? = null
    private var pendingExportCharacter: CharacterFileEntry? = null
    private var pendingLaunchAfterZip = false
    private val _gameLaunch = MutableStateFlow(GameLaunchState.IDLE)
    val gameLaunch: StateFlow<GameLaunchState> = _gameLaunch.asStateFlow()
    private var showReportOnCleanExit = false

    private val _statusLog = MutableStateFlow(AppLanguage.getString(application, R.string.common_ready_period))
    val statusLog: StateFlow<String> = _statusLog.asStateFlow()

    private val _seedColorArgb = MutableStateFlow(DefaultSeedColorArgb)
    val seedColorArgb: StateFlow<Int> = _seedColorArgb.asStateFlow()

    private val _moduleArt = MutableStateFlow<Map<String, ModuleArt>>(emptyMap())
    val moduleArt: StateFlow<Map<String, ModuleArt>> = _moduleArt.asStateFlow()

    private val _heroArt = MutableStateFlow<ModuleArt?>(null)
    val heroArt: StateFlow<ModuleArt?> = _heroArt.asStateFlow()

    private val _r0State = MutableStateFlow(R0UiState())
    val r0State: StateFlow<R0UiState> = _r0State.asStateFlow()

    private val _r4State = MutableStateFlow(R4UiState())
    val r4State: StateFlow<R4UiState> = _r4State.asStateFlow()
    // Shared by every screen of this process: the run outlives the activity (R4ForegroundService).
    private val r4Runner = R4StartupRunner.get(application)
    private val r4Listener: (R4UiState) -> Unit = { s -> if (!isCleared.get()) _r4State.value = s }

    private val _events = Channel<LauncherEvent>(Channel.UNLIMITED)
    val events: Flow<LauncherEvent> = _events.receiveAsFlow()

    private val probeTimeout = Runnable {
        finishProbe(
            "ERROR: Vulkan probe timed out after ${PROBE_TIMEOUT_MS / 1000} s (driver hung); probe process stopped"
        )
    }

    init {
        val sensorManager = app.getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        val hasPhoneGyro = sensorManager?.getDefaultSensor(Sensor.TYPE_GYROSCOPE) != null
        val displayManager = app.getSystemService(Context.DISPLAY_SERVICE) as? DisplayManager
        val maxRefreshHz = maxDisplayRefreshHz(displayManager)
        val initialRates = ALL_FRAME_RATE_VALUES.filter { it == 0 || it <= maxRefreshHz + 1 }
        _settingsState.value = _settingsState.value.copy(
            frameRateValues = initialRates,
            frameRateLabels = initialRates.map { localizedFrameRateLabel(it) },
            presentModeLabels = _settingsState.value.presentModeKeys.map { localizedPresentModeLabel(it) },
            hasPhoneGyro = hasPhoneGyro
        )

        restorePreferences()
        // The phone check runs in this process, so a crash inside it ends the launcher: show what it
        // wrote before the crash as soon as the launcher opens again, not only after another run.
        R0Spikes.crashedRunReport(app)?.let { _r0State.value = R0UiState(report = it) }
        r4Runner.addListener(r4Listener)
        checkForReleaseUpdate()
    }

    fun dismissAvailableUpdate() {
        _availableUpdate.value = null
    }

    private fun checkForReleaseUpdate() {
        if (Build.FINGERPRINT.equals("robolectric", ignoreCase = true)) return
        val currentVersion = BuildConfig.VERSION_NAME
        Thread(
            {
                val update = UpdateChecker.fetchAvailableUpdate(currentVersion)
                if (update != null && !isCleared.get()) {
                    _availableUpdate.value = update
                }
            },
            "wse2-update-check"
        ).apply {
            isDaemon = true
            start()
        }
    }

    override fun onCleared() {
        isCleared.set(true)
        r4Runner.removeListener(r4Listener)
        scanGeneration.incrementAndGet()
        finishProbe(null)
        executor.shutdownNow()
        settingsExecutor.shutdown()
        super.onCleared()
    }

    fun setSeedColor(argb: Int) {
        _seedColorArgb.value = argb
    }

    /**
     * Refreshes cached localized strings held in ViewModel state (which survives Activity.recreate()
     * when the user switches the app language in Settings).
     */
    // The tag the ViewModel's cached strings were built with; null until the first activity
    // asks (the strings built in init already use the current language).
    private var localizedTag: String? = null

    fun refreshLocalizedStrings() {
        val tag = AppLanguage.getTag(app)
        val previous = localizedTag
        localizedTag = tag
        if (previous == null || previous == tag) return
        val currentDriver = _driverState.value
        val modeKey = currentDriver.selectedModeKey
        _driverState.value = currentDriver.copy(
            options = localizedDriverOptions(),
            statusText = computeDriverStatusText(modeKey)
        )
        refreshDiagnostics()
        val currentSettings = _settingsState.value
        _settingsState.value = currentSettings.copy(
            frameRateLabels = currentSettings.frameRateValues.map { localizedFrameRateLabel(it) },
            presentModeLabels = currentSettings.presentModeKeys.map { localizedPresentModeLabel(it) }
        )
        val currentModules = _modulesState.value
        if (currentModules.modules.isEmpty() && !_scanState.value.inProgress) {
            val folderUri = _installFolder.value.treeUri
            if (folderUri == null) {
                _modulesState.value = currentModules.copy(
                    emptyMessage = AppLanguage.getString(app, R.string.modules_empty_default)
                )
            }
        }
    }

    private fun localizedDriverOptions(): List<String> = listOf(
        AppLanguage.getString(app, R.string.driver_option_system),
        AppLanguage.getString(app, R.string.driver_option_turnip),
        AppLanguage.getString(app, R.string.driver_option_panvk)
    )

    private fun localizedFrameRateLabel(hz: Int): String = when (hz) {
        0 -> AppLanguage.getString(app, R.string.settings_framerate_uncapped)
        30 -> AppLanguage.getString(app, R.string.settings_framerate_30_battery)
        else -> AppLanguage.getString(app, R.string.settings_framerate_hz, hz)
    }

    private fun localizedPresentModeLabel(key: String): String = when (key) {
        "fifo" -> AppLanguage.getString(app, R.string.settings_present_fifo)
        "mailbox" -> AppLanguage.getString(app, R.string.settings_present_mailbox)
        "immediate" -> AppLanguage.getString(app, R.string.settings_present_immediate)
        "fifo_relaxed" -> AppLanguage.getString(app, R.string.settings_present_fifo_relaxed)
        else -> key
    }

    fun updateMaxDisplayRefreshHz(maxRefreshHz: Int) {
        val filtered = ALL_FRAME_RATE_VALUES.filter { it == 0 || it <= maxRefreshHz + 1 }
        val current = _settingsState.value
        if (filtered == current.frameRateValues) {
            return
        }
        val labels = filtered.map { localizedFrameRateLabel(it) }
        val committed = lastCommittedSettings
        if (committed != null) {
            val snapped = snapToOffered(committed, filtered, current.languageOptions)
            lastCommittedSettings = snapped
            _settingsState.value = current.copy(
                performance = snapped,
                frameRateValues = filtered,
                frameRateLabels = labels
            )
        } else {
            _settingsState.value = current.copy(
                frameRateValues = filtered,
                frameRateLabels = labels
            )
        }
    }

    fun selectTab(tab: LauncherTab) {
        _selectedTab.value = tab
        if (tab == LauncherTab.ADVANCED) {
            r4Runner.refreshAllStorageSizes()
        }
    }

    fun onFolderPicked(uri: Uri) {
        startScan(
            uri = uri,
            initialDisplayName = quickTreeDisplayName(uri),
            isNewFolderPick = true
        )
    }

    fun rescanSelectedFolder() {
        val folder = _installFolder.value
        val uri = folder.treeUri ?: return
        if (_scanState.value.inProgress) {
            return
        }
        startScan(
            uri = uri,
            initialDisplayName = folder.displayName ?: quickTreeDisplayName(uri),
            isNewFolderPick = false
        )
    }

    fun cancelScan() {
        if (!_scanState.value.inProgress) {
            return
        }
        val restoredGen = scanGeneration.incrementAndGet()
        val snapshot = preScanSnapshot
        preScanSnapshot = null

        if (snapshot != null) {
            _installFolder.value = InstallFolderState(
                treeUri = snapshot.treeUri,
                displayName = snapshot.folderDisplayName
            )
            _scannedLanguages.value = snapshot.languages
            _settingsState.value = _settingsState.value.copy(partialLanguages = snapshot.partialLanguages)
            val emptyMsg = if (snapshot.treeUri == null) {
                AppLanguage.getString(app, R.string.modules_empty_default)
            } else {
                AppLanguage.getString(app, R.string.modules_empty_rescan)
            }
            _modulesState.value = ModulesUiState(
                modules = snapshot.modules,
                selectedIndex = snapshot.selectedModuleIndex,
                installStatuses = snapshot.installStates,
                emptyMessage = emptyMsg
            )
            refreshLanguageOptions()
            _scanState.value = ScanState(
                inProgress = false,
                generation = restoredGen,
                folderLabel = null,
                indexStatsText = snapshot.indexStatsText
            )
        } else {
            _scanState.value = _scanState.value.copy(
                inProgress = false,
                generation = restoredGen,
                folderLabel = null
            )
        }

        _statusLog.value = AppLanguage.getString(app, R.string.vm_status_scan_cancelled)

        val uri = _installFolder.value.treeUri
        val currentModules = _modulesState.value
        if (uri != null) {
            if (currentModules.modules.any {
                    currentModules.installStatuses[it.modulePath]?.state == InstallCheckState.CHECKING
                }
            ) {
                startPendingInstallChecks(uri, restoredGen)
            }
            scheduleArtLoads(uri, restoredGen, currentModules.modules, currentModules.selectedIndex)
        } else {
            _moduleArt.value = emptyMap()
            _heroArt.value = null
            setSeedColor(DefaultSeedColorArgb)
        }
    }

    fun selectModule(position: Int) {
        val current = _modulesState.value
        val uri = _installFolder.value.treeUri
        val gen = _scanState.value.generation
        if (position !in current.modules.indices) {
            _modulesState.value = current.copy(selectedIndex = -1)
            if (uri != null) {
                scheduleHeroFallback(uri, gen)
            } else {
                _heroArt.value = null
                setSeedColor(DefaultSeedColorArgb)
            }
            return
        }
        val mod = current.modules[position]
        prefs().edit().putString(KEY_SELECTED_MODULE, mod.folderName).apply()
        _modulesState.value = current.copy(selectedIndex = position)
        restoreRglConfig(mod.folderName)
        if (uri != null) {
            selectHeroArtForModule(uri, gen, mod.modulePath)
        }
    }

    fun showMissingFiles(module: ModuleChoice, missingFiles: List<String>) {
        _events.trySend(LauncherEvent.ShowMissingFiles(module, missingFiles))
    }

    fun verifySelectedModuleScripts() {
        if (_scanState.value.inProgress) {
            return
        }
        val uri = _installFolder.value.treeUri ?: return
        val mod = _modulesState.value.selectedModule ?: return
        _statusLog.value = "Verifying ${mod.modulePath}/scripts.txt via SafVfs..."
        executor.execute {
            val result = try {
                val bridge = WseSafBridge(app, uri)
                bridge.nativeVerifyModule(mod.modulePath)
            } catch (t: Throwable) {
                "ERROR: ${t.message ?: t.javaClass.simpleName}"
            }
            mainHandler.post {
                if (!isCleared.get()) {
                    _statusLog.value = result
                }
            }
        }
    }

    // Runs on its own thread: translation takes seconds to minutes and must not hold up
    // folder scans on `executor`.
    fun runR0Spikes() {
        if (_r0State.value.running) {
            return
        }
        _r0State.value = R0UiState(running = true)
        val treeUri = _installFolder.value.treeUri
        Thread({
            val report = try {
                R0Spikes.run(app, treeUri)
            } catch (t: Throwable) {
                AppLanguage.getString(app, R.string.vm_error_phone_check_failed, t.message ?: t.javaClass.simpleName)
            }
            mainHandler.post {
                if (!isCleared.get()) {
                    _r0State.value = R0UiState(running = false, report = report)
                }
            }
        }, "wse-r0-spikes").start()
    }

    fun dismissR0Report() {
        _r0State.value = _r0State.value.copy(report = null)
    }

    // Phase 5 R4: translate and start the exe in R4StartupService's own process (R4StartupRunner).
    fun runR4Startup() = r4Runner.start(_installFolder.value.treeUri)

    fun setR4UseCopy(useCopy: Boolean) = r4Runner.setUseCopy(useCopy)

    fun clearInstallCache() = r4Runner.clearInstallCache()

    fun clearTextureCache() = r4Runner.clearTextureCache()

    fun clearSoCache() = r4Runner.clearSoCache()

    fun clearShaderCache() = r4Runner.clearShaderCache()

    fun clearSaveBackups() = r4Runner.clearSaveBackups()

    fun dismissR4Report() = r4Runner.dismissReport()

    // The result notification was tapped (or live R5a/R8 activity returned): open Advanced with the report.
    fun showR4Report(force: Boolean = false) {
        selectTab(LauncherTab.ADVANCED)
        r4Runner.showLastReport(force = force)
    }

    // WSE2's first-run setup turns bOnDemandTextures off on any 64-bit system, so every texture stays
    // loaded (3.5 GB for World of Vasnar, and the phone swaps). Once that setup has run, turn it on,
    // once per module: a player who turns it off afterwards keeps it off. Executor thread only.
    private fun onDemandTexturesOnce(filesDir: File, moduleName: String, cfg: RglConfigState): RglConfigState {
        val key = KEY_ON_DEMAND_DEFAULT_PREFIX + moduleName
        val prefs = prefs()
        if (prefs.getBoolean(key, false)) return cfg
        if (!cfg.ini.get("General", "bFirstRun").equals("false", ignoreCase = true)) return cfg
        var out = cfg
        if (!cfg.useOnDemandTextures) {
            val next = cfg.copy(useOnDemandTextures = true)
            if (!RglConfigStore.saveForModule(filesDir, moduleName, next)) return cfg
            out = next.copy(ini = RglConfigCodec.toIni(next), presetWrites = emptyList())
        }
        prefs.edit().putBoolean(key, true).apply()
        return out
    }

    fun onRecompActivityReturned() {
        _gameLaunch.value = GameLaunchState.IDLE
        r4Runner.refreshAllStorageSizes()
        refreshDiagnostics()
        val mod = activeModuleFolderName()
        settingsExecutor.execute {
            RglConfigStore.captureActiveConfigForModule(app.filesDir, mod)
        }
        restoreRglConfig(mod)
        syncSaveMirrorNow(silentIfUnset = true)
        val reportFile = File(app.filesDir, "recomp/r4/report.txt")
        val tree = _installFolder.value.treeUri
        val recordPgo = _recordPgoProfile.value
        // The game's log (and a recorded speed profile) go to the Warband folder from here: a game
        // quit from its own menu ends its process before the game screen can copy anything.
        Thread({
            RunDiagnostics.appendExitReason(app, reportFile)
            val notes = StringBuilder()
            if (tree != null) {
                notes.append("game log: ").append(GameLog.copyToFolder(app, tree)).append('\n')
                // The speed profile whenever there is one (a release build cannot be read with
                // run-as, and cache rebuilds use it).
                if (recordPgo || UserStorage.pgoProfileFile(app.filesDir).isFile) {
                    notes.append("speed profile: ").append(
                        GameLog.copyProfileToFolder(app, tree)
                    ).append('\n')
                }
            }
            if (notes.isNotEmpty() && reportFile.isFile) {
                try {
                    reportFile.appendText(notes.toString())
                } catch (_: Throwable) {
                }
            }
            // The run's report next to the game log: a release build cannot be read with run-as,
            // and a player can send it from a file manager.
            if (tree != null) {
                GameLog.copyFileToFolder(app, tree, reportFile, GameLog.REPORT_NAME, "no report")
            }
            val text = try {
                reportFile.takeIf { it.isFile }?.readText() ?: ""
            } catch (_: Throwable) {
                ""
            }
            val result = text.lineSequence().lastOrNull { it.startsWith("RESULT ") }?.removePrefix("RESULT ")
            val cleanExit = result != null && (result.startsWith("pass-r5a") || result.startsWith("exit-process 0"))
            mainHandler.post {
                if (showReportOnCleanExit || !cleanExit) showR4Report(force = true)
            }
        }, "wse-run-files").start()
    }

    fun setCustomDriverSharedBuffers(enabled: Boolean) {
        if (_customDriverSharedBuffers.value == enabled) return
        _customDriverSharedBuffers.value = enabled
        prefs().edit().putBoolean(KEY_CUSTOM_DRIVER_SHARED_BUFFERS, enabled).apply()
    }

    fun setStrictTso(enabled: Boolean) {
        if (_strictTso.value == enabled) return
        _strictTso.value = enabled
        prefs().edit().putBoolean(KEY_STRICT_TSO, enabled).apply()
    }

    fun setRecordPgoProfile(enabled: Boolean) {
        if (_recordPgoProfile.value == enabled) return
        _recordPgoProfile.value = enabled
        prefs().edit().putBoolean(KEY_RECORD_PGO_PROFILE, enabled).apply()
    }

    // Reads the speed profile and the crash report off the main thread (this runs at every start).
    fun refreshDiagnostics() {
        settingsExecutor.execute {
            val pgoFile = UserStorage.pgoProfileFile(app.filesDir)
            _hasPgoProfile.value = pgoFile.isFile
            _pgoProfileSummary.value = if (pgoFile.isFile) {
                val fns = runCatching {
                    pgoFile.useLines { lines -> lines.count { it.isNotBlank() && !it.startsWith("#") } }
                }.getOrDefault(0)
                AppLanguage.getString(app, R.string.vm_pgo_summary_active, fns, pgoFile.length() / 1024)
            } else {
                AppLanguage.getString(app, R.string.common_none)
            }
            val crashFile = UserStorage.crashReportFile(app.filesDir)
            val crashText = if (crashFile.isFile) {
                runCatching { crashFile.readText().take(8192) }.getOrNull()?.takeIf { it.isNotBlank() }
            } else {
                null
            }
            _crashReportText.value = crashText
            val crashStamp = if (crashFile.isFile) crashFile.lastModified() else 0L
            _safeModeOffer.value = crashStamp != 0L && !_strictTso.value &&
                crashText?.contains("host signal") == true &&
                prefs().getLong(KEY_SAFE_MODE_OFFERED_FOR, 0L) != crashStamp
        }
    }

    fun acceptSafeMode() {
        markSafeModeOffered()
        setStrictTso(true)
        _events.trySend(LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_safe_mode_on)))
    }

    fun declineSafeMode() = markSafeModeOffered()

    private fun markSafeModeOffered() {
        val crashFile = UserStorage.crashReportFile(getApplication<Application>().filesDir)
        prefs().edit().putLong(KEY_SAFE_MODE_OFFERED_FOR, crashFile.lastModified()).apply()
        _safeModeOffer.value = false
    }

    fun clearPgoProfile() {
        val f = UserStorage.pgoProfileFile(getApplication<Application>().filesDir)
        if (f.exists()) f.delete()
        refreshDiagnostics()
        _events.trySend(LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_pgo_cleared)))
    }

    fun clearCrashReport() {
        val f = UserStorage.crashReportFile(getApplication<Application>().filesDir)
        if (f.exists()) f.delete()
        refreshDiagnostics()
        _events.trySend(LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_crash_cleared)))
    }

    // ---- P14.3 Save Manager & Auto-Sync SAF Save Mirror ----

    fun openSaveManager() {
        val mod = _modulesState.value.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        val mirrorLabel = prefs().getString(KEY_SAVE_MIRROR_LABEL, null)
        _saveManagerState.value = SaveManagerUiState(
            visible = true,
            moduleName = mod,
            saves = emptyList(),
            mirrorFolderLabel = mirrorLabel,
            statusMessage = AppLanguage.getString(app, R.string.saves_status_loading)
        )
        refreshSaveManager(statusMessage = null)
    }

    fun dismissSaveManager() {
        _saveManagerState.value = _saveManagerState.value.copy(visible = false, statusMessage = null)
    }

    // ---- Home-screen Controls Editor & External Button Image Picker ----

    fun openControlsEditor() {
        _controlsEditorOpen.value = true
    }

    fun dismissControlsEditor() {
        _controlsEditorOpen.value = false
    }

    fun requestPickButtonIcon(buttonId: String) {
        pendingIconButtonId = buttonId
        _events.trySend(LauncherEvent.PickButtonIconRequested(buttonId))
    }

    fun onButtonIconPicked(uri: Uri) {
        val buttonId = pendingIconButtonId ?: return
        pendingIconButtonId = null
        val mod = activeModuleFolderName()
        executor.execute {
            val ok = ModuleProfileStore.importButtonIcon(app.contentResolver, uri, app.filesDir, mod, buttonId)
            mainHandler.post {
                if (!isCleared.get()) {
                    if (ok) {
                        _controlsIconRefreshVersion.value = _controlsIconRefreshVersion.value + 1
                    } else {
                        _events.trySend(
                            LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_image_load_failed))
                        )
                    }
                }
            }
        }
    }

    fun refreshSaveManager(statusMessage: String? = null) {
        val mod = _modulesState.value.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        val mirrorLabel = prefs().getString(KEY_SAVE_MIRROR_LABEL, null)
        executor.execute {
            val saves = SaveManager.listSaves(app.filesDir, mod)
            val characters = SaveManager.listCharacters(app.filesDir)
            mainHandler.post {
                if (!isCleared.get()) {
                    _saveManagerState.value = _saveManagerState.value.copy(
                        moduleName = mod,
                        saves = saves,
                        characters = characters,
                        mirrorFolderLabel = mirrorLabel,
                        statusMessage = statusMessage
                    )
                }
            }
        }
    }

    fun requestImportSave() {
        _events.trySend(LauncherEvent.ImportSaveRequested)
    }

    fun requestExportSave(slot: SaveSlotEntry) {
        pendingExportSlot = slot
        _events.trySend(LauncherEvent.ExportSaveRequested(slot))
    }

    fun requestPickSaveMirror() {
        _events.trySend(LauncherEvent.PickSaveMirrorRequested)
    }

    fun onImportSavePicked(uri: Uri) {
        val mod = _saveManagerState.value.moduleName.ifBlank { "Native" }
        executor.execute {
            val slotName = SaveManager.importSlot(SaveManager.listSaves(app.filesDir, mod))
            val (_, msg) = SaveManager.importSaveFromUri(app, uri, app.filesDir, mod, slotName)
            r4Runner.refreshAllStorageSizes()
            refreshSaveManager(statusMessage = msg)
        }
    }

    fun onExportSavePicked(uri: Uri) {
        val slot = pendingExportSlot ?: return
        pendingExportSlot = null
        executor.execute {
            val (_, msg) = SaveManager.exportSaveToUri(app, slot.file, uri)
            refreshSaveManager(statusMessage = msg)
        }
    }

    fun requestImportCharacter() {
        _events.trySend(LauncherEvent.ImportCharacterRequested)
    }

    fun requestExportCharacter(character: CharacterFileEntry) {
        pendingExportCharacter = character
        _events.trySend(LauncherEvent.ExportCharacterRequested(character))
    }

    fun onImportCharacterPicked(uri: Uri) {
        executor.execute {
            val (_, msg) = SaveManager.importCharacterFromUri(app, uri, app.filesDir)
            refreshSaveManager(statusMessage = msg)
        }
    }

    fun onExportCharacterPicked(uri: Uri) {
        val character = pendingExportCharacter ?: return
        pendingExportCharacter = null
        executor.execute {
            val (_, msg) = SaveManager.exportCharacterToUri(app, character.file, uri)
            refreshSaveManager(statusMessage = msg)
        }
    }

    fun openCharacterEditor(character: CharacterFileEntry) {
        executor.execute {
            val (doc, err) = SaveManager.readCharacterDocument(app, character.file)
            mainHandler.post {
                if (isCleared.get()) return@post
                if (doc != null) {
                    _saveManagerState.value = _saveManagerState.value.copy(
                        editingCharacter = CharacterEditorState(character, doc)
                    )
                } else {
                    _saveManagerState.value = _saveManagerState.value.copy(
                        statusMessage = err ?: AppLanguage.getString(app, R.string.chars_err_file_missing)
                    )
                }
            }
        }
    }

    fun dismissCharacterEditor() {
        _saveManagerState.value = _saveManagerState.value.copy(editingCharacter = null)
    }

    fun saveCharacterEdits(updatedValues: Map<Int, String>) {
        val editing = _saveManagerState.value.editingCharacter ?: return
        executor.execute {
            val (ok, msg) = SaveManager.saveCharacterDocument(app, editing.entry.file, editing.document, updatedValues)
            mainHandler.post {
                if (!isCleared.get()) {
                    if (ok && _saveManagerState.value.editingCharacter === editing) {
                        _saveManagerState.value = _saveManagerState.value.copy(editingCharacter = null)
                    } else if (!ok) {
                        _saveManagerState.value = _saveManagerState.value.copy(statusMessage = msg)
                    }
                }
            }
            if (ok) refreshSaveManager(statusMessage = msg)
        }
    }

    fun onSaveMirrorPicked(uri: Uri) {
        val label = quickTreeDisplayName(uri)
        if (prefs().getString(KEY_SAVE_MIRROR_URI, null) != uri.toString()) {
            SaveManager.resetMirrorSyncState(app)  // a new folder gets every save
        }
        prefs().edit()
            .putString(KEY_SAVE_MIRROR_URI, uri.toString())
            .putString(KEY_SAVE_MIRROR_LABEL, label)
            .apply()
        _saveManagerState.value = _saveManagerState.value.copy(
            mirrorFolderLabel = label,
            statusMessage = AppLanguage.getString(app, R.string.saves_status_syncing, label)
        )
        syncSaveMirrorNow(silentIfUnset = false)
    }

    fun clearSaveMirror() {
        prefs().edit()
            .remove(KEY_SAVE_MIRROR_URI)
            .remove(KEY_SAVE_MIRROR_LABEL)
            .apply()
        SaveManager.resetMirrorSyncState(app)
        refreshSaveManager(statusMessage = AppLanguage.getString(app, R.string.saves_status_mirror_off))
    }

    fun syncSaveMirrorNow(silentIfUnset: Boolean = false) {
        val raw = prefs().getString(KEY_SAVE_MIRROR_URI, null)
        if (raw.isNullOrBlank()) {
            if (!silentIfUnset) {
                refreshSaveManager(statusMessage = AppLanguage.getString(app, R.string.saves_status_pick_mirror_first))
            }
            return
        }
        val uri = Uri.parse(raw)
        executor.execute {
            val (_, msg) = try {
                SaveManager.syncSavesToMirror(app, app.filesDir, uri)
            } catch (t: Throwable) {
                0 to AppLanguage.getString(
                    app,
                    R.string.saves_status_mirror_sync_failed,
                    t.message ?: t.javaClass.simpleName
                )
            }
            if (!silentIfUnset || _saveManagerState.value.visible) {
                refreshSaveManager(statusMessage = msg)
            }
        }
    }

    fun restoreSaveBackup(slot: SaveSlotEntry, backup: SaveBackupEntry) {
        executor.execute {
            val (_, msg) = SaveManager.restoreBackup(backup.file, slot.file, app)
            r4Runner.refreshAllStorageSizes()
            refreshSaveManager(statusMessage = msg)
        }
    }

    fun deleteSaveSlot(slot: SaveSlotEntry) {
        executor.execute {
            // The save becomes its newest backup, so "Restore backup" can still bring it back.
            val ok = SaveManager.deleteSlotKeepingBackup(slot.file)
            r4Runner.refreshAllStorageSizes()
            refreshSaveManager(
                statusMessage = if (ok) {
                    AppLanguage.getString(app, R.string.saves_status_deleted_kept, slot.fileName)
                } else {
                    AppLanguage.getString(app, R.string.saves_status_delete_failed, slot.fileName)
                }
            )
        }
    }

    // ---- P14.6 Confirmed SHA-256 PC Zip Import ----

    fun confirmPreparedZipImport() {
        val zip = _pendingPreparedZip.value ?: return
        val treeUri = _installFolder.value.treeUri ?: return
        _pendingPreparedZip.value = null
        _preparedZipStatus.value = AppLanguage.getString(app, R.string.zip_status_verifying, zip.fileName)
        r4Runner.importConfirmedPreparedZip(
            treeUri = treeUri,
            zip = zip,
            onProgress = { msg ->
                if (!isCleared.get()) {
                    _preparedZipStatus.value = msg
                    _statusLog.value = msg
                }
            },
            onDone = { res ->
                if (isCleared.get()) return@importConfirmedPreparedZip
                _preparedZipStatus.value = null
                val shouldLaunch = pendingLaunchAfterZip
                pendingLaunchAfterZip = false
                if (res.ok) {
                    refreshDiagnostics()
                    val summary = AppLanguage.getString(
                        app,
                        R.string.zip_status_done,
                        res.partsImported,
                        res.texturesImported
                    )
                    _statusLog.value = summary
                    _events.trySend(LauncherEvent.ShowToast(summary))
                    if (shouldLaunch) {
                        launchRecompVulkanInternal(treeUri)
                    } else {
                        _gameLaunch.value = GameLaunchState.IDLE
                    }
                } else {
                    _gameLaunch.value = GameLaunchState.IDLE
                    _statusLog.value = res.error
                    _events.trySend(LauncherEvent.ShowToast(res.error))
                }
            }
        )
    }

    fun declinePreparedZipImport() {
        val zip = _pendingPreparedZip.value ?: return
        _pendingPreparedZip.value = null
        r4Runner.declinePreparedZip(zip)
        val shouldLaunch = pendingLaunchAfterZip
        pendingLaunchAfterZip = false
        val treeUri = _installFolder.value.treeUri
        if (shouldLaunch && treeUri != null) {
            launchRecompVulkanInternal(treeUri)
        } else {
            _gameLaunch.value = GameLaunchState.IDLE
        }
    }

    // Phase 5 R5a/R8: launch the translated game on screen with Vulkan using the selected GPU driver.
    fun launchRecompVulkan(fromAdvanced: Boolean = true) {
        if (_r4State.value.running || _r0State.value.running || _preparedZipStatus.value != null) return
        if (_scanState.value.inProgress) return  // the module to start is not known yet
        val treeUri = _installFolder.value.treeUri
        if (treeUri == null) {
            _events.trySend(
                LauncherEvent.ShowWarbandFilesNotFound(AppLanguage.getString(app, R.string.vm_error_no_folder_selected))
            )
            return
        }
        R4Native.loadError?.let { err ->
            _events.trySend(
                LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_app_load_failed, err))
            )
            return
        }
        val driver = _driverState.value
        val mode = driver.selectedModeKey
        val icdPath = if (mode == "system") {
            ""
        } else {
            prefs().getString(KEY_DRIVER_PATH_PREFIX + mode, "") ?: ""
        }
        if (mode != "system" && icdPath.isEmpty()) {
            val driverLabel = localizedDriverOptions().getOrElse(driver.selectedIndex) {
                driver.options[driver.selectedIndex]
            }
            _events.trySend(
                LauncherEvent.ShowToast(
                    AppLanguage.getString(app, R.string.vm_toast_import_driver_first, driverLabel)
                )
            )
            return
        }
        if (_gameLaunch.value != GameLaunchState.IDLE) return
        _gameLaunch.value = GameLaunchState.STARTING
        showReportOnCleanExit = fromAdvanced
        // P14.6: check for an unconfirmed PC-prepared zip before launching so the player confirms
        // and verifies its SHA-256 manifest explicitly. On its own thread:
        // on `executor`, Play waited for the folder scan, every module's check and its art.
        Thread({
            val pending = r4Runner.findPendingPreparedZip(treeUri)
            mainHandler.post {
                if (isCleared.get()) return@post
                if (pending != null) {
                    pendingLaunchAfterZip = true
                    _pendingPreparedZip.value = pending
                } else {
                    launchRecompVulkanInternal(treeUri)
                }
            }
        }, "wse-zip-check").start()
    }

    private fun launchRecompVulkanInternal(treeUri: Uri) {
        val driver = _driverState.value
        val mode = driver.selectedModeKey
        val icdPath = if (mode == "system") "" else (prefs().getString(KEY_DRIVER_PATH_PREFIX + mode, "") ?: "")
        val moduleName = _modulesState.value.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        val maxTex = _settingsState.value.performance?.maxTextureSize ?: 0
        val capHz = _settingsState.value.performance?.frameRateCapHz ?: 60
        val targetFps = if (capHz <= 0) 120 else capHz.coerceIn(30, 120)
        val shaderCache = File(app.cacheDir, "mesa_shader_cache").apply { mkdirs() }
        val nativeLibDir = app.applicationInfo.nativeLibraryDir ?: ""
        val modPic = ModuleProfileStore.loadPicturePrefs(
            app.filesDir,
            moduleName,
            ModulePicturePrefs(
                sharpen = _pictureSharpen.value,
                fxaa = _pictureFxaa.value,
                targetFps = targetFps
            )
        )
        _statusLog.value = AppLanguage.getString(app, R.string.vm_status_getting_ready_play, moduleName)
        // Serialize module rgl_config.ini activation on settingsExecutor so any in-flight
        // Settings save finishes before we copy the module's config to WSE2's active slot.
        settingsExecutor.execute {
            RglConfigStore.activateModuleConfig(app.filesDir, moduleName, defaultTaskThreads())
            mainHandler.post {
                if (isCleared.get()) return@post
                val accepted = r4Runner.prepareForLiveVulkan(treeUri) { copyDir, workDir, jobs ->
                    if (!isCleared.get()) {
                        _gameLaunch.value = GameLaunchState.GAME_OPEN
                        _events.trySend(
                            LauncherEvent.LaunchRecompVulkan(
                                treeUri = treeUri.toString(),
                                copyDir = copyDir,
                                workDir = workDir,
                                moduleName = moduleName,
                                jobs = jobs,
                                driverMode = mode,
                                customIcdPath = icdPath,
                                nativeLibDir = nativeLibDir,
                                shaderCacheDir = shaderCache.absolutePath,
                                maxTextureSize = maxTex,
                                sharpness = modPic.sharpnessValue,
                                fxaa = modPic.fxaa,
                                // Never set by the user: on for Turnip, off for PanVK (on the
                                // reference Mali-G68 PanVK drew grey static with it, 2026-11-22).
                                customDriverSharedBuffers = if (prefs().contains(KEY_CUSTOM_DRIVER_SHARED_BUFFERS)) {
                                    _customDriverSharedBuffers.value
                                } else {
                                    mode == "turnip"
                                },
                                targetFps = modPic.targetFps,
                                strictTso = _strictTso.value,
                                recordPgoProfile = _recordPgoProfile.value,
                                showFpsOverlay = _showFpsOverlay.value
                            )
                        )
                    }
                }
                if (!accepted) _gameLaunch.value = GameLaunchState.IDLE  // a run is already going
            }
        }
    }

    fun selectDriver(index: Int) {
        val current = _driverState.value
        val clamped = index.coerceIn(0, current.modeKeys.lastIndex)
        if (clamped == current.selectedIndex) {
            return
        }
        val modeKey = current.modeKeys[clamped]
        prefs().edit().putString(KEY_GPU_DRIVER, modeKey).apply()
        if (!prefs().contains(KEY_CUSTOM_DRIVER_SHARED_BUFFERS)) {
            _customDriverSharedBuffers.value = modeKey == "turnip"
        }
        _driverState.value = current.copy(
            selectedIndex = clamped,
            statusText = computeDriverStatusText(modeKey)
        )
    }

    fun setAllowMockFallback(allow: Boolean) {
        _driverState.value = _driverState.value.copy(allowMockFallback = allow)
    }

    fun importDriverPackage(uri: Uri) {
        val selectedMode = _driverState.value.selectedModeKey
        _statusLog.value = AppLanguage.getString(app, R.string.vm_status_importing_driver)
        executor.execute {
            val result = try {
                stageDriverPackage(uri, selectedMode)
            } catch (e: Throwable) {  // also an OutOfMemoryError
                "ERROR: ${e.message ?: e.javaClass.simpleName}"
            }
            mainHandler.post {
                if (!isCleared.get()) {
                    applyDriverImportResult(result)
                }
            }
        }
    }

    // Runs the probe in WseVulkanProbeService (separate ":vkprobe" process), so a
    // crashing driver cannot take the launcher down. One probe at a time.
    fun probeVulkanDriver() {
        if (probeConnection != null) {
            return
        }
        val driver = _driverState.value
        val mode = driver.selectedModeKey
        val driverLabel = driver.options[driver.selectedIndex.coerceIn(0, driver.options.lastIndex)]
        val icdPath = if (mode == "system") {
            ""
        } else {
            prefs().getString(KEY_DRIVER_PATH_PREFIX + mode, "") ?: ""
        }
        val shaderCache = File(app.cacheDir, "mesa_shader_cache")
        shaderCache.mkdirs()
        val args = Bundle().apply {
            putString(WseVulkanProbeService.KEY_MODE, mode)
            putString(WseVulkanProbeService.KEY_ICD_PATH, icdPath)
            putString(
                WseVulkanProbeService.KEY_NATIVE_LIB_DIR,
                app.applicationInfo.nativeLibraryDir ?: ""
            )
            putString(WseVulkanProbeService.KEY_SHADER_CACHE_DIR, shaderCache.absolutePath)
            putBoolean(WseVulkanProbeService.KEY_ALLOW_MOCK, driver.allowMockFallback)
        }

        val replies = Messenger(object : Handler(Looper.getMainLooper()) {
            override fun handleMessage(msg: Message) {
                if (msg.what == WseVulkanProbeService.MSG_RESULT) {
                    finishProbe(
                        msg.data.getString(WseVulkanProbeService.KEY_RESULT)
                            ?: "ERROR: empty probe result"
                    )
                } else {
                    super.handleMessage(msg)
                }
            }
        })
        val connection = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                val request = Message.obtain(null, WseVulkanProbeService.MSG_PROBE).apply {
                    data = args
                    replyTo = replies
                }
                try {
                    Messenger(service).send(request)
                } catch (_: RemoteException) {
                    finishProbe("ERROR: Vulkan probe process died before the request was sent")
                }
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                finishProbe(
                    "ERROR: the $driverLabel driver crashed the probe process " +
                        "(native fault while loading or initializing it); the launcher is unaffected"
                )
            }

            override fun onBindingDied(name: ComponentName?) {
                onServiceDisconnected(name)
            }
        }

        _statusLog.value = "Probing $driverLabel Vulkan driver in an isolated process..."
        _driverState.value = _driverState.value.copy(isProbeInProgress = true)
        probeConnection = connection
        val bound = app.bindService(
            Intent(app, WseVulkanProbeService::class.java),
            connection,
            Context.BIND_AUTO_CREATE
        )
        if (!bound) {
            finishProbe("ERROR: cannot start the Vulkan probe service")
            return
        }
        mainHandler.postDelayed(probeTimeout, PROBE_TIMEOUT_MS)
    }

    fun setShowFpsOverlay(enabled: Boolean) {
        if (_showFpsOverlay.value == enabled) {
            return
        }
        prefs().edit().putBoolean(KEY_SHOW_FPS_OVERLAY, enabled).apply()
        _showFpsOverlay.value = enabled
    }

    fun onPlayClicked() {
        if (_gameLaunch.value != GameLaunchState.IDLE || _scanState.value.inProgress) {
            return
        }
        val treeUri = _installFolder.value.treeUri
        val currentMod = _modulesState.value.selectedModule
        if (treeUri == null || currentMod == null) {
            val why = if (treeUri == null) {
                AppLanguage.getString(app, R.string.vm_error_no_folder_selected)
            } else {
                AppLanguage.getString(app, R.string.vm_error_no_modules_in_folder)
            }
            _events.trySend(LauncherEvent.ShowWarbandFilesNotFound(why))
            return
        }
        val checkStatus = _modulesState.value.installStatuses[currentMod.modulePath]
        if (checkStatus?.state == InstallCheckState.MISSING) {
            _events.trySend(LauncherEvent.ShowMissingFiles(currentMod, checkStatus.missingFiles))
            return
        }
        if (checkStatus?.state != InstallCheckState.READY) {
            return
        }
        // P14.1: Home Play launches the real translated WSE2 game (`RecompGameActivity` in `:recomp`).
        launchRecompVulkan(fromAdvanced = false)
    }

    fun onLaunchSelfTestClicked() {
        val selectedMod = _modulesState.value.selectedModule?.folderName ?: "Native"
        _events.trySend(
            LauncherEvent.LaunchGame(
                runModule = false,
                treeUri = _installFolder.value.treeUri?.toString() ?: "",
                moduleName = selectedMod,
                gpuDriver = _driverState.value.selectedModeKey,
                showFpsOverlay = false
            )
        )
    }

    fun setQualityPreset(presetKey: String) {
        val prev = lastCommittedSettings ?: return
        if (presetKey !in QUALITY_PRESET_KEYS || presetKey == prev.qualityPresetKey) {
            return
        }
        val next = prev.copy(qualityPresetKey = presetKey)
        commitSettingsChange(
            nextState = next,
            choicesJson = JSONObject().put("quality_preset", presetKey).toString(),
            refreshGraphics = presetKey != QUALITY_PRESET_CUSTOM
        )
        if (presetKey != QUALITY_PRESET_CUSTOM) {
            updateRglConfig { it.withQualityPreset(presetKey) }
        }
    }

    fun setFrameRateCap(capHz: Int) {
        val prev = lastCommittedSettings ?: return
        val allowed = _settingsState.value.frameRateValues
        val mirroredFps = if (capHz <= 0) 240 else capHz.coerceIn(30, 240)
        // The in-game menu can have changed the game's own limit since: the same cap then sets it back.
        val rgl = _settingsState.value
        val limitMatches = !rgl.rglConfigReady || rgl.rglConfig.maxFramerate == mirroredFps
        if (capHz !in allowed || (capHz == prev.frameRateCapHz && limitMatches)) {
            return
        }
        val next = prev.copy(
            qualityPresetKey = QUALITY_PRESET_CUSTOM,
            frameRateCapHz = capHz
        )
        val json = JSONObject()
            .put("frame_rate_cap", frameRateCapKey(capHz))
            .put("quality_preset", QUALITY_PRESET_CUSTOM)
            .toString()
        commitSettingsChange(next, json, refreshGraphics = false)
        updateRglConfig { it.copy(maxFramerate = mirroredFps) }
        val targetFps = if (capHz <= 0) 120 else capHz.coerceIn(30, 120)
        syncSelectedModulePicture { it.copy(targetFps = targetFps) }
    }

    // A module whose picture settings were changed in the in-game drawer keeps its own copy
    // (`ModuleProfileStore`), which the next launch uses. A change made here is the player's
    // latest choice for the selected module, so it goes into that copy too; otherwise the
    // launcher's Picture settings would silently stop working for that module.
    private fun syncSelectedModulePicture(update: (ModulePicturePrefs) -> ModulePicturePrefs) {
        val mod = _modulesState.value.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        val filesDir = app.filesDir
        executor.execute {
            if (!ModuleProfileStore.hasPicturePrefs(filesDir, mod)) return@execute
            val current = ModuleProfileStore.loadPicturePrefs(filesDir, mod)
            ModuleProfileStore.savePicturePrefs(filesDir, mod, update(current))
        }
    }

    fun setPresentMode(presentModeKey: String) {
        val prev = lastCommittedSettings ?: return
        if (presentModeKey !in PRESENT_MODE_KEYS || presentModeKey == prev.presentModeKey) {
            return
        }
        val next = prev.copy(
            qualityPresetKey = QUALITY_PRESET_CUSTOM,
            presentModeKey = presentModeKey
        )
        val json = JSONObject()
            .put("present_mode", presentModeKey)
            .put("quality_preset", QUALITY_PRESET_CUSTOM)
            .toString()
        commitSettingsChange(next, json, refreshGraphics = false)
        val vsync = presentModeKey == "fifo" || presentModeKey == "fifo_relaxed"
        updateRglConfig { it.copy(forceVsync = vsync) }
    }

    fun setMaxTextureSize(maxTextureSize: Int) {
        val prev = lastCommittedSettings ?: return
        if (maxTextureSize !in TEXTURE_SIZE_VALUES || maxTextureSize == prev.maxTextureSize) {
            return
        }
        val next = prev.copy(
            qualityPresetKey = QUALITY_PRESET_CUSTOM,
            maxTextureSize = maxTextureSize
        )
        val json = JSONObject()
            .put("max_texture_size", maxTextureSize.toString())
            .put("quality_preset", QUALITY_PRESET_CUSTOM)
            .toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setThermalThrottling(enabled: Boolean) {
        val prev = lastCommittedSettings ?: return
        if (enabled == prev.thermalThrottlingEnabled) {
            return
        }
        val next = prev.copy(
            qualityPresetKey = QUALITY_PRESET_CUSTOM,
            thermalThrottlingEnabled = enabled
        )
        val json = JSONObject()
            .put("thermal_throttling_enabled", enabled.toString())
            .put("quality_preset", QUALITY_PRESET_CUSTOM)
            .toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setLodBiasScaling(enabled: Boolean) {
        val prev = lastCommittedSettings ?: return
        if (enabled == prev.lodBiasScalingEnabled) {
            return
        }
        val next = prev.copy(
            qualityPresetKey = QUALITY_PRESET_CUSTOM,
            lodBiasScalingEnabled = enabled
        )
        val json = JSONObject()
            .put("lod_bias_scaling_enabled", enabled.toString())
            .put("quality_preset", QUALITY_PRESET_CUSTOM)
            .toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setBaseFonts(enabled: Boolean) {
        val prev = lastCommittedSettings ?: return
        if (enabled == prev.baseFontsEnabled) {
            return
        }
        val next = prev.copy(baseFontsEnabled = enabled)
        val json = JSONObject().put("base_fonts_enabled", enabled.toString()).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setUiAspect(uiAspectKey: String) {
        val prev = lastCommittedSettings ?: return
        if (uiAspectKey !in UI_ASPECT_KEYS || uiAspectKey == prev.uiAspectKey) {
            return
        }
        val next = prev.copy(uiAspectKey = uiAspectKey)
        val json = JSONObject().put("ui_aspect", uiAspectKey).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setUiScalePercent(percent: Int) {
        val prev = lastCommittedSettings ?: return
        val snapped = snapPercent(percent, UI_SCALE_MIN, UI_SCALE_MAX)
        if (snapped == prev.uiScalePercent) {
            return
        }
        val next = prev.copy(uiScalePercent = snapped)
        val json = JSONObject().put("ui_scale", formatScaleDecimal(snapped)).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setGyroAim(enabled: Boolean) {
        val prev = lastCommittedSettings ?: return
        if (enabled == prev.gyroAimEnabled) {
            return
        }
        val next = prev.copy(gyroAimEnabled = enabled)
        val json = JSONObject().put("gyro_aim_enabled", enabled.toString()).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
        // Mirror into the live `:recomp` controls store so the toggle takes effect in-game.
        app.getSharedPreferences("wse2_r6_prefs", Context.MODE_PRIVATE)
            .edit()
            .putBoolean("gyroEnabled", enabled)
            .apply()
        val mod = _modulesState.value.selectedModule?.folderName?.ifBlank { "Native" } ?: "Native"
        val filesDir = app.filesDir
        executor.execute {
            // Only a module that has its own controls file gets it updated: without one, the game
            // falls back to `wse2_r6_prefs` (written above), and creating the file here would
            // replace the player's other controls with defaults.
            val none = ModuleControlsPrefs()
            val current = ModuleProfileStore.loadControlsPrefs(filesDir, mod, none)
            if (current !== none) {
                ModuleProfileStore.saveControlsPrefs(filesDir, mod, current.copy(gyroEnabled = enabled))
            }
        }
    }

    fun setPinchZoom(enabled: Boolean) {
        val prev = lastCommittedSettings ?: return
        if (enabled == prev.pinchZoomEnabled) {
            return
        }
        val next = prev.copy(pinchZoomEnabled = enabled)
        val json = JSONObject().put("pinch_zoom_enabled", enabled.toString()).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    fun setLanguage(language: String) {
        val prev = lastCommittedSettings ?: return
        if (language !in _settingsState.value.languageOptions || language == prev.language) {
            return
        }
        val next = prev.copy(language = language)
        val json = JSONObject().put("language", language).toString()
        commitSettingsChange(next, json, refreshGraphics = false)
    }

    private fun activeModuleFolderName(): String =
        _modulesState.value.selectedModule?.folderName?.ifBlank { null }
            ?: prefs().getString(KEY_SELECTED_MODULE, null)?.ifBlank { null }
            ?: "Native"

    fun updateRglConfig(transform: (RglConfigState) -> RglConfigState) {
        if (rglLoaded) {
            val current = _settingsState.value
            _settingsState.value = current.copy(rglConfig = transform(current.rglConfig))
        }
        val filesDir = app.filesDir
        val mod = activeModuleFolderName()
        settingsExecutor.execute {
            val base = rglOnDisk ?: RglConfigStore.loadForModule(filesDir, mod).first
            val updated = transform(base)
            if (updated == base) return@execute
            writeRglConfig(
                filesDir,
                mod,
                updated,
                okToast = null,
                failToast = AppLanguage.getString(app, R.string.vm_toast_game_settings_save_failed)
            )
        }
    }

    fun resetRglConfigToDefaults() {
        val filesDir = app.filesDir
        val mod = activeModuleFolderName()
        settingsExecutor.execute {
            // WSE2 writes its own defaults when the file is missing; the old file is kept aside.
            val ok = RglConfigStore.resetForModule(filesDir, mod)
            if (ok) rglOnDisk = null
            mainHandler.post {
                if (isCleared.get()) return@post
                if (ok) {
                    _settingsState.value = _settingsState.value.copy(
                        rglConfig = RglConfigState(),
                        rglConfigReady = false
                    )
                }
                _events.trySend(
                    LauncherEvent.ShowToast(
                        if (ok) AppLanguage.getString(app, R.string.vm_toast_game_settings_reset_ok, mod)
                        else AppLanguage.getString(app, R.string.vm_toast_game_settings_reset_failed)
                    )
                )
            }
        }
    }

    // Executor thread only.
    private fun writeRglConfig(
        filesDir: File,
        moduleName: String,
        next: RglConfigState,
        okToast: String?,
        failToast: String
    ) {
        val saved = RglConfigStore.saveForModule(filesDir, moduleName, next)
        if (saved) rglOnDisk = next.copy(ini = RglConfigCodec.toIni(next), presetWrites = emptyList())
        val shown = rglOnDisk ?: RglConfigState()
        mainHandler.post {
            if (isCleared.get()) return@post
            if (activeModuleFolderName() != moduleName) return@post
            val now = _settingsState.value
            // A saved change is already on screen when the file had been read (a slider moved on
            // meanwhile must not jump back); otherwise, or after a failure, show the file's state.
            _settingsState.value = if (saved && rglLoaded) {
                now.copy(rglConfigReady = true)
            } else {
                now.copy(rglConfig = shown, rglConfigReady = saved || now.rglConfigReady)
            }
            val toast = if (saved) okToast else failToast
            if (toast != null) _events.trySend(LauncherEvent.ShowToast(toast))
        }
    }

    private fun restorePreferences() {
        val prefs = prefs()
        _showFpsOverlay.value = prefs.getBoolean(KEY_SHOW_FPS_OVERLAY, false)
        _pictureSharpen.value = prefs.getBoolean(KEY_PICTURE_SHARPEN, true)
        _pictureFxaa.value = prefs.getBoolean(KEY_PICTURE_FXAA, false)
        _strictTso.value = prefs.getBoolean(KEY_STRICT_TSO, false)
        _recordPgoProfile.value = prefs.getBoolean(KEY_RECORD_PGO_PROFILE, false)
        refreshDiagnostics()

        // Stored as the stable mode id; older builds stored the display label.
        val savedDriver = prefs.getString(KEY_GPU_DRIVER, DRIVER_MODE_KEYS.first()) ?: ""
        val driverIdx = DRIVER_MODE_KEYS.indexOf(savedDriver).takeIf { it >= 0 }
            ?: DRIVER_OPTIONS.indexOf(savedDriver).coerceAtLeast(0)
        val modeKey = DRIVER_MODE_KEYS[driverIdx]
        _customDriverSharedBuffers.value = prefs.getBoolean(KEY_CUSTOM_DRIVER_SHARED_BUFFERS, modeKey == "turnip")
        prefs.edit().putString(KEY_GPU_DRIVER, modeKey).apply()
        _driverState.value = _driverState.value.copy(
            selectedIndex = driverIdx,
            statusText = computeDriverStatusText(modeKey)
        )

        restorePerformanceSettings()
        restoreRglConfig()

        val savedTree = prefs.getString(KEY_TREE_URI, null)
        if (!savedTree.isNullOrEmpty()) {
            val uri = Uri.parse(savedTree)
            val quickName = quickTreeDisplayName(uri)
            startScan(uri, quickName, isNewFolderPick = false, useSaved = true)
        }
    }

    // config/performance.json is the one saved copy of these settings (native serializer via
    // JNI). Builds that kept them in SharedPreferences are migrated once.
    private fun restorePerformanceSettings() {
        val prefs = prefs()
        val root = configRoot
        val jsonFile = File(root, PERFORMANCE_JSON)
        val migratedJson = if (!jsonFile.isFile && prefs.contains(KEY_FRAME_RATE_CAP)) {
            val rawCap = prefs.getInt(KEY_FRAME_RATE_CAP, 60)
            val capKey = when {
                rawCap <= 0 -> "uncapped"
                rawCap <= 30 -> "30"
                rawCap <= 60 -> "60"
                rawCap <= 90 -> "90"
                else -> "120"
            }
            JSONObject()
                .put("frame_rate_cap", capKey)
                .put("present_mode", "fifo")
                .put(
                    "thermal_throttling_enabled",
                    prefs.getBoolean(KEY_THERMAL_THROTTLE, true).toString()
                )
                .put("lod_bias_scaling_enabled", "true")
                .put("gyro_aim_enabled", prefs.getBoolean(KEY_GYRO_AIM, false).toString())
                .put("pinch_zoom_enabled", prefs.getBoolean(KEY_PINCH_ZOOM, true).toString())
                .toString()
        } else {
            null
        }
        prefs.edit()
            .remove(KEY_FRAME_RATE_CAP)
            .remove(KEY_GYRO_AIM)
            .remove(KEY_PINCH_ZOOM)
            .remove(KEY_THERMAL_THROTTLE)
            .apply()

        val seq = ++settingsOpSeq
        settingsNeedsRefresh = false
        settingsExecutor.execute {
            if (migratedJson != null && !File(root, PERFORMANCE_JSON).isFile) {
                WseSafBridge.nativeSaveLauncherSettings(root, migratedJson)
            }
            val loaded = PerformanceUiState.fromJson(
                WseSafBridge.nativeEnsureFirstLaunchSettings(root)
            )
            mainHandler.post {
                if (isCleared.get() || seq != settingsOpSeq) {
                    return@post
                }
                applyFullSettingsState(loaded)
            }
        }
    }

    private fun defaultTaskThreads(): Int? = try {
        if (R4Native.loadError == null) R4Native.defaultTaskThreads() else null
    } catch (_: Throwable) {
        null
    }

    private fun restoreRglConfig(moduleName: String = activeModuleFolderName()) {
        val filesDir = app.filesDir
        val path = RglConfigStore.moduleConfigFile(filesDir, moduleName).absolutePath
        rglLoaded = false
        settingsExecutor.execute {
            RglConfigStore.activateModuleConfig(filesDir, moduleName)
            val (loaded, source) = RglConfigStore.loadForModule(filesDir, moduleName)
            val cfg = if (source == RglConfigSource.LOADED) onDemandTexturesOnce(filesDir, moduleName, loaded) else loaded
            // Defaults for a missing file are what the exe would write; an unreadable file is kept
            // (save moves it aside) and is not taken as the state on disk.
            rglOnDisk = if (source == RglConfigSource.LOADED) cfg else null
            mainHandler.post {
                if (isCleared.get()) return@post
                if (activeModuleFolderName() != moduleName) return@post
                rglLoaded = true
                _settingsState.value = _settingsState.value.copy(
                    rglConfig = cfg,
                    rglConfigReady = source == RglConfigSource.LOADED,
                    rglConfigPath = path
                )
            }
        }
    }

    private fun commitSettingsChange(
        nextState: PerformanceUiState,
        choicesJson: String,
        refreshGraphics: Boolean
    ) {
        lastCommittedSettings = nextState
        _settingsState.value = _settingsState.value.copy(performance = nextState)
        savePerformanceSettings(choicesJson, refreshGraphics)
    }

    private fun savePerformanceSettings(choicesJson: String, refreshGraphics: Boolean) {
        if (refreshGraphics) {
            settingsNeedsRefresh = true
        }
        val seq = ++settingsOpSeq
        val reloadGraphics = settingsNeedsRefresh
        val root = configRoot
        settingsExecutor.execute {
            val saved = WseSafBridge.nativeSaveLauncherSettings(root, choicesJson)
            val reloaded = if (!saved || reloadGraphics) {
                PerformanceUiState.fromJson(WseSafBridge.nativeEnsureFirstLaunchSettings(root))
            } else {
                null
            }
            mainHandler.post {
                if (isCleared.get()) {
                    return@post
                }
                if (!saved) {
                    _events.trySend(
                        LauncherEvent.ShowToast(AppLanguage.getString(app, R.string.vm_toast_settings_save_failed))
                    )
                    if (seq != settingsOpSeq) {
                        restorePerformanceSettings()
                    } else if (reloaded != null) {
                        settingsNeedsRefresh = false
                        applyFullSettingsState(reloaded)
                    }
                } else if (reloaded != null && seq == settingsOpSeq) {
                    settingsNeedsRefresh = false
                    applyGraphicsSettingsState(reloaded)
                }
            }
        }
    }

    private fun applyFullSettingsState(loaded: PerformanceUiState) {
        val current = _settingsState.value
        val langOptions = buildLanguageOptions(_scannedLanguages.value, loaded.language)
        val snapped = snapToOffered(loaded, current.frameRateValues, langOptions)
        lastCommittedSettings = snapped
        _settingsState.value = current.copy(
            performance = snapped,
            isLoaded = true,
            languageOptions = langOptions
        )
    }

    private fun applyGraphicsSettingsState(reloaded: PerformanceUiState) {
        val current = _settingsState.value
        val prev = lastCommittedSettings ?: run {
            applyFullSettingsState(reloaded)
            return
        }
        val snappedReloaded = snapToOffered(reloaded, current.frameRateValues, current.languageOptions)
        val merged = prev.copy(
            qualityPresetKey = snappedReloaded.qualityPresetKey,
            frameRateCapHz = snappedReloaded.frameRateCapHz,
            presentModeKey = snappedReloaded.presentModeKey,
            maxTextureSize = snappedReloaded.maxTextureSize,
            thermalThrottlingEnabled = snappedReloaded.thermalThrottlingEnabled,
            lodBiasScalingEnabled = snappedReloaded.lodBiasScalingEnabled
        )
        lastCommittedSettings = merged
        _settingsState.value = current.copy(
            performance = merged,
            isLoaded = true
        )
    }

    private fun refreshLanguageOptions() {
        val current = _settingsState.value
        val activeLang = lastCommittedSettings?.language ?: "en"
        val options = buildLanguageOptions(_scannedLanguages.value, activeLang)
        val committed = lastCommittedSettings
        if (committed != null) {
            val resolved = if (committed.language in options) committed.language else options.first()
            val updatedPerf = if (resolved != committed.language) {
                committed.copy(language = resolved)
            } else {
                committed
            }
            lastCommittedSettings = updatedPerf
            _settingsState.value = current.copy(
                performance = updatedPerf,
                languageOptions = options
            )
        } else {
            _settingsState.value = current.copy(languageOptions = options)
        }
    }

    // The folder index the game saves at launch; the menu's scan reads and refreshes it too.
    private fun safIndexPath(): String = File(app.filesDir, "recomp/r4/saf_index.bin").path

    // useSaved: list the modules from the saved folder index (the menu opens at once), then walk
    // the folder in the background and show the result only if it differs. A folder pick and
    // Rescan walk the folder straight away.
    private fun startScan(uri: Uri, initialDisplayName: String, isNewFolderPick: Boolean, useSaved: Boolean = false) {
        val currentlyScanning = _scanState.value.inProgress
        if (!currentlyScanning) {
            val prevFolder = _installFolder.value
            val prevModules = _modulesState.value
            preScanSnapshot = ScanSnapshot(
                treeUri = if (isNewFolderPick) prevFolder.treeUri else uri,
                folderDisplayName = if (isNewFolderPick) prevFolder.displayName else initialDisplayName,
                modules = prevModules.modules,
                selectedModuleIndex = prevModules.selectedIndex,
                installStates = HashMap(prevModules.installStatuses),
                languages = _scannedLanguages.value,
                partialLanguages = _settingsState.value.partialLanguages,
                indexStatsText = _scanState.value.indexStatsText
            )
        }

        val gen = scanGeneration.incrementAndGet()
        _installFolder.value = InstallFolderState(treeUri = uri, displayName = initialDisplayName)
        _scanState.value = _scanState.value.copy(
            inProgress = true,
            generation = gen,
            folderLabel = initialDisplayName
        )
        _statusLog.value = "Indexing SAF tree and scanning Modules/*/module.ini..."

        executor.execute {
            if (gen != scanGeneration.get()) {
                return@execute
            }
            val displayName: String
            val rawJson: String
            try {
                displayName = resolveTreeDisplayName(uri)
                val bridge = WseSafBridge(app, uri)
                rawJson = bridge.nativeScanTree(safIndexPath(), useSaved && !isNewFolderPick)
            } catch (t: Throwable) {
                val reason = t.message?.takeIf { it.isNotBlank() } ?: t.javaClass.simpleName
                mainHandler.post {
                    if (isCleared.get() || gen != scanGeneration.get()) {
                        return@post
                    }
                    finishScanWithError(gen, uri, initialDisplayName, reason)
                }
                return@execute
            }
            mainHandler.post {
                if (isCleared.get() || gen != scanGeneration.get()) {
                    return@post
                }
                completeScan(gen, uri, displayName, rawJson)
                if (rawJson.contains("\"saved\":true")) checkSavedScanLater(gen, uri, displayName, rawJson)
            }
        }
    }

    // The modules came from the saved folder index: walk the folder now and apply the result only
    // when the modules or languages differ, so the menu does not redraw for nothing.
    private fun checkSavedScanLater(gen: Long, uri: Uri, displayName: String, savedJson: String) {
        executor.execute {
            if (gen != scanGeneration.get()) return@execute
            val fresh = try {
                WseSafBridge(app, uri).nativeScanTree(safIndexPath(), false)
            } catch (_: Throwable) {
                return@execute
            }
            if (!scanListsDiffer(savedJson, fresh)) return@execute
            mainHandler.post {
                if (isCleared.get() || gen != scanGeneration.get() || _scanState.value.inProgress) return@post
                if (_gameLaunch.value != GameLaunchState.IDLE) return@post  // the game uses the same config file
                completeScan(gen, uri, displayName, fresh)
            }
        }
    }

    private fun scanListsDiffer(a: String, b: String): Boolean = try {
        val ja = JSONObject(a.trim())
        val jb = JSONObject(b.trim())
        jb.optBoolean("ok", false) &&
            (ja.optJSONArray("modules")?.toString() != jb.optJSONArray("modules")?.toString() ||
                ja.optJSONArray("languages")?.toString() != jb.optJSONArray("languages")?.toString() ||
                ja.optJSONArray("partial_languages")?.toString() != jb.optJSONArray("partial_languages")?.toString())
    } catch (_: Exception) {
        false
    }

    private fun completeScan(gen: Long, uri: Uri, displayName: String, rawJson: String) {
        val trimmed = rawJson.trim()
        if (trimmed.startsWith("ERROR:", ignoreCase = true)) {
            val reason = trimmed.substring(6).trim().ifEmpty { trimmed }
            finishScanWithError(gen, uri, displayName, reason)
            return
        }

        val obj = try {
            JSONObject(trimmed)
        } catch (e: Exception) {
            finishScanWithError(
                gen,
                uri,
                displayName,
                "Invalid scan response: ${e.message ?: e.javaClass.simpleName}"
            )
            return
        }

        if (!obj.optBoolean("ok", false)) {
            val rawErr = obj.optString("error", "").trim()
            val reason = when {
                rawErr.startsWith("ERROR:", ignoreCase = true) ->
                    rawErr.substring(6).trim().ifEmpty { rawErr }
                rawErr.isNotEmpty() -> rawErr
                else -> AppLanguage.getString(app, R.string.vm_error_unknown_scan)
            }
            finishScanWithError(gen, uri, displayName, reason)
            return
        }

        preScanSnapshot = null
        prefs().edit().putString(KEY_TREE_URI, uri.toString()).apply()
        _installFolder.value = InstallFolderState(treeUri = uri, displayName = displayName)

        val indexMs = obj.optLong("index_ms", 0L)
        val fileCount = obj.optLong("files", 0L)
        val dirCount = obj.optLong("dirs", 0L)
        _scanState.value = ScanState(
            inProgress = false,
            generation = gen,
            folderLabel = null,
            indexStatsText = "SafVfs index: $fileCount files, $dirCount dirs in $indexMs ms"
        )

        val parsedLanguages = ArrayList<String>()
        val langArr = obj.optJSONArray("languages")
        if (langArr != null) {
            for (i in 0 until langArr.length()) {
                val code = langArr.optString(i, "").trim()
                if (isValidLanguageTag(code) && parsedLanguages.none { it.equals(code, ignoreCase = true) }) {
                    parsedLanguages.add(code)
                }
            }
        }
        _scannedLanguages.value = if (parsedLanguages.isNotEmpty()) parsedLanguages else listOf("en")
        val partialArr = obj.optJSONArray("partial_languages")
        _settingsState.value = _settingsState.value.copy(
            partialLanguages = (0 until (partialArr?.length() ?: 0)).map { partialArr!!.optString(it, "") }.toSet()
        )
        refreshLanguageOptions()

        val parsedModules = ArrayList<ModuleChoice>()
        val installStatuses = HashMap<String, ModuleInstallStatus>()
        val arr = obj.optJSONArray("modules")
        if (arr != null) {
            for (i in 0 until arr.length()) {
                val m = arr.getJSONObject(i)
                val mod = ModuleChoice(
                    folderName = m.optString("folder_name", ""),
                    modulePath = m.optString("module_path", ""),
                    displayName = m.optString("display_name", ""),
                    hasScriptsTxt = m.optBoolean("has_scripts_txt", false),
                    loadResourceCount = m.optInt("load_resource_count", 0),
                    loadModResourceCount = m.optInt("load_mod_resource_count", 0),
                    battleSizeMin = m.optInt("battle_size_min", 0),
                    battleSizeMax = m.optInt("battle_size_max", 0)
                )
                parsedModules.add(mod)
                installStatuses[mod.modulePath] = ModuleInstallStatus(InstallCheckState.CHECKING)
            }
        }

        val savedModule = prefs().getString(KEY_SELECTED_MODULE, null)
        evictArtForTree(uri)
        if (parsedModules.isNotEmpty()) {
            val savedIdx = if (!savedModule.isNullOrBlank()) {
                parsedModules.indexOfFirst { it.folderName.equals(savedModule, ignoreCase = true) }
            } else {
                -1
            }
            val idx = if (savedIdx >= 0) {
                savedIdx
            } else {
                parsedModules.indexOfFirst { it.folderName.equals("Native", ignoreCase = true) }
                    .coerceAtLeast(0)
            }
            if (savedModule.isNullOrBlank()) {
                prefs().edit().putString(KEY_SELECTED_MODULE, parsedModules[idx].folderName).apply()
            }
            _modulesState.value = ModulesUiState(
                modules = parsedModules,
                selectedIndex = idx,
                installStatuses = installStatuses
            )
            restoreRglConfig(parsedModules[idx].folderName)
            _statusLog.value = AppLanguage.getString(app, R.string.vm_status_found_modules, parsedModules.size, indexMs)
            startPendingInstallChecks(uri, gen)
            scheduleArtLoads(uri, gen, parsedModules, idx)
            settingsExecutor.execute {
                ModuleProfileStore.rememberModuleNames(app.filesDir, parsedModules.map { it.folderName })
            }
        } else {
            _modulesState.value = ModulesUiState(
                modules = emptyList(),
                selectedIndex = -1,
                installStatuses = emptyMap(),
                emptyMessage = AppLanguage.getString(app, R.string.modules_empty_none_in_tree)
            )
            _statusLog.value = AppLanguage.getString(app, R.string.vm_status_indexed_zero_modules, fileCount)
            scheduleArtLoads(uri, gen, emptyList(), -1)
        }
    }

    private fun finishScanWithError(gen: Long, uri: Uri, displayName: String, reason: String) {
        preScanSnapshot = null
        _installFolder.value = InstallFolderState(treeUri = uri, displayName = displayName)
        _scanState.value = ScanState(
            inProgress = false,
            generation = gen,
            folderLabel = null,
            indexStatsText = "SafVfs index: error"
        )
        _scannedLanguages.value = listOf("en")
        _settingsState.value = _settingsState.value.copy(partialLanguages = emptySet())
        refreshLanguageOptions()
        _modulesState.value = ModulesUiState(
            modules = emptyList(),
            selectedIndex = -1,
            installStatuses = emptyMap(),
            emptyMessage = reason
        )
        _moduleArt.value = emptyMap()
        _heroArt.value = null
        setSeedColor(DefaultSeedColorArgb)
        _statusLog.value = "ERROR: $reason"
        _events.trySend(LauncherEvent.ShowScanError(reason))
    }

    private fun evictArtForTree(uri: Uri) {
        val prefix = uri.toString()
        for (key in artCache.snapshot().keys) {
            if (key.treeUri == prefix) {
                artCache.remove(key)
            }
        }
        inFlightArtKeys.removeAll { it.treeUri == prefix }
    }

    private fun scheduleArtLoads(
        uri: Uri,
        gen: Long,
        modules: List<ModuleChoice>,
        selectedIndex: Int
    ) {
        _moduleArt.value = emptyMap()
        val selectedMod = modules.getOrNull(selectedIndex)
        if (selectedMod != null) {
            selectHeroArtForModule(uri, gen, selectedMod.modulePath)
            loadModuleArtIfNeeded(uri, gen, "", HERO_ART_MAX_SIDE)
            for (mod in modules) {
                if (mod.modulePath != selectedMod.modulePath) {
                    loadModuleArtIfNeeded(uri, gen, mod.modulePath, CARD_ART_MAX_SIDE)
                }
            }
        } else {
            scheduleHeroFallback(uri, gen)
        }
    }

    private fun scheduleHeroFallback(uri: Uri, gen: Long) {
        val cachedRoot = artCache.get(ArtCacheKey(uri.toString(), "", HERO_ART_MAX_SIDE))
        if (cachedRoot != null) {
            _heroArt.value = cachedRoot
            _moduleArt.value = _moduleArt.value + ("" to cachedRoot)
            setSeedColor(cachedRoot.seedArgb)
        } else {
            _heroArt.value = null
            setSeedColor(DefaultSeedColorArgb)
            loadModuleArtIfNeeded(uri, gen, "", HERO_ART_MAX_SIDE)
        }
    }

    private fun selectHeroArtForModule(uri: Uri, gen: Long, moduleDir: String) {
        val uriStr = uri.toString()
        val cachedHero = artCache.get(ArtCacheKey(uriStr, moduleDir, HERO_ART_MAX_SIDE))
        if (cachedHero != null) {
            _heroArt.value = cachedHero
            _moduleArt.value = _moduleArt.value + (moduleDir to cachedHero)
            setSeedColor(cachedHero.seedArgb)
            return
        }
        val cardArt = artCache.get(ArtCacheKey(uriStr, moduleDir, CARD_ART_MAX_SIDE))
            ?: _moduleArt.value[moduleDir]
        if (cardArt != null) {
            _heroArt.value = cardArt
            _moduleArt.value = _moduleArt.value + (moduleDir to cardArt)
            setSeedColor(cardArt.seedArgb)
        } else {
            _heroArt.value = null
            setSeedColor(DefaultSeedColorArgb)
        }
        loadModuleArtIfNeeded(uri, gen, moduleDir, HERO_ART_MAX_SIDE)
    }

    private fun loadModuleArtIfNeeded(
        uri: Uri,
        gen: Long,
        moduleDir: String,
        maxSide: Int
    ) {
        val key = ArtCacheKey(uri.toString(), moduleDir, maxSide)
        val cached = artCache.get(key)
        if (cached != null) {
            applyLoadedArt(moduleDir, maxSide, cached)
            return
        }
        if (!inFlightArtKeys.add(key)) {
            return
        }
        val relPath = moduleDir  // the JNI side appends "/main.bmp" ("" = install root)
        executor.execute {
            val art = try {
                val bridge = WseSafBridge(app, uri)
                val raw = bridge.nativeLoadModuleArt(relPath, maxSide)
                decodeModuleArtIntArray(raw, DefaultSeedColorArgb)
            } catch (_: Throwable) {
                ModuleArt(bitmap = null, seedArgb = DefaultSeedColorArgb)
            }
            mainHandler.post {
                inFlightArtKeys.remove(key)
                if (isCleared.get() || gen != scanGeneration.get() || _installFolder.value.treeUri != uri) {
                    return@post
                }
                artCache.put(key, art)
                applyLoadedArt(moduleDir, maxSide, art)
            }
        }
    }

    private fun applyLoadedArt(moduleDir: String, maxSide: Int, art: ModuleArt) {
        val existingMap = _moduleArt.value
        if (maxSide == HERO_ART_MAX_SIDE || !existingMap.containsKey(moduleDir)) {
            _moduleArt.value = existingMap + (moduleDir to art)
        }
        val selectedDir = _modulesState.value.selectedModule?.modulePath
        val isActiveHero = if (selectedDir == null) {
            moduleDir.isEmpty()
        } else {
            selectedDir == moduleDir
        }
        if (isActiveHero) {
            if (maxSide == HERO_ART_MAX_SIDE || _heroArt.value == null) {
                _heroArt.value = art
            }
            setSeedColor(art.seedArgb)
        }
    }

    private fun startPendingInstallChecks(uri: Uri, gen: Long) {
        val current = _modulesState.value
        val pendingPaths = current.modules
            .filter {
                val state = current.installStatuses[it.modulePath]?.state
                state == null || state == InstallCheckState.CHECKING
            }
            .map { it.modulePath }
        for (modulePath in pendingPaths) {
            executor.execute {
                if (gen != scanGeneration.get()) {
                    return@execute
                }
                val result = runInstallCheck(uri, modulePath)
                mainHandler.post {
                    if (isCleared.get() || gen != scanGeneration.get()) {
                        return@post
                    }
                    val latest = _modulesState.value
                    val updatedMap = HashMap(latest.installStatuses)
                    updatedMap[modulePath] = result
                    _modulesState.value = latest.copy(installStatuses = updatedMap)
                }
            }
        }
    }

    private fun runInstallCheck(uri: Uri, modulePath: String): ModuleInstallStatus {
        return try {
            val bridge = WseSafBridge(app, uri)
            val raw = bridge.nativeCheckModuleInstall(modulePath)
            parseInstallCheckJson(raw)
        } catch (t: Throwable) {
            ModuleInstallStatus(
                state = InstallCheckState.MISSING,
                missingFiles = listOf(t.message ?: t.javaClass.simpleName)
            )
        }
    }

    private fun parseInstallCheckJson(raw: String): ModuleInstallStatus {
        return try {
            val obj = JSONObject(raw)
            if (obj.optBoolean("ok", false)) {
                ModuleInstallStatus(InstallCheckState.READY, emptyList())
            } else {
                val arr = obj.optJSONArray("missing")
                val missing = ArrayList<String>()
                if (arr != null) {
                    for (i in 0 until arr.length()) {
                        val item = arr.optString(i, "").trim()
                        if (item.isNotEmpty()) {
                            missing.add(item)
                        }
                    }
                }
                if (missing.isEmpty()) {
                    missing.add(AppLanguage.getString(app, R.string.common_required_files_unverified))
                }
                ModuleInstallStatus(InstallCheckState.MISSING, missing)
            }
        } catch (e: Exception) {
            ModuleInstallStatus(
                state = InstallCheckState.MISSING,
                missingFiles = listOf(
                    "Invalid install check response: ${e.message ?: e.javaClass.simpleName}"
                )
            )
        }
    }

    private fun computeDriverStatusText(mode: String): String {
        if (mode == "system") {
            return AppLanguage.getString(app, R.string.driver_status_system)
        }
        val prefs = prefs()
        val path = prefs.getString(KEY_DRIVER_PATH_PREFIX + mode, "") ?: ""
        val name = prefs.getString(KEY_DRIVER_NAME_PREFIX + mode, "") ?: ""
        return if (path.isNotEmpty() && File(path).isFile) {
            AppLanguage.getString(app, R.string.driver_status_imported, name)
        } else {
            AppLanguage.getString(app, R.string.driver_status_none, mode)
        }
    }

    // Reads meta.json and the library it names out of an AdrenoTools-style zip,
    // stages them natively (ELF check + libhardware.so patch) under app storage,
    // and marks the ICD read-only. dlopen needs a real file path, not a SAF URI.
    private fun stageDriverPackage(uri: Uri, selectedMode: String): String {
        // Two passes, so only the library that is used is held in memory.
        fun readEntry(limit: Long, wanted: (String) -> Boolean): Pair<Boolean, ByteArray?> {
            app.contentResolver.openInputStream(uri)?.use { raw ->
                ZipInputStream(raw.buffered()).use { zip ->
                    while (true) {
                        val entry = zip.nextEntry ?: break
                        if (!entry.isDirectory && wanted(entry.name.replace('\\', '/').substringAfterLast('/'))) {
                            return true to readLimited(zip, limit)
                        }
                    }
                }
            } ?: throw java.io.IOException("cannot open the selected file")
            return false to null
        }

        val (hasMeta, metaBytes) = readEntry(MAX_DRIVER_META_BYTES) { it.equals("meta.json", ignoreCase = true) }
        if (!hasMeta) return "ERROR: package has no meta.json"
        val meta = metaBytes?.let { String(it, Charsets.UTF_8) } ?: return "ERROR: meta.json is too large"
        val libName = try {
            JSONObject(meta).optString("libraryName", "")
        } catch (_: Exception) {
            ""
        }
        val (found, library) =
            if (libName.endsWith(".so", ignoreCase = true)) readEntry(MAX_DRIVER_LIBRARY_BYTES) { it == libName }
            else false to null
        if (!found) return "ERROR: package has no '$libName' (libraryName in meta.json)"
        val icd = library
            ?: return "ERROR: '$libName' exceeds ${MAX_DRIVER_LIBRARY_BYTES / (1024 * 1024)} MiB"

        val root = File(app.noBackupFilesDir, "gpu_drivers")
        val staging = File(root, "import")
        staging.deleteRecursively()
        if (!staging.mkdirs()) {
            return "ERROR: cannot create ${staging.path}"
        }
        val bridge = WseSafBridge(app, Uri.EMPTY)
        val res = bridge.nativeStageDriverPackage(meta, icd, staging.absolutePath, selectedMode)
        val parts = res.split('\t')
        if (parts.size < 5 || parts[0] != "OK") {
            staging.deleteRecursively()
            return res
        }
        val mode = when {
            parts[1] == "turnip" || parts[1] == "panvk" -> parts[1]
            selectedMode != "system" -> selectedMode
            else -> {
                staging.deleteRecursively()
                return "ERROR: cannot tell whether '${parts[3]}' is Turnip or PanVK; select one first"
            }
        }
        val icdName = File(parts[2]).name
        val stagedIcd = File(staging, icdName)
        // Android 14+ refuses to load dynamically loaded code from a writable file;
        // enforce this inside staging before swapping out any working driver directory.
        if (!stagedIcd.setReadOnly()) {
            staging.deleteRecursively()
            return "ERROR: cannot mark $icdName read-only"
        }
        val finalDir = File(root, mode)
        val backupDir = File(root, "$mode.bak")
        backupDir.deleteRecursively()
        val hadExisting = finalDir.exists()
        if (hadExisting && !finalDir.renameTo(backupDir)) {
            staging.deleteRecursively()
            return "ERROR: cannot back up ${finalDir.path}"
        }
        if (!staging.renameTo(finalDir)) {
            staging.deleteRecursively()
            if (hadExisting) {
                backupDir.renameTo(finalDir)
            }
            return "ERROR: cannot move driver into ${finalDir.path}"
        }
        backupDir.deleteRecursively()
        val icdFile = File(finalDir, icdName)
        return "OK\t$mode\t${icdFile.absolutePath}\t${parts[3]}\t${parts[4]}"
    }

    private fun applyDriverImportResult(result: String) {
        val parts = result.split('\t')
        if (parts.size < 5 || parts[0] != "OK") {
            _statusLog.value = result
            return
        }
        val mode = parts[1]
        val editor = prefs()
            .edit()
            .putString(KEY_DRIVER_PATH_PREFIX + mode, parts[2])
            .putString(KEY_DRIVER_NAME_PREFIX + mode, parts[3])
        val idx = DRIVER_MODE_KEYS.indexOf(mode)
        if (idx >= 0) {
            editor.putString(KEY_GPU_DRIVER, DRIVER_MODE_KEYS[idx])
        }
        editor.apply()
        val current = _driverState.value
        val nextIdx = if (idx >= 0) idx else current.selectedIndex
        val activeMode = DRIVER_MODE_KEYS[nextIdx.coerceIn(0, DRIVER_MODE_KEYS.lastIndex)]
        _driverState.value = current.copy(
            selectedIndex = nextIdx,
            statusText = computeDriverStatusText(activeMode)
        )
        _statusLog.value =
            "Imported ${parts[3]} as $mode (libhardware.so references patched: ${parts[4]})."
    }

    // Unbinding ends the probe process (WseVulkanProbeService.onUnbind exits it).
    // `result == null` means the ViewModel is clearing: clean up silently.
    private fun finishProbe(result: String?) {
        val connection = probeConnection ?: return
        probeConnection = null
        mainHandler.removeCallbacks(probeTimeout)
        try {
            app.unbindService(connection)
        } catch (_: IllegalArgumentException) {
            // Already unbound.
        }
        if (result != null && !isCleared.get()) {
            _statusLog.value = result
            _driverState.value = _driverState.value.copy(isProbeInProgress = false)
        }
    }

    private fun readLimited(input: InputStream, limit: Long): ByteArray? {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(64 * 1024)
        var total = 0L
        while (true) {
            val n = input.read(buf)
            if (n < 0) {
                break
            }
            total += n
            if (total > limit) {
                return null
            }
            out.write(buf, 0, n)
        }
        return out.toByteArray()
    }

    private fun quickTreeDisplayName(uri: Uri): String {
        val docId = try {
            DocumentsContract.getTreeDocumentId(uri)
        } catch (_: Exception) {
            ""
        }
        if (docId.isNotEmpty()) {
            val segment = docId.substringAfterLast('/').substringAfterLast(':')
            if (segment.isNotBlank()) {
                return segment
            }
            return docId
        }
        return uri.lastPathSegment?.substringAfterLast(':')?.ifBlank { null } ?: uri.toString()
    }

    private fun resolveTreeDisplayName(uri: Uri): String {
        val docId = try {
            DocumentsContract.getTreeDocumentId(uri)
        } catch (_: Exception) {
            ""
        }
        if (docId.isNotEmpty()) {
            try {
                val docUri = DocumentsContract.buildDocumentUriUsingTree(uri, docId)
                app.contentResolver.query(
                    docUri,
                    arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME),
                    null,
                    null,
                    null
                )?.use { cursor ->
                    if (cursor.moveToFirst() && !cursor.isNull(0)) {
                        val name = cursor.getString(0)
                        if (!name.isNullOrBlank()) {
                            return name
                        }
                    }
                }
            } catch (_: Exception) {
                // Fall back to parsing the document ID below.
            }
        }
        return quickTreeDisplayName(uri)
    }

    @Suppress("DEPRECATION")
    private fun maxDisplayRefreshHz(dm: DisplayManager?): Int {
        val display = dm?.getDisplay(Display.DEFAULT_DISPLAY) ?: return 60
        val max = display.supportedModes?.maxOfOrNull { it.refreshRate } ?: return 60
        return Math.round(max)
    }

    fun setPictureSharpen(enabled: Boolean) {
        if (_pictureSharpen.value == enabled) return
        _pictureSharpen.value = enabled
        prefs().edit().putBoolean(KEY_PICTURE_SHARPEN, enabled).apply()
        syncSelectedModulePicture { it.copy(sharpen = enabled) }
    }

    fun setPictureFxaa(enabled: Boolean) {
        if (_pictureFxaa.value == enabled) return
        _pictureFxaa.value = enabled
        prefs().edit().putBoolean(KEY_PICTURE_FXAA, enabled).apply()
        syncSelectedModulePicture { it.copy(fxaa = enabled) }
    }

    private fun prefs() = app.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    private val configRoot: String
        get() = app.filesDir.absolutePath

    companion object {
        val DRIVER_OPTIONS = LauncherDefaults.DRIVER_OPTIONS
        val DRIVER_MODE_KEYS = LauncherDefaults.DRIVER_MODE_KEYS
        val ALL_FRAME_RATE_VALUES = LauncherDefaults.ALL_FRAME_RATE_VALUES

        const val QUALITY_PRESET_CUSTOM = LauncherDefaults.QUALITY_PRESET_CUSTOM
        val QUALITY_PRESET_LABELS = LauncherDefaults.QUALITY_PRESET_LABELS
        val QUALITY_PRESET_KEYS = LauncherDefaults.QUALITY_PRESET_KEYS

        val PRESENT_MODE_KEYS = LauncherDefaults.PRESENT_MODE_KEYS
        val PRESENT_MODE_LABELS = LauncherDefaults.PRESENT_MODE_LABELS

        val TEXTURE_SIZE_LABELS = LauncherDefaults.TEXTURE_SIZE_LABELS
        val TEXTURE_SIZE_VALUES = LauncherDefaults.TEXTURE_SIZE_VALUES

        val UI_ASPECT_LABELS = LauncherDefaults.UI_ASPECT_LABELS
        val UI_ASPECT_KEYS = LauncherDefaults.UI_ASPECT_KEYS

        const val UI_SCALE_MIN = LauncherDefaults.UI_SCALE_MIN
        const val UI_SCALE_MAX = LauncherDefaults.UI_SCALE_MAX
        const val SCALE_STEP = LauncherDefaults.SCALE_STEP

        private const val ART_CACHE_MAX_ENTRIES = 24
        private const val MAX_DRIVER_META_BYTES = 1024L * 1024L
        private const val MAX_DRIVER_LIBRARY_BYTES = 128L * 1024L * 1024L
        private const val PROBE_TIMEOUT_MS = 60_000L
        private const val PREFS_NAME = "wse2_launcher"
        private const val KEY_TREE_URI = "tree_uri"
        private const val KEY_SELECTED_MODULE = "selected_module"
        private const val KEY_GPU_DRIVER = "gpu_driver"
        private const val KEY_DRIVER_PATH_PREFIX = "driver_path_"
        private const val KEY_DRIVER_NAME_PREFIX = "driver_name_"
        private const val KEY_SHOW_FPS_OVERLAY = "show_fps_overlay"
        private const val KEY_PICTURE_SHARPEN = "picture_sharpen"
        private const val KEY_PICTURE_FXAA = "picture_fxaa"
        private const val KEY_CUSTOM_DRIVER_SHARED_BUFFERS = "custom_driver_shared_buffers"
        private const val KEY_STRICT_TSO = "strict_tso"
        private const val KEY_ON_DEMAND_DEFAULT_PREFIX = "on_demand_textures_set_"
        private const val KEY_SAFE_MODE_OFFERED_FOR = "safe_mode_offered_for_crash"
        private const val KEY_RECORD_PGO_PROFILE = "record_pgo_profile"
        private const val KEY_SAVE_MIRROR_URI = "save_mirror_tree_uri"
        private const val KEY_SAVE_MIRROR_LABEL = "save_mirror_label"
        private const val KEY_FRAME_RATE_CAP = "frame_rate_cap_hz"
        private const val KEY_GYRO_AIM = "gyro_aim_enabled"
        private const val KEY_PINCH_ZOOM = "pinch_zoom_enabled"
        private const val KEY_THERMAL_THROTTLE = "thermal_throttling_enabled"
        private const val PERFORMANCE_JSON = "config/performance.json"

        fun frameRateLabel(hz: Int): String = LauncherDefaults.frameRateLabel(hz)

        fun snapPercent(percent: Int, minPct: Int, maxPct: Int): Int =
            LauncherDefaults.snapPercent(percent, minPct, maxPct)

        private fun frameRateCapKey(hz: Int): String = if (hz <= 0) "uncapped" else hz.toString()

        private fun formatScaleDecimal(percent: Int): String {
            val whole = percent / 100
            val frac = percent % 100
            return when {
                frac == 0 -> whole.toString()
                frac % 10 == 0 -> "$whole.${frac / 10}"
                else -> String.format(Locale.US, "%d.%02d", whole, frac)
            }
        }

        private fun isValidLanguageTag(tag: String): Boolean =
            LauncherDefaults.isValidLanguageTag(tag)

        private fun buildLanguageOptions(
            scanned: List<String>,
            activeLanguage: String
        ): List<String> {
            val base = if (scanned.isNotEmpty()) scanned else listOf("en")
            val merged = ArrayList<String>(base.size + 1)
            for (lang in base) {
                if (lang.isNotEmpty() && !merged.contains(lang)) {
                    merged.add(lang)
                }
            }
            if (activeLanguage.isNotEmpty() && !merged.contains(activeLanguage)) {
                merged.add(activeLanguage)
            }
            if (merged.isEmpty()) {
                merged.add("en")
            }
            return merged
        }

        private fun snapToOffered(
            state: PerformanceUiState,
            frameRateValues: List<Int>,
            languageOptions: List<String>
        ): PerformanceUiState {
            val cap = if (state.frameRateCapHz in frameRateValues) {
                state.frameRateCapHz
            } else {
                frameRateValues.filter { it in 1..state.frameRateCapHz }.maxOrNull()
                    ?: frameRateValues.firstOrNull { it > 0 }
                    ?: 0
            }
            val tex = if (state.maxTextureSize in TEXTURE_SIZE_VALUES) {
                state.maxTextureSize
            } else if (state.maxTextureSize <= 0) {
                0
            } else {
                TEXTURE_SIZE_VALUES.filter { it in 1..state.maxTextureSize }.maxOrNull() ?: 0
            }
            val preset = if (state.qualityPresetKey in QUALITY_PRESET_KEYS) {
                state.qualityPresetKey
            } else {
                QUALITY_PRESET_CUSTOM
            }
            val mode = if (state.presentModeKey in PRESENT_MODE_KEYS) {
                state.presentModeKey
            } else {
                PRESENT_MODE_KEYS.first()
            }
            val aspect = if (state.uiAspectKey in UI_ASPECT_KEYS) {
                state.uiAspectKey
            } else {
                UI_ASPECT_KEYS.first()
            }
            val lang = if (state.language in languageOptions) {
                state.language
            } else {
                languageOptions.firstOrNull() ?: "en"
            }
            return state.copy(
                qualityPresetKey = preset,
                frameRateCapHz = cap,
                presentModeKey = mode,
                maxTextureSize = tex,
                uiAspectKey = aspect,
                uiScalePercent = snapPercent(state.uiScalePercent, UI_SCALE_MIN, UI_SCALE_MAX),
                language = lang
            )
        }
    }
}
