package org.wse2.android

import android.Manifest
import android.annotation.SuppressLint
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.PowerManager
import android.provider.Settings
import android.view.Display
import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.getValue
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.ViewModelProvider
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.wse2.android.launcher.LauncherApp
import org.wse2.android.launcher.LauncherEvent
import org.wse2.android.launcher.LauncherTab
import org.wse2.android.launcher.LauncherViewModel
import org.wse2.android.launcher.R4StartupRunner
import org.wse2.android.launcher.theme.Wse2Theme
import org.wse2.android.launcher.ui.LauncherFocusBridge
import org.wse2.android.launcher.ui.LauncherGamepadKeys

class WseLauncherActivity : ComponentActivity() {

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    // Controller in the launcher: the D-pad and left stick move between items (Android turns the
    // stick into D-pad presses), A selects, B goes back, L1 / R1 switch tabs.
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        // When the visual controller editor is waiting for a button press, forward raw controller
        // keys (including A, B, L1, R1) straight to Compose without translating or swallowing them.
        if (LauncherFocusBridge.capturingRawInput) {
            return super.dispatchKeyEvent(event)
        }
        if ((event.keyCode == KeyEvent.KEYCODE_BUTTON_L1 || event.keyCode == KeyEvent.KEYCODE_BUTTON_R1) &&
            !viewModel.controlsEditorOpen.value
        ) {
            if (event.action == KeyEvent.ACTION_DOWN && event.repeatCount == 0) {
                val tabs = LauncherTab.entries
                val step = if (event.keyCode == KeyEvent.KEYCODE_BUTTON_R1) 1 else -1
                val cur = tabs.indexOf(viewModel.selectedTab.value)
                viewModel.selectTab(tabs[(cur + step + tabs.size) % tabs.size])
            }
            return true
        }
        val translated = LauncherGamepadKeys.translate(event) ?: event
        val handled = super.dispatchKeyEvent(translated)
        if (!handled && translated.action == KeyEvent.ACTION_DOWN && isDirectionOrSelect(translated.keyCode)) {
            // Nothing selected yet: the first press selects the first item.
            return LauncherFocusBridge.enter() || handled
        }
        return handled
    }

    private fun isDirectionOrSelect(keyCode: Int): Boolean = when (keyCode) {
        KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_DPAD_LEFT,
        KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_DPAD_CENTER -> true
        else -> false
    }

    private val viewModel: LauncherViewModel by lazy {
        ViewModelProvider(this)[LauncherViewModel::class.java]
    }

    private val pickTreeLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) {
            return@registerForActivityResult
        }
        val data = result.data ?: return@registerForActivityResult
        val uri = data.data ?: return@registerForActivityResult
        val grantFlags = data.flags and
            (Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        try {
            contentResolver.takePersistableUriPermission(
                uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            )
        } catch (_: SecurityException) {
            if ((grantFlags and Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0) {
                try {
                    contentResolver.takePersistableUriPermission(
                        uri,
                        Intent.FLAG_GRANT_READ_URI_PERMISSION
                    )
                } catch (_: SecurityException) {
                    // Continue with temporary grant if provider disallows persistence.
                }
            }
        }
        viewModel.onFolderPicked(uri)
    }

    private val pickDriverLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) {
            return@registerForActivityResult
        }
        val driverUri = result.data?.data ?: return@registerForActivityResult
        viewModel.importDriverPackage(driverUri)
    }

    // Phase 5 R5a/R8: when the live Vulkan activity exits, refresh storage, auto-sync saves to
    // the SAF mirror (if configured), and show the report if needed.
    private val recompVulkanLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) {
        viewModel.onRecompActivityReturned()
    }

    private val importSaveLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        viewModel.onImportSavePicked(uri)
    }

    private val exportSaveLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        viewModel.onExportSavePicked(uri)
    }

    private val importCharacterLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        viewModel.onImportCharacterPicked(uri)
    }

    private val exportCharacterLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        viewModel.onExportCharacterPicked(uri)
    }

    private val pickSaveMirrorLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val data = result.data ?: return@registerForActivityResult
        val uri = data.data ?: return@registerForActivityResult
        try {
            contentResolver.takePersistableUriPermission(
                uri,
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
            )
        } catch (_: SecurityException) {
        }
        viewModel.onSaveMirrorPicked(uri)
    }

    private val pickButtonIconLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        if (result.resultCode != RESULT_OK) return@registerForActivityResult
        val uri = result.data?.data ?: return@registerForActivityResult
        viewModel.onButtonIconPicked(uri)
    }

    // Android 13+: the R4 run's progress and result notifications need this; the run starts
    // whatever the answer (denied, the run still goes on in the background, silently).
    private val notificationPermission = registerForActivityResult(
        ActivityResultContracts.RequestPermission()
    ) {
        viewModel.runR4Startup()
        askToSkipBatteryOptimization()
    }

    private fun runR4Startup() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            notificationPermission.launch(Manifest.permission.POST_NOTIFICATIONS)
        } else {
            viewModel.runR4Startup()
            askToSkipBatteryOptimization()
        }
    }

    // Battery optimization (and vendor "app freezers" that follow it) can still stop the run in the
    // background; Android's own dialog lets the user exempt the app. Asked only while not exempt.
    @SuppressLint("BatteryLife")
    private fun askToSkipBatteryOptimization() {
        val pm = getSystemService(POWER_SERVICE) as PowerManager
        if (pm.isIgnoringBatteryOptimizations(packageName)) return
        try {
            startActivity(
                Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS, Uri.parse("package:$packageName"))
            )
        } catch (_: Throwable) {
            // No such screen on this device: the run goes on without the exemption.
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        showR4ReportIfAsked(intent)
    }

    private fun showR4ReportIfAsked(intent: Intent?) {
        if (intent?.getBooleanExtra(EXTRA_SHOW_R4_REPORT, false) != true) return
        intent.removeExtra(EXTRA_SHOW_R4_REPORT)
        viewModel.showR4Report()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.dark(Color.TRANSPARENT)
        )
        super.onCreate(savedInstanceState)
        // Opened with the installer's "Open" button, the app's task does not match the home
        // screen's icon: tapping the icon then puts a second launcher over a running game, where
        // Play would start the game again. Closing this one shows the game.
        if (!isTaskRoot && intent?.action == Intent.ACTION_MAIN && intent.hasCategory(Intent.CATEGORY_LAUNCHER)) {
            finish()
            return
        }

        if (savedInstanceState != null) {
            val savedTab = savedInstanceState
                .getInt(STATE_SELECTED_TAB, 0)
                .coerceIn(0, LauncherTab.entries.lastIndex)
            viewModel.selectTab(LauncherTab.entries[savedTab])
        }
        viewModel.updateMaxDisplayRefreshHz(maxDisplayRefreshHz())
        viewModel.refreshLocalizedStrings()
        if (savedInstanceState == null) showR4ReportIfAsked(intent)
        if (savedInstanceState == null) askAllFilesAccessOnceForPickedFolder()
        preferFastestDisplayMode()
        // A run the system ended with the whole app goes on by itself.
        R4StartupRunner.get(application).resumeIfInterrupted()

        setContent {
            val seedColor by viewModel.seedColorArgb.collectAsStateWithLifecycle()
            Wse2Theme(seedColorArgb = seedColor) {
                LauncherApp(
                    viewModel = viewModel,
                    onChooseFolder = { openWarbandFolderPicker() },
                    onImportDriver = { openDriverPackagePicker() },
                    onLaunchGame = { event -> launchWseActivity(event) },
                    onRunR4Startup = { runR4Startup() },
                    onLaunchRecompVulkan = { event -> launchRecompVulkanActivity(event) },
                    onImportSave = { openImportSavePicker() },
                    onExportSave = { slot -> openExportSavePicker(slot.fileName) },
                    onImportCharacter = { openImportCharacterPicker() },
                    onExportCharacter = { ch -> openExportCharacterPicker(ch.fileName) },
                    onPickSaveMirror = { openSaveMirrorPicker() },
                    onPickButtonIcon = { openButtonIconPicker() }
                )
            }
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applySystemBars()
    }

    // Landscape is full screen (a swipe from the edge shows the bars for a moment); portrait
    // keeps the status and navigation bars.
    private fun applySystemBars() {
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) {
            controller.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            controller.hide(WindowInsetsCompat.Type.systemBars())
        } else {
            controller.show(WindowInsetsCompat.Type.systemBars())
        }
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putInt(STATE_SELECTED_TAB, viewModel.selectedTab.value.ordinal)
    }

    // "All files access": with it the game folder is read as plain files (WseSafBridge), much
    // faster than through the storage provider. Asked with a short explanation before the folder
    // picker, and once at start for a folder picked before; the game works without it as well.
    private var afterAllFilesAccess: (() -> Unit)? = null

    private val allFilesAccessLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) {
        val next = afterAllFilesAccess
        afterAllFilesAccess = null
        next?.invoke()
    }

    private fun askAllFilesAccess(then: () -> Unit) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R || WseSafBridge.hasAllFilesAccess()) {
            then()
            return
        }
        AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
            .setTitle(R.string.all_files_title)
            .setMessage(R.string.all_files_text)
            .setPositiveButton(R.string.all_files_open) { _, _ ->
                afterAllFilesAccess = then
                val intent = Intent(
                    Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:$packageName")
                )
                try {
                    allFilesAccessLauncher.launch(intent)
                } catch (_: Throwable) {
                    try {
                        allFilesAccessLauncher.launch(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
                    } catch (_: Throwable) {
                        afterAllFilesAccess = null
                        then()
                    }
                }
            }
            .setNegativeButton(R.string.all_files_not_now) { _, _ -> then() }
            .setOnCancelListener { then() }
            .show()
    }

    private fun askAllFilesAccessOnceForPickedFolder() {
        val prefs = getSharedPreferences(PREFS_ALL_FILES, MODE_PRIVATE)
        if (prefs.getBoolean(PREF_ALL_FILES_ASKED, false) || WseSafBridge.hasAllFilesAccess()) return
        if (viewModel.installFolder.value.treeUri == null) return
        prefs.edit().putBoolean(PREF_ALL_FILES_ASKED, true).apply()
        askAllFilesAccess {}
    }

    private fun openWarbandFolderPicker() {
        if (viewModel.scanState.value.inProgress) {
            return
        }
        askAllFilesAccess { openWarbandFolderPickerNow() }
    }

    private fun openWarbandFolderPickerNow() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(
                Intent.FLAG_GRANT_READ_URI_PERMISSION or
                    Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PREFIX_URI_PERMISSION
            )
        }
        pickTreeLauncher.launch(intent)
    }

    private fun openDriverPackagePicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(
                Intent.EXTRA_MIME_TYPES,
                arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream")
            )
        }
        pickDriverLauncher.launch(intent)
    }

    private fun launchWseActivity(event: LauncherEvent.LaunchGame) {
        val intent = Intent(this, WseActivity::class.java).apply {
            putExtra(EXTRA_RUN_MODULE, event.runModule)
            if (event.runModule) {
                putExtra(WseActivity.EXTRA_SHOW_FPS, event.showFpsOverlay)
            }
            putExtra(EXTRA_TREE_URI, event.treeUri)
            putExtra(EXTRA_MODULE_NAME, event.moduleName)
            // Stable mode id ("system" / "turnip" / "panvk"), as parse_driver_mode expects.
            putExtra(EXTRA_GPU_DRIVER, event.gpuDriver)
        }
        startActivity(intent)
    }

    private fun launchRecompVulkanActivity(event: LauncherEvent.LaunchRecompVulkan) {
        val intent = Intent(this, RecompGameActivity::class.java).apply {
            putExtra(RecompGameActivity.EXTRA_TREE_URI, event.treeUri)
            putExtra(RecompGameActivity.EXTRA_COPY_DIR, event.copyDir)
            putExtra(RecompGameActivity.EXTRA_WORK_DIR, event.workDir)
            putExtra(RecompGameActivity.EXTRA_MODULE, event.moduleName)
            putExtra(RecompGameActivity.EXTRA_JOBS, event.jobs)
            putExtra(RecompGameActivity.EXTRA_DRIVER_MODE, event.driverMode)
            putExtra(RecompGameActivity.EXTRA_CUSTOM_ICD_PATH, event.customIcdPath)
            putExtra(RecompGameActivity.EXTRA_NATIVE_LIB_DIR, event.nativeLibDir)
            putExtra(RecompGameActivity.EXTRA_SHADER_CACHE_DIR, event.shaderCacheDir)
            putExtra(RecompGameActivity.EXTRA_MAX_TEXTURE_SIZE, event.maxTextureSize)
            putExtra(RecompGameActivity.EXTRA_SHARPNESS, event.sharpness)
            putExtra(RecompGameActivity.EXTRA_FXAA, event.fxaa)
            putExtra(RecompGameActivity.EXTRA_CUSTOM_DRIVER_SHARED_BUFFERS, event.customDriverSharedBuffers)
            putExtra(RecompGameActivity.EXTRA_TARGET_FPS, event.targetFps)
            putExtra(RecompGameActivity.EXTRA_STRICT_TSO, event.strictTso)
            putExtra(RecompGameActivity.EXTRA_RECORD_PGO_PROFILE, event.recordPgoProfile)
            putExtra(RecompGameActivity.EXTRA_SHOW_FPS_OVERLAY, event.showFpsOverlay)
        }
        recompVulkanLauncher.launch(intent)
    }

    private fun openImportSavePicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }
        importSaveLauncher.launch(intent)
    }

    private fun openExportSavePicker(suggestedName: String) {
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "application/octet-stream"
            putExtra(Intent.EXTRA_TITLE, suggestedName)
        }
        exportSaveLauncher.launch(intent)
    }

    private fun openImportCharacterPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "text/plain"
            putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("text/plain", "application/octet-stream"))
        }
        importCharacterLauncher.launch(intent)
    }

    private fun openExportCharacterPicker(suggestedName: String) {
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "text/plain"
            putExtra(Intent.EXTRA_TITLE, suggestedName)
        }
        exportCharacterLauncher.launch(intent)
    }

    private fun openSaveMirrorPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
            addFlags(
                Intent.FLAG_GRANT_READ_URI_PERMISSION or
                    Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or
                    Intent.FLAG_GRANT_PREFIX_URI_PERMISSION
            )
        }
        pickSaveMirrorLauncher.launch(intent)
    }

    private fun openButtonIconPicker() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "image/*"
        }
        pickButtonIconLauncher.launch(intent)
    }

    // The launcher asks for the screen's fastest mode at its current size (120 Hz on the reference
    // phone, which otherwise ran the launcher at 60 Hz): every scroll and transition gets twice
    // the frames. The game sets its own rate.
    @Suppress("DEPRECATION")
    private fun preferFastestDisplayMode() {
        val d: Display = (if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) display else windowManager.defaultDisplay)
            ?: return
        val cur = d.mode
        val best = d.supportedModes
            .filter { it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight }
            .maxByOrNull { it.refreshRate } ?: return
        val attrs = window.attributes
        if (attrs.preferredDisplayModeId != best.modeId) {
            attrs.preferredDisplayModeId = best.modeId
            window.attributes = attrs
        }
    }

    // Highest refresh rate among the display's modes (60 when unknown).
    @Suppress("DEPRECATION")
    private fun maxDisplayRefreshHz(): Int {
        val d: Display? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            display
        } else {
            windowManager.defaultDisplay
        }
        val max = d?.supportedModes?.maxOfOrNull { it.refreshRate } ?: return 60
        return Math.round(max)
    }

    companion object {
        private const val STATE_SELECTED_TAB = "wse2.state.SELECTED_TAB"
        private const val PREFS_ALL_FILES = "wse2_all_files"
        private const val PREF_ALL_FILES_ASKED = "asked"

        const val EXTRA_TREE_URI = "wse2.extra.TREE_URI"
        const val EXTRA_MODULE_NAME = "wse2.extra.MODULE_NAME"
        const val EXTRA_GPU_DRIVER = "wse2.extra.GPU_DRIVER"
        const val EXTRA_RUN_MODULE = "wse2.extra.RUN_MODULE"
        // Set by R4ForegroundService's result notification.
        const val EXTRA_SHOW_R4_REPORT = "wse2.extra.SHOW_R4_REPORT"
    }
}
