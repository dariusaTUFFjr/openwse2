package org.wse2.android.launcher

import android.view.KeyCharacterMap
import android.view.KeyEvent
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.Surface
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.test.ext.junit.runners.AndroidJUnit4
import com.github.takahirom.roborazzi.captureRoboImage
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import org.wse2.android.NativeKeyboardMapper
import org.wse2.android.launcher.theme.DefaultSeedColorArgb
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.Wse2Theme
import org.wse2.android.launcher.theme.wseBackdrop
import java.io.File

private const val VISUAL_OUT_DIR = "build/outputs/roborazzi"

@RunWith(AndroidJUnit4::class)
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@Config(sdk = [34])
class NativeKeyboardAndVisualControlsTest {

    @get:Rule
    val composeRule = createComposeRule()

    @Test
    fun nativeKeyboardMapper_mapsFullPcKeySetAndScanCodeFallbacks() {
        // Core gameplay & function keys
        assertEquals(NativeKeyboardMapper.KeyMapping(0x01, 0x1B), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_ESCAPE))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x11, 'W'.code), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_W))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x3B, 0x70), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_F1))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x58, 0x7B), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_F12))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xC8, 0x26), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_DPAD_UP))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x9C, 0x0D), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_NUMPAD_ENTER))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x36, 0x10), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_SHIFT_RIGHT))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x9D, 0x11), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_CTRL_RIGHT))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xB8, 0x12), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_ALT_RIGHT))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xDB, 0x5B), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_META_LEFT))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xDC, 0x5C), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_META_RIGHT))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xDD, 0x5D), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_MENU))
        assertEquals(NativeKeyboardMapper.KeyMapping(0x8D, 0xBB), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_NUMPAD_EQUALS))
        assertEquals(NativeKeyboardMapper.KeyMapping(0xB3, 0x6C), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_NUMPAD_COMMA))

        // Hardware Esc reported as KEYCODE_BACK with Linux scanCode=1 -> PC Escape
        assertEquals(
            NativeKeyboardMapper.KeyMapping(0x01, 0x1B),
            NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_BACK, NativeKeyboardMapper.LINUX_SCANCODE_ESC)
        )
        // Normal Android Back (scanCode=158 or 0) must stay unmapped so Back opens Launcher Options
        assertEquals(NativeKeyboardMapper.KeyMapping(0, 0), NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_BACK, 0))

        // ISO European '< > |' key (Linux scanCode=86) -> DIK_OEM_102 / VK_OEM_102
        assertEquals(
            NativeKeyboardMapper.KeyMapping(0x56, 0xE2),
            NativeKeyboardMapper.mapKey(KeyEvent.KEYCODE_UNKNOWN, NativeKeyboardMapper.LINUX_SCANCODE_102ND)
        )
    }

    @Test
    fun nativeKeyboardMapper_launcherShortcutPreservesWarbandKeys() {
        assertTrue(NativeKeyboardMapper.isLauncherQuickMenuShortcut(KeyEvent.KEYCODE_ESCAPE, isShiftPressed = true, isCtrlPressed = false, isAltPressed = false))
        assertFalse(NativeKeyboardMapper.isLauncherQuickMenuShortcut(KeyEvent.KEYCODE_ESCAPE, isShiftPressed = false, isCtrlPressed = false, isAltPressed = false))
        assertTrue(NativeKeyboardMapper.isLauncherQuickMenuShortcut(KeyEvent.KEYCODE_F11, isShiftPressed = false, isCtrlPressed = false, isAltPressed = false))
        // Ctrl+F11 is Warband's Edit Mode Stop Time and must pass through to Warband!
        assertFalse(NativeKeyboardMapper.isLauncherQuickMenuShortcut(KeyEvent.KEYCODE_F11, isShiftPressed = false, isCtrlPressed = true, isAltPressed = false))
    }

    @Test
    fun deadKeyAccumulator_composesInternationalAccents() {
        val acc = NativeKeyboardMapper.DeadKeyAccumulator()
        val deadAcute = KeyCharacterMap.COMBINING_ACCENT or '\u00B4'.code
        assertArrayEquals(IntArray(0), acc.consume(deadAcute))
        assertArrayEquals(intArrayOf('\u00E9'.code), acc.consume('e'.code)) // é
        // Normal char after composition passes straight through
        assertArrayEquals(intArrayOf('a'.code), acc.consume('a'.code))
        // Double dead key emits a single accent char
        assertArrayEquals(IntArray(0), acc.consume(deadAcute))
        assertArrayEquals(intArrayOf('\u00B4'.code), acc.consume(deadAcute))
    }

    @Test
    fun nonWidescreenRenderSizeAndAspectScale_coverTabletsAnd16x9() {
        // 4:3 tablet (2048x1536) -> 1440x1080
        assertEquals(1440 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(2048, 1536))
        // Portrait-boot 4:3 tablet (1536x2048) -> STILL landscape 1440x1080!
        assertEquals(1440 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(1536, 2048))
        // 16:10 tablet (2560x1600) -> 1728x1080
        assertEquals(1728 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(2560, 1600))
        // 3:2 tablet (2160x1440) -> 1620x1080
        assertEquals(1620 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(2160, 1440))
        // 16:9 QHD (2560x1440) -> 1920x1080
        assertEquals(1920 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(2560, 1440))
        // 6:5 foldable (2208x1840) -> 1296x1080
        assertEquals(1296 to 1080, NativeKeyboardMapper.cappedLandscapeRenderSize(2208, 1840))
        // 16:9 FHD (1920x1080) & 4:3 XGA (1024x768) need no capping
        assertNull(NativeKeyboardMapper.cappedLandscapeRenderSize(1920, 1080))
        assertNull(NativeKeyboardMapper.cappedLandscapeRenderSize(1024, 768))

        // Aspect button scale: 20:9 stays 1.0, narrower screens scale down cleanly
        assertEquals(1.0f, NativeKeyboardMapper.aspectButtonScale(2412f, 1080f), 0.001f)
        assertTrue(NativeKeyboardMapper.aspectButtonScale(1920f, 1080f) in 0.95f..0.97f)
        assertTrue(NativeKeyboardMapper.aspectButtonScale(1728f, 1080f) in 0.85f..0.88f)
        assertTrue(NativeKeyboardMapper.aspectButtonScale(1440f, 1080f) in 0.71f..0.73f)
    }

    @Test
    fun pcKeyboardCatalog_rowsAreUniformWidthAndComplete() {
        assertEquals(6, PcKeyboardCatalog.ROWS.size)
        for ((idx, row) in PcKeyboardCatalog.ROWS.withIndex()) {
            val sum = row.sumOf { it.widthUnits.toDouble() }.toFloat()
            assertEquals("Row $idx width mismatch", 15.0f, sum, 0.05f)
        }
        val ids = PcKeyboardCatalog.ALL_KEYS.map { it.id }
        assertEquals(ids.size, ids.toSet().size)
        assertNotNull(PcKeyboardCatalog.findByKeyCode(KeyEvent.KEYCODE_W))
        assertNotNull(PcKeyboardCatalog.findByKeyCode(KeyEvent.KEYCODE_ESCAPE))
        assertNotNull(PcKeyboardCatalog.findByKeyCode(KeyEvent.KEYCODE_F12))
        assertNotNull(PcKeyboardCatalog.findByKeyCode(KeyEvent.KEYCODE_SPACE))
        assertEquals(5, PcKeyboardCatalog.MOUSE_BUTTONS.size)
    }

    @Test
    @Config(sdk = [34], qualifiers = "w411dp-h891dp-port-xxhdpi")
    fun controlsEditor_controllerAndKeyboardTabs_renderOnPhonePortrait() {
        renderControlsEditor()
        composeRule.onNodeWithText("Controller").performClick()
        composeRule.waitForIdle()
        capture("controls_controller_phone_portrait.png")

        // Tap a button on the visual controller diagram (RT) and verify inspector opens
        composeRule.onNodeWithTag("pad_cap_RT").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("Button: RT / R2").assertExists()
        composeRule.onNodeWithText("Done").performScrollTo().performClick()
        composeRule.waitForIdle()

        // Bind a 2-button combo (UP + X) to Crouch via the Combo (2) picker mode
        composeRule.onNodeWithText("Crouch (Z)").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("Combo (2)").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithTag("pad_cap_UP").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithTag("pad_cap_X").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("↑ + X").assertExists()

        // Switch to Keyboard & Mouse tab and tap the Space key on the full keyboard visual
        composeRule.onNodeWithText("Keyboard & Mouse").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithTag("kbd_key_space").performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("Battle: Jump / Rear Horse").assertExists()
        capture("controls_keyboard_phone_portrait.png")
    }

    @Test
    @Config(sdk = [34], qualifiers = "w1024dp-h768dp-land-xhdpi")
    fun controlsEditor_allTabs_renderCleanlyOn4x3Tablet() {
        renderControlsEditor()
        capture("controls_touch_tablet_4x3.png")

        composeRule.onNodeWithText("Controller").performClick()
        composeRule.waitForIdle()
        capture("controls_controller_tablet_4x3.png")

        composeRule.onNodeWithText("Keyboard & Mouse").performClick()
        composeRule.waitForIdle()
        capture("controls_keyboard_tablet_4x3.png")
    }

    private fun renderControlsEditor() {
        composeRule.setContent {
            Wse2Theme(darkTheme = true, dynamicColor = false, seedColorArgb = DefaultSeedColorArgb) {
                Box(
                    modifier = Modifier
                        .fillMaxSize()
                        .wseBackdrop(LocalWseColors.current.accent)
                ) {
                    Surface(modifier = Modifier.fillMaxSize(), color = Color.Transparent) {
                        CompositionLocalProvider(LocalInspectionMode provides true) {
                            ControlsEditorScreen(
                                moduleName = "Age of Shinobi",
                                iconRefreshVersion = 0,
                                onRequestPickExternalIcon = {},
                                onClose = {}
                            )
                        }
                    }
                }
            }
        }
        composeRule.waitForIdle()
    }

    private fun capture(fileName: String) {
        val out = "$VISUAL_OUT_DIR/$fileName"
        File(out).parentFile?.mkdirs()
        composeRule.onRoot().captureRoboImage(out)
    }
}
