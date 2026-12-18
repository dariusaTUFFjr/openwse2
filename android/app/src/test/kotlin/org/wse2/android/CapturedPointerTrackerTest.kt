package org.wse2.android

import android.view.InputDevice
import android.view.MotionEvent
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class CapturedPointerTrackerTest {
    @Test
    fun fractionalDeltasAccumulateAcrossEvents() {
        val tracker = CapturedPointerTracker()
        assertEquals(0 to 0, tracker.accumulateDelta(0.4f, -0.4f))
        assertEquals(0 to 0, tracker.accumulateDelta(0.4f, -0.4f))
        assertEquals(1 to -1, tracker.accumulateDelta(0.4f, -0.4f))
        // Remainder (0.2, -0.2) carries forward.
        assertEquals(0 to 0, tracker.accumulateDelta(0.5f, -0.5f))
        assertEquals(1 to -1, tracker.accumulateDelta(0.5f, -0.5f))
    }

    @Test
    fun nonFiniteDeltaResetsRemainderWithoutPoisoningState() {
        val tracker = CapturedPointerTracker()
        tracker.accumulateDelta(0.9f, -0.9f)
        assertEquals(0 to 0, tracker.accumulateDelta(Float.NaN, 1.0f))
        assertEquals(0 to 0, tracker.accumulateDelta(0.5f, Float.POSITIVE_INFINITY))
        assertEquals(0 to 0, tracker.accumulateDelta(0.4f, 0.4f))
    }

    @Test
    fun resetClearsAccumulatedRemainderAndSyntheticButton() {
        val tracker = CapturedPointerTracker()
        tracker.accumulateDelta(0.8f, 0.8f)
        tracker.resolveEffectiveButtonState(MotionEvent.ACTION_DOWN, 0, 0)
        assertTrue(tracker.syntheticLmb)

        tracker.reset()
        assertFalse(tracker.syntheticLmb)
        assertEquals(0, tracker.syntheticButtonsMask)
        assertEquals(0 to 0, tracker.accumulateDelta(0.4f, 0.4f))
    }

    @Test
    fun buttonPressAndReleaseUseActionButtonFallback() {
        val tracker = CapturedPointerTracker()
        val pressed = tracker.resolveEffectiveButtonState(
            actionMasked = MotionEvent.ACTION_BUTTON_PRESS,
            buttonState = 0,
            actionButton = MotionEvent.BUTTON_PRIMARY
        )
        assertEquals(MotionEvent.BUTTON_PRIMARY, pressed)

        // Subsequent moves with zero buttonState keep the button pressed until release.
        assertEquals(
            MotionEvent.BUTTON_PRIMARY,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_MOVE, 0, 0)
        )

        val released = tracker.resolveEffectiveButtonState(
            actionMasked = MotionEvent.ACTION_BUTTON_RELEASE,
            buttonState = MotionEvent.BUTTON_PRIMARY,
            actionButton = MotionEvent.BUTTON_PRIMARY
        )
        assertEquals(0, released)
    }

    @Test
    fun zeroButtonStateMultiButtonChordPersistsAcrossMovesAndReleases() {
        val tracker = CapturedPointerTracker()
        assertEquals(
            MotionEvent.BUTTON_PRIMARY,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_DOWN, 0, 0)
        )
        assertEquals(
            MotionEvent.BUTTON_PRIMARY or MotionEvent.BUTTON_SECONDARY,
            tracker.resolveEffectiveButtonState(
                MotionEvent.ACTION_BUTTON_PRESS,
                0,
                MotionEvent.BUTTON_SECONDARY
            )
        )
        assertEquals(
            MotionEvent.BUTTON_PRIMARY or MotionEvent.BUTTON_SECONDARY,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_MOVE, 0, 0)
        )
        assertEquals(
            MotionEvent.BUTTON_PRIMARY,
            tracker.resolveEffectiveButtonState(
                MotionEvent.ACTION_BUTTON_RELEASE,
                0,
                MotionEvent.BUTTON_SECONDARY
            )
        )
        assertEquals(
            0,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_UP, 0, 0)
        )
    }

    @Test
    fun actionDownWithZeroButtonStateSynthesizesPrimaryClick() {
        val tracker = CapturedPointerTracker()
        assertEquals(
            MotionEvent.BUTTON_PRIMARY,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_DOWN, 0, 0)
        )
        assertTrue(tracker.syntheticLmb)
        assertEquals(
            MotionEvent.BUTTON_PRIMARY,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_MOVE, 0, 0)
        )
        assertEquals(
            0,
            tracker.resolveEffectiveButtonState(MotionEvent.ACTION_UP, 0, 0)
        )
        assertFalse(tracker.syntheticLmb)
    }

    @Test
    fun onlyMoveAndHoverMoveAreTreatedAsMotionActions() {
        assertTrue(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_MOVE))
        assertTrue(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_HOVER_MOVE))
        assertFalse(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_BUTTON_PRESS))
        assertFalse(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_BUTTON_RELEASE))
        assertFalse(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_SCROLL))
        assertFalse(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_DOWN))
        assertFalse(CapturedPointerTracker.isMotionAction(MotionEvent.ACTION_UP))
    }

    @Test
    fun sourceClassificationDistinguishesTouchpadsAndRelativeMouseKeys() {
        assertTrue(CapturedPointerTracker.shouldUseAxisRelativeOnly(InputDevice.SOURCE_TOUCHPAD))
        assertFalse(CapturedPointerTracker.shouldUseAxisRelativeOnly(InputDevice.SOURCE_MOUSE_RELATIVE))
        assertFalse(CapturedPointerTracker.shouldUseAxisRelativeOnly(InputDevice.SOURCE_MOUSE))

        assertTrue(CapturedPointerTracker.isMouseKeySource(InputDevice.SOURCE_MOUSE))
        assertTrue(CapturedPointerTracker.isMouseKeySource(InputDevice.SOURCE_MOUSE_RELATIVE))
        assertFalse(CapturedPointerTracker.isMouseKeySource(InputDevice.SOURCE_KEYBOARD))
    }
}
