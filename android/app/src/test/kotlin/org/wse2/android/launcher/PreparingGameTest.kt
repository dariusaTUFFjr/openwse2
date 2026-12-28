package org.wse2.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.wse2.android.PreparingProgress

class PreparingGameTest {
    @Test
    fun readsTheEnginesProgressLine() {
        assertEquals(PreparingProgress(0, 131), PreparingProgress.parse("Preparing the game: 0 of 131"))
        assertNull(PreparingProgress.parse("Loading Warband (Native)…"))
        assertNull(PreparingProgress.parse("Preparing the game: 99999999999 of 131"))
    }

    @Test
    fun aFinishedPreparationGetsEveryThreadBack() {
        assertNull(R4StartupRunner.threadLimit(saved = 1, fit = 4, unfinished = false, lowMemory = false))
        assertNull(R4StartupRunner.threadLimit(saved = null, fit = 4, unfinished = false, lowMemory = true))
    }

    @Test
    fun lowMemoryHalvesTheThreadsUntilThePreparationIsDone() {
        assertEquals(2, R4StartupRunner.threadLimit(saved = null, fit = 4, unfinished = true, lowMemory = true))
        assertEquals(1, R4StartupRunner.threadLimit(saved = 2, fit = 4, unfinished = true, lowMemory = true))
        assertEquals(1, R4StartupRunner.threadLimit(saved = 1, fit = 4, unfinished = true, lowMemory = true))
        // Little memory free right after the kill: the limit is not forgotten when there is more again.
        assertEquals(1, R4StartupRunner.threadLimit(saved = null, fit = 1, unfinished = true, lowMemory = true))
        assertEquals(1, R4StartupRunner.threadLimit(saved = 1, fit = 1, unfinished = true, lowMemory = false))
        // Closed by the player: go on as before.
        assertEquals(2, R4StartupRunner.threadLimit(saved = 2, fit = 4, unfinished = true, lowMemory = false))
        assertNull(R4StartupRunner.threadLimit(saved = null, fit = 4, unfinished = true, lowMemory = false))
    }

    @Test
    fun aKillWithoutAReasonCountsAsLowMemoryUnlessTheGameWasClosing() {
        val killed = "started\n${RunDiagnostics.EXIT}${RunDiagnostics.KILLED} status=9 importance=100\n"
        assertTrue(RunDiagnostics.saysLowMemory(killed))
        assertFalse(RunDiagnostics.saysLowMemory("started\n${RunDiagnostics.CLOSING}\n" + killed))
        assertFalse(RunDiagnostics.saysLowMemory("started\n"))
    }
}
