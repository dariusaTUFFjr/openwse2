package org.wse2.android

import android.view.InputDevice
import android.view.MotionEvent

/**
 * Pure state helper for Android pointer-capture mouse events (Issue #5).
 *
 * Keeps fractional sub-pixel remainders across frames so slow mouse movements
 * aren't lost to per-event rounding, and normalizes OTG/Bluetooth button events
 * (including ACTION_BUTTON_PRESS/RELEASE, zero-buttonState ACTION_DOWN/UP, and
 * multi-button chords).
 */
internal class CapturedPointerTracker {
    private var remX = 0f
    private var remY = 0f

    var syntheticButtonsMask: Int = 0
        private set

    val syntheticLmb: Boolean
        get() = (syntheticButtonsMask and MotionEvent.BUTTON_PRIMARY) != 0

    fun resetDeltas() {
        remX = 0f
        remY = 0f
    }

    fun resetButtons() {
        syntheticButtonsMask = 0
    }

    fun reset() {
        resetDeltas()
        resetButtons()
    }

    fun accumulateDelta(rawDx: Float, rawDy: Float): Pair<Int, Int> {
        if (!rawDx.isFinite() || !rawDy.isFinite()) {
            resetDeltas()
            return 0 to 0
        }
        val totalX = remX + rawDx
        val totalY = remY + rawDy
        val dx = totalX.toInt()
        val dy = totalY.toInt()
        remX = totalX - dx
        remY = totalY - dy
        return dx to dy
    }

    fun resolveEffectiveButtonState(
        actionMasked: Int,
        buttonState: Int,
        actionButton: Int
    ): Int {
        // Any button bit reported by hardware buttonState is no longer synthetic.
        syntheticButtonsMask = syntheticButtonsMask and buttonState.inv()
        return when (actionMasked) {
            MotionEvent.ACTION_BUTTON_PRESS -> {
                if (actionButton != 0 && (buttonState and actionButton) == 0) {
                    syntheticButtonsMask = syntheticButtonsMask or actionButton
                }
                buttonState or actionButton or syntheticButtonsMask
            }
            MotionEvent.ACTION_BUTTON_RELEASE -> {
                if (actionButton != 0) {
                    syntheticButtonsMask = syntheticButtonsMask and actionButton.inv()
                    (buttonState and actionButton.inv()) or syntheticButtonsMask
                } else {
                    if (buttonState == 0) {
                        syntheticButtonsMask = 0
                    }
                    buttonState or syntheticButtonsMask
                }
            }
            MotionEvent.ACTION_DOWN -> {
                if (buttonState == 0) {
                    syntheticButtonsMask = syntheticButtonsMask or MotionEvent.BUTTON_PRIMARY
                }
                buttonState or syntheticButtonsMask
            }
            MotionEvent.ACTION_UP -> {
                syntheticButtonsMask = syntheticButtonsMask and MotionEvent.BUTTON_PRIMARY.inv()
                (buttonState and MotionEvent.BUTTON_PRIMARY.inv()) or syntheticButtonsMask
            }
            MotionEvent.ACTION_CANCEL -> {
                syntheticButtonsMask = 0
                buttonState and MotionEvent.BUTTON_PRIMARY.inv()
            }
            else -> buttonState or syntheticButtonsMask
        }
    }

    companion object {
        fun isMotionAction(actionMasked: Int): Boolean =
            actionMasked == MotionEvent.ACTION_MOVE ||
                actionMasked == MotionEvent.ACTION_HOVER_MOVE

        // Under pointer capture, SOURCE_TOUCHPAD keeps absolute coordinates in x/y and reports
        // relative movement only in AXIS_RELATIVE_X / AXIS_RELATIVE_Y.
        fun shouldUseAxisRelativeOnly(source: Int): Boolean =
            (source and InputDevice.SOURCE_TOUCHPAD) == InputDevice.SOURCE_TOUCHPAD &&
                (source and InputDevice.SOURCE_MOUSE_RELATIVE) != InputDevice.SOURCE_MOUSE_RELATIVE

        fun isMouseKeySource(source: Int): Boolean =
            (source and InputDevice.SOURCE_MOUSE) == InputDevice.SOURCE_MOUSE ||
                (source and InputDevice.SOURCE_MOUSE_RELATIVE) == InputDevice.SOURCE_MOUSE_RELATIVE
    }
}
