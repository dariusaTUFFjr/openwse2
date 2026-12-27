package org.wse2.android

import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.util.Log
import java.io.File

class WseSafBridge(
    private val context: Context,
    private val treeUri: Uri
) {
    fun treeUriString(): String = treeUri.toString()

    // With "All files access" granted and a folder on the phone's own storage, the folder is read
    // and written as plain files: much faster than asking the storage provider for each file. The
    // document ids stay the provider's own ("primary:path/to/file"), so saved folder indexes, the
    // save mirror and every other user of the folder link work the same in both ways.
    private val directRoot: File? = directRootFor(treeUri)

    private fun fileOf(docId: String): File? {
        val root = directRoot ?: return null
        if (!docId.startsWith(PRIMARY)) return null
        val rel = docId.substring(PRIMARY.length)
        if (rel.split('/').any { it == ".." }) return null
        return if (rel.isEmpty()) root else File(root, rel)
    }

    private fun childId(parentDocId: String, name: String): String =
        if (parentDocId.endsWith(":")) parentDocId + name else "$parentDocId/$name"

    private fun parentId(docId: String): String {
        val slash = docId.lastIndexOf('/')
        return if (slash >= 0) docId.substring(0, slash) else docId.substring(0, docId.indexOf(':') + 1)
    }

    private fun listDirect(dir: File, parentDocId: String): Array<String>? {
        val names = dir.list() ?: return null
        return Array(names.size) { i ->
            val f = File(dir, names[i])
            val isDir = if (f.isDirectory) "1" else "0"
            "$isDir\t${f.length()}\t${childId(parentDocId, names[i])}\t${names[i]}\t${f.lastModified()}"
        }
    }

    fun rootDocumentId(): String =
        try {
            DocumentsContract.getTreeDocumentId(treeUri)
        } catch (_: Exception) {
            ""
        }

    fun listChildren(parentDocId: String): Array<String>? {
        fileOf(parentDocId)?.let { return listDirect(it, parentDocId) }
        val childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, parentDocId)
        val projection = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED
        )
        return try {
            val out = ArrayList<String>()
            context.contentResolver.query(childrenUri, projection, null, null, null)?.use { cursor ->
                val idxId = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
                val idxName = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
                val idxMime = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_MIME_TYPE)
                val idxSize = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_SIZE)
                val idxMtime = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_LAST_MODIFIED)
                while (cursor.moveToNext()) {
                    if (idxId < 0 || idxName < 0 || cursor.isNull(idxId) || cursor.isNull(idxName)) {
                        continue
                    }
                    val docId = cursor.getString(idxId) ?: continue
                    val name = cursor.getString(idxName) ?: continue
                    val mime = if (idxMime >= 0 && !cursor.isNull(idxMime)) cursor.getString(idxMime) else ""
                    val isDir = if (mime == DocumentsContract.Document.MIME_TYPE_DIR) "1" else "0"
                    val size = if (idxSize >= 0 && !cursor.isNull(idxSize)) {
                        cursor.getLong(idxSize).coerceAtLeast(0L)
                    } else {
                        0L
                    }
                    val mtimeMs = if (idxMtime >= 0 && !cursor.isNull(idxMtime)) {
                        cursor.getLong(idxMtime).coerceAtLeast(0L)
                    } else {
                        0L
                    }
                    out.add("$isDir\t$size\t$docId\t$name\t$mtimeMs")
                }
            } ?: run {
                Log.w(TAG, "listing folder $parentDocId: the storage provider returned no cursor")
                return null
            }
            out.toTypedArray()
        } catch (e: Exception) {
            Log.w(TAG, "listing folder $parentDocId failed", e)
            null
        }
    }

    // Opens a document for native code and hands over its file descriptor (the caller reads and
    // closes it), or returns -1. The game's file reads go through this: reading in Java copied
    // each file several times and left the bytes for the garbage collector (2026-11-23).
    fun openDocumentFd(docId: String): Int {
        fileOf(docId)?.let { f ->
            return try {
                ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY).detachFd()
            } catch (_: Exception) {
                -1
            }
        }
        val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
        return try {
            context.contentResolver.openFileDescriptor(docUri, "r")?.detachFd() ?: -1
        } catch (_: Exception) {
            -1
        }
    }

    fun readDocument(docId: String): ByteArray? {
        fileOf(docId)?.let { f -> return try { f.readBytes() } catch (_: Exception) { null } }
        val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
        return try {
            val pfd = context.contentResolver.openFileDescriptor(docUri, "r") ?: return null
            ParcelFileDescriptor.AutoCloseInputStream(pfd).use { input ->
                input.readBytes()
            }
        } catch (_: Exception) {
            null
        }
    }

    fun writeDocument(
        parentDocId: String,
        existingDocId: String,
        displayName: String,
        data: ByteArray
    ): String? {
        if (directRoot != null) {
            val id = existingDocId.ifEmpty { childId(parentDocId, displayName) }
            val f = fileOf(id) ?: return null
            // Beside the old file and then in its place: a full storage or a kill leaves the old one whole.
            val tmp = File(f.parentFile, "${f.name}.wse_tmp")
            return try {
                tmp.writeBytes(data)
                if (!tmp.renameTo(f)) f.writeBytes(data)
                id
            } catch (_: Exception) {
                null
            } finally {
                tmp.delete()  // gone already when the rename worked
            }
        }
        return try {
            val targetUri: Uri
            val resultDocId: String
            if (existingDocId.isNotEmpty()) {
                resultDocId = existingDocId
                targetUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, existingDocId)
            } else {
                val parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentDocId)
                val created = DocumentsContract.createDocument(
                    context.contentResolver,
                    parentUri,
                    "application/octet-stream",
                    displayName
                ) ?: return null
                targetUri = created
                resultDocId = DocumentsContract.getDocumentId(created)
            }

            val pfd = context.contentResolver.openFileDescriptor(targetUri, "wt")
                ?: context.contentResolver.openFileDescriptor(targetUri, "w")
                ?: return null
            ParcelFileDescriptor.AutoCloseOutputStream(pfd).use { output ->
                output.write(data)
            }
            resultDocId
        } catch (_: Exception) {
            null
        }
    }

    fun createDirectory(parentDocId: String, displayName: String): String? {
        if (directRoot != null) {
            val id = childId(parentDocId, displayName)
            val f = fileOf(id) ?: return null
            return if (f.mkdir() || f.isDirectory) id else null
        }
        return try {
            val parentUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentDocId)
            val created = DocumentsContract.createDocument(
                context.contentResolver,
                parentUri,
                DocumentsContract.Document.MIME_TYPE_DIR,
                displayName
            ) ?: return null
            DocumentsContract.getDocumentId(created)
        } catch (_: Exception) {
            null
        }
    }

    fun deleteDocument(docId: String): Boolean {
        fileOf(docId)?.let { f -> return f.exists() && f.deleteRecursively() }
        return try {
            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            DocumentsContract.deleteDocument(context.contentResolver, docUri)
        } catch (_: Exception) {
            false
        }
    }

    // Renames a document in place; returns its (possibly new) document id, or null.
    fun renameDocument(docId: String, newName: String): String? {
        fileOf(docId)?.let { f ->
            val id = childId(parentId(docId), newName)
            val to = fileOf(id) ?: return null
            return if (!to.exists() && f.renameTo(to)) id else null
        }
        return try {
            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            val renamed = DocumentsContract.renameDocument(context.contentResolver, docUri, newName)
                ?: return null
            DocumentsContract.getDocumentId(renamed)
        } catch (_: Exception) {
            null
        }
    }

    // Moves a document to another directory of the same tree; returns its new document id, or null.
    fun moveDocument(docId: String, sourceParentId: String, targetParentId: String): String? {
        fileOf(docId)?.let { f ->
            val id = childId(targetParentId, f.name)
            val to = fileOf(id) ?: return null
            return if (!to.exists() && f.renameTo(to)) id else null
        }
        return try {
            val docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId)
            val srcUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, sourceParentId)
            val dstUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, targetParentId)
            val moved = DocumentsContract.moveDocument(context.contentResolver, docUri, srcUri, dstUri)
                ?: return null
            DocumentsContract.getDocumentId(moved)
        } catch (_: Exception) {
            null
        }
    }

    // indexPath: the folder index the game saves at launch (files/recomp/r4/saf_index.bin).
    // useSaved: answer from it when it is for this folder, without walking the folder.
    external fun nativeScanTree(indexPath: String, useSaved: Boolean): String
    // Keeps this bridge (JNI global reference) for the game thread's module shell
    // (platform/android/saf_game_tree.h); `WseActivity` calls it before SDL starts.
    external fun nativeRegisterGameTree()
    external fun nativeVerifyModule(moduleRelDir: String): String
    external fun nativeCheckModuleInstall(moduleRelDir: String): String

    // P12.2: decodes `relPath` (a `main.bmp` under the picked tree, "" -> the install root's
    // `main.bmp`) scaled so its longer side is at most `maxSide`. Returns null when the file is
    // missing or not a supported BMP, else `[width, height, seedArgb, pixel0, pixel1, ...]` with
    // pixels as opaque ARGB ints, rows top-down.
    external fun nativeLoadModuleArt(relPath: String, maxSide: Int): IntArray?
    external fun nativeProbeVulkanAndRenderMesh(
        driverMode: String,
        customIcdPath: String,
        nativeLibDir: String,
        shaderCacheDir: String,
        allowMockFallback: Boolean
    ): String

    // Validates meta.json (minApi vs this device; a turnip/panvk requestedMode
    // refuses the other kind), ELF-checks and patches the ICD, and writes both
    // into stageDir. Returns "OK\t<mode>\t<icd path>\t<name>\t<patched>" or "ERROR: ...".
    external fun nativeStageDriverPackage(
        metaJson: String,
        icdBytes: ByteArray,
        stageDir: String,
        requestedMode: String
    ): String

    companion object {
        private const val TAG = "WseSafBridge"
        private const val PRIMARY = "primary:"

        /** "All files access" is granted (Android 11+). */
        @JvmStatic
        fun hasAllFilesAccess(): Boolean =
            Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && Environment.isExternalStorageManager()

        // The phone's own storage, for a folder link on it while all-files access is granted.
        private fun directRootFor(treeUri: Uri): File? {
            if (!hasAllFilesAccess() || treeUri.authority != "com.android.externalstorage.documents") return null
            val treeId = try {
                DocumentsContract.getTreeDocumentId(treeUri)
            } catch (_: Exception) {
                return null
            }
            if (!treeId.startsWith(PRIMARY)) return null
            val root = Environment.getExternalStorageDirectory()
            return if (root.canRead()) root else null
        }

        // `<configRoot>/config/performance.json` is the one saved copy of the performance and
        // launcher settings; these read, update and apply it through the native serializer.
        @JvmStatic
        external fun nativeLoadPerformanceSettings(configRoot: String): String

        @JvmStatic
        external fun nativeSavePerformanceSettings(
            configRoot: String,
            frameRateCapHz: Int,
            presentMode: String,
            thermalThrottlingEnabled: Boolean,
            lodBiasScalingEnabled: Boolean,
            gyroAimEnabled: Boolean,
            pinchZoomEnabled: Boolean
        ): Boolean

        @JvmStatic
        external fun nativeSaveLauncherSettings(
            configRoot: String,
            choicesJson: String
        ): Boolean

        @JvmStatic
        external fun nativeEnsureFirstLaunchSettings(configRoot: String): String

        @JvmStatic
        external fun nativeApplyPerformanceSettings(configRoot: String)

        @JvmStatic
        external fun nativeUpdateThermalState(
            thermalStatus: Int,
            thermalHeadroom: Float
        )

        // P14.3 Save Manager: validates and parses Warband `.sav` header via Phase 2A `savegame.h`.
        @JvmStatic
        external fun nativeInspectSavegame(filePath: String): String

        init {
            System.loadLibrary("SDL3")
            System.loadLibrary("wse2")
        }
    }
}
