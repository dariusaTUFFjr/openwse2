package org.wse2.android.launcher

import android.app.Application
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import android.os.RemoteException
import android.provider.DocumentsContract
import org.wse2.android.AppLanguage
import org.wse2.android.R
import org.wse2.android.R4ForegroundService
import org.wse2.android.R4StartupService
import java.io.File
import java.util.concurrent.CopyOnWriteArraySet

// Phase 5 R4 startup run on the phone (docs/RECOMP_PLAN.md "R4 design", "Phone run"): optionally
// copies the install into app storage, then runs R4StartupService in its own ":recomp" process,
// which translates the user's exe and lua5164.dll (cached in filesDir/recomp/r4/so), starts the exe
// on the recording D3D9 device and ends after FRAME_LIMIT frames or the first fault. While it runs,
// `status` follows filesDir/recomp/r4/progress.txt and the report's last line; when the process
// ends, the report (filesDir/recomp/r4/report.txt) is shown.
//
// One runner per launcher process (`get`), not per screen: the run goes on in the background, with
// the screen off, or after the app is swiped from Recents, kept alive by R4ForegroundService (its
// notification shows the status and has Stop). Screens subscribe with `addListener`. Every ending
// of the worker (frame limit, fault, crash, being killed) reaches this process as the binding
// dying, so the result notification is always posted here.
//
// Resuming by itself: when Android ends the worker before the run has a RESULT line (in practice
// for memory while translating on every core), the runner binds it again a few seconds later with
// half the threads (kept for later runs); finished batches are cached, so only the batches in
// flight are lost. It gives up after MAX_STALLS deaths in a row that cached no new batch. When the
// launcher process itself was killed mid-run, R4ForegroundService (sticky) or the next app start
// calls `resumeIfInterrupted`, which starts the run again from the saved folder and counts the
// kill like a worker death (halving the threads, and giving up the same way), from preferences:
// otherwise a few huge batches that run the phone out of memory on every core restart from zero
// forever (seen on the phone at 77/80, 2026-11-21).
class R4StartupRunner private constructor(private val app: Application) {
    private val main = Handler(Looper.getMainLooper())
    @Volatile
    private var state = R4UiState()
    private val listeners = CopyOnWriteArraySet<(R4UiState) -> Unit>()
    private var connection: ServiceConnection? = null
    private var finished = false
    @Volatile
    private var stopRequested = false
    private val prefs = app.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
    private var runTree: Uri? = null
    private var runCopy = ""
    private var jobs = 1
    private var soAtBind = 0
    private var stalls = 0
    private var resumes = 0
    @Volatile
    private var copying = false
    @Volatile
    private var r5Preparing = false

    init {
        UserStorage.migrateLegacyUserDirIfNeeded(app.filesDir)
        // "Work from a copy" is remembered across app starts, not only across interrupted runs.
        state = state.copy(useCopy = prefs.getBoolean(PREF_USE_COPY, false))
        refreshAllStorageSizes()
    }

    fun addListener(listener: (R4UiState) -> Unit) {
        listeners.add(listener)
        val now = state
        main.post { listener(now) }
    }

    fun removeListener(listener: (R4UiState) -> Unit) {
        listeners.remove(listener)
    }

    fun isRunning(): Boolean = state.running

    // The launcher process was killed while a run was going on: start it again (cached batches are
    // reused). Called by R4ForegroundService's sticky restart and when the launcher opens.
    fun resumeIfInterrupted() {
        if (state.running || !prefs.getBoolean(PREF_WANTED, false)) return
        val uri = prefs.getString(PREF_TREE, null) ?: return
        update(state.copy(useCopy = prefs.getBoolean(PREF_USE_COPY, state.useCopy)))
        start(Uri.parse(uri), resumed = true)
    }

    // The notification's Stop: ends the worker process (translated batches stay cached).
    fun stop() {
        if (!state.running || stopRequested) return
        stopRequested = true
        // While copying, the copy thread sees the flag and finishes; otherwise end the worker now
        // (or the resume waiting to bind it again).
        if (!copying) main.post { finish(AppLanguage.getString(app, R.string.r4_stopped)) }
    }

    // The result notification was tapped (or RecompGameActivity returned): show the last report,
    // even if this process was restarted since the run (the report is in app storage).
    fun showLastReport(force: Boolean = false) {
        refreshAllStorageSizes()
        if (state.running || (!force && state.report != null)) return
        val file = File(r4Dir, "report.txt")
        if (!file.isFile) return
        update(state.copy(report = reportText(null)))
    }

    fun refreshAllStorageSizes() {
        Thread({
            val installBytes = readInstallCacheBytes()
            val texBytes = readTextureCacheBytes()
            val soBytes = dirSizeBytes(File(r4Dir, "so"))
            val shaderBytes = dirSizeBytes(File(app.cacheDir, "mesa_shader_cache"))
            val backupBytes = SaveManager.backupBytesUsed(app.filesDir)
            synchronized(this) {
                if (state.installCacheBytes != installBytes ||
                    state.textureCacheBytes != texBytes ||
                    state.soCacheBytes != soBytes ||
                    state.shaderCacheBytes != shaderBytes ||
                    state.saveBackupsBytes != backupBytes
                ) {
                    update(
                        state.copy(
                            installCacheBytes = installBytes,
                            textureCacheBytes = texBytes,
                            soCacheBytes = soBytes,
                            shaderCacheBytes = shaderBytes,
                            saveBackupsBytes = backupBytes
                        )
                    )
                }
            }
        }, "wse-r4-storage-sizes").start()
    }

