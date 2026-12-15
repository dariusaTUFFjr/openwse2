package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.annotation.Config

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class UpdateCheckerTest {

    @Test
    fun versionComparisonHandlesSemverAndPrefixes() {
        assertTrue(UpdateChecker.isNewerVersion("v0.1.8", "0.1.7"))
        assertTrue(UpdateChecker.isNewerVersion("0.1.8", "v0.1.7"))
        assertTrue(UpdateChecker.isNewerVersion("v0.1.10", "0.1.9"))
        assertTrue(UpdateChecker.isNewerVersion("v0.2", "0.1.9"))
        assertTrue(UpdateChecker.isNewerVersion("v1.0.0", "0.9.9"))
        assertTrue(UpdateChecker.isNewerVersion("v0.1.7", "0.1.7-rc1"))

        assertFalse(UpdateChecker.isNewerVersion("v0.1.7", "0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("0.1.7", "v0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("v0.1.6", "0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("v0.1.7-rc1", "0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("", "0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("nightly", "0.1.7"))
        assertFalse(UpdateChecker.isNewerVersion("v0.1.8", "unknown"))
    }

    @Test
    fun parseLatestReleaseReturnsUpdateWhenNewer() {
        val json = """
            {
              "tag_name": "v0.1.8",
              "html_url": "https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.8",
              "draft": false,
              "prerelease": false,
              "body": "## What's New\r\n- Faster battles\r\n- Bug fixes"
            }
        """.trimIndent()
        val update = UpdateChecker.parseLatestRelease(json, "0.1.7")
        assertNotNull(update)
        assertEquals("v0.1.8", update!!.tagName)
        assertEquals("v0.1.8", update.versionLabel)
        assertEquals("https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.8", update.releaseUrl)
        assertTrue(update.notes.contains("What's New"))
        assertTrue(update.notes.contains("- Faster battles"))
        assertFalse(update.notes.contains("##"))
    }

    @Test
    fun parseLatestReleaseIgnoresSameOlderDraftPrereleaseAndUntrustedUrl() {
        val same = """{"tag_name":"v0.1.7","html_url":"https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.7"}"""
        assertNull(UpdateChecker.parseLatestRelease(same, "0.1.7"))

        val older = """{"tag_name":"v0.1.6","html_url":"https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.6"}"""
        assertNull(UpdateChecker.parseLatestRelease(older, "0.1.7"))

        val draft = """{"tag_name":"v0.1.8","draft":true,"html_url":"https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.8"}"""
        assertNull(UpdateChecker.parseLatestRelease(draft, "0.1.7"))

        val pre = """{"tag_name":"v0.1.8","prerelease":true,"html_url":"https://github.com/dariusaTUFFjr/openwse2/releases/tag/v0.1.8"}"""
        assertNull(UpdateChecker.parseLatestRelease(pre, "0.1.7"))

        val evilUrl = """{"tag_name":"v0.1.8","html_url":"https://evil.example/malware.apk"}"""
        assertNull(UpdateChecker.parseLatestRelease(evilUrl, "0.1.7"))

        val traversalUrl =
            """{"tag_name":"v0.1.8","html_url":"https://github.com/dariusaTUFFjr/openwse2/releases/../../other/repo"}"""
        assertNull(UpdateChecker.parseLatestRelease(traversalUrl, "0.1.7"))

        val nullFields = """{"tag_name":"v0.1.8","html_url":null,"body":null}"""
        val okNullFields = UpdateChecker.parseLatestRelease(nullFields, "0.1.7")
        assertNotNull(okNullFields)
        assertEquals("", okNullFields!!.notes)
        assertEquals("https://github.com/dariusaTUFFjr/openwse2/releases/latest", okNullFields.releaseUrl)

        val fallbackUrl = """{"tag_name":"0.1.8","html_url":""}"""
        val okFallback = UpdateChecker.parseLatestRelease(fallbackUrl, "0.1.7")
        assertNotNull(okFallback)
        assertEquals("v0.1.8", okFallback!!.versionLabel)
        assertEquals("https://github.com/dariusaTUFFjr/openwse2/releases/latest", okFallback.releaseUrl)

        assertNull(UpdateChecker.parseLatestRelease("not json", "0.1.7"))
    }

    @Test
    fun longReleaseNotesAreTruncatedCleanly() {
        val longBody = (1..40).joinToString("\n") { "Line $it: performance improvement details here." }
        val formatted = UpdateChecker.formatReleaseNotes(longBody)
        assertTrue(formatted.length <= 602)
        assertTrue(formatted.endsWith("…"))

        // Surrogate pair (emoji) spanning index 599..600 must not leave an unpaired high surrogate.
        val emojiBoundary = "a".repeat(599) + "\uD83D\uDE80" + "trailing"
        val truncated = UpdateChecker.formatReleaseNotes(emojiBoundary)
        assertTrue(truncated.endsWith("…"))
        assertFalse(Character.isHighSurrogate(truncated[truncated.length - 2]))
    }
}
