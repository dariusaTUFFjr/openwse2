package org.wse2.android.launcher.ui

import android.view.InputDevice
import android.view.KeyEvent as AndroidKeyEvent
import androidx.compose.foundation.border
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.unit.dp
import org.wse2.android.launcher.theme.LocalWseColors

/**
 * Gold outline around the item a controller or keyboard has selected. Put it before the
 * clickable / selectable / toggleable it outlines (it sees the focus of what comes after it).
 */
fun Modifier.wseFocusRing(shape: Shape = RoundedCornerShape(10.dp)): Modifier = composed {
    var focused by remember { mutableStateOf(false) }
    val color = LocalWseColors.current.accent
    this
        .onFocusChanged { focused = it.hasFocus }
        .then(if (focused) Modifier.border(2.dp, color, shape) else Modifier)
}

/** Controller A/B as the launcher reads them: A selects (D-pad centre), B goes back. */
object LauncherGamepadKeys {
    fun isSelect(keyCode: Int): Boolean = keyCode == AndroidKeyEvent.KEYCODE_BUTTON_A
    fun isBack(keyCode: Int): Boolean = keyCode == AndroidKeyEvent.KEYCODE_BUTTON_B

    /** The same press as a D-pad centre or Back key, which Compose and the activity understand. */
    fun translate(event: AndroidKeyEvent): AndroidKeyEvent? {
        val code = when {
            isSelect(event.keyCode) -> AndroidKeyEvent.KEYCODE_DPAD_CENTER
            isBack(event.keyCode) -> AndroidKeyEvent.KEYCODE_BACK
            else -> return null
        }
        return AndroidKeyEvent(
            event.downTime, event.eventTime, event.action, code, event.repeatCount,
            event.metaState, event.deviceId, event.scanCode, event.flags, event.source
        )
    }
}

/**
 * For dialogs (their own window, which the activity's key handling never sees): controller A
 * clicks the selected item and B closes the dialog.
 */
fun Modifier.wseDialogGamepadKeys(onBack: () -> Unit): Modifier = composed {
    val view = LocalView.current
    onPreviewKeyEvent { e ->
        // When the controller editor is waiting for a live button press, let A/B reach the picker raw.
        if (LauncherFocusBridge.capturingRawInput) return@onPreviewKeyEvent false
        val native = e.nativeKeyEvent
        when {
            LauncherGamepadKeys.isBack(native.keyCode) -> {
                if (e.type == KeyEventType.KeyUp) onBack()
                true
            }
            LauncherGamepadKeys.isSelect(native.keyCode) -> {
                LauncherGamepadKeys.translate(native)?.let { view.dispatchKeyEvent(it) }
                true
            }
            else -> false
        }
    }
}

/**
 * The launcher's way to select its first item when a controller is used before anything is
 * selected (set by LauncherApp, called by the activity).
 */
object LauncherFocusBridge {
    @Volatile var onEnter: (() -> Boolean)? = null
    /** True while the visual controller editor is waiting for a raw button press to bind. */
    @Volatile var capturingRawInput: Boolean = false
    fun enter(): Boolean = onEnter?.invoke() ?: false
}

/** A real (not virtual) gamepad or joystick is connected. */
fun isControllerConnected(): Boolean = InputDevice.getDeviceIds().any { id ->
    val d = InputDevice.getDevice(id) ?: return@any false
    !d.isVirtual && ((d.sources and InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD ||
        (d.sources and InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
}
