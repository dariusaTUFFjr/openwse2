package org.wse2.android

/** "Preparing the game: N of M", as the engine reports it (`r4_jni.cpp`, `o.progress`). */
data class PreparingProgress(val done: Int, val total: Int) {
    companion object {
        private val LINE = Regex("""Preparing the game: (\d+) of (\d+)""")

        fun parse(text: String): PreparingProgress? {
            val match = LINE.matchEntire(text.trim()) ?: return null
            val done = match.groupValues[1].toIntOrNull() ?: return null
            val total = match.groupValues[2].toIntOrNull() ?: return null
            return PreparingProgress(done, total)
        }
    }
}
