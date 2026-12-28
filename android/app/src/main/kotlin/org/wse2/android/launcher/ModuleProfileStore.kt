package org.wse2.android.launcher

import android.content.ContentResolver
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.net.Uri
import org.json.JSONObject
import java.io.File

data class ModuleControlsPrefs(
    val touchOpacity: Float = 0.55f,
    val buttonScale: Float = 1.0f,
    val lookSensitivity: Float = 1.0f,
    val aimHold: Boolean = true,
    val gyroEnabled: Boolean = false,
    val showTouchControls: Boolean = true,
    val soundVolume: Float = 1.0f,
    val hapticsEnabled: Boolean = true,
    val hapticWhenHit: Boolean = true,
    val hapticWhenDealing: Boolean = true,
    val hapticStrength: Int = 60,
    val showButtonLabels: Boolean = false,
    val reduceMapButtonsToGestures: Boolean = false,
    // Inventory/Trade Ctrl quick-transfer: 0 = Toggle button, 1 = Hold button, 2 = None (double-tap item)
    val tradeCtrlMode: Int = 0,
    val gamepadDeadzone: Float = 0.18f,
    val gamepadSensitivity: Float = 1.0f,
    val fpsPillCompact: Boolean = false,
    val fpsPillXFrac: Float = -1f,
    val fpsPillYFrac: Float = -1f,
    // Typing keyboard: false = Phone keyboard (opens by itself when the game wants text),
    // true = External keyboard (never opens by itself; the manual Keyboard button still works).
    val externalKeyboard: Boolean = false
)

data class ModulePicturePrefs(
    val sharpen: Boolean = true,
    val fxaa: Boolean = false,
    val targetFps: Int = 60
) {
    val sharpnessValue: Float get() = if (sharpen) 0.2f else 0.0f
}

/**
 * Per-module profile persistence under permanent `filesDir/wse2/user/profiles/<module>/`
 * (`docs/PLATFORM_PLAN.md` "P14.5").
 */
object ModuleProfileStore {
    private const val TOUCH_LAYOUT_FILE = "touch_layout.json"
    private const val CONTROLS_PREFS_FILE = "controls_prefs.json"
    private const val PICTURE_PREFS_FILE = "picture_prefs.json"
    // The module's real name: a profile folder's own name has "_" for spaces and other letters.
    private const val MODULE_NAME_FILE = "module_name.txt"

