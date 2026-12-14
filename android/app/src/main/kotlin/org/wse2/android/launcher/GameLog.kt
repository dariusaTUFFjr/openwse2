package org.wse2.android.launcher

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File

/**
 * The game's own log, `rgl_log.txt`. The game writes it next to the executable, but a run never
 * writes the Warband folder (those writes land in private storage, `UserStorage`), so a file
 * manager cannot reach it. After a run, the launcher (Play) and the game test copy it back into
 * the top of the Warband folder, where it is on a PC. The launcher does it, not the game's
 * process: a game quit from its own menu ends that process itself (ExitProcess), before any code
 * of the game screen runs. A recorded speed profile (`wse_pgo.txt`) goes there the same way.
 */
object GameLog {
    const val NAME = "rgl_log.txt"
    const val PROFILE_NAME = "wse_pgo.txt"
    const val REPORT_NAME = "wse2_report.txt"

    fun file(filesDir: File): File = File(UserStorage.userDir(filesDir), "install/$NAME")

    /** Copies the log into the Warband folder [tree]; blocks. Returns what happened, for a report. */
    fun copyToFolder(context: Context, tree: Uri): String =
        copyFileToFolder(context, tree, file(context.filesDir), NAME, "the game wrote no $NAME")

    /** Copies the recorded speed profile into the Warband folder [tree]; blocks. */
    fun copyProfileToFolder(context: Context, tree: Uri): String =
        copyFileToFolder(context, tree, UserStorage.pgoProfileFile(context.filesDir), PROFILE_NAME, "none was recorded")

    /**
     * Copies [src] into the top of the Warband folder [tree] as [name] (replacing one already
     * there); blocks. Returns what happened, for a report; [missing] when [src] does not exist.
     */
    fun copyFileToFolder(context: Context, tree: Uri, src: File, name: String, missing: String): String {
        if (!src.isFile) return missing
        return try {
            val bytes = src.readBytes()
            val resolver = context.contentResolver
            val root = DocumentsContract.getTreeDocumentId(tree)
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, root)
            val projection = arrayOf(
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME
            )
            var existing: String? = null
            resolver.query(children, projection, null, null, null)?.use { c ->
                while (existing == null && c.moveToNext()) {
                    if (c.getString(1).equals(name, ignoreCase = true)) existing = c.getString(0)
                }
            }
            val target = existing?.let { DocumentsContract.buildDocumentUriUsingTree(tree, it) }
                ?: DocumentsContract.createDocument(
                    resolver,
                    DocumentsContract.buildDocumentUriUsingTree(tree, root),
                    "text/plain",
                    name
                )
                ?: return "could not create $name in the Warband folder"
            val out = resolver.openOutputStream(target, "wt")
                ?: return "could not write $name in the Warband folder"
            out.use { it.write(bytes) }
            "copied to the Warband folder as $name (${bytes.size} bytes)"
        } catch (t: Throwable) {
            "copy to the Warband folder failed (${t.javaClass.simpleName}: ${t.message})"
        }
    }
}
