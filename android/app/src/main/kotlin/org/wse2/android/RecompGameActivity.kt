package org.wse2.android

import org.wse2.android.launcher.UserStorage
import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.hardware.input.InputManager
import android.media.AudioDeviceCallback
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.net.Uri
import android.os.BatteryManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.Process
import android.os.SystemClock
import android.text.format.DateUtils
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.util.TypedValue
import android.view.Display
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.PointerIcon
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewConfiguration
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.Window
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedDispatcher
import androidx.activity.ComponentDialog
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.ui.platform.ComposeView
import org.wse2.android.launcher.ControlsEditorScreen
import org.wse2.android.launcher.ControlsInputTab
import org.wse2.android.launcher.DetectedModCatalog
import org.wse2.android.launcher.GamepadBindings
import org.wse2.android.launcher.ModuleControlsPrefs
import org.wse2.android.launcher.ModulePicturePrefs
import org.wse2.android.launcher.ModuleProfileStore
import org.wse2.android.launcher.R4Native
import org.wse2.android.launcher.RglConfigStore
import org.wse2.android.launcher.RunDiagnostics
import org.wse2.android.launcher.SaveManager
import org.wse2.android.launcher.TouchNames
import org.wse2.android.launcher.detectConnectedInputDevices
import org.wse2.android.launcher.theme.Wse2Theme
import java.io.File
import java.util.Locale
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.math.abs
import kotlin.math.roundToInt

