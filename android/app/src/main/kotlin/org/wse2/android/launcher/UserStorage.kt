package org.wse2.android.launcher

import java.io.File
import java.util.UUID

/**
 * Permanent app-private user storage layout (`docs/PLATFORM_PLAN.md` "P14.3").
 *
 * Keeps saves, `rgl_config.ini`, and per-module profiles under `filesDir/wse2/user/`
 * (separate from `filesDir/recomp/r4/` caches) and migrates any existing legacy
 * `filesDir/recomp/r4/user/` tree once without overwriting newer files.
 */
object UserStorage {
    private const val MIGRATION_SENTINEL = ".migrated_v1"

    fun userDir(filesDir: File): File = File(filesDir, "wse2/user")

    fun legacyUserDir(filesDir: File): File = File(filesDir, "recomp/r4/user")

    fun profilesRoot(filesDir: File): File = File(userDir(filesDir), "profiles")

    fun pgoProfileFile(filesDir: File): File = File(userDir(filesDir), "wse_pgo.txt")

    fun crashReportFile(filesDir: File): File = File(userDir(filesDir), "crash_report.txt")

    // A name with non-Latin letters gets a hash of the name as well: with only "_" for each such
    // letter, two Chinese or Russian module names of the same length shared one profile. Such a
    // shared profile (up to v0.1.18) is copied, so every module keeps the settings it showed.
    @Synchronized
    fun moduleProfileDir(filesDir: File, moduleName: String): File {
        val name = moduleName.trim().ifEmpty { "Native" }
        val root = profilesRoot(filesDir)
        val shared = File(root, name.replace(Regex("""[^A-Za-z0-9._-]"""), "_"))
        if (name.all { it.code < 128 }) return shared
        val dir = File(root, "${shared.name}_${UUID.nameUUIDFromBytes(name.toByteArray())}")
        if (!dir.exists() && shared.isDirectory) {
            val tmp = File(root, "${dir.name}.tmp")
            try {
                if (!shared.copyRecursively(tmp, overwrite = true) || !tmp.renameTo(dir)) return shared
            } catch (_: Throwable) {
                return shared  // not enough space, say: keep using the old one and try again later
            }
        }
        return dir
    }

    /**
     * Migrates files from `filesDir/recomp/r4/user/` into `filesDir/wse2/user/` once.
     *
     * Never writes anything when the legacy directory does not exist (preserves clean-room
     * "opening the launcher writes nothing" behavior), and never overwrites an existing file
     * already present in `wse2/user/`.
     */
    @Synchronized
    fun migrateLegacyUserDirIfNeeded(filesDir: File): Int {
        val legacy = legacyUserDir(filesDir)
        if (!legacy.isDirectory) return 0
        val destRoot = userDir(filesDir)
        val sentinel = File(destRoot, MIGRATION_SENTINEL)
        if (sentinel.isFile) return 0

        var copied = 0
        var allOk = true
        val legacyBase = legacy.toPath().toAbsolutePath().normalize()
        for (src in legacy.walkTopDown()) {
            if (!src.isFile) continue
            val rel = legacyBase.relativize(src.toPath().toAbsolutePath().normalize()).toString()
            val dst = File(destRoot, rel)
            if (dst.isFile) continue
            try {
                dst.parentFile?.mkdirs()
                val tmp = File(dst.parentFile, "${dst.name}.mig_tmp")
                src.inputStream().use { input ->
                    tmp.outputStream().use { output -> input.copyTo(output, 1 shl 16) }
                }
                if (tmp.length() == src.length()) {
                    if (tmp.renameTo(dst) || run { tmp.copyTo(dst, overwrite = true); tmp.delete(); true }) {
                        ++copied
                    } else {
                        tmp.delete()
                        allOk = false
                    }
                } else {
                    tmp.delete()
                    allOk = false
                }
            } catch (_: Throwable) {
                allOk = false
            }
        }
        if (allOk) {
            try {
                destRoot.mkdirs()
                sentinel.writeText("migrated=$copied\n")
            } catch (_: Throwable) {
            }
        }
        return copied
    }
}
