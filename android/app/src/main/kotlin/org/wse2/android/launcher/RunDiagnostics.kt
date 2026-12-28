package org.wse2.android.launcher

import android.app.ActivityManager
import android.app.ApplicationExitInfo
import android.content.Context
import android.os.Build
import android.os.PowerManager
import org.wse2.android.BuildConfig
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone

/**
 * What a player's report needs besides the engine's own lines: the app and phone, the settings in
 * use, and why Android ended the game. Only settings the launcher shows are written, no names.
 */
object RunDiagnostics {
    private const val STARTED = "started_ms="
    internal const val EXIT = "android exit: "
    internal const val KILLED = "process killed (also after a normal exit)"
    internal const val CLOSING = "app: closing the game"  // `RecompGameActivity.onDestroy`
    private const val LOW_MEMORY = "closed for low memory"

    /** The first lines of a report. */
    fun header(context: Context, module: String): String {
        val now = System.currentTimeMillis()
        val clock = SimpleDateFormat("yyyy-MM-dd HH:mm:ss 'UTC'", Locale.US)
            .apply { timeZone = TimeZone.getTimeZone("UTC") }.format(Date(now))
        val memory = ActivityManager.MemoryInfo()
        (context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager)?.getMemoryInfo(memory)
        val freeMiB = context.filesDir.usableSpace / 1048576L
        val config = RglConfigStore.configFile(context.filesDir)
        val settings = try {
            if (config.isFile) settingsLine(RglIni.parse(config.readText())) else "not written yet"
        } catch (_: Throwable) {
            "could not be read"
        }
        return "app version: ${BuildConfig.VERSION_NAME} (${BuildConfig.GIT_COMMIT})\n" +
            "phone: ${Build.MANUFACTURER} ${Build.MODEL}, Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT}), " +
            "ram=${memory.totalMem / 1048576L} MiB, storage_free=$freeMiB MiB\n" +
            "run: $clock, module $module, $STARTED$now\n" +
            "settings: $settings\n"
    }

    /** `Section.key=value` of the settings the launcher edits, as the file has them. */
    fun settingsLine(ini: RglIni): String =
        (RglConfigCodec.EDITED_KEYS + "Threads.iNumTaskThreads").mapNotNull { name ->
            val dot = name.indexOf('.')
            ini.get(name.substring(0, dot), name.substring(dot + 1))?.let { "$name=${it.trim()}" }
        }.joinToString(" ")

    /** Adds Android's own reason for the game process's end to [report], once Android knows it. */
    @Synchronized
    fun appendExitReason(context: Context, report: File) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R || !report.isFile) return
        try {
            val text = report.readText()
            val started = startedMs(text) ?: return
            if (text.contains("\n$EXIT")) return
            val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager ?: return
            val info = am.getHistoricalProcessExitReasons(context.packageName, 0, 10)
                .filter { it.processName.endsWith(":recomp") && it.timestamp >= started }
                .minByOrNull { it.timestamp } ?: return
            val line = "$EXIT${reasonName(info.reason)} status=${info.status} importance=${info.importance} " +
                "rss=${info.rss / 1024L} MiB after=${(info.timestamp - started) / 1000L} s" +
                (info.description?.let { " ($it)" } ?: "")
            report.appendText((if (text.endsWith("\n")) "" else "\n") + line.replace('\n', ' ') + "\n")
        } catch (_: Throwable) {
            // A report without this line is still a report.
        }
    }

    /**
     * Whether [report] says that Android closed the game for low memory ([appendExitReason]). Phones
     * that do not report that reason only say "killed by signal 9"; the game's own exit does too, but
     * leaves [CLOSING] first.
     */
    fun closedForLowMemory(report: File): Boolean = try {
        saysLowMemory(report.readText())
    } catch (_: Throwable) {
        false
    }

    fun saysLowMemory(report: String): Boolean =
        report.contains("\n$EXIT$LOW_MEMORY") ||
            (report.contains("\n$EXIT$KILLED status=9 ") && !report.contains(CLOSING))

    fun startedMs(report: String): Long? =
        report.lineSequence().take(20).firstOrNull { it.contains(STARTED) }
            ?.substringAfter(STARTED)?.trim()?.toLongOrNull()

    fun reasonName(reason: Int): String = when (reason) {
        ApplicationExitInfo.REASON_EXIT_SELF -> "the game closed itself"
        ApplicationExitInfo.REASON_SIGNALED -> KILLED
        ApplicationExitInfo.REASON_LOW_MEMORY -> LOW_MEMORY
        ApplicationExitInfo.REASON_CRASH -> "app crash"
        ApplicationExitInfo.REASON_CRASH_NATIVE -> "engine crash"
        ApplicationExitInfo.REASON_ANR -> "not responding"
        ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE -> "closed for using too much"
        ApplicationExitInfo.REASON_USER_REQUESTED -> "closed by the player"
        else -> "reason $reason"
    }

    fun thermalName(status: Int): String = when (status) {
        PowerManager.THERMAL_STATUS_NONE -> "normal"
        PowerManager.THERMAL_STATUS_LIGHT -> "light throttling"
        PowerManager.THERMAL_STATUS_MODERATE -> "moderate throttling"
        PowerManager.THERMAL_STATUS_SEVERE -> "severe throttling"
        else -> "critical ($status)"
    }
}
