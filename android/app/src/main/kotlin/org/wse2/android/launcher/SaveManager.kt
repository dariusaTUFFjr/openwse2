package org.wse2.android.launcher

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import java.io.ByteArrayOutputStream
import org.json.JSONObject
import org.wse2.android.AppLanguage
import org.wse2.android.R
import org.wse2.android.WseSafBridge
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

data class SaveHeaderInfo(
    val valid: Boolean,
    val saveName: String = "",
    val playerName: String = "",
    val playerLevel: Int = 1,
    val day: Int = 1,
    val saveVersion: Int = 0,
    val moduleVersion: Int = 0,
    val error: String = ""
)

data class SaveBackupEntry(
    val file: File,
    val backupIndex: Int,
    val sizeBytes: Long,
    val lastModifiedMs: Long
)

data class CharacterFileEntry(
    val file: File,
    val fileName: String,
    val sizeBytes: Long,
    val lastModifiedMs: Long
)

data class SaveSlotEntry(
    val moduleName: String,
    val file: File,
    val fileName: String,
    val sizeBytes: Long,
    val lastModifiedMs: Long,
    val header: SaveHeaderInfo,
    val backups: List<SaveBackupEntry>,
    // The save itself is gone (deleted) but its backups are still there to restore.
    val deleted: Boolean = false
)

/**
 * Launcher Save Manager & optional Auto-Sync SAF Save Mirror (`docs/PLATFORM_PLAN.md` "P14.3").
 */
object SaveManager {
    private const val WRDR_MAGIC = 0x52445257
    private const val MIN_SAVE_VER = 802
    private const val MAX_SAVE_VER = 1174
    private const val MIRROR_PREFS = "wse2_save_mirror_sync"
    private val BACKUP_NAME = Regex("""(.+\.sav)\.bak[1-3]""", RegexOption.IGNORE_CASE)

