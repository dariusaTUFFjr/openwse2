package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.annotation.Config

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class GameLanguageLabelTest {
    @Test
    fun `known folders show their own name`() {
        assertEquals("Deutsch (de)", gameLanguageLabel("de"))
        assertEquals("简体中文 (cns)", gameLanguageLabel("cns"))
        assertEquals("Čeština (cz)", gameLanguageLabel("cz"))
    }

    @Test
    fun `an unknown folder keeps its name`() {
        assertEquals("elvish", gameLanguageLabel("elvish"))
    }
}