// Phase 5 R5a/R6 live Vulkan presentation & input window (`docs/RECOMP_PLAN.md` "R5", "R6").
// Runs in its own isolated `:recomp` process so translated fixed-address game mappings and
// experimental GPU drivers never affect the launcher process.
class RecompGameActivity : Activity(), SurfaceHolder.Callback, SensorEventListener,
    InputManager.InputDeviceListener {

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLanguage.wrap(newBase))
    }

    private lateinit var rootContainer: FrameLayout
    private lateinit var surfaceView: SurfaceView
    private var customIconsView: CustomButtonIconsView? = null
    private lateinit var hudPill: TextView
    private lateinit var loadingOverlay: LinearLayout
    private lateinit var loadingStatusText: TextView
    private lateinit var editLayoutBar: LinearLayout
    private var quickOptionsOverlay: QuickOptionsOverlay? = null
    private var keyboardOverlay: InGameKeyboardOverlay? = null
    private var controlsEditorDialog: ComponentDialog? = null
    private var modKeysBannerView: View? = null
    private var modKeysBannerAutoHide: Runnable? = null
    private var detectedModCatalog: DetectedModCatalog = DetectedModCatalog()
    private var modKeysBannerShownThisSession = false
    // Bumped when a picked button image is saved, so the open editor reloads its icons.
    private val controlsIconRefresh = mutableIntStateOf(0)
    private var pendingIconButtonId: String? = null
    private var activityResumed = false
    // True only while the on-screen keyboard is open because the game asked for text.
    private var keyboardOpenedByGame = false
    private var tapDownX = 0f
    private var tapDownY = 0f
    private var tapSingleFinger = false
    private var gameTextScene = 0  // the screen that text box is on
    private var gameTextFocused = false  // a text box of the game has the focus (UI thread)

    private val started = AtomicBoolean(false)
    private val finishing = AtomicBoolean(false)
    private val firstFrameShown = AtomicBoolean(false)
    private var showFpsOverlay = false
    private var fpsPillCompact = false
    private var fpsPillXFrac = -1f
    private var fpsPillYFrac = -1f
    private var lastHudText = ""
    private var activeModule = "Native"
    private var layoutSnapshotBeforeEdit = ""

    // Live R6/P14 controls, picture & sound preferences (persisted per module via ModuleProfileStore).
    private var touchOpacity = 0.55f
    private var buttonScale = 1.0f
    private var lookSensitivity = 1.0f
    private var aimHold = true
    private var gyroEnabled = false
    private var showTouchControls = true
    private var forceCursorMode = false
    private var showButtonLabels = false
    private var wheelNeedsOverlay = false
    private var reduceMapButtonsToGestures = false
    private var tradeCtrlMode = 0
    private var gamepadDeadzone = 0.18f
    private var gamepadSensitivity = 1.0f
    private var soundVolume = 1.0f
    private var hapticsEnabled = true
    private var hapticWhenHit = true
    private var hapticWhenDealing = true
    private var hapticStrength = 60
    @Volatile private var externalKeyboard = false

    private var pictureSharpen = true
    private var pictureFxaa = false
    private var pictureTargetFps = 60
    private var savedFrameRateLimit = 60  // WSE2's own, until the running game tells it

    // 30-second battery drain telemetry sampler for sustained phone benchmarks.
    private val telemetryHandler = Handler(Looper.getMainLooper())
    private var batteryStartElapsedMs = 0L
    private var batteryStartPct = -1
    private val batterySampler = object : Runnable {
        override fun run() {
            if (isFinishing || isDestroyed || R4Native.loadError != null) return
            sampleBatteryTelemetry()
            // The limit may have changed in the game's own options.
            applyDisplayFrameRateIfOptedIn(null)
            telemetryHandler.postDelayed(this, 30_000L)
        }
    }

    // The phone slowing itself down for heat: noted in the report when it changes.
    private val thermalListener = PowerManager.OnThermalStatusChangedListener { status ->
        noteInReport("heat: ${RunDiagnostics.thermalName(status)}")
    }

    // Called once when added, then whenever headphones, Bluetooth, USB or a TV comes or goes.
    private val audioOutputs = object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(added: Array<out AudioDeviceInfo>?) = update()
        override fun onAudioDevicesRemoved(removed: Array<out AudioDeviceInfo>?) = update()

        private fun update() {
            val audio = getSystemService(Context.AUDIO_SERVICE) as? AudioManager ?: return
            val outputs = audio.getDevices(AudioManager.GET_DEVICES_OUTPUTS)
            R4Native.nativeSetPhoneSpeaker(outputs.isNotEmpty() && outputs.none { it.type in EXTERNAL_AUDIO_OUTPUTS })
        }
    }

    private fun noteInReport(line: String) {
        if (started.get() && R4Native.loadError == null) R4Native.nativeAppendReportLine(line)
    }

    // 20 Hz custom external PNG icon position refresh (active ONLY when custom icons exist).
    private val customIconsRefresher = object : Runnable {
        override fun run() {
            val view = customIconsView ?: return
            if (isFinishing || isDestroyed || R4Native.loadError != null) return
            if (view.width > 0 && view.height > 0 && started.get()) {
                val raw = R4Native.nativeGetCustomIconButtons(view.width, view.height)
                view.updatePositions(raw)
            }
            telemetryHandler.postDelayed(this, 50L)
        }
    }

    // Native mouse 5-button state bitmask diffing (prevents dropped button releases during chords).
    private var lastMouseButtonState = 0
    private var mouseInputSeen = false
    private var systemPointerHidden = false
    private val capturedPointerTracker = CapturedPointerTracker()

    // Physical keyboard tracking: prevents stuck keys (e.g. Shift from Shift+Esc) when overlays open
    // or window focus is lost, and composes international dead-key accents natively.
    private val pressedPhysicalKeys = HashMap<Int, NativeKeyboardMapper.KeyMapping>()
    private val deadKeyAccumulator = NativeKeyboardMapper.DeadKeyAccumulator()

    // Gamepad state snapshot for XInput 1.3 (D-pad keys and analog hat tracked separately).
    private var padKeyButtons = 0
    private var padHatButtons = 0
    private var padLt = 0
    private var padRt = 0
    private var padLx = 0
    private var padLy = 0
    private var padRx = 0
    private var padRy = 0
    private var padConnected = false
    private var inputManager: InputManager? = null

    // Optional gyroscope aiming sensor.
    private var sensorManager: SensorManager? = null
    private var gyroSensor: Sensor? = null
    private var lastGyroNs = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        activeModule = intent.getStringExtra(EXTRA_MODULE).orEmpty().ifEmpty { "Native" }
        loadPrefs()
        GameKeepAliveService.start(this)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        savedFrameRateLimit = RglConfigStore.activeFrameRateLimit(filesDir) ?: 60
        applyDisplayFrameRateIfOptedIn(null)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            }
        }
        window.decorView.setBackgroundColor(Color.BLACK)

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        gyroSensor = sensorManager?.getDefaultSensor(Sensor.TYPE_GYROSCOPE)
        inputManager = getSystemService(Context.INPUT_SERVICE) as? InputManager
        inputManager?.registerInputDeviceListener(this, null)

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            // Keep focus on surfaceView so Android delivers captured pointer events to it.
            isFocusable = false
            isFocusableInTouchMode = false
        }
        rootContainer = root
        showFpsOverlay = intent.getBooleanExtra(EXTRA_SHOW_FPS_OVERLAY, true)

        surfaceView = SurfaceView(this).apply {
            holder.addCallback(this@RecompGameActivity)
            isFocusable = true
            isFocusableInTouchMode = true
            setOnTouchListener { _, event -> handleTouchEvent(event) }
            setOnGenericMotionListener { _, event -> handleGenericMotionEvent(event) }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                setOnCapturedPointerListener { _, event -> handleCapturedPointerEvent(event) }
            }
        }
        root.addView(
            surfaceView,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )
        surfaceView.requestFocus()

        // Optional non-touch-intercepting overlay for user-picked external PNG button icons.
        rebuildCustomIconsView()

        var lastInsets: WindowInsets? = null
        fun updateSafeArea(v: View, insets: WindowInsets?) {
            if (v.width <= 0 || v.height <= 0 || R4Native.loadError != null) return
            val w = v.width.toFloat()
            val h = v.height.toFloat()
            val cutout = insets?.displayCutout
            if (cutout != null) {
                R4Native.nativeSetSafeArea(
                    cutout.safeInsetLeft / w,
                    cutout.safeInsetTop / h,
                    cutout.safeInsetRight / w,
                    cutout.safeInsetBottom / h
                )
            } else {
                R4Native.nativeSetSafeArea(0f, 0f, 0f, 0f)
            }
        }
        root.setOnApplyWindowInsetsListener { v, insets ->
            lastInsets = insets
            updateSafeArea(v, insets)
            insets
        }
        root.addOnLayoutChangeListener { v, _, _, _, _, _, _, _, _ ->
            updateSafeArea(v, lastInsets)
            if (surfaceView.width > 0 && surfaceView.height > 0 && R4Native.loadError == null) {
                R4Native.nativeSetSurfaceSize(surfaceView.width, surfaceView.height)
            }
            applyHudPillPosition()
        }

        val margin = dp(12)

        // Movable & compact-toggle FPS stats pill:
        // - Drag to move anywhere on screen (persisted per module)
        // - Tap to toggle compact minimal FPS badge vs full telemetry
        // - Long-press to open Launcher Quick Options
        hudPill = TextView(this).apply {
            text = getString(R.string.ingame_hud_starting)
            setTextColor(Color.WHITE)
            typeface = Typeface.MONOSPACE
            background = pillDrawable(0xB314161A.toInt())
        }
        var pillDownRawX = 0f
        var pillDownRawY = 0f
        var pillStartX = 0f
        var pillStartY = 0f
        var pillDragged = false
        var pillLongPressed = false
        val pillLongPressRunnable = Runnable {
            if (!pillDragged) {
                pillLongPressed = true
                showQuickDrawer()
            }
        }
        val dragSlopPx = dp(8).toFloat()
        hudPill.setOnTouchListener { v, ev ->
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    pillDownRawX = ev.rawX
                    pillDownRawY = ev.rawY
                    pillStartX = v.x
                    pillStartY = v.y
                    pillDragged = false
                    pillLongPressed = false
                    telemetryHandler.removeCallbacks(pillLongPressRunnable)
                    telemetryHandler.postDelayed(pillLongPressRunnable, 450L)
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = ev.rawX - pillDownRawX
                    val dy = ev.rawY - pillDownRawY
                    if (!pillDragged && (abs(dx) > dragSlopPx || abs(dy) > dragSlopPx)) {
                        pillDragged = true
                        telemetryHandler.removeCallbacks(pillLongPressRunnable)
                    }
                    if (pillDragged && rootContainer.width > v.width && rootContainer.height > v.height) {
                        val minPad = dp(4).toFloat()
                        val maxX = (rootContainer.width - v.width - minPad).coerceAtLeast(minPad)
                        val maxY = (rootContainer.height - v.height - minPad).coerceAtLeast(minPad)
                        v.x = (pillStartX + dx).coerceIn(minPad, maxX)
                        v.y = (pillStartY + dy).coerceIn(minPad, maxY)
                        // Every FPS text change relays out the screen, and the layout listener puts
                        // the badge back at the saved position: keep that position under the finger
                        // (saved to the profile on release), or the badge jumps back and forth.
                        fpsPillXFrac = (v.x / rootContainer.width.toFloat()).coerceIn(0f, 0.95f)
                        fpsPillYFrac = (v.y / rootContainer.height.toFloat()).coerceIn(0f, 0.95f)
                    }
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    telemetryHandler.removeCallbacks(pillLongPressRunnable)
                    if (pillDragged && rootContainer.width > 0 && rootContainer.height > 0) {
                        fpsPillXFrac = (v.x / rootContainer.width.toFloat()).coerceIn(0f, 0.95f)
                        fpsPillYFrac = (v.y / rootContainer.height.toFloat()).coerceIn(0f, 0.95f)
                        savePrefs()
                    } else if (!pillLongPressed && ev.actionMasked == MotionEvent.ACTION_UP) {
                        fpsPillCompact = !fpsPillCompact
                        applyHudPillStyle()
                        refreshHudPillText()
                        savePrefs()
                        v.post { applyHudPillPosition() }
                    }
                    true
                }
                else -> false
            }
        }
        applyHudPillStyle()
        root.addView(
            hudPill,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.CENTER_HORIZONTAL
            ).apply {
                setMargins(margin, margin, margin, margin)
            }
        )

        // P14.1 Branded iron-and-gold pre-warm loading overlay (fades out on first rendered frame).
        loadingStatusText = TextView(this).apply {
            text = getString(R.string.ingame_loading_status)
            setTextColor(0xFFBDB3A3.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            gravity = Gravity.CENTER
        }
        loadingOverlay = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(0xF0111215.toInt())
            setPadding(dp(28), dp(24), dp(28), dp(24))
            addView(TextView(this@RecompGameActivity).apply {
                text = getString(R.string.ingame_loading_title)
                setTextColor(0xFFC8A45D.toInt())
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                typeface = Typeface.DEFAULT_BOLD
                gravity = Gravity.CENTER
            })
            addView(TextView(this@RecompGameActivity).apply {
                text = activeModule
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 26f)
                typeface = Typeface.SERIF
                gravity = Gravity.CENTER
                setPadding(0, dp(4), 0, dp(16))
            })
            addView(ProgressBar(this@RecompGameActivity).apply {
                isIndeterminate = true
            })
            addView(loadingStatusText, LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(14) })
        }
        root.addView(
            loadingOverlay,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )

        // Minimal Iron & Gold Floating Touch Layout Editor banner (shown only while dragging buttons).
        val uiStyle = InGameStyle(this)
        editLayoutBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(14), dp(8), dp(10), dp(8))
            background = uiStyle.rounded(uiStyle.bgCard, 18, uiStyle.gold)
            visibility = View.GONE
            addView(uiStyle.label(getString(R.string.ingame_edit_layout_hint), 12.5f, uiStyle.goldText, uiStyle.manropeBold).apply {
                setPadding(0, 0, dp(12), 0)
            })
            addView(uiStyle.pillButton(getString(R.string.common_save), primary = true, sp = 12f, padH = 14, padV = 6) {
                finishLayoutEdit(save = true)
            })
            addView(
                uiStyle.pillButton(getString(R.string.common_reset), sp = 12f, padH = 12, padV = 6) {
                    if (R4Native.loadError == null) {
                        R4Native.nativeResetTouchLayout()
                    }
                },
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { marginStart = dp(6) }
            )
            addView(
                uiStyle.pillButton(getString(R.string.common_cancel), sp = 12f, padH = 12, padV = 6) {
                    finishLayoutEdit(save = false)
                },
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { marginStart = dp(6) }
            )
        }
        root.addView(
            editLayoutBar,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.CENTER_HORIZONTAL
            ).apply {
                setMargins(margin, margin, margin, margin)
            }
        )

        setContentView(root)
        applyImmersiveFullscreen()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT
            ) {
                handleBackNavigation()
            }
        }
    }

    // "No limit" in the launcher: phones with 6 GB of memory or less get 2048 instead, so
    // full-size textures do not push the game out of memory.
    private fun defaultMaxTextureSize(): Int {
        val memory = android.app.ActivityManager.MemoryInfo()
        (getSystemService(Context.ACTIVITY_SERVICE) as android.app.ActivityManager).getMemoryInfo(memory)
        return if (memory.totalMem in 1 until 7L * 1024 * 1024 * 1024) 2048 else 0
    }

    private fun handleBackNavigation() {
        when {
            keyboardOverlay?.isShowing == true -> keyboardOverlay?.dismiss()
            quickOptionsOverlay?.isShowing == true -> quickOptionsOverlay?.dismiss()
            editLayoutBar.visibility == View.VISIBLE -> finishLayoutEdit(save = false)
            else -> showQuickDrawer()
        }
    }

    override fun onPause() {
        super.onPause()
        activityResumed = false
        releasePressedPhysicalKeys()
        releaseGamepad()
        releaseMousePointerCapture(releaseButtons = true)
        unregisterGyro()
        telemetryHandler.removeCallbacks(customIconsRefresher)
        noteInReport("app: left the screen")
        if (started.get() && R4Native.loadError == null) {
            R4Native.nativeSetPaused(true)
        }
    }

    override fun onResume() {
        super.onResume()
        activityResumed = true
        noteInReport("app: back on the screen")
        applyImmersiveFullscreen()
        registerGyroIfEnabled()
        if (customIconsView != null) {
            telemetryHandler.removeCallbacks(customIconsRefresher)
            telemetryHandler.postDelayed(customIconsRefresher, 50L)
        }
        // The controls editor keeps the game paused until it closes (the image picker resumes us).
        if (started.get() && R4Native.loadError == null && controlsEditorDialog == null) {
            R4Native.nativeSetPaused(false)
        }
        updateMousePointerCapture()
    }

    private fun syncSurfaceAndFocusAfterWindowChange() {
        if (!activityResumed || isFinishing || isDestroyed) return
        applyImmersiveFullscreen()
        if (started.get() && R4Native.loadError == null && ::surfaceView.isInitialized) {
            if (surfaceView.width > 0 && surfaceView.height > 0) {
                R4Native.nativeSetSurfaceSize(surfaceView.width, surfaceView.height)
            }
            if (!surfaceView.hasFocus()) {
                surfaceView.requestFocus()
            }
        }
        updateMousePointerCapture()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            syncSurfaceAndFocusAfterWindowChange()
            if (::surfaceView.isInitialized) {
                surfaceView.post { syncSurfaceAndFocusAfterWindowChange() }
            }
        } else {
            releasePressedPhysicalKeys()
            releaseGamepad()
            releaseMousePointerCapture(releaseButtons = true)
            if (started.get() && R4Native.loadError == null) {
                R4Native.nativeReleaseInput()
            }
        }
    }

    override fun onMultiWindowModeChanged(isInMultiWindowMode: Boolean, newConfig: Configuration) {
        super.onMultiWindowModeChanged(isInMultiWindowMode, newConfig)
        releasePressedPhysicalKeys()
        releaseGamepad()
        releaseMousePointerCapture(releaseButtons = true)
        if (started.get() && R4Native.loadError == null) {
            R4Native.nativeReleaseInput()
        }
        if (::surfaceView.isInitialized) {
            surfaceView.post { syncSurfaceAndFocusAfterWindowChange() }
        }
        telemetryHandler.postDelayed({ syncSurfaceAndFocusAfterWindowChange() }, 200L)
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        if (::surfaceView.isInitialized) {
            surfaceView.post { syncSurfaceAndFocusAfterWindowChange() }
        }
    }

    override fun onPointerCaptureChanged(hasCapture: Boolean) {
        super.onPointerCaptureChanged(hasCapture)
        capturedPointerTracker.resetDeltas()
        if (!hasCapture) {
            releaseMousePointerCapture(releaseButtons = true)
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        handleBackNavigation()
    }

    // Screens taller than MAX_RENDER_LINES (QHD phones) get a surface of that height at the
    // view's shape, which the display scales up at no GPU cost, so the game draws ~44% fewer
    // pixels there. The game starts once the surface has that size (`surfaceChanged`).
    private var renderSize: Pair<Int, Int>? = null
    private var renderSizeChosen = false

    private fun cappedRenderSize(viewW: Int, viewH: Int): Pair<Int, Int>? =
        NativeKeyboardMapper.cappedLandscapeRenderSize(viewW, viewH, MAX_RENDER_LINES)

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (R4Native.loadError == null && !renderSizeChosen && surfaceView.width > 0 && surfaceView.height > 0) {
            renderSizeChosen = true
            renderSize = cappedRenderSize(surfaceView.width, surfaceView.height)
            renderSize?.let { (w, h) ->
                holder.setFixedSize(w, h)
                return
            }
        }
        val surface = holder.surface
        applyDisplayFrameRateIfOptedIn(surface)
        if (started.compareAndSet(false, true)) {
            startGameThread(surface)
        } else if (R4Native.loadError == null) {
            R4Native.nativeSetSurface(surface)
        }
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (R4Native.loadError == null && width > 0 && height > 0) {
            applyDisplayFrameRateIfOptedIn(holder.surface)
            // Touches arrive in view pixels, which differ from the surface's under a capped size.
            val viewW = surfaceView.width.takeIf { it > 0 } ?: width
            val viewH = surfaceView.height.takeIf { it > 0 } ?: height
            R4Native.nativeSetSurfaceSize(viewW, viewH)
            // A capped surface starts the game here, whatever size the system finally gave it.
            if (renderSize != null && started.compareAndSet(false, true)) {
                startGameThread(holder.surface)
            } else if (started.get()) {
                R4Native.nativeSetSurface(holder.surface)
            }
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        if (started.get() && R4Native.loadError == null) {
            R4Native.nativeSetSurface(null)
        }
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        noteInReport("memory warning from Android: level $level")
        if (level >= TRIM_MEMORY_RUNNING_MODERATE && R4Native.loadError == null) {
            R4Native.nativeTrimMemory()
        }
    }

    // Some phones (OnePlus) keep an app at 60 Hz until it asks for more, so a limit above 60 FPS was
    // never reached. Up to 60 the choice stays with the phone, which saves battery.
    @Suppress("DEPRECATION")
    private fun askForScreenRate() {
        val now = if (R4Native.loadError == null) R4Native.nativeGetFrameRateLimit() else -1
        val limit = if (now >= 0) now else savedFrameRateLimit
        val d: Display = (if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) display else windowManager.defaultDisplay)
            ?: return
        val cur = d.mode
        val rates = d.supportedModes
            .filter { it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight }
            .associate { it.modeId to it.refreshRate }
        val wanted = screenModeForLimit(limit, rates)
        val attrs = window.attributes
        if (attrs.preferredDisplayModeId != wanted) {
            attrs.preferredDisplayModeId = wanted
            window.attributes = attrs
        }
    }

    // Opt-in display refresh-rate lock for A/B testing (`<work>/r4/lock_refresh.on`, OFF by default).
    @Suppress("DEPRECATION")
    private fun applyDisplayFrameRateIfOptedIn(surface: Surface?) {
        val workDir = intent.getStringExtra(EXTRA_WORK_DIR).orEmpty()
        if (workDir.isEmpty() || !File(workDir, "r4/lock_refresh.on").isFile) {
            askForScreenRate()
            return
        }
        val targetHz = pictureTargetFps.coerceIn(30, 120).toFloat()
        val d: Display? = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            display
        } else {
            windowManager.defaultDisplay
        }
        if (d != null) {
            val cur = d.mode
            val sameSize = d.supportedModes.filter {
                it.physicalWidth == cur.physicalWidth && it.physicalHeight == cur.physicalHeight
            }
            val best = sameSize
                .filter { it.refreshRate >= targetHz - 0.5f }
                .minByOrNull { it.refreshRate }
                ?: sameSize.maxByOrNull { it.refreshRate }
            if (best != null) {
                val attrs = window.attributes
                if (attrs.preferredDisplayModeId != best.modeId) {
                    attrs.preferredDisplayModeId = best.modeId
                    window.attributes = attrs
                }
            }
        }
        if (surface != null && surface.isValid && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                surface.setFrameRate(targetHz, Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE)
            } catch (_: Throwable) {
            }
        }
    }

    private fun isMouseInputDevice(d: InputDevice, externalOnly: Boolean): Boolean =
        !d.isVirtual && (!externalOnly || d.isExternal) &&
            ((d.sources and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE ||
                (d.sources and InputDevice.SOURCE_MOUSE_RELATIVE) == InputDevice.SOURCE_MOUSE_RELATIVE)

    private fun hasConnectedMouseDevice(externalOnly: Boolean): Boolean =
        InputDevice.getDeviceIds().any { id ->
            val d = InputDevice.getDevice(id)
            d != null && isMouseInputDevice(d, externalOnly)
        }

    override fun onInputDeviceAdded(deviceId: Int) {
        val d = InputDevice.getDevice(deviceId) ?: return
        if (isMouseInputDevice(d, externalOnly = true) && started.get() && R4Native.loadError == null) {
            updateMousePointerCapture()
        }
        if (!d.isVirtual &&
            ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) &&
            started.get() && R4Native.loadError == null
        ) {
            padConnected = true
            pushGamepadState()
            if (firstFrameShown.get()) {
                maybeShowNewModKeysBanner()
            }
        }
    }
    override fun onInputDeviceChanged(deviceId: Int) {}
    override fun onInputDeviceRemoved(deviceId: Int) {
        if (R4Native.loadError != null) return
        if (padConnected) {
            val hasAnyGamepad = InputDevice.getDeviceIds().any { id ->
                val d = InputDevice.getDevice(id)
                d != null && !d.isVirtual &&
                    ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                        (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
            }
            if (!hasAnyGamepad) {
                padConnected = false
                padKeyButtons = 0
                padHatButtons = 0
                padLt = 0; padRt = 0; padLx = 0; padLy = 0; padRx = 0; padRy = 0
                pushGamepadState()
            }
        }
        val captureActive = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O &&
            ::surfaceView.isInitialized && surfaceView.hasPointerCapture()
        if ((mouseInputSeen || captureActive) && !hasConnectedMouseDevice(externalOnly = true)) {
            mouseInputSeen = false
            updateMousePointerCapture()
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        telemetryHandler.removeCallbacksAndMessages(null)
        try {
            (getSystemService(Context.POWER_SERVICE) as? PowerManager)?.removeThermalStatusListener(thermalListener)
        } catch (_: IllegalArgumentException) {
            // Not added: the game never got as far as starting.
        }
        inputManager?.unregisterInputDeviceListener(this)
        unregisterGyro()
        if (R4Native.loadError == null) {
            try {
                noteInReport(RunDiagnostics.CLOSING)
                R4Native.nativeFinishReport()
            } catch (_: Throwable) {
            }
        }
        GameKeepAliveService.stop(this)
        // End the isolated `:recomp` process so the next run starts with clean fixed-address maps.
        Process.killProcess(Process.myPid())
    }

    // ---- Multi-touch, Mouse, Keyboard & Gamepad Input ----

    private fun handleTouchEvent(event: MotionEvent): Boolean {
        if (!started.get() || R4Native.loadError != null) return false
        val src = event.source
        if ((src and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE &&
            event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE
        ) {
            handleMouseMotion(event)
            return true
        }
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val idx = event.actionIndex
                if (event.actionMasked == MotionEvent.ACTION_DOWN) {
                    tapDownX = event.x
                    tapDownY = event.y
                }
                tapSingleFinger = event.pointerCount == 1
                R4Native.nativeTouchEvent(event.getPointerId(idx), 0, event.getX(idx), event.getY(idx))
            }
            MotionEvent.ACTION_MOVE -> {
                for (i in 0 until event.pointerCount) {
                    R4Native.nativeTouchEvent(event.getPointerId(i), 2, event.getX(i), event.getY(i))
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                val idx = event.actionIndex
                R4Native.nativeTouchEvent(event.getPointerId(idx), 1, event.getX(idx), event.getY(idx))
                if (gameTextFocused && isShortTap(event)) reopenKeyboardAfterTap()
            }
            MotionEvent.ACTION_CANCEL -> {
                for (i in 0 until event.pointerCount) {
                    R4Native.nativeTouchEvent(event.getPointerId(i), 3, event.getX(i), event.getY(i))
                }
            }
        }
        return true
    }

    private fun syncMouseButtonState(buttonState: Int) {
        val diff = buttonState xor lastMouseButtonState
        if (diff == 0) return
        val masks = intArrayOf(
            MotionEvent.BUTTON_PRIMARY,
            MotionEvent.BUTTON_SECONDARY,
            MotionEvent.BUTTON_TERTIARY,
            MotionEvent.BUTTON_BACK,
            MotionEvent.BUTTON_FORWARD
        )
        for (idx in masks.indices) {
            val mask = masks[idx]
            if ((diff and mask) != 0) {
                R4Native.nativeMouseButton(idx, (buttonState and mask) != 0)
            }
        }
        lastMouseButtonState = buttonState
    }

    private fun setSystemPointerHidden(hide: Boolean) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.N || !::surfaceView.isInitialized) return
        if (hide == systemPointerHidden) return
        surfaceView.pointerIcon = if (hide) {
            PointerIcon.getSystemIcon(this, PointerIcon.TYPE_NULL)
        } else {
            null
        }
        systemPointerHidden = hide
    }

    private fun releaseMousePointerCapture(releaseButtons: Boolean = true, restorePointer: Boolean = true) {
        if (restorePointer) {
            setSystemPointerHidden(false)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && ::surfaceView.isInitialized && surfaceView.hasPointerCapture()) {
            surfaceView.releasePointerCapture()
        }
        if (releaseButtons) {
            capturedPointerTracker.reset()
            if (started.get() && R4Native.loadError == null) {
                syncMouseButtonState(0)
            } else {
                lastMouseButtonState = 0
            }
        } else {
            capturedPointerTracker.resetDeltas()
        }
    }

    private fun updateMousePointerCapture() {
        if (R4Native.loadError != null || !::surfaceView.isInitialized) return
        val overlayOpen = keyboardOverlay?.isShowing == true ||
            quickOptionsOverlay?.isShowing == true ||
            controlsEditorDialog != null ||
            (::loadingOverlay.isInitialized && loadingOverlay.visibility == View.VISIBLE) ||
            (::editLayoutBar.isInitialized && editLayoutBar.visibility == View.VISIBLE)
        val hasMouse = mouseInputSeen || hasConnectedMouseDevice(externalOnly = true)
        val activeGameSurface = started.get() && !overlayOpen && hasWindowFocus() && hasMouse
        setSystemPointerHidden(activeGameSurface)
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return
        val wantCapture = activeGameSurface && !R4Native.nativeIsCursorVisible()
        if (wantCapture && !surfaceView.hasPointerCapture()) {
            capturedPointerTracker.reset()
            syncMouseButtonState(0)
            if (!surfaceView.hasFocus()) {
                surfaceView.requestFocus()
            }
            surfaceView.requestPointerCapture()
        } else if (!wantCapture && surfaceView.hasPointerCapture()) {
            releaseMousePointerCapture(releaseButtons = true, restorePointer = !activeGameSurface)
        }
    }

    private fun handleMouseMotion(event: MotionEvent) {
        if (!started.get() || R4Native.loadError != null) return
        mouseInputSeen = true
        updateMousePointerCapture()
        R4Native.nativeMouseMove(event.x.roundToInt(), event.y.roundToInt(), false)
        val effectiveButtonState = capturedPointerTracker.resolveEffectiveButtonState(
            actionMasked = event.actionMasked,
            buttonState = event.buttonState,
            actionButton = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) event.actionButton else 0
        )
        syncMouseButtonState(effectiveButtonState)
    }

    private fun handleCapturedPointerEvent(event: MotionEvent): Boolean {
        if (!started.get() || R4Native.loadError != null) return false
        mouseInputSeen = true
        val actionMasked = event.actionMasked
        val cursorVisible = R4Native.nativeIsCursorVisible()
        if (!cursorVisible && CapturedPointerTracker.isMotionAction(actionMasked)) {
            var rawDx = 0f
            var rawDy = 0f
            val historySize = event.historySize
            val axisRelativeOnly = CapturedPointerTracker.shouldUseAxisRelativeOnly(event.source)
            if (!axisRelativeOnly) {
                for (h in 0 until historySize) {
                    rawDx += event.getHistoricalX(h)
                    rawDy += event.getHistoricalY(h)
                }
                rawDx += event.x
                rawDy += event.y
            }
            if (axisRelativeOnly || (rawDx == 0f && rawDy == 0f)) {
                for (h in 0 until historySize) {
                    rawDx += event.getHistoricalAxisValue(MotionEvent.AXIS_RELATIVE_X, h)
                    rawDy += event.getHistoricalAxisValue(MotionEvent.AXIS_RELATIVE_Y, h)
                }
                rawDx += event.getAxisValue(MotionEvent.AXIS_RELATIVE_X)
                rawDy += event.getAxisValue(MotionEvent.AXIS_RELATIVE_Y)
            }
            val (dx, dy) = capturedPointerTracker.accumulateDelta(rawDx, rawDy)
            if (dx != 0 || dy != 0) {
                R4Native.nativeMouseMove(dx, dy, true)
            }
        }
        val effectiveButtonState = capturedPointerTracker.resolveEffectiveButtonState(
            actionMasked = actionMasked,
            buttonState = event.buttonState,
            actionButton = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) event.actionButton else 0
        )
        syncMouseButtonState(effectiveButtonState)
        if (actionMasked == MotionEvent.ACTION_SCROLL) {
            val v = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
            if (v != 0f) R4Native.nativeMouseWheel((v * 120f).roundToInt())
        }
        if (cursorVisible && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            // The cursor came back: deliver this event's clicks and wheel first, then hand off cleanly.
            releaseMousePointerCapture(releaseButtons = true, restorePointer = false)
        }
        return true
    }

    private fun handleGenericMotionEvent(event: MotionEvent): Boolean {
        if (!started.get() || R4Native.loadError != null) return false
        val src = event.source
        if ((src and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK ||
            (src and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
        ) {
            padConnected = true
            padLx = (event.getAxisValue(MotionEvent.AXIS_X) * 32767f).roundToInt().coerceIn(-32768, 32767)
            padLy = (-event.getAxisValue(MotionEvent.AXIS_Y) * 32767f).roundToInt().coerceIn(-32768, 32767)
            // Support both AXIS_Z/RZ (Xbox/Standard) and AXIS_RX/RY (PlayStation/Switch/HID) right sticks.
            val zVal = event.getAxisValue(MotionEvent.AXIS_Z)
            val rzVal = event.getAxisValue(MotionEvent.AXIS_RZ)
            val rxFallback = event.getAxisValue(MotionEvent.AXIS_RX)
            val ryFallback = event.getAxisValue(MotionEvent.AXIS_RY)
            val rx = if (abs(zVal) >= abs(rxFallback)) zVal else rxFallback
            val ry = if (abs(rzVal) >= abs(ryFallback)) rzVal else ryFallback
            padRx = (rx * 32767f).roundToInt().coerceIn(-32768, 32767)
            padRy = (-ry * 32767f).roundToInt().coerceIn(-32768, 32767)
            val lt = maxOf(event.getAxisValue(MotionEvent.AXIS_LTRIGGER), event.getAxisValue(MotionEvent.AXIS_BRAKE))
            val rt = maxOf(event.getAxisValue(MotionEvent.AXIS_RTRIGGER), event.getAxisValue(MotionEvent.AXIS_GAS))
            padLt = (lt * 255f).roundToInt().coerceIn(0, 255)
            padRt = (rt * 255f).roundToInt().coerceIn(0, 255)
            val hx = event.getAxisValue(MotionEvent.AXIS_HAT_X)
            val hy = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
            padHatButtons =
                (if (hy < -0.5f) 0x0001 else 0) or
                (if (hy > 0.5f) 0x0002 else 0) or
                (if (hx < -0.5f) 0x0004 else 0) or
                (if (hx > 0.5f) 0x0008 else 0)
            pushGamepadState()
            return true
        }
        if ((src and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE) {
            mouseInputSeen = true
            when (event.actionMasked) {
                MotionEvent.ACTION_HOVER_MOVE -> {
                    updateMousePointerCapture()
                    R4Native.nativeMouseMove(event.x.roundToInt(), event.y.roundToInt(), false)
                    // Non-captured hover cannot occur while a primary click is held; release stale synthetic LMB if any.
                    val effective = capturedPointerTracker.resolveEffectiveButtonState(
                        actionMasked = MotionEvent.ACTION_UP,
                        buttonState = event.buttonState,
                        actionButton = 0
                    )
                    syncMouseButtonState(effective)
                }
                MotionEvent.ACTION_BUTTON_PRESS, MotionEvent.ACTION_BUTTON_RELEASE -> {
                    updateMousePointerCapture()
                    R4Native.nativeMouseMove(event.x.roundToInt(), event.y.roundToInt(), false)
                    val effective = capturedPointerTracker.resolveEffectiveButtonState(
                        actionMasked = event.actionMasked,
                        buttonState = event.buttonState,
                        actionButton = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) event.actionButton else 0
                    )
                    syncMouseButtonState(effective)
                }
                MotionEvent.ACTION_SCROLL -> {
                    val v = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
                    if (v != 0f) R4Native.nativeMouseWheel((v * 120f).roundToInt())
                }
            }
            return true
        }
        return false
    }

    private fun releasePressedPhysicalKeys() {
        deadKeyAccumulator.reset()
        if (pressedPhysicalKeys.isEmpty()) return
        if (started.get() && R4Native.loadError == null) {
            for (mapping in pressedPhysicalKeys.values) {
                R4Native.nativeKeyEvent(mapping.dik, mapping.vk, false)
            }
        }
        pressedPhysicalKeys.clear()
    }

    @Suppress("DEPRECATION")
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (!started.get() || R4Native.loadError != null) return super.dispatchKeyEvent(event)
        if (keyboardOverlay?.isShowing == true && event.keyCode != KeyEvent.KEYCODE_BACK) {
            return super.dispatchKeyEvent(event)
        }
        // Some Bluetooth keyboards / IMEs emit ACTION_MULTIPLE with a UTF-8 characters string.
        if (event.action == KeyEvent.ACTION_MULTIPLE) {
            val chars = event.characters
            if (!chars.isNullOrEmpty() && quickOptionsOverlay?.isShowing != true) {
                deadKeyAccumulator.reset()
                R4Native.nativeTextInput(chars)
                return true
            }
            return super.dispatchKeyEvent(event)
        }
        val down = event.action == KeyEvent.ACTION_DOWN
        if (event.action != KeyEvent.ACTION_DOWN && event.action != KeyEvent.ACTION_UP) {
            return super.dispatchKeyEvent(event)
        }
        // Prevent right-click mouse button synthesized KEYCODE_BACK from opening Launcher Options.
        if (event.keyCode == KeyEvent.KEYCODE_BACK &&
            CapturedPointerTracker.isMouseKeySource(event.source)
        ) {
            return true
        }
        if (quickOptionsOverlay?.isShowing == true) {
            val isPlainF11 = event.keyCode == KeyEvent.KEYCODE_F11 &&
                !event.isShiftPressed && !event.isCtrlPressed && !event.isAltPressed
            if (event.keyCode == KeyEvent.KEYCODE_ESCAPE ||
                isPlainF11 ||
                event.keyCode == KeyEvent.KEYCODE_BUTTON_B ||
                event.keyCode == KeyEvent.KEYCODE_BUTTON_SELECT ||
                event.keyCode == KeyEvent.KEYCODE_BACK
            ) {
                if (down && event.repeatCount == 0) {
                    quickOptionsOverlay?.dismiss()
                }
                return true
            }
            // Controller A presses the selected row (the D-pad moves between rows).
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_A) {
                return super.dispatchKeyEvent(
                    KeyEvent(event.downTime, event.eventTime, event.action, KeyEvent.KEYCODE_DPAD_CENTER,
                        event.repeatCount, event.metaState, event.deviceId, event.scanCode, event.flags, event.source)
                )
            }
            return super.dispatchKeyEvent(event)
        }
        // Normalize OEM/Bluetooth keyboards that send Linux KEY_ESC (scanCode=1) as KEYCODE_BACK.
        val isHardwareEscAsBack = event.keyCode == KeyEvent.KEYCODE_BACK &&
            event.scanCode == NativeKeyboardMapper.LINUX_SCANCODE_ESC
        val effectiveKeyCode = if (isHardwareEscAsBack) KeyEvent.KEYCODE_ESCAPE else event.keyCode

        // Physical keyboard shortcut for Launcher Quick Options: Shift+Esc or plain F11
        // (plain Esc and Ctrl+F11 Edit Mode Stop Time go straight to Warband like on PC!).
        if (down && event.repeatCount == 0 &&
            NativeKeyboardMapper.isLauncherQuickMenuShortcut(
                effectiveKeyCode, event.isShiftPressed, event.isCtrlPressed, event.isAltPressed
            )
        ) {
            showQuickDrawer()
            return true
        }
        // Many controllers send their D-pad as plain D-pad keys (source DPAD, not GAMEPAD): they
        // are still controller buttons, never the keyboard's arrow keys. Exclude alphabetic
        // physical keyboards from joystick/DPAD heuristic so composite USB/BT keyboards never
        // lose their arrow keys, while still allowing dedicated SOURCE_GAMEPAD buttons on hybrids.
        val isPhysKeyboard = NativeKeyboardMapper.isAlphabeticPhysicalKeyboard(event.device)
        val fromGamepad = KeyEvent.isGamepadButton(event.keyCode) ||
            (event.source and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (!isPhysKeyboard && (
                (event.source and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK ||
                    (isDpadKey(event.keyCode) && isGamepadDevice(event.device))
                ))
        if (fromGamepad) {
            // A held button repeats its press: after `releaseGamepad` that must not press it again.
            if (down && event.repeatCount > 0 &&
                (event.keyCode == KeyEvent.KEYCODE_BUTTON_L2 || event.keyCode == KeyEvent.KEYCODE_BUTTON_R2 ||
                    event.keyCode == KeyEvent.KEYCODE_BACK || mapGamepadButton(event.keyCode) != 0)
            ) {
                return true
            }
            // Digital L2/R2 trigger fallback for controllers that report key events instead of analog axes.
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_L2) {
                padConnected = true
                padLt = if (down) 255 else 0
                pushGamepadState()
                return true
            }
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_R2) {
                padConnected = true
                padRt = if (down) 255 else 0
                pushGamepadState()
                return true
            }
            val padBit = if (event.keyCode == KeyEvent.KEYCODE_BACK) {
                0x0020 // XINPUT_GAMEPAD_BACK -> Launcher Quick Options
            } else {
                mapGamepadButton(event.keyCode)
            }
            if (padBit != 0) {
                padConnected = true
                padKeyButtons = if (down) (padKeyButtons or padBit) else (padKeyButtons and padBit.inv())
                pushGamepadState()
                return true
            }
        }
        val mapping = NativeKeyboardMapper.mapKey(event.keyCode, event.scanCode)
        val dik = mapping.dik
        val vk = mapping.vk
        if (dik != 0 || vk != 0) {
            val physKey = (dik shl 16) or (vk and 0xFFFF)
            if (down) {
                pressedPhysicalKeys[physKey] = mapping
            } else {
                pressedPhysicalKeys.remove(physKey)
            }
            // Forward repeats as well: DirectInput deduplicates held keys while USER32 receives
            // native WM_KEYDOWN repeats (so holding arrows/Backspace/Delete works just like PC).
            R4Native.nativeKeyEvent(dik, vk, down)
            if (down && (!event.isCtrlPressed || event.isAltPressed)) {
                when (effectiveKeyCode) {
                    KeyEvent.KEYCODE_DEL -> {
                        deadKeyAccumulator.reset()
                        R4Native.nativeCharInput(0x08, dik)
                    }
                    KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> {
                        deadKeyAccumulator.reset()
                        R4Native.nativeCharInput(0x0D, dik)
                    }
                    KeyEvent.KEYCODE_TAB -> {
                        deadKeyAccumulator.reset()
                        R4Native.nativeCharInput(0x09, dik)
                    }
                    KeyEvent.KEYCODE_ESCAPE,
                    KeyEvent.KEYCODE_DPAD_UP,
                    KeyEvent.KEYCODE_DPAD_DOWN,
                    KeyEvent.KEYCODE_DPAD_LEFT,
                    KeyEvent.KEYCODE_DPAD_RIGHT,
                    KeyEvent.KEYCODE_MOVE_HOME,
                    KeyEvent.KEYCODE_MOVE_END,
                    KeyEvent.KEYCODE_PAGE_UP,
                    KeyEvent.KEYCODE_PAGE_DOWN,
                    KeyEvent.KEYCODE_INSERT,
                    KeyEvent.KEYCODE_FORWARD_DEL,
                    KeyEvent.KEYCODE_F1,
                    KeyEvent.KEYCODE_F2,
                    KeyEvent.KEYCODE_F3,
                    KeyEvent.KEYCODE_F4,
                    KeyEvent.KEYCODE_F5,
                    KeyEvent.KEYCODE_F6,
                    KeyEvent.KEYCODE_F7,
                    KeyEvent.KEYCODE_F8,
                    KeyEvent.KEYCODE_F9,
                    KeyEvent.KEYCODE_F10,
                    KeyEvent.KEYCODE_F11,
                    KeyEvent.KEYCODE_F12 -> {
                        deadKeyAccumulator.reset()
                    }
                    else -> {
                        val uni = event.unicodeChar
                        if (uni != 0) {
                            for (cp in deadKeyAccumulator.consume(uni)) {
                                if (cp in 0x20..0xFFFF) {
                                    R4Native.nativeCharInput(cp, dik)
                                }
                            }
                        }
                    }
                }
            }
            return true
        }
        if (down && event.unicodeChar != 0 && (!event.isCtrlPressed || event.isAltPressed)) {
            for (cp in deadKeyAccumulator.consume(event.unicodeChar)) {
                if (cp in 0x20..0xFFFF) {
                    R4Native.nativeCharInput(cp, 0)
                }
            }
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    private fun isDpadKey(keyCode: Int): Boolean = keyCode == KeyEvent.KEYCODE_DPAD_UP ||
        keyCode == KeyEvent.KEYCODE_DPAD_DOWN || keyCode == KeyEvent.KEYCODE_DPAD_LEFT ||
        keyCode == KeyEvent.KEYCODE_DPAD_RIGHT

    private fun isGamepadDevice(d: InputDevice?): Boolean = d != null && !d.isVirtual &&
        ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
            (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)

    // Controller sticks go to the game whichever view has focus (the drawer or the FPS badge can
    // take it); with the quick menu open they are left to Android, which turns them into D-pad moves.
    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        val src = event.source
        val joystick = (src and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK ||
            (src and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
        if (joystick && quickOptionsOverlay?.isShowing != true && keyboardOverlay?.isShowing != true &&
            handleGenericMotionEvent(event)
        ) {
            return true
        }
        if (joystick && started.get() && R4Native.loadError == null &&
            (padLx or padLy or padRx or padRy or padLt or padRt) != 0
        ) {
            // A menu of the app is open: the game's character must not keep walking.
            padLx = 0; padLy = 0; padRx = 0; padRy = 0; padLt = 0; padRt = 0
            pushGamepadState()
        }
        return super.dispatchGenericMotionEvent(event)
    }

    // Lets go of everything on the controller. A menu of the app, or another app, gets the button-up
    // events from here on, and a button that stayed "down" would do nothing on its next press.
    private fun releaseGamepad() {
        if ((padKeyButtons or padHatButtons or padLx or padLy or padRx or padRy or padLt or padRt) == 0) return
        padKeyButtons = 0; padHatButtons = 0
        padLx = 0; padLy = 0; padRx = 0; padRy = 0; padLt = 0; padRt = 0
        if (started.get() && R4Native.loadError == null) pushGamepadState()
    }

    private fun pushGamepadState() {
        R4Native.nativeGamepadState(
            0, padConnected, padKeyButtons or padHatButtons, padLt, padRt, padLx, padLy, padRx, padRy
        )
    }

    private fun mapGamepadButton(keyCode: Int): Int = when (keyCode) {
        KeyEvent.KEYCODE_DPAD_UP -> 0x0001
        KeyEvent.KEYCODE_DPAD_DOWN -> 0x0002
        KeyEvent.KEYCODE_DPAD_LEFT -> 0x0004
        KeyEvent.KEYCODE_DPAD_RIGHT -> 0x0008
        KeyEvent.KEYCODE_BUTTON_START -> 0x0010
        KeyEvent.KEYCODE_BUTTON_SELECT -> 0x0020
        KeyEvent.KEYCODE_BUTTON_THUMBL -> 0x0040
        KeyEvent.KEYCODE_BUTTON_THUMBR -> 0x0080
        KeyEvent.KEYCODE_BUTTON_L1 -> 0x0100
        KeyEvent.KEYCODE_BUTTON_R1 -> 0x0200
        KeyEvent.KEYCODE_BUTTON_A -> 0x1000
        KeyEvent.KEYCODE_BUTTON_B -> 0x2000
        KeyEvent.KEYCODE_BUTTON_X -> 0x4000
        KeyEvent.KEYCODE_BUTTON_Y -> 0x8000
        else -> 0
    }

    // ---- Opt-in Gyro Aiming ----

    private fun registerGyroIfEnabled() {
        val sm = sensorManager ?: return
        val gs = gyroSensor ?: return
        if (gyroEnabled) {
            lastGyroNs = 0L
            sm.registerListener(this, gs, SensorManager.SENSOR_DELAY_GAME)
        }
    }

    private fun unregisterGyro() {
        sensorManager?.unregisterListener(this)
        lastGyroNs = 0L
    }

    @Suppress("DEPRECATION")
    override fun onSensorChanged(event: SensorEvent) {
        if (!gyroEnabled || !started.get() || R4Native.loadError != null) return
        if (event.sensor.type != Sensor.TYPE_GYROSCOPE) return
        val nowNs = event.timestamp
        if (lastGyroNs != 0L && nowNs > lastGyroNs) {
            val dt = (nowNs - lastGyroNs) * 1e-9f
            val rot = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                display?.rotation ?: Surface.ROTATION_90
            } else {
                windowManager.defaultDisplay?.rotation ?: Surface.ROTATION_90
            }
            R4Native.nativeGyroSample(event.values[0], event.values[1], dt, rot == Surface.ROTATION_270)
        }
        lastGyroNs = nowNs
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    // ---- Combat Haptics (VibrationEffect) ----

    @Suppress("DEPRECATION")
    private fun triggerHapticPulse(durationMs: Int, amplitude: Int) {
        if (!hapticsEnabled || durationMs <= 0 || amplitude <= 0) return
        try {
            val vib = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                (getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as? VibratorManager)?.defaultVibrator
            } else {
                getSystemService(Context.VIBRATOR_SERVICE) as? Vibrator
            } ?: return
            if (!vib.hasVibrator()) return
            val clampedAmp = amplitude.coerceIn(1, 255)
            val clampedMs = durationMs.coerceIn(8, 120).toLong()
            vib.vibrate(VibrationEffect.createOneShot(clampedMs, clampedAmp))
        } catch (_: Throwable) {
        }
    }

    // ---- Minimal Iron & Gold Keyboard Bar & Quick Options Side-Sheet ----

    private fun pulseKey(dik: Int, vk: Int, ctrl: Boolean = false, alt: Boolean = false) {
        if (R4Native.loadError != null) return
        if (ctrl) R4Native.nativeVirtualKeyEvent(0x1D, 0x11, true)
        if (alt) R4Native.nativeVirtualKeyEvent(0x38, 0x12, true)
        R4Native.nativeVirtualKeyEvent(dik, vk, true)
        telemetryHandler.postDelayed({
            if (R4Native.loadError != null) return@postDelayed
            R4Native.nativeVirtualKeyEvent(dik, vk, false)
            if (alt) R4Native.nativeVirtualKeyEvent(0x38, 0x12, false)
            if (ctrl) R4Native.nativeVirtualKeyEvent(0x1D, 0x11, false)
        }, 55L)
    }

    private fun showSoftKeyboardDialog() {
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            releasePressedPhysicalKeys()
            releaseMousePointerCapture(releaseButtons = true)
            quickOptionsOverlay?.dismiss(notifyDismissed = false)
            if (keyboardOverlay?.isShowing == true) return@runOnUiThread
            val kbd = InGameKeyboardOverlay(
                activity = this,
                parent = rootContainer,
                onText = { txt ->
                    if (R4Native.loadError == null) {
                        R4Native.nativeTextInput(txt)
                    }
                },
                onKeyPulse = { dik, vk, ctrl, alt ->
                    pulseKey(dik, vk, ctrl, alt)
                },
                // Back closed the phone's keyboard: one that a text box opened goes away whole, so the
                // next tap on the box opens it again. One the player opened keeps its row of keys.
                onSystemKeyboardClosed = {
                    if (keyboardOpenedByGame) keyboardOverlay?.dismiss()
                },
                onDismissed = {
                    keyboardOverlay = null
                    keyboardOpenedByGame = false
                    applyImmersiveFullscreen()
                    updateMousePointerCapture()
                }
            )
            keyboardOverlay = kbd
            releaseGamepad()
            kbd.show()
        }
    }

    private fun showQuickDrawer() {
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            releasePressedPhysicalKeys()
            releaseGamepad()
            releaseMousePointerCapture(releaseButtons = true)
            keyboardOverlay?.dismiss()
            if (quickOptionsOverlay?.isShowing == true) return@runOnUiThread
            val cb = object : QuickOptionsOverlay.Callbacks {
                override var pictureTargetFps: Int
                    get() = frameRateLimit()
                    set(value) { setFrameRateLimit(value) }
                override var pictureSharpen: Boolean
                    get() = this@RecompGameActivity.pictureSharpen
                    set(value) { this@RecompGameActivity.pictureSharpen = value }
                override var pictureFxaa: Boolean
                    get() = this@RecompGameActivity.pictureFxaa
                    set(value) { this@RecompGameActivity.pictureFxaa = value }
                override var showTouchControls: Boolean
                    get() = this@RecompGameActivity.showTouchControls
                    set(value) { this@RecompGameActivity.showTouchControls = value }
                override var forceCursorMode: Boolean
                    get() = this@RecompGameActivity.forceCursorMode
                    set(value) { this@RecompGameActivity.forceCursorMode = value }
                override var aimHold: Boolean
                    get() = this@RecompGameActivity.aimHold
                    set(value) { this@RecompGameActivity.aimHold = value }
                override var gyroEnabled: Boolean
                    get() = this@RecompGameActivity.gyroEnabled
                    set(value) {
                        this@RecompGameActivity.gyroEnabled = value
                        if (value) registerGyroIfEnabled() else unregisterGyro()
                    }
                override var touchOpacity: Float
                    get() = this@RecompGameActivity.touchOpacity
                    set(value) { this@RecompGameActivity.touchOpacity = value }
                override var buttonScale: Float
                    get() = this@RecompGameActivity.buttonScale
                    set(value) { this@RecompGameActivity.buttonScale = value }
                override var lookSensitivity: Float
                    get() = this@RecompGameActivity.lookSensitivity
                    set(value) { this@RecompGameActivity.lookSensitivity = value }
                override var showButtonLabels: Boolean
                    get() = this@RecompGameActivity.showButtonLabels
                    set(value) { this@RecompGameActivity.showButtonLabels = value }
                override var reduceMapButtonsToGestures: Boolean
                    get() = this@RecompGameActivity.reduceMapButtonsToGestures
                    set(value) { this@RecompGameActivity.reduceMapButtonsToGestures = value }
                override var tradeCtrlMode: Int
                    get() = this@RecompGameActivity.tradeCtrlMode
                    set(value) { this@RecompGameActivity.tradeCtrlMode = value }
                override var gamepadSensitivity: Float
                    get() = this@RecompGameActivity.gamepadSensitivity
                    set(value) { this@RecompGameActivity.gamepadSensitivity = value }
                override var soundVolume: Float
                    get() = this@RecompGameActivity.soundVolume
                    set(value) { this@RecompGameActivity.soundVolume = value }
                override var hapticsEnabled: Boolean
                    get() = this@RecompGameActivity.hapticsEnabled
                    set(value) { this@RecompGameActivity.hapticsEnabled = value }
                override var hapticWhenHit: Boolean
                    get() = this@RecompGameActivity.hapticWhenHit
                    set(value) { this@RecompGameActivity.hapticWhenHit = value }
                override var hapticWhenDealing: Boolean
                    get() = this@RecompGameActivity.hapticWhenDealing
                    set(value) { this@RecompGameActivity.hapticWhenDealing = value }
                override var hapticStrength: Int
                    get() = this@RecompGameActivity.hapticStrength
                    set(value) { this@RecompGameActivity.hapticStrength = value }
                override var showFpsOverlay: Boolean
                    get() = this@RecompGameActivity.showFpsOverlay
                    set(value) { this@RecompGameActivity.showFpsOverlay = value }
                override var fpsPillCompact: Boolean
                    get() = this@RecompGameActivity.fpsPillCompact
                    set(value) { this@RecompGameActivity.fpsPillCompact = value }

                override fun onGraphicsChanged() = pushGraphicsConfig()
                override fun onControlsChanged() = pushLiveConfig()
                override fun onForceCursorModeChanged(enabled: Boolean) {
                    this@RecompGameActivity.forceCursorMode = enabled
                    if (R4Native.loadError == null) {
                        runCatching { R4Native.nativeSetForceCursorMode(enabled) }
                    }
                }
                override fun onFpsOverlayChanged(show: Boolean) {
                    hudPill.visibility = if (show) View.VISIBLE else View.GONE
                    getSharedPreferences("wse2_launcher", Context.MODE_PRIVATE)
                        .edit()
                        .putBoolean("show_fps_overlay", show)
                        .apply()
                }
                override fun onFpsCompactChanged(compact: Boolean) {
                    fpsPillCompact = compact
                    applyHudPillStyle()
                    refreshHudPillText()
                    savePrefs()
                    hudPill.post { applyHudPillPosition() }
                }
                override fun onResetFpsPillPosition() {
                    fpsPillXFrac = -1f
                    fpsPillYFrac = -1f
                    savePrefs()
                    applyHudPillPosition()
                }
                override fun onOpenKeyboard() = showSoftKeyboardDialog()
                override fun onOpenControlsEditor() = showControlsEditor()
                override fun onEnterLayoutEdit() = enterLayoutEditMode()
                override fun onSendEscape() {
                    pulseKey(0x01, 0x1B)
                    applyImmersiveFullscreen()
                }
                override fun onSendQuickSave() {
                    pulseKey(0x58, 0x7B)
                    applyImmersiveFullscreen()
                }
                override fun onExitGame() = exitAndFinish()
                override fun onDismissed() {
                    quickOptionsOverlay = null
                    applyImmersiveFullscreen()
                    updateMousePointerCapture()
                }
            }
            val overlay = QuickOptionsOverlay(
                activity = this,
                parent = rootContainer,
                moduleName = activeModule,
                telemetryText = lastHudText,
                callbacks = cb
            )
            quickOptionsOverlay = overlay
            overlay.show()
        }
    }

    // The game asked for text (text_focus_on) or stopped asking (text_focus_off). May come from
    // the game thread and repeat: only the first "on" opens the keyboard, and "off" closes it only
    // if it was opened that way (never one the player opened with the Keyboard button).
    private fun onGameTextFocus(focused: Boolean) {
        runOnUiThread {
            if (isFinishing || isDestroyed) return@runOnUiThread
            gameTextFocused = focused
            if (focused) gameTextScene = R4Native.nativeCurrentScene()
            if (focused) {
                if (externalKeyboard || detectConnectedInputDevices().hasKeyboard || keyboardOverlay?.isShowing == true) {
                    return@runOnUiThread
                }
                if (controlsEditorDialog != null || quickOptionsOverlay?.isShowing == true) return@runOnUiThread
                showSoftKeyboardDialog() // on the UI thread this runs at once
                keyboardOpenedByGame = keyboardOverlay?.isShowing == true
            } else if (keyboardOpenedByGame) {
                keyboardOpenedByGame = false
                keyboardOverlay?.dismiss()
            }
        }
    }

    // One finger, down and up again at the same place, that the game itself got.
    private fun isShortTap(up: MotionEvent): Boolean {
        val slop = ViewConfiguration.get(this).scaledTouchSlop
        return up.actionMasked == MotionEvent.ACTION_UP && tapSingleFinger &&
            up.eventTime - up.downTime < ViewConfiguration.getLongPressTimeout() &&
            abs(up.x - tapDownX) <= slop && abs(up.y - tapDownY) <= slop &&
            !R4Native.nativeLastTouchOnControl()
    }

    // The player closed the keyboard and tapped the same text box again. The game reports only
    // changes, so nothing comes from it; a tap elsewhere in the game takes the focus away first. On
    // another screen the text box is gone, whether or not the game said so.
    private fun reopenKeyboardAfterTap() {
        telemetryHandler.postDelayed({
            if (gameTextFocused && keyboardOverlay?.isShowing != true && R4Native.nativeIsCursorVisible() &&
                R4Native.nativeCurrentScene() == gameTextScene
            ) {
                onGameTextFocus(true)
            }
        }, 250L)
    }

    // Full-screen launcher Controls Editor over the paused game; on close the game takes the new
    // layout and settings at once.
    private fun showControlsEditor(initialTab: ControlsInputTab = ControlsInputTab.TOUCH) {
        runOnUiThread {
            if (isFinishing || isDestroyed || controlsEditorDialog != null) return@runOnUiThread
            dismissModKeysBanner()
            releasePressedPhysicalKeys()
            releaseMousePointerCapture(releaseButtons = true)
            keyboardOverlay?.dismiss()
            quickOptionsOverlay?.dismiss(notifyDismissed = false)
            if (editLayoutBar.visibility == View.VISIBLE) finishLayoutEdit(save = false)
            // The editor reads the saved files: save what the game menu changed first.
            savePrefs()
            if (started.get() && R4Native.loadError == null) {
                R4Native.nativeSetPaused(true)
            }
            val dialog = ComponentDialog(this, android.R.style.Theme_DeviceDefault_NoActionBar_Fullscreen)
            val content = ComposeView(dialog.context).apply {
                setContent {
                    Wse2Theme {
                        ControlsEditorScreen(
                            moduleName = activeModule,
                            iconRefreshVersion = controlsIconRefresh.intValue,
                            onRequestPickExternalIcon = { buttonId -> openButtonIconPicker(buttonId) },
                            onClose = { dialog.dismiss() },
                            initialTab = initialTab
                        )
                    }
                }
            }
            dialog.setContentView(content)
            dialog.setOnDismissListener { onControlsEditorClosed() }
            dialog.window?.let { w ->
                w.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                    w.attributes = w.attributes.apply {
                        layoutInDisplayCutoutMode =
                            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
                    }
                }
            }
            controlsEditorDialog = dialog
            releaseGamepad()
            dialog.show()
            dialog.window?.let { applyImmersiveFullscreen(it) }
        }
    }

    private fun onControlsEditorClosed() {
        controlsEditorDialog = null
        pendingIconButtonId = null
        loadPrefs()
        pushLiveConfig()
        if (R4Native.loadError == null) {
            val layoutJson = ModuleProfileStore.loadTouchLayoutJson(filesDir, activeModule)
            if (layoutJson != null) {
                R4Native.nativeImportTouchLayoutJson(layoutJson)
            } else {
                R4Native.nativeResetTouchLayout() // the editor's Reset deletes the saved layout
            }
        }
        unregisterGyro()
        if (activityResumed) registerGyroIfEnabled()
        rebuildCustomIconsView()
        if (activityResumed && started.get() && R4Native.loadError == null) {
            R4Native.nativeSetPaused(false)
        }
        applyImmersiveFullscreen()
        updateMousePointerCapture()
    }

    private fun shouldShowCustomOverlay(): Boolean =
        showButtonLabels || wheelNeedsOverlay || ModuleProfileStore.hasAnyButtonIcons(filesDir, activeModule)

    // (Re)creates the overlay that draws custom button images and non-ASCII button labels.
    private fun rebuildCustomIconsView() {
        telemetryHandler.removeCallbacks(customIconsRefresher)
        customIconsView?.let { rootContainer.removeView(it) }
        customIconsView = null
        if (!shouldShowCustomOverlay()) return
        val iconsOverlay = CustomButtonIconsView(this, filesDir, activeModule).apply {
            isClickable = false
            isFocusable = false
        }
        customIconsView = iconsOverlay
        // Right above the game picture, under the FPS badge and menus.
        rootContainer.addView(
            iconsOverlay,
            rootContainer.indexOfChild(surfaceView) + 1,
            FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        )
        if (started.get()) {
            telemetryHandler.postDelayed(customIconsRefresher, 50L)
        }
    }

    private fun openButtonIconPicker(buttonId: String) {
        pendingIconButtonId = buttonId
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "image/*"
        }
        try {
            startActivityForResult(intent, REQUEST_PICK_BUTTON_ICON)
        } catch (_: Throwable) {
            pendingIconButtonId = null
            Toast.makeText(this, getString(R.string.ingame_toast_picker_failed), Toast.LENGTH_SHORT).show()
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQUEST_PICK_BUTTON_ICON) return
        val buttonId = pendingIconButtonId ?: return
        pendingIconButtonId = null
        val uri = data?.data
        if (resultCode != RESULT_OK || uri == null) return
        val module = activeModule
        Thread {
            val ok = ModuleProfileStore.importButtonIcon(contentResolver, uri, filesDir, module, buttonId)
            runOnUiThread {
                if (isFinishing || isDestroyed) return@runOnUiThread
                if (ok) {
                    controlsIconRefresh.intValue += 1
                } else {
                    Toast.makeText(this, getString(R.string.ingame_toast_image_failed), Toast.LENGTH_SHORT).show()
                }
            }
        }.start()
    }

    private fun enterLayoutEditMode() {
        if (R4Native.loadError != null) return
        releaseMousePointerCapture(releaseButtons = true)
        layoutSnapshotBeforeEdit = R4Native.nativeExportTouchLayoutJson()
        R4Native.nativeSetLayoutEditMode(true)
        hudPill.visibility = View.GONE
        editLayoutBar.visibility = View.VISIBLE
        applyImmersiveFullscreen()
    }

    private fun finishLayoutEdit(save: Boolean) {
        if (R4Native.loadError == null) {
            if (save) {
                val json = R4Native.nativeExportTouchLayoutJson()
                ModuleProfileStore.saveTouchLayoutJson(filesDir, activeModule, json)
            } else if (layoutSnapshotBeforeEdit.isNotEmpty()) {
                R4Native.nativeImportTouchLayoutJson(layoutSnapshotBeforeEdit)
            }
            R4Native.nativeSetLayoutEditMode(false)
        }
        editLayoutBar.visibility = View.GONE
        hudPill.visibility = if (showFpsOverlay) View.VISIBLE else View.GONE
        applyImmersiveFullscreen()
        updateMousePointerCapture()
    }

    private fun loadPrefs() {
        val sp = getSharedPreferences("wse2_r6_prefs", Context.MODE_PRIVATE)
        val fallbackControls = ModuleControlsPrefs(
            touchOpacity = sp.getFloat("touchOpacity", 0.55f).coerceIn(0.2f, 1.0f),
            buttonScale = sp.getFloat("buttonScale", 1.0f).coerceIn(0.7f, 1.45f),
            lookSensitivity = sp.getFloat("lookSensitivity", 1.0f).coerceIn(0.25f, 2.0f),
            aimHold = sp.getBoolean("aimHold", true),
            gyroEnabled = sp.getBoolean("gyroEnabled", false),
            showTouchControls = sp.getBoolean("showTouchControls", true),
            soundVolume = sp.getFloat("soundVolume", 1.0f).coerceIn(0.0f, 1.0f),
            hapticsEnabled = sp.getBoolean("hapticsEnabled", true),
            hapticWhenHit = sp.getBoolean("hapticWhenHit", true),
            hapticWhenDealing = sp.getBoolean("hapticWhenDealing", true),
            hapticStrength = sp.getInt("hapticStrength", 60).coerceIn(10, 100)
        )
        val c = ModuleProfileStore.loadControlsPrefs(filesDir, activeModule, fallbackControls)
        touchOpacity = c.touchOpacity
        buttonScale = c.buttonScale
        lookSensitivity = c.lookSensitivity
        aimHold = c.aimHold
        gyroEnabled = c.gyroEnabled
        showTouchControls = c.showTouchControls
        showButtonLabels = c.showButtonLabels
        wheelNeedsOverlay = TouchNames.wheelNeedsOverlay(
            this, ModuleProfileStore.loadTouchLayoutJson(filesDir, activeModule)
        )
        reduceMapButtonsToGestures = c.reduceMapButtonsToGestures
        tradeCtrlMode = c.tradeCtrlMode
        gamepadDeadzone = c.gamepadDeadzone
        gamepadSensitivity = c.gamepadSensitivity
        fpsPillCompact = c.fpsPillCompact
        fpsPillXFrac = c.fpsPillXFrac
        fpsPillYFrac = c.fpsPillYFrac
        soundVolume = c.soundVolume
        hapticsEnabled = c.hapticsEnabled
        hapticWhenHit = c.hapticWhenHit
        hapticWhenDealing = c.hapticWhenDealing
        hapticStrength = c.hapticStrength
        externalKeyboard = c.externalKeyboard

        val fallbackPic = ModulePicturePrefs(
            sharpen = intent.getFloatExtra(EXTRA_SHARPNESS, 0.2f) > 0.01f,
            fxaa = intent.getBooleanExtra(EXTRA_FXAA, false),
            targetFps = intent.getIntExtra(EXTRA_TARGET_FPS, 60).coerceIn(30, 120)
        )
        val p = ModuleProfileStore.loadPicturePrefs(filesDir, activeModule, fallbackPic)
        pictureSharpen = p.sharpen
        pictureFxaa = p.fxaa
        pictureTargetFps = p.targetFps
    }

    private fun savePrefs() {
        getSharedPreferences("wse2_r6_prefs", Context.MODE_PRIVATE).edit()
            .putFloat("touchOpacity", touchOpacity)
            .putFloat("buttonScale", buttonScale)
            .putFloat("lookSensitivity", lookSensitivity)
            .putBoolean("aimHold", aimHold)
            .putBoolean("gyroEnabled", gyroEnabled)
            .putBoolean("showTouchControls", showTouchControls)
            .putFloat("soundVolume", soundVolume)
            .putBoolean("hapticsEnabled", hapticsEnabled)
            .putBoolean("hapticWhenHit", hapticWhenHit)
            .putBoolean("hapticWhenDealing", hapticWhenDealing)
            .putInt("hapticStrength", hapticStrength)
            .apply()
        ModuleProfileStore.saveControlsPrefs(
            filesDir,
            activeModule,
            ModuleControlsPrefs(
                touchOpacity = touchOpacity,
                buttonScale = buttonScale,
                lookSensitivity = lookSensitivity,
                aimHold = aimHold,
                gyroEnabled = gyroEnabled,
                showTouchControls = showTouchControls,
                soundVolume = soundVolume,
                hapticsEnabled = hapticsEnabled,
                hapticWhenHit = hapticWhenHit,
                hapticWhenDealing = hapticWhenDealing,
                hapticStrength = hapticStrength,
                showButtonLabels = showButtonLabels,
                reduceMapButtonsToGestures = reduceMapButtonsToGestures,
                tradeCtrlMode = tradeCtrlMode,
                gamepadDeadzone = gamepadDeadzone,
                gamepadSensitivity = gamepadSensitivity,
                fpsPillCompact = fpsPillCompact,
                fpsPillXFrac = fpsPillXFrac,
                fpsPillYFrac = fpsPillYFrac,
                externalKeyboard = externalKeyboard
            )
        )
    }

    // The game's own limit when it is known (0 = none), else the saved choice.
    private fun frameRateLimit(): Int {
        val now = if (R4Native.loadError == null) R4Native.nativeGetFrameRateLimit() else -1
        return if (now >= 0) now else pictureTargetFps
    }

    // The game waits for its own limit, so that is what changes; `pushGraphicsConfig` saves the choice.
    private fun setFrameRateLimit(fps: Int) {
        pictureTargetFps = fps
        if (R4Native.loadError == null) R4Native.nativeSetFrameRateLimit(fps)
        RglConfigStore.saveActiveFrameRateLimit(filesDir, fps)
    }

    private fun pushGraphicsConfig() {
        val pic = ModulePicturePrefs(
            sharpen = pictureSharpen,
            fxaa = pictureFxaa,
            targetFps = pictureTargetFps.coerceIn(30, 120)
        )
        ModuleProfileStore.savePicturePrefs(filesDir, activeModule, pic)
        if (R4Native.loadError != null) return
        R4Native.nativeSetGraphicsConfig(
            pic.sharpnessValue,
            pic.fxaa,
            pic.targetFps.toFloat()
        )
        applyDisplayFrameRateIfOptedIn(if (::surfaceView.isInitialized) surfaceView.holder.surface else null)
    }

    private fun sampleBatteryTelemetry() {
        try {
            val bm = getSystemService(Context.BATTERY_SERVICE) as? BatteryManager ?: return
            val pct = bm.getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY)
            if (pct !in 0..100) return
            val nowMs = SystemClock.elapsedRealtime()
            if (batteryStartPct < 0) {
                batteryStartPct = pct
                batteryStartElapsedMs = nowMs
            }
            val elapsedSec = ((nowMs - batteryStartElapsedMs) / 1000L).coerceAtLeast(0L)
            val ratePerHr = if (elapsedSec >= 30L) {
                (batteryStartPct - pct) * 3600.0 / elapsedSec.toDouble()
            } else {
                0.0
            }
            val sticky = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
            val tempTenths = sticky?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0
            val tempC = tempTenths / 10.0
            val line = String.format(
                Locale.US,
                "BATTERY t=%ds pct=%d%% drain=%.1f%%/hr temp=%.1fC",
                elapsedSec, pct, ratePerHr, tempC
            )
            R4Native.nativeAppendReportLine(line)
        } catch (_: Throwable) {
        }
    }

    private fun pushLiveConfig() {
        savePrefs()
        if (R4Native.loadError != null) return
        R4Native.nativeSetTouchConfigEx(
            touchOpacity, buttonScale, lookSensitivity, aimHold, gyroEnabled, showTouchControls,
            showButtonLabels, reduceMapButtonsToGestures, tradeCtrlMode,
            true, gamepadDeadzone, gamepadSensitivity  // a connected controller is always used
        )
        R4Native.nativeSetGamepadBindings(GamepadBindings.load(filesDir, activeModule).toNativeSpec())
        R4Native.nativeSetAudioConfig(
            soundVolume, hapticsEnabled, hapticWhenHit, hapticWhenDealing, hapticStrength
        )
        if (shouldShowCustomOverlay() != (customIconsView != null)) {
            rebuildCustomIconsView()
        }
    }

    private fun startGameThread(initialSurface: Surface) {
        val loadErr = R4Native.loadError
        if (loadErr != null) {
            updateHud(getString(R.string.ingame_err_start_engine))
            exitAndFinish()
            return
        }
        val treeUri = intent.getStringExtra(EXTRA_TREE_URI).orEmpty()
        val copyDir = intent.getStringExtra(EXTRA_COPY_DIR).orEmpty()
        val workDir = intent.getStringExtra(EXTRA_WORK_DIR).orEmpty()
        val module = intent.getStringExtra(EXTRA_MODULE).orEmpty().ifEmpty { "Native" }
        val jobs = intent.getIntExtra(EXTRA_JOBS, 1).coerceAtLeast(1)
        val driverMode = intent.getStringExtra(EXTRA_DRIVER_MODE).orEmpty().ifEmpty { "system" }
        val customIcdPath = intent.getStringExtra(EXTRA_CUSTOM_ICD_PATH).orEmpty()
        val nativeLibDir = intent.getStringExtra(EXTRA_NATIVE_LIB_DIR).orEmpty()
        val shaderCacheDir = intent.getStringExtra(EXTRA_SHADER_CACHE_DIR).orEmpty()
        val maxTextureSize = intent.getIntExtra(EXTRA_MAX_TEXTURE_SIZE, 0).coerceAtLeast(0)
            .let { if (it == 0) defaultMaxTextureSize() else it }
        val pic = ModulePicturePrefs(
            sharpen = pictureSharpen,
            fxaa = pictureFxaa,
            targetFps = pictureTargetFps
        )
        val sharpness = pic.sharpnessValue
        val fxaa = pic.fxaa
        val customDriverSharedBuffers = intent.getBooleanExtra(EXTRA_CUSTOM_DRIVER_SHARED_BUFFERS, false)
        val strictTso = intent.getBooleanExtra(EXTRA_STRICT_TSO, false)
        val recordPgo = intent.getBooleanExtra(EXTRA_RECORD_PGO_PROFILE, false)
        val pgoFile = UserStorage.pgoProfileFile(filesDir)
        val profileInPath = if (pgoFile.isFile) pgoFile.absolutePath else ""
        val profileOutPath = if (recordPgo) pgoFile.absolutePath else ""
        val crashReportPath = UserStorage.crashReportFile(filesDir).absolutePath

        SaveManager.repairCharacterNames(filesDir)
        pushLiveConfig()
        R4Native.nativeSetBuiltInButtonNames(TouchNames.nativeSpec(this))
        ModuleProfileStore.loadTouchLayoutJson(filesDir, module)?.let { layoutJson ->
            R4Native.nativeImportTouchLayoutJson(layoutJson)
        }
        // Detect any controller already attached before launch so XInput is ready immediately.
        val hasPad = InputDevice.getDeviceIds().any { id ->
            val d = InputDevice.getDevice(id)
            d != null && !d.isVirtual &&
                ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
                    (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
        }
        if (hasPad) {
            padConnected = true
            pushGamepadState()
        }
        if (customIconsView != null) {
            telemetryHandler.removeCallbacks(customIconsRefresher)
            telemetryHandler.postDelayed(customIconsRefresher, 100L)
        }
        telemetryHandler.postDelayed(batterySampler, 5_000L)
        // Kept by the engine until it opens the report.
        R4Native.nativeAppendReportLine(RunDiagnostics.header(this, module))
        (getSystemService(Context.POWER_SERVICE) as? PowerManager)
            ?.addThermalStatusListener(mainExecutor, thermalListener)
        (getSystemService(Context.AUDIO_SERVICE) as? AudioManager)
            ?.registerAudioDeviceCallback(audioOutputs, telemetryHandler)

        val hudListener = object : R4Native.HudListener {
            override fun onHudUpdate(text: String) {
                updateHud(text)
            }
            override fun onHapticPulse(durationMs: Int, amplitude: Int) {
                triggerHapticPulse(durationMs, amplitude)
            }
            override fun onUiAction(action: String) {
                if (action.startsWith(SHADER_UNREADABLE)) {
                    showShaderUnreadable(action.removePrefix(SHADER_UNREADABLE))
                    return
                }
                when (action) {
                    "pause_drawer" -> showQuickDrawer()
                    "soft_keyboard" -> showSoftKeyboardDialog()
                    "text_focus_on" -> onGameTextFocus(true)
                    "text_focus_off" -> onGameTextFocus(false)
                    "cursor_hidden", "cursor_visible" -> runOnUiThread {
                        if (!isFinishing && !isDestroyed) {
                            updateMousePointerCapture()
                        }
                    }
                    "mod_controls_detected" -> onModControlsDetected()
                    "save_failed" -> runOnUiThread {
                        Toast.makeText(
                            applicationContext, getString(R.string.ingame_toast_save_failed), Toast.LENGTH_LONG
                        ).show()
                    }
                    "first_frame" -> {
                        if (firstFrameShown.compareAndSet(false, true)) {
                            runOnUiThread {
                                if (!isFinishing && !isDestroyed) {
                                    loadingOverlay.animate().alpha(0f).setDuration(260L).withEndAction {
                                        loadingOverlay.visibility = View.GONE
                                        updateMousePointerCapture()
                                    }.start()
                                    if (!showFpsOverlay) {
                                        hudPill.visibility = View.GONE
                                    }
                                    telemetryHandler.postDelayed({ maybeShowNewModKeysBanner() }, 450L)
                                }
                            }
                        }
                    }
                }
            }
        }

        // The start keeps this flag, so leaving the game while it loads pauses it; clear an older one.
        R4Native.nativeSetPaused(!activityResumed)
        Thread(null, {
            raisePriority()
            val bridge = if (copyDir.isEmpty() && treeUri.isNotEmpty()) {
                WseSafBridge(applicationContext, Uri.parse(treeUri))
            } else {
                null
            }
            val rc = try {
                R4Native.nativeRunVulkan(
                    bridge,
                    copyDir,
                    workDir,
                    module,
                    jobs,
                    0L, // continuous live run until user taps Exit / Back
                    initialSurface,
                    driverMode,
                    customIcdPath,
                    nativeLibDir,
                    shaderCacheDir,
                    maxTextureSize,
                    sharpness,
                    fxaa,
                    pic.targetFps.toFloat(),
                    customDriverSharedBuffers,
                    strictTso,
                    profileInPath,
                    profileOutPath,
                    crashReportPath,
                    hudListener
                )
            } catch (t: Throwable) {
                updateHud(getString(R.string.ingame_err_stopped_with, t.message ?: t.javaClass.simpleName))
                1
            }
            runOnUiThread {
                updateHud(
                    getString(
                        if (rc == 0) R.string.ingame_game_closed else R.string.ingame_game_stopped_unexpectedly
                    )
                )
                exitAndFinish()
            }
        }, "wse-r5a-vulkan", R4Native.GAME_STACK_BYTES).start()
    }

    private fun onModControlsDetected() {
        if (R4Native.loadError != null) return
        val raw = try {
            R4Native.nativeGetDetectedModControlsJson()
        } catch (_: Throwable) {
            ""
        }
        if (raw.isBlank()) return
        DetectedModCatalog.saveRaw(filesDir, activeModule, raw)
        val parsed = DetectedModCatalog.fromJsonString(raw)
        runOnUiThread {
            detectedModCatalog = parsed
            if (firstFrameShown.get()) {
                maybeShowNewModKeysBanner()
            }
        }
    }

    private fun dismissModKeysBanner() {
        modKeysBannerAutoHide?.let { telemetryHandler.removeCallbacks(it) }
        modKeysBannerAutoHide = null
        modKeysBannerView?.let { v ->
            rootContainer.removeView(v)
        }
        modKeysBannerView = null
    }

    private fun maybeShowNewModKeysBanner() {
        runOnUiThread {
            if (isFinishing || isDestroyed || !firstFrameShown.get()) return@runOnUiThread
            if (!padConnected || modKeysBannerShownThisSession) return@runOnUiThread
            if (controlsEditorDialog != null || quickOptionsOverlay?.isShowing == true) return@runOnUiThread
            if (detectedModCatalog.isEmpty) return@runOnUiThread
            val bindings = GamepadBindings.load(filesDir, activeModule)
            val missing = bindings.unconfiguredNewModKeys(detectedModCatalog)
            if (missing.isEmpty()) return@runOnUiThread

            modKeysBannerShownThisSession = true
            dismissModKeysBanner()

            val previewNames = if (missing.size <= 3) {
                missing.joinToString(", ") { it.second }
            } else {
                missing.take(3).joinToString(", ") { it.second } + " +${missing.size - 3}"
            }
            val ui = InGameStyle(this)
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(ui.dp(14), ui.dp(10), ui.dp(10), ui.dp(10))
                background = ui.rounded(ui.bgCard, 14, ui.gold, 1)
                isClickable = true
            }
            val textCol = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
            }
            textCol.addView(ui.label(getString(R.string.ingame_mod_keys_title), 12.5f, ui.goldText, ui.manropeBold))
            textCol.addView(
                ui.label(getString(R.string.ingame_mod_keys_body, previewNames), 11.5f, ui.textPrimary, ui.manrope)
            )
            card.addView(
                textCol,
                LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    marginEnd = ui.dp(10)
                }
            )
            card.addView(
                ui.pillButton(getString(R.string.ingame_mod_keys_setup), primary = true, sp = 11.5f, padH = 12, padV = 7) {
                    dismissModKeysBanner()
                    showControlsEditor(initialTab = ControlsInputTab.CONTROLLER)
                }
            )
            card.addView(
                ui.pillButton(getString(R.string.ingame_mod_keys_dismiss), sp = 11.5f, padH = 10, padV = 7) {
                    dismissModKeysBanner()
                    val latest = GamepadBindings.load(filesDir, activeModule)
                    GamepadBindings.save(
                        filesDir,
                        activeModule,
                        latest.acknowledgeModKeys(missing.map { it.first })
                    )
                },
                LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT
                ).apply { marginStart = ui.dp(6) }
            )

            val maxBannerW = (resources.displayMetrics.widthPixels - ui.dp(32))
                .coerceAtMost(ui.dp(560))
                .coerceAtLeast(ui.dp(280))
            val lp = FrameLayout.LayoutParams(
                maxBannerW,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.CENTER_HORIZONTAL
            ).apply {
                topMargin = ui.dp(14)
            }
            card.alpha = 0f
            rootContainer.addView(card, lp)
            modKeysBannerView = card
            card.animate().alpha(1f).setDuration(220L).start()

            val hideRunnable = Runnable { dismissModKeysBanner() }
            modKeysBannerAutoHide = hideRunnable
            telemetryHandler.postDelayed(hideRunnable, 12_000L)
        }
    }

    private fun exitAndFinish() {
        if (!finishing.compareAndSet(false, true)) return
        if (R4Native.loadError == null) {
            try {
                R4Native.nativeFinishReport()
            } catch (_: Throwable) {
            }
        }
        setResult(RESULT_OK)
        finish()
    }

    private fun applyHudPillStyle() {
        if (fpsPillCompact) {
            hudPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
            hudPill.setPadding(dp(8), dp(3), dp(8), dp(3))
            hudPill.alpha = 0.78f
        } else {
            hudPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            hudPill.setPadding(dp(12), dp(6), dp(12), dp(6))
            hudPill.alpha = 1.0f
        }
    }

    private fun applyHudPillPosition() {
        val rw = rootContainer.width
        val rh = rootContainer.height
        val pw = hudPill.width
        val ph = hudPill.height
        if (rw <= 0 || rh <= 0 || pw <= 0 || ph <= 0) return
        if (fpsPillXFrac >= 0f && fpsPillYFrac >= 0f) {
            val minPad = dp(4).toFloat()
            val maxX = (rw - pw - minPad).coerceAtLeast(minPad)
            val maxY = (rh - ph - minPad).coerceAtLeast(minPad)
            hudPill.x = (fpsPillXFrac * rw).coerceIn(minPad, maxX)
            hudPill.y = (fpsPillYFrac * rh).coerceIn(minPad, maxY)
        } else {
            // Right of the middle, around the same point as the text width changes: in the middle it
            // covered the name box of the character screen and took the taps meant for it.
            hudPill.translationX = (rw * 0.25f).coerceAtMost(((rw - pw) / 2f - dp(4)).coerceAtLeast(0f))
            hudPill.translationY = 0f
        }
    }

    private fun formatCompactHud(full: String): String {
        val fpsIdx = full.indexOf(" FPS")
        if (fpsIdx > 0) {
            val num = full.substring(0, fpsIdx).trim().toDoubleOrNull()
            if (num != null) return getString(R.string.common_fps_upper_value, num.roundToInt())
            return full.substring(0, fpsIdx + 4)
        }
        return full.take(16)
    }

    private fun refreshHudPillText() {
        hudPill.text = if (fpsPillCompact && firstFrameShown.get()) {
            formatCompactHud(lastHudText)
        } else {
            lastHudText.ifEmpty { getString(R.string.ingame_hud_starting) }
        }
    }

    private fun updateHud(text: String) {
        runOnUiThread {
            if (!isFinishing && !isDestroyed) {
                val parts = PreparingProgress.parse(text)
                telemetryHandler.removeCallbacks(preparingTick)
                preparing = parts
                lastHudText = if (parts != null) getString(R.string.ingame_preparing, parts.done, parts.total) else text
                refreshHudPillText()
                if (!firstFrameShown.get()) {
                    if (parts != null) preparingTick.run() else loadingStatusText.text = text
                }
            }
        }
    }

    // While the game is being prepared, a clock runs under the count: the biggest parts mostly go first,
    // and "0 of 131" for many minutes looked like a hang (issue 27).
    private var preparing: PreparingProgress? = null
    private val preparingSinceMs = SystemClock.elapsedRealtime()
    private val preparingTick: Runnable = object : Runnable {
        override fun run() {
            val parts = preparing ?: return
            if (firstFrameShown.get()) return
            val seconds = (SystemClock.elapsedRealtime() - preparingSinceMs) / 1000L
            loadingStatusText.text = getString(R.string.ingame_preparing, parts.done, parts.total) + "\n" +
                getString(R.string.ingame_preparing_time, DateUtils.formatElapsedTime(seconds)) + "\n\n" +
                getString(R.string.ingame_preparing_note)
            telemetryHandler.postDelayed(this, 1000L)
        }
    }

    private var shaderDialog: AlertDialog? = null  // once per run: the game may read several files

    private fun showShaderUnreadable(file: String) {
        runOnUiThread {
            if (isFinishing || isDestroyed || shaderDialog != null) return@runOnUiThread
            shaderDialog = AlertDialog.Builder(this)
                .setTitle(R.string.ingame_shader_unreadable_title)
                .setMessage(getString(R.string.ingame_shader_unreadable_text, file))
                .setPositiveButton(android.R.string.ok, null)
                .show()
        }
    }

    /**
     * Lightweight transparent overlay drawing user-picked external PNG icons clipped cleanly
     * inside each custom button circle. Created ONLY when at least one custom icon file exists.
     */
    private class CustomButtonIconsView(
        context: Context,
        filesDir: java.io.File,
        moduleName: String
    ) : View(context) {
        private data class DrawItem(
            val bmp: Bitmap?,
            val cx: Float,
            val cy: Float,
            val r: Float,
            val alpha: Int,
            val label: String,
            val labelY: Float,
            val labelH: Float,
            val labelRgb: Int
        )

        private val bitmaps = HashMap<String, Bitmap>()
        private val items = ArrayList<DrawItem>()
        private val paint = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
        private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER
            typeface = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD)
            setShadowLayer(2f, 0f, 1f, Color.argb(200, 0, 0, 0))
        }
        private val dstRect = RectF()
        private val clipPath = Path()
        private var lastRaw = ""

        init {
            val dir = ModuleProfileStore.buttonIconsDir(filesDir, moduleName)
            dir.listFiles()?.forEach { file ->
                if (file.isFile && file.name.endsWith(".png")) {
                    val id = file.name.removeSuffix(".png")
                    try {
                        BitmapFactory.decodeFile(file.absolutePath)?.let { bitmaps[id] = it }
                    } catch (_: Throwable) {
                    }
                }
            }
        }

        fun updatePositions(raw: String) {
            if (raw == lastRaw) return
            lastRaw = raw
            items.clear()
            if (raw.isNotEmpty()) {
                for (line in raw.lineSequence()) {
                    if (line.isBlank()) continue
                    val parts = line.split('\t')
                    if (parts.size < 5) continue
                    val bmp = bitmaps[parts[0]]
                    val label = if (parts.size >= 9) parts[8] else ""
                    if (bmp == null && label.isEmpty()) continue
                    val cx = parts[1].toFloatOrNull() ?: continue
                    val cy = parts[2].toFloatOrNull() ?: continue
                    val r = parts[3].toFloatOrNull() ?: continue
                    val a = ((parts[4].toFloatOrNull() ?: 1f) * 255f).roundToInt().coerceIn(0, 255)
                    val labelY = if (parts.size >= 6) parts[5].toFloatOrNull() ?: (cy + r) else (cy + r)
                    val labelH = if (parts.size >= 7) parts[6].toFloatOrNull() ?: 0f else 0f
                    val labelRgb = if (parts.size >= 8) parts[7].toIntOrNull(16) ?: 0xFFFFFF else 0xFFFFFF
                    items.add(DrawItem(bmp, cx, cy, r * 0.78f, a, label, labelY, labelH, labelRgb))
                }
            }
            invalidate()
        }

        override fun onDraw(canvas: Canvas) {
            for (it in items) {
                if (it.bmp != null) {
                    paint.alpha = it.alpha
                    dstRect.set(it.cx - it.r, it.cy - it.r, it.cx + it.r, it.cy + it.r)
                    canvas.save()
                    clipPath.reset()
                    clipPath.addCircle(it.cx, it.cy, it.r, Path.Direction.CW)
                    canvas.clipPath(clipPath)
                    canvas.drawBitmap(it.bmp, null, dstRect, paint)
                    canvas.restore()
                }
                if (it.label.isNotEmpty() && it.labelH >= 4f) {
                    textPaint.color = (0xFF000000.toInt() or (it.labelRgb and 0xFFFFFF))
                    textPaint.alpha = it.alpha.coerceAtMost(242)
                    textPaint.textSize = it.labelH * 1.15f
                    val fm = textPaint.fontMetrics
                    val baseline = it.labelY - (fm.ascent + fm.descent) * 0.5f
                    canvas.drawText(it.label, it.cx, baseline, textPaint)
                }
            }
        }
    }

    private fun raisePriority() {
        for (p in intArrayOf(
            Process.THREAD_PRIORITY_URGENT_DISPLAY,
            Process.THREAD_PRIORITY_DISPLAY,
            Process.THREAD_PRIORITY_FOREGROUND
        )) {
            try {
                Process.setThreadPriority(p)
                return
            } catch (_: Throwable) {
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun applyImmersiveFullscreen(target: Window = window) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            target.setDecorFitsSystemWindows(false)
            target.insetsController?.let { controller ->
                controller.hide(WindowInsets.Type.statusBars() or WindowInsets.Type.navigationBars())
                controller.systemBarsBehavior =
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            target.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                    View.SYSTEM_UI_FLAG_FULLSCREEN or
                    View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                    View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                    View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                )
        }
    }

    private fun dp(value: Int): Int =
        TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value.toFloat(), resources.displayMetrics).toInt()

    private fun pillDrawable(color: Int): GradientDrawable = GradientDrawable().apply {
        setColor(color)
        cornerRadius = dp(16).toFloat()
    }

    companion object {
        // Bluetooth SCO is left out: a watch that only takes calls has it. The BLE types are newer
        // than minSdk, but these are plain numbers that older phones never report.
        private val EXTERNAL_AUDIO_OUTPUTS = setOf(
            AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_WIRED_HEADPHONES,
            AudioDeviceInfo.TYPE_LINE_ANALOG, AudioDeviceInfo.TYPE_LINE_DIGITAL, AudioDeviceInfo.TYPE_AUX_LINE,
            AudioDeviceInfo.TYPE_USB_DEVICE, AudioDeviceInfo.TYPE_USB_HEADSET, AudioDeviceInfo.TYPE_USB_ACCESSORY,
            AudioDeviceInfo.TYPE_BLUETOOTH_A2DP, AudioDeviceInfo.TYPE_HEARING_AID,
            AudioDeviceInfo.TYPE_BLE_HEADSET, AudioDeviceInfo.TYPE_BLE_SPEAKER, AudioDeviceInfo.TYPE_BLE_BROADCAST,
            AudioDeviceInfo.TYPE_HDMI, AudioDeviceInfo.TYPE_HDMI_ARC, AudioDeviceInfo.TYPE_HDMI_EARC,
            AudioDeviceInfo.TYPE_DOCK
        )

        const val EXTRA_TREE_URI = "wse.recomp.tree_uri"
        const val EXTRA_COPY_DIR = "wse.recomp.copy_dir"
        const val EXTRA_WORK_DIR = "wse.recomp.work_dir"
        const val EXTRA_MODULE = "wse.recomp.module"
        const val EXTRA_JOBS = "wse.recomp.jobs"
        const val EXTRA_DRIVER_MODE = "wse.recomp.driver_mode"
        const val EXTRA_CUSTOM_ICD_PATH = "wse.recomp.custom_icd_path"
        const val EXTRA_NATIVE_LIB_DIR = "wse.recomp.native_lib_dir"
        const val EXTRA_SHADER_CACHE_DIR = "wse.recomp.shader_cache_dir"
        const val EXTRA_MAX_TEXTURE_SIZE = "wse.recomp.max_texture_size"
        private const val MAX_RENDER_LINES = 1080
        private const val SHADER_UNREADABLE = "shader_unreadable:"  // r4_jni.cpp, `on_effect_unreadable`
        private const val REQUEST_PICK_BUTTON_ICON = 4101
        const val EXTRA_SHARPNESS = "wse.recomp.sharpness"
        const val EXTRA_FXAA = "wse.recomp.fxaa"
        const val EXTRA_CUSTOM_DRIVER_SHARED_BUFFERS = "wse.recomp.custom_driver_shared_buffers"
        const val EXTRA_TARGET_FPS = "wse.recomp.target_fps"
        const val EXTRA_STRICT_TSO = "wse.recomp.strict_tso"
        const val EXTRA_RECORD_PGO_PROFILE = "wse.recomp.record_pgo_profile"
        const val EXTRA_SHOW_FPS_OVERLAY = "wse.recomp.show_fps_overlay"
    }
}
