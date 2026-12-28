package org.wse2.android.launcher

import android.view.Surface
import org.wse2.android.WseSafBridge

// Phase 5 R4 startup run and R5a live Vulkan run (docs/RECOMP_PLAN.md "R4 design", "R5 — Graphics"):
// `libwse_r0.so` (`platform/android/r4_jni.cpp`). Called only in the isolated `:recomp` process
// (`R4StartupService` or `RecompGameActivity`): the run maps the game at fixed addresses and ends
// the process when it is done.
object R4Native {
    // Stack of the thread that calls nativeRun / nativeRunVulkan: translated game code nests on the
    // host stack, and the default ~1 MiB ran out at startup (wse/recomp/host_stack.h,
    // kHostStackBytes). Address space only; pages are used as the stack grows.
    const val GAME_STACK_BYTES = 64L shl 20

    interface HudListener {
        fun onHudUpdate(text: String)
        fun onHapticPulse(durationMs: Int, amplitude: Int) {}
        fun onUiAction(action: String) {}
    }

    val loadError: String? by lazy {
        try {
            System.loadLibrary("wse_r0")
            null
        } catch (t: Throwable) {
            t.message ?: t.javaClass.simpleName
        }
    }

    // Reads the install through `bridge` (the SAF folder) or, when `copyDir` is not empty, from
    // that directory; works in `workDir/r4`. Returns only when nothing could be started (the
    // report says why); otherwise the process ends when the run does.
    @JvmStatic
    external fun nativeRun(
        bridge: WseSafBridge?,
        copyDir: String,
        workDir: String,
        module: String,
        jobs: Int,
        frames: Long
    ): Int

    // Phase 5 R5a live Vulkan run on an Android `Surface` using the user's selected GPU driver
    // (`system` / `panvk` / `turnip`). Returns only on setup/Vulkan failure.
    @JvmStatic
    external fun nativeRunVulkan(
        bridge: WseSafBridge?,
        copyDir: String,
        workDir: String,
        module: String,
        jobs: Int,
        frames: Long,
        surface: Surface?,
        driverMode: String,
        customIcdPath: String,
        nativeLibDir: String,
        shaderCacheDir: String,
        maxTextureSize: Int,
        sharpness: Float,
        fxaa: Boolean,
        targetFps: Float,
        customDriverSharedBuffers: Boolean,
        strictTso: Boolean,
        profileInPath: String,
        profileOutPath: String,
        crashReportPath: String,
        hudListener: HudListener?
    ): Int

    // Updates or detaches (`surface == null`) the active Android presentation surface.
    @JvmStatic
    external fun nativeSetSurface(surface: Surface?)

    // Pauses or resumes the translated game loop at the next frame boundary (when backgrounded).
    @JvmStatic
    external fun nativeSetPaused(paused: Boolean)

    // Releases all held touches, virtual stick/buttons, keys, and mouse buttons (e.g. on focus/window transitions).
    @JvmStatic
    external fun nativeReleaseInput()

    // Saves the pipeline cache, detaches the surface, and flushes the final driver + FPS report.
    @JvmStatic
    external fun nativeFinishReport()

    // The `[Threads] iNumTaskThreads` WSE2 picks on its first run on this phone: the processors the
    // game is told it has (`wse/recomp/cpu_topology.h`), less one.
    @JvmStatic
    external fun defaultTaskThreads(): Int

    // Size in bytes of the copied game files under `<workDir>/r4/install-cache`.
    @JvmStatic
    external fun installCacheBytes(workDir: String): Long

    // Deletes the copied game files under `<workDir>/r4/install-cache`.
    @JvmStatic
    external fun clearInstallCache(workDir: String): Boolean

    // Size in bytes of the converted ETC2 textures under `<workDir>/r4/texcache`.
    @JvmStatic
    external fun textureCacheBytes(workDir: String): Long

    // Deletes the converted ETC2 textures under `<workDir>/r4/texcache`.
    @JvmStatic
    external fun clearTextureCache(workDir: String): Boolean

    // ---- Phase 5 R6: Sound, Input, Touch Controls, Gamepad & Desktop Mode ----

    @JvmStatic
    external fun nativeTouchEvent(pointerId: Int, action: Int, x: Float, y: Float)

    @JvmStatic
    external fun nativeLastTouchOnControl(): Boolean

    @JvmStatic
    external fun nativeCurrentScene(): Int

    @JvmStatic
    external fun nativeKeyEvent(dikCode: Int, vkCode: Int, down: Boolean)

