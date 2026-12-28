package org.wse2.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Test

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
