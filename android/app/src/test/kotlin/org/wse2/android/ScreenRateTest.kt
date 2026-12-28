package org.wse2.android

import org.junit.Assert.assertEquals
import org.junit.Test

class ScreenRateTest {
    private val phone = mapOf(1 to 60f, 2 to 120.00001f)

    @Test
    fun `the screen is fast enough for the limit`() {
        assertEquals(2, screenModeForLimit(90, phone))
        assertEquals(2, screenModeForLimit(120, phone))
        assertEquals(3, screenModeForLimit(90, phone + (3 to 90f)))
        assertEquals("no limit", 2, screenModeForLimit(0, phone))
        assertEquals("faster than the screen", 2, screenModeForLimit(240, phone))
    }

    @Test
    fun `up to 60 the phone chooses`() {
        assertEquals(0, screenModeForLimit(60, phone))
        assertEquals(0, screenModeForLimit(30, phone))
        assertEquals(0, screenModeForLimit(90, emptyMap()))
    }
}