    @JvmStatic
    external fun nativeVirtualKeyEvent(dikCode: Int, vkCode: Int, down: Boolean)

    @JvmStatic
    external fun nativeTextInput(utf8: String)

    @JvmStatic
    external fun nativeCharInput(codepoint: Int, dikCode: Int)

    @JvmStatic
    external fun nativeMouseMove(x: Int, y: Int, relative: Boolean)

    @JvmStatic
    external fun nativeMouseButton(button: Int, down: Boolean)

    @JvmStatic
    external fun nativeMouseWheel(delta: Int)

    @JvmStatic
    external fun nativeGamepadState(
        userIndex: Int,
        connected: Boolean,
        buttons: Int,
        leftTrigger: Int,
        rightTrigger: Int,
        thumbLx: Int,
        thumbLy: Int,
        thumbRx: Int,
        thumbRy: Int
    )

    @JvmStatic
    external fun nativeGyroSample(radPerSecX: Float, radPerSecY: Float, dtSec: Float, rotated270: Boolean)

    @JvmStatic
    external fun nativeSetSurfaceSize(width: Int, height: Int)

    @JvmStatic
    external fun nativeSetSafeArea(left: Float, top: Float, right: Float, bottom: Float)

    @JvmStatic
    external fun nativeSetTouchConfig(
        opacity: Float,
        buttonScale: Float,
        lookSensitivity: Float,
        aimHold: Boolean,
        gyroEnabled: Boolean,
        showTouch: Boolean
    )

    @JvmStatic
    external fun nativeSetTouchConfigEx(
        opacity: Float,
        buttonScale: Float,
        lookSensitivity: Float,
        aimHold: Boolean,
        gyroEnabled: Boolean,
        showTouch: Boolean,
        showButtonLabels: Boolean,
        reduceMapButtonsToGestures: Boolean,
        tradeCtrlMode: Int,
        gamepadEnabled: Boolean,
        gamepadDeadzone: Float,
        gamepadSensitivity: Float
    )

    @JvmStatic
    external fun nativeGetCustomIconButtons(viewportW: Int, viewportH: Int): String

    /** Only the phone's own speaker plays: the mix leaves out the deep bass it cannot play. */
    @JvmStatic
    external fun nativeSetPhoneSpeaker(on: Boolean)

    @JvmStatic
    external fun nativeSetAudioConfig(
        masterVolume: Float,
        hapticsEnabled: Boolean,
        whenHit: Boolean,
        whenDealing: Boolean,
        hapticStrength: Int
    )

    @JvmStatic
    external fun nativeIsCursorVisible(): Boolean

    // ---- Phase 5 P14.2 / P14.4: Live Graphics Drawer, Touch Layout Editor & Telemetry ----

    @JvmStatic
    external fun nativeSetGraphicsConfig(
        sharpness: Float,
        fxaa: Boolean,
        targetFps: Float
    )

    /** The game's own frame-rate limit (its `iMaxFrameRate`), changed at the next frame. */
    @JvmStatic
    external fun nativeSetFrameRateLimit(fps: Int)

    /** The game's frame-rate limit now; 0 = none, -1 = not known. */
    @JvmStatic
    external fun nativeGetFrameRateLimit(): Int

    @JvmStatic
    external fun nativeSetLayoutEditMode(enabled: Boolean)

    @JvmStatic
    external fun nativeSetForceCursorMode(enabled: Boolean)

    @JvmStatic
    external fun nativeResetTouchLayout()

    @JvmStatic
    external fun nativeExportTouchLayoutJson(): String

    @JvmStatic
    external fun nativeImportTouchLayoutJson(json: String): Boolean

    /** The built-in button names in the app's language ([TouchNames.nativeSpec]). */
    @JvmStatic
    external fun nativeSetBuiltInButtonNames(spec: String)

    @JvmStatic
    external fun nativeAppendReportLine(line: String)

    /** Controller editor bindings ("attack=RT;jump=A;...;swap_sticks=0"), see [GamepadBindings]. */
    @JvmStatic
    external fun nativeSetGamepadBindings(spec: String)

    /** JSON summary of auto-detected mod keybinds for the running module. */
    @JvmStatic
    external fun nativeGetDetectedModControlsJson(): String

    /** Releases idle allocator pages back to Android under memory pressure (`mallopt(M_PURGE)`). */
    @JvmStatic
    external fun nativeTrimMemory()
}