    fun loadTouchLayoutJson(filesDir: File, moduleName: String): String? {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), TOUCH_LAYOUT_FILE)
        return try {
            file.takeIf { it.isFile && it.length() > 0L }?.readText(Charsets.UTF_8)
        } catch (_: Throwable) {
            null
        }
    }

    fun saveTouchLayoutJson(filesDir: File, moduleName: String, json: String): Boolean {
        val dir = UserStorage.moduleProfileDir(filesDir, moduleName)
        val ok = writeAtomicText(File(dir, TOUCH_LAYOUT_FILE), json)
        if (ok) writeAtomicText(File(dir, MODULE_NAME_FILE), moduleName.trim().ifEmpty { "Native" })
        return ok
    }

    /**
     * Notes the real names of [modules] beside layouts saved before v0.1.26, for the controls
     * editor inside the game, which does not know the installed modules.
     */
    fun rememberModuleNames(filesDir: File, modules: List<String>) {
        for (module in modules) {
            val dir = UserStorage.moduleProfileDir(filesDir, module)
            val name = File(dir, MODULE_NAME_FILE)
            if (File(dir, TOUCH_LAYOUT_FILE).isFile && !name.isFile) writeAtomicText(name, module)
        }
    }

    /** Another module whose touch layout can be copied: its name and its profile folder. */
    data class LayoutSource(val name: String, val dir: File)

    /**
     * The other modules with a saved touch layout, by name. `knownModules` (the installed ones,
     * where the caller has them) gives the real name of a profile saved before v0.1.26.
     */
    fun touchLayoutSources(
        filesDir: File,
        moduleName: String,
        knownModules: List<String> = emptyList()
    ): List<LayoutSource> {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val own = UserStorage.moduleProfileDir(filesDir, moduleName)
        val known = knownModules.associateBy { UserStorage.moduleProfileDir(filesDir, it).name }
        return UserStorage.profilesRoot(filesDir).listFiles().orEmpty()
            .filter { dir ->
                dir.isDirectory && dir.name != own.name && !dir.name.endsWith(".tmp") &&
                    File(dir, TOUCH_LAYOUT_FILE).let { it.isFile && it.length() > 0L }
            }
            .map { dir ->
                val saved = try {
                    File(dir, MODULE_NAME_FILE).takeIf { it.isFile }?.readText(Charsets.UTF_8)?.trim()
                } catch (_: Throwable) {
                    null
                }
                LayoutSource(known[dir.name] ?: saved?.ifEmpty { null } ?: dir.name.replace('_', ' ').trim(), dir)
            }
            .filter { it.name.isNotEmpty() }  // "___": an old shared profile of names in other letters
            .sortedBy { it.name.lowercase() }
    }

    fun readTouchLayout(source: LayoutSource): String? = try {
        File(source.dir, TOUCH_LAYOUT_FILE).takeIf { it.isFile && it.length() > 0L }?.readText(Charsets.UTF_8)
    } catch (_: Throwable) {
        null
    }

    fun sourceIconsDir(source: LayoutSource): File = File(source.dir, "icons")

    /** The source module's own control settings, or null when it never saved any. */
    fun readControlsPrefs(source: LayoutSource): ModuleControlsPrefs? =
        parseControlsPrefs(File(source.dir, CONTROLS_PREFS_FILE), ModuleControlsPrefs())

    /**
     * Gives `moduleName` the source's pictures for the buttons in `buttonIds`, and removes its own
     * for those the source has none for. Other buttons (a mod's own keys) keep theirs.
     */
    fun copyButtonIcons(filesDir: File, source: LayoutSource, moduleName: String, buttonIds: List<String>): Boolean {
        var ok = true
        for (id in buttonIds) {
            val dst = buttonIconFile(filesDir, moduleName, id)
            val src = File(sourceIconsDir(source), dst.name)
            try {
                if (src.isFile) {
                    dst.parentFile?.mkdirs()
                    val part = File(dst.path + ".tmp")  // a full storage must not leave half a picture
                    src.copyTo(part, overwrite = true)
                    if (!part.renameTo(dst)) {
                        part.delete()
                        ok = false
                    }
                } else if (dst.exists() && !dst.delete()) {
                    ok = false
                }
            } catch (_: Throwable) {
                ok = false
            }
        }
        return ok
    }

    fun clearTouchLayout(filesDir: File, moduleName: String): Boolean {
        val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), TOUCH_LAYOUT_FILE)
        return !file.exists() || file.delete()
    }

    fun loadControlsPrefs(
        filesDir: File,
        moduleName: String,
        fallback: ModuleControlsPrefs = ModuleControlsPrefs()
    ): ModuleControlsPrefs {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), CONTROLS_PREFS_FILE)
        return parseControlsPrefs(file, fallback) ?: fallback
    }

    // Null when there is no readable file; a damaged one gives `fallback`.
    private fun parseControlsPrefs(file: File, fallback: ModuleControlsPrefs): ModuleControlsPrefs? {
        val raw = try {
            file.takeIf { it.isFile }?.readText(Charsets.UTF_8)
        } catch (_: Throwable) {
            null
        } ?: return null
        return try {
            val obj = JSONObject(raw)
            ModuleControlsPrefs(
                touchOpacity = obj.optDouble("touchOpacity", fallback.touchOpacity.toDouble()).toFloat().coerceIn(0.2f, 1.0f),
                buttonScale = obj.optDouble("buttonScale", fallback.buttonScale.toDouble()).toFloat().coerceIn(0.7f, 1.45f),
                lookSensitivity = obj.optDouble("lookSensitivity", fallback.lookSensitivity.toDouble()).toFloat().coerceIn(0.25f, 2.0f),
                aimHold = obj.optBoolean("aimHold", fallback.aimHold),
                gyroEnabled = obj.optBoolean("gyroEnabled", fallback.gyroEnabled),
                showTouchControls = obj.optBoolean("showTouchControls", fallback.showTouchControls),
                soundVolume = obj.optDouble("soundVolume", fallback.soundVolume.toDouble()).toFloat().coerceIn(0.0f, 1.0f),
                hapticsEnabled = obj.optBoolean("hapticsEnabled", fallback.hapticsEnabled),
                hapticWhenHit = obj.optBoolean("hapticWhenHit", fallback.hapticWhenHit),
                hapticWhenDealing = obj.optBoolean("hapticWhenDealing", fallback.hapticWhenDealing),
                hapticStrength = obj.optInt("hapticStrength", fallback.hapticStrength).coerceIn(10, 100),
                showButtonLabels = obj.optBoolean("showButtonLabels", fallback.showButtonLabels),
                reduceMapButtonsToGestures = obj.optBoolean("reduceMapButtonsToGestures", fallback.reduceMapButtonsToGestures),
                tradeCtrlMode = obj.optInt("tradeCtrlMode", fallback.tradeCtrlMode).coerceIn(0, 2),
                gamepadDeadzone = obj.optDouble("gamepadDeadzone", fallback.gamepadDeadzone.toDouble()).toFloat().coerceIn(0.05f, 0.45f),
                gamepadSensitivity = obj.optDouble("gamepadSensitivity", fallback.gamepadSensitivity.toDouble()).toFloat().coerceIn(0.25f, 2.5f),
                fpsPillCompact = obj.optBoolean("fpsPillCompact", fallback.fpsPillCompact),
                fpsPillXFrac = obj.optDouble("fpsPillXFrac", fallback.fpsPillXFrac.toDouble()).toFloat(),
                fpsPillYFrac = obj.optDouble("fpsPillYFrac", fallback.fpsPillYFrac.toDouble()).toFloat(),
                externalKeyboard = obj.optBoolean("externalKeyboard", fallback.externalKeyboard)
            )
        } catch (_: Throwable) {
            fallback
        }
    }

    fun saveControlsPrefs(filesDir: File, moduleName: String, prefs: ModuleControlsPrefs): Boolean {
        val obj = JSONObject()
            .put("touchOpacity", prefs.touchOpacity.toDouble())
            .put("buttonScale", prefs.buttonScale.toDouble())
            .put("lookSensitivity", prefs.lookSensitivity.toDouble())
            .put("aimHold", prefs.aimHold)
            .put("gyroEnabled", prefs.gyroEnabled)
            .put("showTouchControls", prefs.showTouchControls)
            .put("soundVolume", prefs.soundVolume.toDouble())
            .put("hapticsEnabled", prefs.hapticsEnabled)
            .put("hapticWhenHit", prefs.hapticWhenHit)
            .put("hapticWhenDealing", prefs.hapticWhenDealing)
            .put("hapticStrength", prefs.hapticStrength)
            .put("showButtonLabels", prefs.showButtonLabels)
            .put("reduceMapButtonsToGestures", prefs.reduceMapButtonsToGestures)
            .put("tradeCtrlMode", prefs.tradeCtrlMode.coerceIn(0, 2))
            .put("gamepadDeadzone", prefs.gamepadDeadzone.toDouble())
            .put("gamepadSensitivity", prefs.gamepadSensitivity.toDouble())
            .put("fpsPillCompact", prefs.fpsPillCompact)
            .put("fpsPillXFrac", prefs.fpsPillXFrac.toDouble())
            .put("fpsPillYFrac", prefs.fpsPillYFrac.toDouble())
            .put("externalKeyboard", prefs.externalKeyboard)
        val dir = UserStorage.moduleProfileDir(filesDir, moduleName)
        return writeAtomicText(File(dir, CONTROLS_PREFS_FILE), obj.toString(2))
    }

    fun buttonIconsDir(filesDir: File, moduleName: String): File =
        File(UserStorage.moduleProfileDir(filesDir, moduleName), "icons")

    fun buttonIconFile(filesDir: File, moduleName: String, buttonId: String): File {
        val safe = buttonId.replace(Regex("[^A-Za-z0-9_-]"), "_").ifBlank { "btn" }
        return File(buttonIconsDir(filesDir, moduleName), "$safe.png")
    }

    fun deleteButtonIcon(filesDir: File, moduleName: String, buttonId: String): Boolean {
        val f = buttonIconFile(filesDir, moduleName, buttonId)
        return !f.exists() || f.delete()
    }

    /**
     * Decodes a picked image, crops it to a centred square, scales it to 128x128 and saves it as
     * the button's PNG icon. Blocking: call off the UI thread. Returns false if it could not.
     */
    fun importButtonIcon(
        resolver: ContentResolver,
        uri: Uri,
        filesDir: File,
        moduleName: String,
        buttonId: String
    ): Boolean = try {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        resolver.openInputStream(uri)?.use { stream ->
            BitmapFactory.decodeStream(stream, null, bounds)
        }
        val rawW = bounds.outWidth
        val rawH = bounds.outHeight
        if (rawW > 0 && rawH > 0) {
            var sample = 1
            while ((rawW / (sample * 2)) >= 256 && (rawH / (sample * 2)) >= 256) {
                sample *= 2
            }
            val opts = BitmapFactory.Options().apply { inSampleSize = sample }
            val decoded = resolver.openInputStream(uri)?.use { stream ->
                BitmapFactory.decodeStream(stream, null, opts)
            }
            if (decoded != null) {
                var cropped: Bitmap? = null
                var scaled: Bitmap? = null
                try {
                    val side = minOf(decoded.width, decoded.height).coerceAtLeast(1)
                    val x0 = (decoded.width - side) / 2
                    val y0 = (decoded.height - side) / 2
                    cropped = Bitmap.createBitmap(decoded, x0, y0, side, side)
                    scaled = Bitmap.createScaledBitmap(cropped, 128, 128, true)
                    val dst = buttonIconFile(filesDir, moduleName, buttonId)
                    dst.parentFile?.mkdirs()
                    val tmp = File(dst.parentFile, "${dst.name}.tmp")
                    tmp.outputStream().use { out ->
                        scaled.compress(Bitmap.CompressFormat.PNG, 95, out)
                    }
                    if (!tmp.renameTo(dst)) {
                        tmp.copyTo(dst, overwrite = true)
                        tmp.delete()
                    }
                    true
                } finally {
                    if (scaled != null && scaled !== cropped && scaled !== decoded) scaled.recycle()
                    if (cropped != null && cropped !== decoded) cropped.recycle()
                    decoded.recycle()
                }
            } else {
                false
            }
        } else {
            false
        }
    } catch (_: Throwable) {
        false
    }

    fun hasAnyButtonIcons(filesDir: File, moduleName: String): Boolean {
        val dir = buttonIconsDir(filesDir, moduleName)
        return dir.isDirectory && (dir.listFiles()?.any { it.isFile && it.name.endsWith(".png") } == true)
    }

    /** Whether the module has its own picture settings (saved from the in-game drawer). */
    fun hasPicturePrefs(filesDir: File, moduleName: String): Boolean =
        File(UserStorage.moduleProfileDir(filesDir, moduleName), PICTURE_PREFS_FILE).isFile

    fun loadPicturePrefs(
        filesDir: File,
        moduleName: String,
        fallback: ModulePicturePrefs = ModulePicturePrefs()
    ): ModulePicturePrefs {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val file = File(UserStorage.moduleProfileDir(filesDir, moduleName), PICTURE_PREFS_FILE)
        val raw = try {
            file.takeIf { it.isFile }?.readText(Charsets.UTF_8)
        } catch (_: Throwable) {
            null
        } ?: return fallback
        return try {
            val obj = JSONObject(raw)
            ModulePicturePrefs(
                sharpen = obj.optBoolean("sharpen", fallback.sharpen),
                fxaa = obj.optBoolean("fxaa", fallback.fxaa),
                targetFps = obj.optInt("targetFps", fallback.targetFps).coerceIn(30, 120)
            )
        } catch (_: Throwable) {
            fallback
        }
    }

    fun savePicturePrefs(filesDir: File, moduleName: String, prefs: ModulePicturePrefs): Boolean {
        val obj = JSONObject()
            .put("sharpen", prefs.sharpen)
            .put("fxaa", prefs.fxaa)
            .put("targetFps", prefs.targetFps.coerceIn(30, 120))
        val dir = UserStorage.moduleProfileDir(filesDir, moduleName)
        return writeAtomicText(File(dir, PICTURE_PREFS_FILE), obj.toString(2))
    }

    internal fun writeAtomicText(target: File, text: String): Boolean {
        return try {
            target.parentFile?.mkdirs()
            val tmp = File(target.parentFile, "${target.name}.tmp")
            tmp.writeText(text, Charsets.UTF_8)
            if (!tmp.renameTo(target)) {
                tmp.copyTo(target, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }
}