    private fun dirSizeBytes(dir: File): Long {
        if (!dir.isDirectory) return 0L
        return dir.walkTopDown().filter { it.isFile }.sumOf { it.length() }
    }

    fun clearSoCache() {
        if (state.running) return
        Thread({
            File(r4Dir, "so").listFiles()?.forEach { it.deleteRecursively() }
            // The zip from the PC brings the code back: Play offers it again.
            prefs.edit().remove(PREF_IMPORTED).remove(PREF_IMPORTED_PGO_SHA).remove(PREF_DECLINED_ZIP).apply()
            refreshAllStorageSizes()
        }, "wse-r4-so-clear").start()
    }

    fun clearShaderCache() {
        if (state.running) return
        Thread({
            File(app.cacheDir, "mesa_shader_cache").listFiles()?.forEach { it.deleteRecursively() }
            refreshAllStorageSizes()
        }, "wse-r4-shader-clear").start()
    }

    fun clearSaveBackups() {
        if (state.running) return
        Thread({
            SaveManager.clearAllBackups(app.filesDir)
            refreshAllStorageSizes()
        }, "wse-r4-backups-clear").start()
    }

    /**
     * Checks whether the Warband folder contains an unconfirmed `wse2-prepared*.zip` prepared on
     * a PC (`docs/PLATFORM_PLAN.md` "P14.6"). Returns `null` if none exists or if the user already
     * imported or declined that exact zip (name/size/lastModified stamp).
     */
    fun findPendingPreparedZip(treeUri: Uri): PendingPreparedZip? {
        val damaged = removeDamagedParts()
        return try {
            val root = DocumentsContract.getTreeDocumentId(treeUri)
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, root)
            val projection = arrayOf(
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_SIZE,
                DocumentsContract.Document.COLUMN_LAST_MODIFIED
            )
            var pending: PendingPreparedZip? = null
            app.contentResolver.query(children, projection, null, null, null)?.use { c ->
                while (c.moveToNext()) {
                    val name = c.getString(1) ?: continue
                    if (PREPARED_ZIP.matches(name)) {
                        val size = if (c.isNull(2)) -1L else c.getLong(2)
                        val mtime = if (c.isNull(3)) -1L else c.getLong(3)
                        val stamp = "$name/$size/$mtime"
                        val wasImported = prefs.getString(PREF_IMPORTED, null) == stamp
                        val alreadyImported = wasImported && damaged == 0 && !importedPgoPartsMissing()
                        val alreadyDeclined = prefs.getString(PREF_DECLINED_ZIP, null) == stamp
                        if (!alreadyImported && !alreadyDeclined) {
                            pending = PendingPreparedZip(
                                documentId = c.getString(0),
                                fileName = name,
                                sizeBytes = size,
                                lastModifiedMs = mtime,
                                stamp = stamp
                            )
                            break
                        }
                    }
                }
            }
            pending
        } catch (_: Throwable) {
            null
        }
    }

    // A part that is not an ELF file never loads ("bad ELF magic": a PC switched off while it was
    // written left it zero-filled). Removed with its key, so the zip is offered again (or the part
    // is translated again here); returns how many were removed.
    private fun removeDamagedParts(): Int {
        val dir = File(r4Dir, "so")
        var removed = 0
        dir.listFiles { f -> f.isFile && f.name.endsWith(".so") }?.forEach { so ->
            val elf = try {
                so.inputStream().use { input ->
                    val b = ByteArray(4)
                    input.read(b) == 4 && b[0] == 0x7F.toByte() && b[1] == 'E'.code.toByte() &&
                        b[2] == 'L'.code.toByte() && b[3] == 'F'.code.toByte()
                }
            } catch (_: Throwable) {
                false
            }
            if (!elf) {
                so.delete()
                File(dir, so.name.removeSuffix(".so") + ".key").delete()
                ++removed
            }
        }
        return removed
    }

    // An imported zip is offered again only when its PGO parts are gone (a run without the
    // profile removed them) while the profile on the phone is still the one that zip brought:
    // that profile and those parts belong together. A profile recorded on the phone since then
    // is never replaced by re-importing, and a zip without a profile is never offered again.
    private fun importedPgoPartsMissing(): Boolean {
        val importedSha = prefs.getString(PREF_IMPORTED_PGO_SHA, null).orEmpty()
        if (importedSha.isEmpty()) return false
        if (File(r4Dir, "so/exe_hot_0.so").isFile) return false
        val profile = UserStorage.pgoProfileFile(app.filesDir)
        if (!profile.isFile) return false
        val currentSha = try {
            PreparedZipVerifier.sha256Hex(profile.readBytes())
        } catch (_: Throwable) {
            return false
        }
        return currentSha.equals(importedSha, ignoreCase = true)
    }

    private fun rememberImportedZip(stamp: String, result: PreparedZipImportResult) {
        val edit = prefs.edit().putString(PREF_IMPORTED, stamp).remove(PREF_DECLINED_ZIP)
        if (result.pgoSha256.isNotEmpty()) {
            edit.putString(PREF_IMPORTED_PGO_SHA, result.pgoSha256)
        } else {
            edit.remove(PREF_IMPORTED_PGO_SHA)
        }
        edit.apply()
    }

    fun declinePreparedZip(zip: PendingPreparedZip) {
        prefs.edit().putString(PREF_DECLINED_ZIP, zip.stamp).apply()
        importNote("Skipped ${zip.fileName} (user declined).")
    }

    fun importConfirmedPreparedZip(
        treeUri: Uri,
        zip: PendingPreparedZip,
        onProgress: (String) -> Unit,
        onDone: (PreparedZipImportResult) -> Unit
    ) {
        if (!state.running) stopRequested = false  // a game test stopped earlier must not cancel this import
        Thread({
            r4Dir.mkdirs()
            val soDir = File(r4Dir, "so").apply { mkdirs() }
            val texDir = File(r4Dir, "texcache").apply { mkdirs() }
            val doc = DocumentsContract.buildDocumentUriUsingTree(treeUri, zip.documentId)
            val result = try {
                app.contentResolver.openInputStream(doc)?.use { input ->
                    main.post { onProgress(AppLanguage.getString(app, R.string.zip_status_verifying, zip.fileName)) }
                    PreparedZipVerifier.verifyAndExtract(
                        zipStream = input,
                        soDir = soDir,
                        texDir = texDir,
                        isCancelled = { stopRequested },
                        onProgress = { parts, tex ->
                            main.post {
                                onProgress(AppLanguage.getString(app, R.string.zip_status_progress, parts, tex))
                            }
                        },
                        pgoProfileDest = UserStorage.pgoProfileFile(app.filesDir)
                    )
                } ?: PreparedZipImportResult(ok = false, error = AppLanguage.getString(app, R.string.zip_err_open, zip.fileName))
            } catch (t: Throwable) {
                PreparedZipImportResult(ok = false, error = t.message ?: t.javaClass.simpleName)
            }
            if (result.ok) {
                rememberImportedZip(zip.stamp, result)
                importNote("Verified and imported ${result.partsImported} parts and ${result.texturesImported} textures from ${zip.fileName}.")
                refreshAllStorageSizes()
            } else {
                importNote("PC zip verification failed (${zip.fileName}): ${result.error}")
            }
            main.post { onDone(result) }
        }, "wse-r4-zip-verify").start()
    }

    fun refreshInstallCacheSize() {
        Thread({
            val bytes = readInstallCacheBytes()
            updateInstallCacheBytes(bytes)
        }, "wse-r4-cache-size").start()
    }

    fun clearInstallCache() {
        if (state.running) return
        Thread({
            if (R4Native.loadError == null) {
                try {
                    R4Native.clearInstallCache(workDir.absolutePath)
                } catch (_: Throwable) {
                }
            }
            val bytes = readInstallCacheBytes()
            updateInstallCacheBytes(bytes)
        }, "wse-r4-cache-clear").start()
    }

    private fun readInstallCacheBytes(): Long {
        if (R4Native.loadError != null) return 0L
        return try {
            R4Native.installCacheBytes(workDir.absolutePath).coerceAtLeast(0L)
        } catch (_: Throwable) {
            0L
        }
    }

    @Synchronized
    private fun updateInstallCacheBytes(bytes: Long) {
        if (state.installCacheBytes != bytes) {
            update(state.copy(installCacheBytes = bytes))
        }
    }

    fun refreshTextureCacheSize() {
        Thread({
            val bytes = readTextureCacheBytes()
            updateTextureCacheBytes(bytes)
        }, "wse-r4-texcache-size").start()
    }

    fun clearTextureCache() {
        if (state.running) return
        Thread({
            if (R4Native.loadError == null) {
                try {
                    R4Native.clearTextureCache(workDir.absolutePath)
                } catch (_: Throwable) {
                }
            }
            val bytes = readTextureCacheBytes()
            updateTextureCacheBytes(bytes)
        }, "wse-r4-texcache-clear").start()
    }

    private fun readTextureCacheBytes(): Long {
        if (R4Native.loadError != null) return 0L
        return try {
            R4Native.textureCacheBytes(workDir.absolutePath).coerceAtLeast(0L)
        } catch (_: Throwable) {
            0L
        }
    }

    @Synchronized
    private fun updateTextureCacheBytes(bytes: Long) {
        if (state.textureCacheBytes != bytes) {
            update(state.copy(textureCacheBytes = bytes))
        }
    }

    // Prepares for a live R5a/R8 Vulkan run: rotates the previous report, computes the memory-safe
    // thread count, and calls `onReady` on the main thread with (copyDir, workDir, jobs).
    // PC-prepared zips are now confirmed and SHA-256 verified via `findPendingPreparedZip` +
    // `importConfirmedPreparedZip` before launching (P14.6).
    // False when a run or another launch is already being prepared (`onReady` is then not called).
    fun prepareForLiveVulkan(
        treeUri: Uri,
        onReady: (copyDir: String, workDir: String, jobs: Int) -> Unit
    ): Boolean {
        if (state.running || r5Preparing) return false
        r5Preparing = true
        stopRequested = false
        UserStorage.migrateLegacyUserDirIfNeeded(app.filesDir)
        r4Dir.mkdirs()
        val previous = File(r4Dir, "report.txt")
        var lowMemory = false
        if (previous.isFile && previous.length() > 0) {
            RunDiagnostics.appendExitReason(app, previous)
            lowMemory = RunDiagnostics.closedForLowMemory(previous)
            val kept = File(r4Dir, PREVIOUS_REPORT)
            kept.delete()
            if (!previous.renameTo(kept)) previous.delete()
        } else {
            previous.delete()
        }
        val fit = threadsThatFit()
        val limit = threadLimit(savedJobs(), fit, preparingUnfinished(), lowMemory)
        prefs.edit().apply { if (limit != null) putInt(PREF_JOBS, limit) else remove(PREF_JOBS) }.apply()
        val resolvedJobs = minOf(limit ?: fit, fit)
        // `progress.txt` stays: a run that ends before the engine writes it changed nothing.
        val resolvedCopy = if (state.useCopy && File(copyDir, "mb_warband_wse2_x64.exe").isFile) {
            copyDir.absolutePath
        } else {
            ""
        }
        main.post {
            r5Preparing = false
            onReady(resolvedCopy, workDir.absolutePath, resolvedJobs)
        }
        return true
    }

    // The report to save as a file (Advanced > "Save the game test report"), during a run too:
    // the finished report, else what the running test has written so far under its status.
    // Null when there is no report yet.
    // What the last run's zip import did, for the saved report (one line, replaced each run).
    private fun importNote(text: String) {
        try {
            File(r4Dir, IMPORT_NOTE).writeText(text + "\n")
        } catch (_: Throwable) {
        }
    }

    fun reportToSave(): String? {
        val earlier = try {
            File(r4Dir, PREVIOUS_REPORT).takeIf { it.isFile }?.readText()
        } catch (_: Throwable) {
            null
        }
        val imported = try {
            File(r4Dir, IMPORT_NOTE).takeIf { it.isFile }?.readText()?.trim()
        } catch (_: Throwable) {
            null
        }
        val tail = (if (imported.isNullOrEmpty()) "" else "\n\nPC zip: $imported") +
            (if (earlier.isNullOrBlank()) "" else "\n\n${AppLanguage.getString(app, R.string.r4_prev_attempt_header)}\n$earlier")
        state.report?.let { return it + tail }
        val file = File(r4Dir, "report.txt")
        val text = try {
            file.takeIf { it.isFile }?.readText()
        } catch (_: Throwable) {
            null
        }
        if (text == null) return if (tail.isEmpty()) null else tail.trimStart()
        val headline = if (state.running) {
            AppLanguage.getString(
                app,
                R.string.r4_still_running,
                state.status.ifEmpty { AppLanguage.getString(app, R.string.common_working) }
            )
        } else {
            reportText(null).substringBefore("\n\n")
        }
        return "$headline\n\n${AppLanguage.getString(app, R.string.r4_details_header)}\n$text$tail"
    }

    // Writes `text` to the document the player picked (ACTION_CREATE_DOCUMENT). False on failure.
    fun saveReport(uri: Uri, text: String): Boolean = try {
        app.contentResolver.openOutputStream(uri, "wt")?.use { it.write(text.toByteArray(Charsets.UTF_8)) } != null
    } catch (_: Throwable) {
        false
    }

    // The recorded performance profile (`wse_pgo.txt`), for the PC preparation to translate the
    // battle's hot code with (`tools/prepare_for_phone.ps1` looks for it in Downloads). Null when
    // nothing has been recorded.
    fun pgoProfileToSave(): String? = try {
        UserStorage.pgoProfileFile(app.filesDir).takeIf { it.isFile && it.length() > 0 }?.readText()
    } catch (_: Throwable) {
        null
    }

    // The report of the run before this one (rotated to PREVIOUS_REPORT when a run starts).
    fun hasPreviousCrashReport(): Boolean {
        val f = File(r4Dir, PREVIOUS_REPORT)
        return f.isFile && f.length() > 0
    }

    fun previousCrashReportToSave(): String? {
        val f = File(r4Dir, PREVIOUS_REPORT)
        return try {
            f.takeIf { it.isFile && it.length() > 0 }?.readText()
        } catch (_: Throwable) {
            null
        }
    }

    private val workDir: File get() = File(app.filesDir, "recomp")
    private val r4Dir: File get() = File(workDir, "r4")
    private val copyDir: File get() = File(r4Dir, "install")

    private val poll = object : Runnable {
        override fun run() {
            if (!state.running) return
            val status = statusLine()
            update(state.copy(status = status))
            R4ForegroundService.showProgress(app, status)
            main.postDelayed(this, 1000L)
        }
    }

    // Turning the copy off removes it: it is a whole game folder (1.5-4 GB) in app storage.
    fun setUseCopy(useCopy: Boolean) {
        if (state.running) return
        update(state.copy(useCopy = useCopy))
        prefs.edit().putBoolean(PREF_USE_COPY, useCopy).apply()
        if (!useCopy && copyDir.exists()) {
            Thread({
                val freed = copyDir.walkBottomUp().filter { it.isFile }.sumOf { it.length() }
                val removed = copyDir.deleteRecursively()
                main.post {
                    if (!state.running) {
                        update(state.copy(status = if (removed) {
                            AppLanguage.getString(app, R.string.r4_removed_copied_files, freed / (1024 * 1024))
                        } else {
                            AppLanguage.getString(app, R.string.r4_remove_copied_failed)
                        }))
                    }
                }
            }, "wse-r4-remove-copy").start()
        }
    }

    fun dismissReport() = update(state.copy(report = null))

    fun start(treeUri: Uri?) = start(treeUri, resumed = false)

    private fun start(treeUri: Uri?, resumed: Boolean) {
        if (state.running) return
        if (treeUri == null) {
            update(state.copy(report = AppLanguage.getString(app, R.string.r4_choose_folder_first)))
            return
        }
        R4Native.loadError?.let {
            update(state.copy(report = AppLanguage.getString(app, R.string.r4_not_available, it)))
            return
        }
        r4Dir.mkdirs()
        // The last attempt's report is kept (one back) so it can still be saved: a resume after
        // an app update or a kill starts a new report before the player could save the old one.
        val previous = File(r4Dir, "report.txt")
        if (previous.isFile && previous.length() > 0) {
            RunDiagnostics.appendExitReason(app, previous)
            val kept = File(r4Dir, PREVIOUS_REPORT)
            kept.delete()
            if (!previous.renameTo(kept)) previous.delete()
        } else {
            previous.delete()
        }
        File(r4Dir, "progress.txt").delete()
        finished = false
        stopRequested = false
        runTree = treeUri
        if (resumed) {
            // Android killed the whole app mid-run (the launcher too, not only the worker), which
            // `workerEnded` never sees: count it the same way, from what the last bind recorded.
            val before = prefs.getInt(PREF_SO_AT_BIND, -1)
            stalls = if (before < 0 || cachedBatches() > before) 0 else prefs.getInt(PREF_STALLS, 0) + 1
            resumes = prefs.getInt(PREF_RESUMES, 0) + 1
        } else {
            stalls = 0
            resumes = 0
        }
        val fit = threadsThatFit()
        jobs = prefs.getInt(PREF_JOBS, fit).coerceIn(1, fit)
        if (resumed) {
            // As in `workerEnded`: half the threads, down to 1 once a death brought no new batch.
            val floor = if (stalls > 0) 1 else 2
            if (jobs > floor) jobs = (jobs / 2).coerceAtLeast(floor)
        }
        prefs.edit().putBoolean(PREF_WANTED, true).putString(PREF_TREE, treeUri.toString())
            .putBoolean(PREF_USE_COPY, state.useCopy).putInt(PREF_STALLS, stalls)
            .putInt(PREF_RESUMES, resumes).apply()
        if (resumed) prefs.edit().putInt(PREF_JOBS, jobs).apply()
        if (stalls > MAX_STALLS) {
            finish(AppLanguage.getString(app, R.string.r4_oom_stopped_resumed, stalls))
            return
        }
        R4ForegroundService.clearResult(app)
        update(state.copy(running = true, status = AppLanguage.getString(app, R.string.r4_getting_ready), report = null))
        try {
            R4ForegroundService.start(app)
        } catch (_: Throwable) {
            // A sticky restart is already the foreground service; elsewhere the run still goes on.
        }
        val useCopy = state.useCopy
        copying = true
        Thread({
            // A zip prepared on the PC (tools/prepare_for_phone.ps1) in the Warband folder is
            // imported first; failing to read it only means translating here as before.
            val imported = try {
                importPrepared(treeUri)
            } catch (t: Throwable) {
                importNote("Importing the zip prepared on a PC failed: ${t.message ?: t.javaClass.simpleName}")
                0
            }
            val error = if (!useCopy || stopRequested) {
                null
            } else {
                try {
                    copyInstall(treeUri)
                    null
                } catch (t: Throwable) {
                    t.message ?: t.javaClass.simpleName
                }
            }
            main.post {
                copying = false
                if (imported > 0) {
                    update(state.copy(status = AppLanguage.getString(app, R.string.r4_imported_pc_parts, imported)))
                }
                if (stopRequested) {
                    finish(AppLanguage.getString(app, R.string.r4_stopped))
                } else if (error != null) {
                    finish(AppLanguage.getString(app, R.string.r4_copy_failed, error))
                } else {
                    bind(treeUri, if (useCopy) copyDir.absolutePath else "")
                }
            }
        }, "wse-r4-copy").start()
    }

    // Background R4 game test: only imports a PC zip if it passes full SHA-256 `manifest.json`
    // verification (P14.6). Unverified zips are refused and logged cleanly.
    private fun importPrepared(treeUri: Uri): Int {
        val pending = findPendingPreparedZip(treeUri) ?: run {
            importNote("No new wse2-prepared*.zip to import.")
            return 0
        }
        val soDir = File(r4Dir, "so").apply { mkdirs() }
        val texDir = File(r4Dir, "texcache").apply { mkdirs() }
        update(state.copy(status = AppLanguage.getString(app, R.string.zip_status_verifying, pending.fileName)))
        val doc = DocumentsContract.buildDocumentUriUsingTree(treeUri, pending.documentId)
        val res = app.contentResolver.openInputStream(doc)?.use { input ->
            PreparedZipVerifier.verifyAndExtract(
                zipStream = input,
                soDir = soDir,
                texDir = texDir,
                isCancelled = { stopRequested },
                onProgress = { parts, _ ->
                    if (parts > 0) {
                        update(
                            state.copy(
                                status = AppLanguage.getString(
                                    app,
                                    R.string.zip_status_progress_parts,
                                    parts,
                                    pending.fileName
                                )
                            )
                        )
                    }
                },
                pgoProfileDest = UserStorage.pgoProfileFile(app.filesDir)
            )
        } ?: PreparedZipImportResult(ok = false, error = AppLanguage.getString(app, R.string.zip_err_open, pending.fileName))
        if (!res.ok) {
            importNote("Refused ${pending.fileName}: ${res.error}")
            return 0
        }
        rememberImportedZip(pending.stamp, res)
        importNote("Verified and imported ${res.partsImported} parts and ${res.texturesImported} converted textures from ${pending.fileName}.")
        return res.partsImported
    }

    private fun bind(treeUri: Uri, copy: String) {
        runCopy = copy
        soAtBind = cachedBatches()
        prefs.edit().putInt(PREF_SO_AT_BIND, soAtBind).apply()
        val args = Bundle().apply {
            putString(R4StartupService.KEY_TREE_URI, treeUri.toString())
            putString(R4StartupService.KEY_COPY_DIR, copy)
            putString(R4StartupService.KEY_WORK_DIR, workDir.absolutePath)
            putString(R4StartupService.KEY_MODULE, MODULE)
            // Every core the free memory holds (the user's choice, 2026-11-21: the phone does
            // nothing else meanwhile; see `start`), halved each time Android ends the worker
            // (`workerEnded`). The thread count is not part of the batch cache key.
            putInt(R4StartupService.KEY_JOBS, jobs)
            putLong(R4StartupService.KEY_FRAMES, FRAME_LIMIT)
        }
        val replies = Messenger(object : Handler(Looper.getMainLooper()) {
            override fun handleMessage(msg: Message) {
                if (msg.what == R4StartupService.MSG_RESULT) {
                    val code = msg.data.getInt(R4StartupService.KEY_RESULT)
                    finish(AppLanguage.getString(app, R.string.r4_start_error_code, code))
                } else {
                    super.handleMessage(msg)
                }
            }
        })
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                val request = Message.obtain(null, R4StartupService.MSG_RUN).apply {
                    data = args
                    replyTo = replies
                }
                try {
                    Messenger(service).send(request)
                } catch (_: RemoteException) {
                    finish(AppLanguage.getString(app, R.string.r4_start_process_closed))
                }
            }

            // The run ends its process: frame limit, fault, or a crash in translated code.
            override fun onServiceDisconnected(name: ComponentName?) = workerEnded()

            override fun onBindingDied(name: ComponentName?) = workerEnded()
        }
        connection = conn
        // BIND_IMPORTANT | BIND_ABOVE_CLIENT: the worker gets the launcher's priority (top app while
        // it is on screen, foreground service otherwise) and is the last of the two to be killed.
        val flags = Context.BIND_AUTO_CREATE or Context.BIND_IMPORTANT or Context.BIND_ABOVE_CLIENT
        if (!app.bindService(Intent(app, R4StartupService::class.java), conn, flags)) {
            finish(AppLanguage.getString(app, R.string.r4_start_service_failed))
            return
        }
        main.post(poll)
    }

    // The worker process ended. With a RESULT line the run is over; without one Android ended it
    // (or it crashed): bind again with half the threads unless it keeps dying without progress.
    private fun workerEnded() {
        if (finished || connection == null) return
        val tree = runTree
        if (stopRequested || tree == null || resultLine() != null) {
            finish(null)
            return
        }
        val cached = cachedBatches()
        stalls = if (cached > soAtBind) 0 else stalls + 1
        if (stalls > MAX_STALLS) {
            finish(AppLanguage.getString(app, R.string.r4_oom_stopped_worker, stalls))
            return
        }
        val floor = if (stalls > 0) 1 else 2
        if (jobs > floor) jobs = (jobs / 2).coerceAtLeast(floor)
        ++resumes
        prefs.edit().putInt(PREF_JOBS, jobs).putInt(PREF_STALLS, stalls).putInt(PREF_RESUMES, resumes).apply()
        unbindQuietly()
        main.removeCallbacks(poll)
        val status = AppLanguage.getString(app, R.string.r4_oom_paused)
        update(state.copy(status = status))
        R4ForegroundService.showProgress(app, status)
        main.postDelayed({ if (!finished && !stopRequested) bind(tree, runCopy) }, RESUME_DELAY_MS)
    }

    private fun unbindQuietly() {
        connection?.let {
            try {
                app.unbindService(it)
            } catch (_: Throwable) {
            }
        }
        connection = null
    }

    // One thread per core, but no more than the free memory holds. More threads than memory make
    // Android swap until the run crawls, or kill the worker.
    private fun threadsThatFit(): Int {
        val cores = Runtime.getRuntime().availableProcessors().coerceAtLeast(1)
        val memory = android.app.ActivityManager.MemoryInfo()
        (app.getSystemService(Context.ACTIVITY_SERVICE) as android.app.ActivityManager).getMemoryInfo(memory)
        return (memory.availMem / BYTES_PER_THREAD).toInt().coerceIn(1, cores)
    }

    private fun savedJobs(): Int? = prefs.getInt(PREF_JOBS, 0).takeIf { it > 0 }

    // The last run ended before every part was prepared (`progress.txt`: image, done, to do).
    private fun preparingUnfinished(): Boolean = try {
        val progress = File(r4Dir, "progress.txt").readText().trim().split(' ')
        progress.size == 3 && progress[1] != progress[2]
    } catch (_: Throwable) {
        false
    }

    private fun cachedBatches(): Int =
        File(r4Dir, "so").listFiles { f -> f.name.endsWith(".so") }?.size ?: 0

    private fun resultLine(): String? = try {
        File(r4Dir, "report.txt").readLines().lastOrNull { it.startsWith("RESULT ") }
    } catch (_: Throwable) {
        null
    }

    private fun finish(error: String?) {
        if (finished) return
        finished = true
        prefs.edit().putBoolean(PREF_WANTED, false).remove(PREF_SO_AT_BIND).remove(PREF_STALLS)
            .remove(PREF_RESUMES).apply()
        // The lower thread count of a run that was killed is for that run only: once everything is
        // prepared, the next one (an app or game update) starts from what the memory holds again.
        if (error == null && !preparingUnfinished()) prefs.edit().remove(PREF_JOBS).apply()
        unbindQuietly()
        main.removeCallbacks(poll)
        val report = reportText(error)
        update(state.copy(running = false, status = "", report = report))
        R4ForegroundService.finish(app, report.substringBefore("\n\n"))
        refreshAllStorageSizes()
        runTree?.let { copyGameLogToFolder(it) }
    }

    // Copies the game's log into the Warband folder (`GameLog`), off the main thread.
    private fun copyGameLogToFolder(tree: Uri) {
        Thread({ noteGameLog(GameLog.copyToFolder(app, tree)) }, "wse-r4-game-log").start()
    }

    // Adds a "game log:" line to the shown report and to report.txt, which Save report writes.
    private fun noteGameLog(what: String) {
        val line = "game log: $what\n"
        try {
            File(r4Dir, "report.txt").appendText(line)
        } catch (_: Throwable) {
        }
        main.post { state.report?.let { update(state.copy(report = it + line)) } }
    }

    // The headline (the given error, or a plain-language diagnostic from the report) and the report.
    private fun reportText(error: String?): String {
        RunDiagnostics.appendExitReason(app, File(r4Dir, "report.txt"))
        val text = try {
            File(r4Dir, "report.txt").readText()
        } catch (_: Throwable) {
            ""
        }
        val result = text.lineSequence().lastOrNull { it.startsWith("RESULT ") }?.removePrefix("RESULT ")
        val lower = text.lowercase()
        val headline = when {
            error != null -> error
            result == null -> AppLanguage.getString(app, R.string.r4_headline_ended_unexpectedly)
            result.startsWith("pass-r5a") -> AppLanguage.getString(app, R.string.r4_headline_finished_cleanly, result)
            result.startsWith("exit-process 0") -> AppLanguage.getString(app, R.string.r4_headline_quit_menu)
            result.startsWith("exit-process") -> AppLanguage.getString(
                app,
                R.string.r4_headline_exit_code,
                result.removePrefix("exit-process").trim()
            )
            result.startsWith("stopped-r5a") -> AppLanguage.getString(app, R.string.r4_headline_stopped_early)
            result.startsWith("vulkan-error") -> AppLanguage.getString(app, R.string.r4_headline_vulkan_error)
            result.startsWith("setup") && lower.contains("pdb") &&
                (lower.contains("missing") || lower.contains("mismatch") || lower.contains("must be in")) ->
                AppLanguage.getString(app, R.string.r4_headline_pdb_missing)
            lower.contains("missing_import") -> {
                val impLine = text.lineSequence().firstOrNull { it.contains("missing_import", ignoreCase = true) }?.trim()
                if (impLine != null) {
                    AppLanguage.getString(app, R.string.r4_headline_missing_import_detail, impLine)
                } else {
                    AppLanguage.getString(app, R.string.r4_headline_missing_import)
                }
            }
            result.startsWith("pass") -> AppLanguage.getString(app, R.string.r4_headline_test_passed)
            else -> {
                val faultLine = text.lineSequence().firstOrNull {
                    it.contains("FAULT", ignoreCase = true) || it.contains("SIGSEGV", ignoreCase = true)
                }?.trim()
                if (faultLine != null) {
                    AppLanguage.getString(app, R.string.r4_headline_error_detail, faultLine)
                } else {
                    AppLanguage.getString(app, R.string.r4_headline_error)
                }
            }
        }
        return "$headline\n\n${AppLanguage.getString(app, R.string.r4_details_header)}\napp: ${org.wse2.android.BuildConfig.GIT_COMMIT}\n$text"
    }

    private fun statusLine(): String {
        val progress = try {
            File(r4Dir, "progress.txt").readText().trim().split(' ')
        } catch (_: Throwable) {
            emptyList()
        }
        // Plain words for the player (2026-11-21, the user's request): the report's raw lines stay in
        // the final report, under "Details for the developers".
        // progress.txt counts this attempt's batches; the report's "<tag>: ...; N batches (...), T to
        // translate" line adds the cached ones, so the status counts the whole image.
        val translating = if (progress.size == 3 && progress[1] != progress[2]) {
            val done = progress[1].toIntOrNull() ?: 0
            val todo = progress[2].toIntOrNull() ?: 0
            val summary = try {
                File(r4Dir, "report.txt").readLines()
                    .lastOrNull { it.startsWith(progress[0] + ": ") && it.contains(" to translate") }
            } catch (_: Throwable) {
                null
            }
            val total = summary?.let { BATCHES.find(it)?.groupValues?.get(1)?.toIntOrNull() } ?: todo
            val kept = (total - todo).coerceAtLeast(0)
            val what = AppLanguage.getString(
                app,
                if (progress[0] == "exe") R.string.r4_what_game else R.string.r4_what_script_engine
            )
            AppLanguage.getString(app, R.string.r4_status_preparing, what, kept + done, total)
        } else if (progress.size == 3) {
            AppLanguage.getString(app, R.string.r4_status_starting_test)
        } else {
            AppLanguage.getString(app, R.string.r4_getting_ready)
        }
        val again = when (resumes) {
            0 -> ""
            1 -> AppLanguage.getString(app, R.string.r4_status_restarted_once)
            else -> AppLanguage.getString(app, R.string.r4_status_restarted_many, resumes)
        }
        return translating + again
    }

    // The copy thread and the main thread both update `state`.
    @Synchronized
    private fun update(next: R4UiState) {
        state = next
        main.post { for (l in listeners) l(next) }
    }

    // Everything under the folder except the other modules in Modules/: root files, CommonRes,
    // Data, Textures, languages, ... and Modules/<MODULE>. A file already copied with the same size
    // is kept, so a second run copies only what changed.
    private fun copyInstall(treeUri: Uri) {
        copyDir.mkdirs()
        var files = 0
        var bytes = 0L
        fun walk(parentId: String, dest: File, depth: Int) {
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentId)
            val projection = arrayOf(
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,
                DocumentsContract.Document.COLUMN_SIZE
            )
            val entries = ArrayList<Array<Any?>>()
            app.contentResolver.query(children, projection, null, null, null)?.use { c ->
                while (c.moveToNext()) {
                    entries.add(arrayOf(c.getString(0), c.getString(1), c.getString(2), if (c.isNull(3)) -1L else c.getLong(3)))
                }
            }
            for (e in entries) {
                if (stopRequested) return
                val id = e[0] as String? ?: continue
                val name = e[1] as String? ?: continue
                val isDir = e[2] == DocumentsContract.Document.MIME_TYPE_DIR
                val size = e[3] as Long
                if (isDir) {
                    // Inside Modules/, only the module the run starts.
                    if (depth == 1 && dest.name.equals("Modules", ignoreCase = true) && !name.equals(MODULE, ignoreCase = true)) {
                        continue
                    }
                    val sub = File(dest, name)
                    sub.mkdirs()
                    walk(id, sub, depth + 1)
                    continue
                }
                val out = File(dest, name)
                if (size >= 0 && out.isFile && out.length() == size) continue
                // Stop before the storage runs full (the phone needs room for itself and for the
                // translated game too) rather than fail halfway with a cryptic error.
                if (size > 0 && copyDir.usableSpace - size < COPY_RESERVE_BYTES) {
                    throw IllegalStateException(AppLanguage.getString(app, R.string.r4_copy_no_space))
                }
                val doc = DocumentsContract.buildDocumentUriUsingTree(treeUri, id)
                app.contentResolver.openInputStream(doc)?.use { input ->
                    out.outputStream().use { output -> bytes += input.copyTo(output, 1 shl 16) }
                } ?: throw IllegalStateException("cannot open $name")
                ++files
                if (files % 50 == 0) {
                    update(state.copy(status = AppLanguage.getString(app, R.string.r4_copy_progress, files, bytes / (1024 * 1024))))
                }
            }
        }
        walk(DocumentsContract.getTreeDocumentId(treeUri), copyDir, 0)
        update(state.copy(status = AppLanguage.getString(app, R.string.r4_copy_done, files, bytes / (1024 * 1024))))
    }

    companion object {
        const val MODULE = "Native"
        const val FRAME_LIMIT = 1000L
        private const val PREFS = "r4_startup"
        private const val PREF_WANTED = "running"
        private const val PREF_TREE = "tree_uri"
        private const val PREF_USE_COPY = "use_copy"
        private const val COPY_RESERVE_BYTES = 1024L * 1024L * 1024L
        private const val PREF_JOBS = "jobs"
        private const val PREVIOUS_REPORT = "report.previous.txt"
        private const val IMPORT_NOTE = "import.txt"
        private const val PREF_IMPORTED = "imported_zip"  // the last PC zip imported (name/size/time)
        private const val PREF_IMPORTED_PGO_SHA = "imported_zip_pgo_sha256"  // its wse_pgo.txt, if any
        private const val PREF_DECLINED_ZIP = "declined_zip"
        private val PREPARED_ZIP = Regex("""(?i)wse2-prepared.*\.zip""")
        // Kept across launcher restarts, so a run Android keeps killing whole still slows down and
        // gives up: the cached batch count when the worker was last bound, the deaths in a row
        // without a new batch, and the resumes so far.
        private const val PREF_SO_AT_BIND = "so_at_bind"
        private const val PREF_STALLS = "stalls"
        private const val PREF_RESUMES = "resumes"
        private const val MAX_STALLS = 3
        private const val RESUME_DELAY_MS = 3000L
        // Free memory asked for per translation thread. Not the most one part can need (1.5 GB,
        // `kPerThreadBatchRssBudgetBytes`): the engine itself runs those few parts alone and keeps
        // what is in work at once under half of the free memory (`r4_startup.cpp`, `budget`).
        private const val BYTES_PER_THREAD = 750L * 1024 * 1024

        /**
         * The most threads the next run in the game may use besides what the memory holds ([fit]),
         * or null for no limit. One is kept while a preparation that Android closed for low memory
         * is unfinished: [saved] from the run before, halved again when it was closed again.
         */
        fun threadLimit(saved: Int?, fit: Int, unfinished: Boolean, lowMemory: Boolean): Int? = when {
            !unfinished -> null
            lowMemory -> (minOf(saved ?: fit, fit) / 2).coerceAtLeast(1)
            else -> saved
        }
        private val BATCHES = Regex("""(\d+) batches \(""")

        @Volatile
        private var instance: R4StartupRunner? = null

        fun get(app: Application): R4StartupRunner =
            instance ?: synchronized(this) { instance ?: R4StartupRunner(app).also { instance = it } }
    }
}
