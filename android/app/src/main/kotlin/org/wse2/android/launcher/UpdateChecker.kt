package org.wse2.android.launcher

import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URI
import java.net.URL

data class AvailableUpdate(
    val tagName: String,
    val versionLabel: String,
    val releaseUrl: String,
    val notes: String
)

/**
 * Checks the project's GitHub Releases API for a newer version than the installed build.
 * All network/parse failures return null silently so offline play is never disturbed.
 */
object UpdateChecker {
    const val LATEST_RELEASE_API_URL =
        "https://api.github.com/repos/dariusaTUFFjr/openwse2/releases/latest"
    const val ALLOWED_RELEASE_URL_PREFIX =
        "https://github.com/dariusaTUFFjr/openwse2/releases/"
    private const val CONNECT_TIMEOUT_MS = 5000
    private const val READ_TIMEOUT_MS = 5000
    private const val MAX_RESPONSE_BYTES = 256 * 1024
    private const val MAX_NOTES_CHARS = 600

    private data class ParsedVersion(
        val parts: List<Int>,
        val isPreRelease: Boolean
    )

    private fun parseVersion(raw: String): ParsedVersion? {
        val trimmed = raw.trim()
        if (trimmed.isEmpty()) return null
        val noPrefix = if (trimmed.startsWith("v", ignoreCase = true)) {
            trimmed.substring(1)
        } else {
            trimmed
        }
        val noBuild = noPrefix.substringBefore('+')
        val dashIdx = noBuild.indexOf('-')
        val core = if (dashIdx >= 0) noBuild.substring(0, dashIdx) else noBuild
        val isPre = dashIdx >= 0 && dashIdx + 1 < noBuild.length
        if (core.isEmpty()) return null
        val segs = core.split('.')
        val nums = ArrayList<Int>(segs.size)
        for (seg in segs) {
            if (seg.isEmpty() || !seg.all { it in '0'..'9' }) return null
            val v = seg.toIntOrNull() ?: return null
            nums.add(v)
        }
        return ParsedVersion(nums, isPre)
    }

    fun isNewerVersion(remoteTag: String, currentVersion: String): Boolean {
        val remote = parseVersion(remoteTag) ?: return false
        val current = parseVersion(currentVersion) ?: return false
        val maxLen = maxOf(remote.parts.size, current.parts.size)
        for (i in 0 until maxLen) {
            val r = remote.parts.getOrElse(i) { 0 }
            val c = current.parts.getOrElse(i) { 0 }
            if (r != c) return r > c
        }
        // Same numeric core: stable release is newer than a pre-release build (e.g. 0.1.7 > 0.1.7-rc1).
        return !remote.isPreRelease && current.isPreRelease
    }

    private fun JSONObject.optNonNullString(key: String): String =
        if (isNull(key)) "" else optString(key, "")

    internal fun isAllowedReleaseUrl(url: String): Boolean {
        if (url.isEmpty() || url.any { it.isWhitespace() || it.code < 0x20 }) return false
        val normalized = try {
            URI(url).normalize().toString()
        } catch (_: Exception) {
            return false
        }
        return normalized.startsWith(ALLOWED_RELEASE_URL_PREFIX)
    }

    internal fun formatReleaseNotes(rawBody: String): String {
        val cleaned = rawBody
            .replace("\r\n", "\n")
            .replace('\r', '\n')
            .lineSequence()
            .map { line ->
                val t = line.trimEnd()
                val stripped = t.trimStart('#').trimStart()
                if (t.startsWith("#")) stripped else t
            }
            .joinToString("\n")
            .trim()
        if (cleaned.length <= MAX_NOTES_CHARS) return cleaned
        var cutEnd = MAX_NOTES_CHARS
        if (cutEnd > 0 && Character.isHighSurrogate(cleaned[cutEnd - 1])) {
            cutEnd -= 1
        }
        val cut = cleaned.substring(0, cutEnd)
        val lastBreak = cut.lastIndexOf('\n')
        val prefix = if (lastBreak >= MAX_NOTES_CHARS / 2) cut.substring(0, lastBreak) else cut.trimEnd()
        return "$prefix…"
    }

    fun parseLatestRelease(jsonText: String, currentVersion: String): AvailableUpdate? {
        val obj = try {
            JSONObject(jsonText)
        } catch (_: Exception) {
            return null
        }
        if (obj.optBoolean("draft", false) || obj.optBoolean("prerelease", false)) {
            return null
        }
        val tagName = obj.optNonNullString("tag_name").trim()
        if (tagName.isEmpty() || !isNewerVersion(tagName, currentVersion)) {
            return null
        }
        val htmlUrl = obj.optNonNullString("html_url").trim()
        val releaseUrl = when {
            htmlUrl.isEmpty() -> "${ALLOWED_RELEASE_URL_PREFIX}latest"
            isAllowedReleaseUrl(htmlUrl) -> htmlUrl
            else -> return null
        }
        val versionLabel = if (tagName.startsWith("v", ignoreCase = true)) tagName else "v$tagName"
        val notes = formatReleaseNotes(obj.optNonNullString("body"))
        return AvailableUpdate(
            tagName = tagName,
            versionLabel = versionLabel,
            releaseUrl = releaseUrl,
            notes = notes
        )
    }

    fun fetchAvailableUpdate(
        currentVersion: String,
        apiUrl: String = LATEST_RELEASE_API_URL
    ): AvailableUpdate? {
        var conn: HttpURLConnection? = null
        return try {
            conn = (URL(apiUrl).openConnection() as? HttpURLConnection) ?: return null
            conn.requestMethod = "GET"
            conn.connectTimeout = CONNECT_TIMEOUT_MS
            conn.readTimeout = READ_TIMEOUT_MS
            conn.instanceFollowRedirects = true
            conn.setRequestProperty("Accept", "application/vnd.github+json")
            conn.setRequestProperty("User-Agent", "WSE2-Android/$currentVersion")
            if (conn.responseCode != HttpURLConnection.HTTP_OK) return null
            val out = ByteArrayOutputStream()
            conn.inputStream.use { input ->
                val buf = ByteArray(8192)
                var total = 0
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    total += n
                    if (total > MAX_RESPONSE_BYTES) return null
                    out.write(buf, 0, n)
                }
            }
            parseLatestRelease(out.toString(Charsets.UTF_8.name()), currentVersion)
        } catch (_: Exception) {
            null
        } finally {
            conn?.disconnect()
        }
    }
}