    /**
     * Forgets which saves were already copied to the mirror. Called when the mirror folder
     * changes or is turned off: the remembered copies were made into the old folder, and a new
     * folder must receive every save, not only the ones changed since.
     */
    fun resetMirrorSyncState(context: Context) {
        context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE).edit().clear().apply()
    }

    fun savegameDirs(filesDir: File, moduleName: String): List<File> {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val user = UserStorage.userDir(filesDir)
        val mod = moduleName.ifBlank { "Native" }
        return listOf(
            File(user, "Documents/Mount&Blade Warband WSE2/$mod/Savegames"),
            File(user, "Documents/Mount&Blade Warband/$mod/Savegames")
        )
    }

    fun primarySaveDir(filesDir: File, moduleName: String): File =
        savegameDirs(filesDir, moduleName).first()

    private const val MAX_CHARACTER_FILE_BYTES = 2 * 1024 * 1024

    fun characterDirs(filesDir: File): List<File> {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val user = UserStorage.userDir(filesDir)
        return listOf(
            File(user, "Documents/Mount&Blade Warband WSE2/Characters"),
            File(user, "Documents/Mount&Blade Warband/Characters")
        )
    }

    fun primaryCharacterDir(filesDir: File): File =
        characterDirs(filesDir).first()

    /** Renames characters exported under a scrambled name, so the game finds them. */
    fun repairCharacterNames(filesDir: File) {
        characterDirs(filesDir).forEach { CharacterFileNames.repair(it) }
    }

    internal fun sanitizeCharacterFileName(rawName: String?, nameInside: String? = null): String? {
        val normalized = rawName.orEmpty().replace('\\', '/')
        if (normalized.split('/').any { it == ".." }) return null
        val base = normalized.substringAfterLast('/').trim()
        if (base.isEmpty() || base == "." || base == ".." || base.contains("..")) return null
        if (!base.lowercase().endsWith(".txt")) return null
        val stem = CharacterFileNames.cleanStem(base.dropLast(4), nameInside)
        if (stem.isEmpty()) return null
        return "$stem.txt"
    }

    private fun writeAtomicNoBackup(target: File, bytes: ByteArray): Boolean {
        return try {
            target.parentFile?.mkdirs()
            val tmp = File(target.parentFile, "${target.name}.wse_tmp")
            tmp.writeBytes(bytes)
            if (!tmp.renameTo(target)) {
                tmp.copyTo(target, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun readCharacterDocument(context: Context, charFile: File): Pair<CharacterDocument?, String?> {
        if (!charFile.isFile) return null to AppLanguage.getString(context, R.string.chars_err_file_missing)
        if (charFile.length() > MAX_CHARACTER_FILE_BYTES.toLong()) {
            return null to AppLanguage.getString(context, R.string.chars_err_bad_size)
        }
        return try {
            val text = charFile.readText(Charsets.UTF_8)
            CharacterFileCodec.parse(text) to null
        } catch (t: Throwable) {
            null to (t.message ?: t.javaClass.simpleName)
        }
    }

    fun saveCharacterDocument(
        context: Context,
        charFile: File,
        doc: CharacterDocument,
        updatedValues: Map<Int, String>
    ): Pair<Boolean, String> {
        val text = CharacterFileCodec.serialize(doc, updatedValues)
        val bytes = text.toByteArray(Charsets.UTF_8)
        if (bytes.isEmpty() || bytes.size > MAX_CHARACTER_FILE_BYTES) {
            return false to AppLanguage.getString(context, R.string.chars_err_bad_size)
        }
        return if (writeAtomicNoBackup(charFile, bytes)) {
            true to AppLanguage.getString(context, R.string.chars_editor_saved, charFile.name)
        } else {
            false to AppLanguage.getString(context, R.string.saves_err_write_failed, charFile.name)
        }
    }

    fun listCharacters(filesDir: File): List<CharacterFileEntry> {
        repairCharacterNames(filesDir)
        val byLowerName = LinkedHashMap<String, CharacterFileEntry>()
        for (dir in characterDirs(filesDir)) {
            if (!dir.isDirectory) continue
            val files = dir.listFiles() ?: continue
            for (f in files) {
                if (!f.isFile || !f.name.lowercase().endsWith(".txt")) continue
                val key = f.name.lowercase()
                val prev = byLowerName[key]
                if (prev == null || f.lastModified() > prev.lastModifiedMs) {
                    byLowerName[key] = CharacterFileEntry(
                        file = f,
                        fileName = f.name,
                        sizeBytes = f.length(),
                        lastModifiedMs = f.lastModified()
                    )
                }
            }
        }
        return byLowerName.values.sortedBy { it.fileName.lowercase() }
    }

    fun exportCharacterToUri(context: Context, charFile: File, destUri: Uri): Pair<Boolean, String> {
        if (!charFile.isFile) return false to AppLanguage.getString(context, R.string.chars_err_file_missing)
        return try {
            context.contentResolver.openOutputStream(destUri, "wt")?.use { out ->
                charFile.inputStream().use { input -> input.copyTo(out, 1 shl 14) }
            } ?: return false to AppLanguage.getString(context, R.string.saves_err_dest_open)
            true to AppLanguage.getString(context, R.string.chars_exported_ok, charFile.name)
        } catch (t: Throwable) {
            false to AppLanguage.getString(context, R.string.saves_err_export_failed, t.message ?: t.javaClass.simpleName)
        }
    }

    fun importCharacterFromUri(context: Context, srcUri: Uri, filesDir: File): Pair<Boolean, String> {
        var displayName: String? = null
        try {
            context.contentResolver.query(srcUri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) displayName = c.getString(0)
            }
        } catch (_: Throwable) {
        }
        val pickedName = displayName ?: srcUri.lastPathSegment
        sanitizeCharacterFileName(pickedName)
            ?: return false to AppLanguage.getString(context, R.string.chars_err_bad_name)
        val bytes = try {
            context.contentResolver.openInputStream(srcUri)?.use { input ->
                val out = ByteArrayOutputStream()
                val buf = ByteArray(8192)
                var total = 0
                while (true) {
                    val n = input.read(buf)
                    if (n < 0) break
                    total += n
                    if (total > MAX_CHARACTER_FILE_BYTES) {
                        return false to AppLanguage.getString(context, R.string.chars_err_bad_size)
                    }
                    out.write(buf, 0, n)
                }
                out.toByteArray()
            } ?: return false to AppLanguage.getString(context, R.string.saves_err_read_selected)
        } catch (t: Throwable) {
            return false to AppLanguage.getString(context, R.string.saves_err_open_file, t.message ?: t.javaClass.simpleName)
        }
        if (bytes.isEmpty()) {
            return false to AppLanguage.getString(context, R.string.chars_err_bad_size)
        }
        val safeName = sanitizeCharacterFileName(pickedName, CharacterFileNames.nameInside(String(bytes, Charsets.UTF_8)))
            ?: return false to AppLanguage.getString(context, R.string.chars_err_bad_name)
        val dest = File(primaryCharacterDir(filesDir), safeName)
        return if (writeAtomicNoBackup(dest, bytes)) {
            true to AppLanguage.getString(context, R.string.chars_imported_ok, safeName)
        } else {
            false to AppLanguage.getString(context, R.string.saves_err_write_failed, safeName)
        }
    }

    /**
     * Parses a Warband `.sav` header using native Phase 2A `savegame.h` when available,
     * falling back to pure-Kotlin binary parsing (used in Robolectric / JVM unit tests).
     */
    fun inspectSaveFile(file: File): SaveHeaderInfo {
        if (!file.isFile || file.length() < 16L) {
            return SaveHeaderInfo(valid = false, error = "File is missing or too small.")
        }
        val nativeJson = try {
            WseSafBridge.nativeInspectSavegame(file.absolutePath)
        } catch (_: Throwable) {
            null
        }
        if (!nativeJson.isNullOrBlank()) {
            try {
                val obj = JSONObject(nativeJson)
                return if (obj.optBoolean("ok", false)) {
                    SaveHeaderInfo(
                        valid = true,
                        saveName = obj.optString("name", ""),
                        playerName = obj.optString("player", ""),
                        playerLevel = obj.optInt("level", 1),
                        day = obj.optInt("day", 1),
                        saveVersion = obj.optInt("save_ver", 0),
                        moduleVersion = obj.optInt("module_ver", 0)
                    )
                } else {
                    SaveHeaderInfo(valid = false, error = obj.optString("error", "Invalid savegame."))
                }
            } catch (_: Throwable) {
            }
        }
        return parseHeaderBytes(file.readBytes())
    }

    internal fun parseHeaderBytes(bytes: ByteArray): SaveHeaderInfo {
        if (bytes.size < 20) return SaveHeaderInfo(valid = false, error = "Truncated savegame header.")
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val magic = bb.int
        if (magic != WRDR_MAGIC) {
            return SaveHeaderInfo(valid = false, error = "Not a Warband savegame (expected WRDR header).")
        }
        val saveVer = bb.int
        if (saveVer < MIN_SAVE_VER || saveVer > MAX_SAVE_VER) {
            return SaveHeaderInfo(valid = false, error = "Unsupported savegame version ($saveVer).")
        }
        val modVer = bb.int
        fun readRglString(): String? {
            if (bb.remaining() < 4) return null
            val len = bb.int
            if (len < 0 || len > 4096 || bb.remaining() < len) return null
            val buf = ByteArray(len)
            bb.get(buf)
            return String(buf, Charsets.UTF_8)
        }
        val saveName = readRglString() ?: return SaveHeaderInfo(valid = false, error = "Truncated save name.")
        val playerName = readRglString() ?: return SaveHeaderInfo(valid = false, error = "Truncated player name.")
        if (bb.remaining() < 8) return SaveHeaderInfo(valid = false, error = "Truncated player stats.")
        val level = bb.int
        val dateHours = bb.float
        val day = (dateHours / 24f).toInt().coerceAtLeast(0) + 1
        return SaveHeaderInfo(
            valid = true,
            saveName = saveName,
            playerName = playerName,
            playerLevel = level,
            day = day,
            saveVersion = saveVer,
            moduleVersion = modVer
        )
    }

    fun listSaves(filesDir: File, moduleName: String): List<SaveSlotEntry> {
        val mod = moduleName.ifBlank { "Native" }
        val seen = LinkedHashMap<String, SaveSlotEntry>()
        for (dir in savegameDirs(filesDir, mod)) {
            if (!dir.isDirectory) continue
            val files = dir.listFiles()?.filter { it.isFile }?.sortedBy { it.name.lowercase() } ?: continue
            for (f in files) {
                val lower = f.name.lowercase()
                if (!lower.endsWith(".sav")) continue
                if (lower == "new_game.sav" || lower == "last_savegame_backup.sav") continue
                if (seen.containsKey(lower)) continue
                val backups = (1..3).mapNotNull { idx ->
                    val bf = File(dir, "${f.name}.bak$idx")
                    if (bf.isFile) {
                        SaveBackupEntry(bf, idx, bf.length(), bf.lastModified())
                    } else {
                        null
                    }
                }
                seen[lower] = SaveSlotEntry(
                    moduleName = mod,
                    file = f,
                    fileName = f.name,
                    sizeBytes = f.length(),
                    lastModifiedMs = f.lastModified(),
                    header = inspectSaveFile(f),
                    backups = backups
                )
            }
            // A slot whose save was deleted keeps its backups: list it so they can be restored.
            for (f in files) {
                val m = BACKUP_NAME.matchEntire(f.name) ?: continue
                val saveName = m.groupValues[1]
                val lower = saveName.lowercase()
                if (lower == "new_game.sav" || lower == "last_savegame_backup.sav") continue
                if (seen.containsKey(lower)) continue
                val backups = (1..3).mapNotNull { idx ->
                    val bf = File(dir, "$saveName.bak$idx")
                    if (bf.isFile) SaveBackupEntry(bf, idx, bf.length(), bf.lastModified()) else null
                }
                if (backups.isEmpty()) continue
                val newest = backups.first()
                seen[lower] = SaveSlotEntry(
                    moduleName = mod,
                    file = File(dir, saveName),
                    fileName = saveName,
                    sizeBytes = 0L,
                    lastModifiedMs = backups.maxOf { it.lastModifiedMs },
                    header = inspectSaveFile(newest.file),
                    backups = backups,
                    deleted = true
                )
            }
        }
        return seen.values.sortedByDescending { it.lastModifiedMs }
    }

    /** Where an imported save goes: an unused slot, else one whose save was deleted, else sg00. */
    internal fun importSlot(saves: List<SaveSlotEntry>): String {
        val slots = (0..8).map { "sg0$it.sav" }
        val listed = saves.map { it.fileName.lowercase() }.toSet()
        val live = saves.filterNot { it.deleted }.map { it.fileName.lowercase() }.toSet()
        return slots.firstOrNull { it !in listed } ?: slots.firstOrNull { it !in live } ?: slots.first()
    }

    /**
     * Deletes a save the way the game's own saves are replaced: the current file becomes `.bak1`
     * (older backups move down, the oldest drops off), so a mistaken delete can be restored.
     */
    fun deleteSlotKeepingBackup(target: File): Boolean {
        if (!target.isFile) return false
        return try {
            val b1 = File(target.parentFile, "${target.name}.bak1")
            val b2 = File(target.parentFile, "${target.name}.bak2")
            val b3 = File(target.parentFile, "${target.name}.bak3")
            if (b3.exists()) b3.delete()
            if (b2.exists()) b2.renameTo(b3)
            if (b1.exists()) b1.renameTo(b2)
            target.renameTo(b1) || run {
                target.copyTo(b1, overwrite = true)
                target.delete()
            }
        } catch (_: Throwable) {
            false
        }
    }

    fun backupBytesUsed(filesDir: File): Long {
        val user = UserStorage.userDir(filesDir)
        if (!user.isDirectory) return 0L
        return user.walkTopDown()
            .filter { it.isFile && Regex("""\.sav\.bak[1-3]$""", RegexOption.IGNORE_CASE).containsMatchIn(it.name) }
            .sumOf { it.length() }
    }

    fun clearAllBackups(filesDir: File): Int {
        val user = UserStorage.userDir(filesDir)
        if (!user.isDirectory) return 0
        var removed = 0
        for (f in user.walkTopDown()) {
            if (f.isFile && Regex("""\.sav\.bak[1-3]$""", RegexOption.IGNORE_CASE).containsMatchIn(f.name)) {
                if (f.delete()) ++removed
            }
        }
        return removed
    }

    fun writeAtomicWithBackup(target: File, bytes: ByteArray): Boolean {
        val tmp = File(target.parentFile, "${target.name}.wse_tmp")
        return try {
            target.parentFile?.mkdirs()
            tmp.writeBytes(bytes)
            if (target.isFile) {
                val b1 = File(target.parentFile, "${target.name}.bak1")
                val b2 = File(target.parentFile, "${target.name}.bak2")
                val b3 = File(target.parentFile, "${target.name}.bak3")
                // A copy, so the slot always holds a whole save, whenever the app is killed.
                val copy = File(target.parentFile, "${target.name}.bak_tmp")
                val copied = runCatching { target.copyTo(copy, overwrite = true) }.isSuccess
                if (b3.exists()) b3.delete()
                if (b2.exists()) b2.renameTo(b3)
                if (b1.exists()) b1.renameTo(b2)
                if (copied) {
                    copy.renameTo(b1)
                } else {
                    copy.delete()  // no room for a copy: the old save itself becomes the backup
                    target.renameTo(b1)
                }
            }
            if (!tmp.renameTo(target)) {
                tmp.copyTo(target, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            tmp.delete()  // half written, most likely because the storage is full
            false
        }
    }

    fun restoreBackup(backup: File, target: File, context: Context): Pair<Boolean, String> {
        fun str(resId: Int, vararg args: Any): String =
            if (context != null) AppLanguage.getString(context, resId, *args) else ""
        if (!backup.isFile) return false to str(R.string.saves_err_backup_missing)
        val header = inspectSaveFile(backup)
        if (!header.valid) return false to str(R.string.saves_err_backup_header, header.error)
        val bytes = try {
            backup.readBytes()
        } catch (t: Throwable) {
            return false to str(R.string.saves_err_backup_read, t.message ?: t.javaClass.simpleName)
        }
        val ok = writeAtomicWithBackup(target, bytes)
        return if (ok) {
            true to str(R.string.saves_restored_from, target.name, backup.name)
        } else {
            false to str(R.string.saves_err_write_failed, target.name)
        }
    }

    fun exportSaveToUri(context: Context, saveFile: File, destUri: Uri): Pair<Boolean, String> {
        if (!saveFile.isFile) return false to AppLanguage.getString(context, R.string.saves_err_file_missing)
        return try {
            context.contentResolver.openOutputStream(destUri, "wt")?.use { out ->
                saveFile.inputStream().use { input -> input.copyTo(out, 1 shl 16) }
            } ?: return false to AppLanguage.getString(context, R.string.saves_err_dest_open)
            true to AppLanguage.getString(context, R.string.saves_exported_ok, saveFile.name, saveFile.length() / 1024)
        } catch (t: Throwable) {
            false to AppLanguage.getString(context, R.string.saves_err_export_failed, t.message ?: t.javaClass.simpleName)
        }
    }

    fun importSaveFromUri(
        context: Context,
        srcUri: Uri,
        filesDir: File,
        moduleName: String,
        targetSlotFileName: String = "sg00.sav"
    ): Pair<Boolean, String> {
        val bytes = try {
            context.contentResolver.openInputStream(srcUri)?.use { it.readBytes() }
                ?: return false to AppLanguage.getString(context, R.string.saves_err_read_selected)
        } catch (t: Throwable) {
            return false to AppLanguage.getString(context, R.string.saves_err_open_file, t.message ?: t.javaClass.simpleName)
        }
        val header = parseHeaderBytes(bytes)
        if (!header.valid) {
            return false to AppLanguage.getString(context, R.string.saves_err_refused_import, header.error)
        }
        val safeName = targetSlotFileName.trim().ifEmpty { "sg00.sav" }.let {
            if (it.lowercase().endsWith(".sav")) it else "$it.sav"
        }
        val dest = File(primarySaveDir(filesDir, moduleName), safeName)
        return if (writeAtomicWithBackup(dest, bytes)) {
            true to AppLanguage.getString(
                context,
                R.string.saves_imported_ok,
                header.playerName.ifBlank { safeName },
                header.day,
                safeName
            )
        } else {
            false to AppLanguage.getString(context, R.string.saves_err_write_failed, safeName)
        }
    }

    /**
     * Auto-Sync SAF Save Mirror: mirrors changed `.sav` files for all modules into
     * `<mirrorTree>/WSE2_Saves/<Module>/<slot>.sav`. Safe to run on a background thread.
     */
    fun syncSavesToMirror(context: Context, filesDir: File, mirrorTreeUri: Uri): Pair<Int, String> {
        val user = UserStorage.userDir(filesDir)
        // The second folder is the plain Warband's; its saves get a folder of their own in the mirror.
        val modDirs = listOf("Mount&Blade Warband WSE2" to "", "Mount&Blade Warband" to " (Warband)").flatMap { (docs, suffix) ->
            File(user, "Documents/$docs").listFiles()?.filter { it.isDirectory }?.map { it to it.name + suffix } ?: emptyList()
        }
        if (modDirs.isEmpty()) return 0 to AppLanguage.getString(context, R.string.saves_mirror_no_saves)
        val prefs = context.getSharedPreferences(MIRROR_PREFS, Context.MODE_PRIVATE)
        val bridge = WseSafBridge(context, mirrorTreeUri)
        val rootId = bridge.rootDocumentId()
        if (rootId.isEmpty()) return 0 to AppLanguage.getString(context, R.string.saves_mirror_permission_missing)

        fun ensureChildDir(parentId: String, name: String): String? {
            val kids = bridge.listChildren(parentId) ?: return null
            for (line in kids) {
                val parts = line.split('\t')
                if (parts.size >= 4 && parts[0] == "1" && parts[3].equals(name, ignoreCase = true)) {
                    return parts[2]
                }
            }
            return bridge.createDirectory(parentId, name)
        }

        val savesRootId = ensureChildDir(rootId, "WSE2_Saves")
            ?: return 0 to AppLanguage.getString(context, R.string.saves_mirror_mkdir_failed)
        var synced = 0
        var failed = false
        for ((modDir, mirrorName) in modDirs) {
            val sgDir = File(modDir, "Savegames")
            if (!sgDir.isDirectory) continue
            val savFiles = sgDir.listFiles()?.filter {
                it.isFile && it.name.lowercase().endsWith(".sav") &&
                    !it.name.equals("new_game.sav", ignoreCase = true)
            } ?: continue
            if (savFiles.isEmpty()) continue
            val modDocId = ensureChildDir(savesRootId, mirrorName)
            val children = modDocId?.let { bridge.listChildren(it) }
            if (modDocId == null || children == null) {
                failed = true
                continue
            }
            val existingDocs = HashMap<String, String>()
            for (line in children) {
                val parts = line.split('\t')
                if (parts.size >= 4 && parts[0] == "0") {
                    existingDocs[parts[3].lowercase()] = parts[2]
                }
            }
            for (sav in savFiles) {
                val key = "$mirrorName/${sav.name}"
                val stamp = "${sav.length()}:${sav.lastModified()}"
                val existingId = existingDocs[sav.name.lowercase()] ?: ""
                // An unchanged save is copied again when its copy was deleted from the mirror.
                if (existingId.isNotEmpty() && prefs.getString(key, null) == stamp) continue
                // One save that cannot be read does not keep the others from being copied.
                val written = runCatching { bridge.writeDocument(modDocId, existingId, sav.name, sav.readBytes()) }.getOrNull()
                if (written != null) {
                    prefs.edit().putString(key, stamp).apply()
                    ++synced
                } else {
                    failed = true
                }
            }
        }
        val said = listOfNotNull(
            if (synced > 0) AppLanguage.getString(context, R.string.saves_mirror_synced_count, synced) else null,
            if (failed) AppLanguage.getString(context, R.string.saves_mirror_write_failed) else null
        )
        return synced to said.joinToString(" ").ifEmpty { AppLanguage.getString(context, R.string.saves_mirror_up_to_date) }
    }
}
