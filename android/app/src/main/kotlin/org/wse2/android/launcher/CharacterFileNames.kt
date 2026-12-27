package org.wse2.android.launcher

import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.charset.CharacterCodingException
import java.nio.charset.Charset

/**
 * Names of exported characters. The game looks for exactly "<player name>.txt". Up to 0.1.24 a name
 * with letters outside ASCII was saved scrambled: its UTF-8 bytes read in the game language's code
 * page. The game now uses the real name (`character_path` in shim_files.h).
 */
internal object CharacterFileNames {
    private val COPY_SUFFIX = Regex("""\s?\(\d{1,3}\)$""")
    private val NAME_LINE = Regex("""^\s*name\s*=\s*(.*?)\s*$""")
    private const val NOT_IN_FILE_NAMES = "<>:\"/\\|?*"

    // Letter -> byte, for the code pages the game runs with (`ansi_code_page_for_language`).
    private val codePages: List<Map<Char, Byte>> by lazy {
        listOf("windows-1252", "windows-1251", "windows-1250", "windows-1253", "windows-1254").mapNotNull { name ->
            val charset = try {
                Charset.forName(name)
            } catch (_: IllegalArgumentException) {
                return@mapNotNull null
            }
            (0x80..0xFF).associate { b ->
                val c = String(byteArrayOf(b.toByte()), charset).firstOrNull() ?: '\uFFFD'
                // A byte without a letter is kept as the control character of that number.
                (if (c == '\uFFFD') b.toChar() else c) to b.toByte()
            }
        }
    }

    /** The real name behind a scrambled one; any other name comes back unchanged. */
    fun unscramble(name: String): String {
        if (name.all { it.code < 0x80 }) return name
        for (page in codePages) {
            val bytes = ByteArray(name.length)
            val fits = name.indices.all { i ->
                val c = name[i]
                val b = if (c.code < 0x80) c.code.toByte() else page[c]
                if (b != null) bytes[i] = b
                b != null
            }
            if (!fits) continue
            try {
                return Charsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(bytes)).toString()
            } catch (_: CharacterCodingException) {
                // Not UTF-8 in this code page.
            }
        }
        return name
    }

    /** The player name the game wrote into an exported file, with "_" for spaces, or null. */
    fun nameInside(text: String): String? =
        text.lineSequence().take(20).firstNotNullOfOrNull { NAME_LINE.find(it)?.groupValues?.get(1) }

    /**
     * The player name behind a file's [stem] (its name without ".txt"). A short real name can look
     * like a scrambled one, and a real name can end in "(1)", so the name inside the file
     * ([inside], see [nameInside]) decides. Without its help (edited, or not there) only a clearly
     * scrambled name is changed: one that hides at least two letters outside ASCII.
     */
    fun playerName(stem: String, inside: String?): String {
        val plain = unscramble(stem)
        // "Hero (1)" is the phone's name for a second copy of "Hero".
        val candidates = listOf(stem, plain, stem.replace(COPY_SUFFIX, ""), unscramble(stem.replace(COPY_SUFFIX, "")))
        if (inside != null) {
            candidates.firstOrNull { it.replace(' ', '_') == inside.replace(' ', '_') }?.let { return it }
        }
        return if (plain.count { it.code >= 0x80 } >= 2) plain else stem
    }

    /** [playerName] of a picked file as a file name, or "" when nothing is left. */
    fun cleanStem(stem: String, inside: String?): String =
        playerName(stem, inside)
            .filter { it >= ' ' && it != '\u007F' && it !in NOT_IN_FILE_NAMES }
            .trim()

    /** Gives scrambled files in [dir] their real name, the newest first; never replaces a file. */
    fun repair(dir: File) {
        val files = dir.listFiles() ?: return
        files.filter { f -> f.isFile && f.name.endsWith(".txt", ignoreCase = true) && f.name.any { it.code >= 0x80 } }
            .sortedByDescending { it.lastModified() }
            .forEach { file ->
                val stem = file.name.dropLast(4)
                val plain = unscramble(stem)
                if (plain == stem) return@forEach
                val inside = try {
                    file.bufferedReader().use { r -> nameInside(r.lineSequence().take(20).joinToString("\n")) }
                } catch (_: IOException) {
                    null
                }
                if (playerName(stem, inside) != plain) return@forEach
                val target = File(dir, plain + file.name.takeLast(4))
                if (!target.exists()) file.renameTo(target)
            }
    }
}
