package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.wse2.android.AppLanguage

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class TouchNamesTest {

    private fun spec(tag: String): Map<String, List<String>> {
        val app = RuntimeEnvironment.getApplication()
        AppLanguage.setTag(app, tag)
        try {
            return TouchNames.nativeSpec(AppLanguage.wrap(app)).lines().filter { it.isNotEmpty() }
                .map { it.split('\t') }.associateBy { it[0] }
        } finally {
            AppLanguage.setTag(app, "")
        }
    }

    @Test
    fun everyBuiltInButtonHasAName() {
        val same = setOf("Esc", "Tab", "Ctrl", "10")
        for (b in ControlsEditorCodec.defaultButtons()) {
            if (b.defaultLabel in same) continue
            assertEquals(b.id, b.defaultLabel, TouchNames.englishNames[b.id])
        }
    }

    @Test
    fun namesAreTranslatedAndFitUnderAButton() {
        assertTrue(spec("en").isEmpty())
        for (opt in AppLanguage.OPTIONS) {
            if (opt.tag.isEmpty() || opt.tag == "en") continue
            val names = spec(opt.tag)
            assertTrue(opt.tag, names.size > 30)
            for ((id, line) in names) {
                assertEquals("${opt.tag} $id", 3, line.size)
                assertTrue("${opt.tag} $id: ${line[2]}", line[2].isNotBlank() && line[2].length <= 18)
            }
        }
        assertEquals(listOf("attack", "Attack", "攻击"), spec("zh-CN")["attack"])
    }

    @Test
    fun theOverlayIsNeededOnlyForWedgeNamesOutsidePlainLetters() {
        val app = RuntimeEnvironment.getApplication()
        try {
            AppLanguage.setTag(app, "en")
            val english = AppLanguage.wrap(app)
            assertFalse(TouchNames.wheelNeedsOverlay(english, null))
            assertTrue(TouchNames.wheelNeedsOverlay(english, """{"meta":{"wheel_orders_0":{"label":"冲锋"}}}"""))
            AppLanguage.setTag(app, "zh-CN")
            assertTrue(TouchNames.wheelNeedsOverlay(AppLanguage.wrap(app), null))
        } finally {
            AppLanguage.setTag(app, "")
        }
    }

    @Test
    fun aWedgeNamedLikeItsTranslationCountsAsTheBuiltInName() {
        val app = RuntimeEnvironment.getApplication()
        try {
            AppLanguage.setTag(app, "zh-CN")
            val chinese = AppLanguage.wrap(app)
            val charge = chinese.getString(org.wse2.android.R.string.controls_wheel_charge)
            assertEquals(
                mapOf("wheel_orders_0" to "", "wheel_orders_1" to "我的"),
                TouchNames.withoutBuiltInWedges(chinese, mapOf("wheel_orders_0" to " $charge", "wheel_orders_1" to "我的"))
            )
        } finally {
            AppLanguage.setTag(app, "")
        }
    }
}
