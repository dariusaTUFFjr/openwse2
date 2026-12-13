package org.wse2.android.launcher

import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsOff
import androidx.compose.ui.test.assertIsOn
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.wse2.android.AppLanguage
import org.wse2.android.R
import org.wse2.android.launcher.theme.Wse2Theme

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class Settings1158RobolectricTest {

    @get:Rule
    val composeRule = createComposeRule()

    private fun baseSettingsState(
        rgl: RglConfigState = RglConfigState()
    ): SettingsUiState = SettingsUiState(
        performance = PerformanceUiState.fromJson("{}"),
        isLoaded = true,
        rglConfig = rgl,
        rglConfigReady = true
    )

    private fun renderSettings(
        stateProvider: () -> SettingsUiState,
        onUpdateRglConfig: ((RglConfigState) -> RglConfigState) -> Unit,
        category: SettingsCategory
    ) {
        composeRule.setContent {
            Wse2Theme(darkTheme = true, dynamicColor = false) {
                CompositionLocalProvider(LocalInspectionMode provides true) {
                    SettingsScreen(
                        state = stateProvider(),
                        onQualityPresetChange = {},
                        onFrameRateCapChange = {},
                        onPresentModeChange = {},
                        onMaxTextureSizeChange = {},
                        onThermalThrottlingChange = {},
                        onLodBiasScalingChange = {},
                        onUiAspectChange = {},
                        onUiScaleChange = {},
                        onGyroAimChange = {},
                        onPinchZoomChange = {},
                        onLanguageChange = {},
                        onUpdateRglConfig = onUpdateRglConfig,
                        initialCategory = category
                    )
                }
            }
        }
    }

    @Test
    fun graphicsTab_togglesWaterWavesAndNeverShowsDesktopWindowKeys() {
        var rgl by mutableStateOf(RglConfigState())
        renderSettings(
            stateProvider = { baseSettingsState(rgl = rgl) },
            onUpdateRglConfig = { transform -> rgl = transform(rgl) },
            category = SettingsCategory.GRAPHICS
        )

        val waterWaves = composeRule.onNodeWithText("Water waves")
        waterWaves.performScrollTo().assertIsDisplayed().assertIsOn()
        waterWaves.performClick()
        composeRule.waitForIdle()
        assertFalse(rgl.waterWaves)
        waterWaves.assertIsOff()

        // Desktop-only 1.1.5.8 window keys and the removed Graphics backend picker must never appear.
        composeRule.onNodeWithText("Borderless", substring = true).assertDoesNotExist()
        composeRule.onNodeWithText("Flip present", substring = true).assertDoesNotExist()
        composeRule.onNodeWithText("Advanced rendering & frame rate").performScrollTo().performClick()
        composeRule.waitForIdle()
        composeRule.onNodeWithText("Graphics backend").assertDoesNotExist()
        composeRule.onNodeWithText("DXVK", substring = true).assertDoesNotExist()
    }

    @Test
    fun battleTab_togglesLookAtHead() {
        var rgl by mutableStateOf(RglConfigState())
        renderSettings(
            stateProvider = { baseSettingsState(rgl = rgl) },
            onUpdateRglConfig = { transform -> rgl = transform(rgl) },
            category = SettingsCategory.WORLD
        )

        val lookAtHead = composeRule.onNodeWithText("True head position")
        lookAtHead.performScrollTo().assertIsDisplayed().assertIsOn()
        composeRule.onNodeWithText("Conversations frame", substring = true).assertIsDisplayed()
        lookAtHead.performClick()
        composeRule.waitForIdle()
        assertFalse(rgl.lookAtHead)
        lookAtHead.assertIsOff()
    }

    @Test
    fun audioInputTab_togglesFrameRateIndependentCamera() {
        var rgl by mutableStateOf(RglConfigState())
        renderSettings(
            stateProvider = { baseSettingsState(rgl = rgl) },
            onUpdateRglConfig = { transform -> rgl = transform(rgl) },
            category = SettingsCategory.AUDIO_INPUT
        )

        val cam = composeRule.onNodeWithText("Frame-rate independent camera")
        cam.performScrollTo().assertIsDisplayed().assertIsOn()
        cam.performClick()
        composeRule.waitForIdle()
        assertFalse(rgl.frameRateIndependentCamera)
        cam.assertIsOff()
    }

    @Test
    fun new1158Strings_existInEverySupportedLanguage() {
        val app = RuntimeEnvironment.getApplication()
        val ids = listOf(
            R.string.settings_water_waves,
            R.string.settings_look_at_head,
            R.string.settings_look_at_head_supporting,
            R.string.settings_framerate_independent_camera
        )
        try {
            AppLanguage.setTag(app, "en")
            val english = ids.associateWith { id ->
                AppLanguage.getString(app, id).also {
                    assertTrue("Empty English string for id=$id", it.isNotBlank())
                }
            }
            for (opt in AppLanguage.OPTIONS) {
                if (opt.tag.isEmpty() || opt.tag == "en") continue
                AppLanguage.setTag(app, opt.tag)
                for (id in ids) {
                    val resolved = AppLanguage.getString(app, id)
                    assertTrue("Empty string for tag=${opt.tag} id=$id", resolved.isNotBlank())
                    assertNotEquals(
                        "Expected translated string (not English fallback) for tag=${opt.tag} id=$id",
                        english.getValue(id),
                        resolved
                    )
                }
            }
        } finally {
            AppLanguage.setTag(app, "")
        }
    }
}
