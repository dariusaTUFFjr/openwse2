package org.wse2.android.launcher

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File

/**
 * The game's own log, `rgl_log.txt`. The game writes it next to the executable, but a run never
 * writes the Warband folder (those writes land in private storage, `UserStorage`), so a file
 * manager cannot reach it. After a run, Play and the game test both copy it back into the top
 * of the Warband folder, where it is on a PC.
 */
object GameLog {
    const val NAME = "rgl_log.txt"

    fun file(filesDir: File): File = File(UserStorage.userDir(filesDir), "install/$NAME")

    /** Copies the log into the Warband folder [tree]; blocks. Returns what happened, for a report. */
    fun copyToFolder(context: Context, tree: Uri): String {
        val log = file(context.filesDir)
        if (!log.isFile) return "the game wrote no $NAME"
        return try {
            val bytes = log.readBytes()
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
                    if (c.getString(1).equals(NAME, ignoreCase = true)) existing = c.getString(0)
                }
            }
            val target = existing?.let { DocumentsContract.buildDocumentUriUsingTree(tree, it) }
                ?: DocumentsContract.createDocument(
                    resolver,
                    DocumentsContract.buildDocumentUriUsingTree(tree, root),
                    "text/plain",
                    NAME
                )
                ?: return "could not create $NAME in the Warband folder"
            val out = resolver.openOutputStream(target, "wt")
                ?: return "could not write $NAME in the Warband folder"
            out.use { it.write(bytes) }
            "copied to the Warband folder as $NAME (${bytes.size} bytes)"
        } catch (t: Throwable) {
            "copy to the Warband folder failed (${t.javaClass.simpleName}: ${t.message})"
        }
    }
}
