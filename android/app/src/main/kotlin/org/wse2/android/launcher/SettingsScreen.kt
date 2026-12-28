package org.wse2.android.launcher

import org.wse2.android.launcher.ui.wseFocusRing
import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import androidx.annotation.StringRes
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import org.wse2.android.AppLanguage
import org.wse2.android.R
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.Wse2Theme
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseCategoryStrip
import org.wse2.android.launcher.ui.WseCategoryTab
import org.wse2.android.launcher.ui.WseDialog
import org.wse2.android.launcher.ui.WseDialogAction
import org.wse2.android.launcher.ui.WseKeyValueGrid
import org.wse2.android.launcher.ui.WseMetricItem
import org.wse2.android.launcher.ui.WseScreenHeader
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseStatusDot
import org.wse2.android.launcher.ui.WseStatusTone
import org.wse2.android.launcher.ui.rememberWseAnimationsEnabled
import org.wse2.android.launcher.ui.wsePageTransition
import java.util.Locale
import kotlin.math.roundToInt

private val SettingsPlaceholderPerformance = PerformanceUiState.fromJson("{}")

enum class SettingsCategory(@StringRes val labelRes: Int) {
    PERFORMANCE(R.string.settings_category_performance),
    GRAPHICS(R.string.settings_category_graphics),
    WORLD(R.string.settings_category_battle),
    GAMEPLAY(R.string.settings_category_gameplay),
    AUDIO_INPUT(R.string.settings_category_audio_input),
    SYSTEM(R.string.settings_category_system)
}

private tailrec fun Context.findActivity(): Activity? = when (this) {
    is Activity -> this
    is ContextWrapper -> baseContext.findActivity()
    else -> null
}

@Composable
fun SettingsScreen(
    state: SettingsUiState,
    onQualityPresetChange: (String) -> Unit,
    onFrameRateCapChange: (Int) -> Unit,
    onPresentModeChange: (String) -> Unit,
    onMaxTextureSizeChange: (Int) -> Unit,
    onThermalThrottlingChange: (Boolean) -> Unit,
    onLodBiasScalingChange: (Boolean) -> Unit,
    onBaseFontsChange: (Boolean) -> Unit,
    onUiAspectChange: (String) -> Unit,
    onUiScaleChange: (Int) -> Unit,
    onGyroAimChange: (Boolean) -> Unit,
    onPinchZoomChange: (Boolean) -> Unit,
    onLanguageChange: (String) -> Unit,
    modifier: Modifier = Modifier,
    topContentPadding: Dp = 0.dp,
    onUpdateRglConfig: ((RglConfigState) -> RglConfigState) -> Unit = {},
    onResetRglConfig: () -> Unit = {},
    selectedModule: ModuleChoice? = null,
    initialCategory: SettingsCategory = SettingsCategory.PERFORMANCE,
    pictureSharpen: Boolean = true,
    pictureFxaa: Boolean = false,
    onPictureSharpenChange: (Boolean) -> Unit = {},
    onPictureFxaaChange: (Boolean) -> Unit = {},
    onOpenControlsEditor: (() -> Unit)? = null
) {
    val perf = state.performance ?: SettingsPlaceholderPerformance
    val rgl = state.rglConfig
    val enabled = state.isLoaded
    var selectedCategory by rememberSaveable { mutableStateOf(initialCategory) }
    var showResetDialog by remember { mutableStateOf(false) }

    val categories = remember { SettingsCategory.entries }
    val categoryTabs = categories.map { WseCategoryTab(label = stringResource(it.labelRes)) }

    Box(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState()),
        contentAlignment = Alignment.TopCenter
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .widthIn(max = 720.dp)
                .padding(
                    start = 16.dp,
                    end = 16.dp,
                    top = topContentPadding + 16.dp,
                    bottom = 28.dp
                ),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            val activeModLabel = selectedModule?.displayName?.ifBlank { null }
                ?: selectedModule?.folderName?.ifBlank { null }
                ?: "Native"
            WseScreenHeader(
                title = stringResource(R.string.tab_settings),
                trailing = {
                    WseStatusDot(
                        text = if (state.rglConfigReady) {
                            stringResource(R.string.settings_status_saved, activeModLabel)
                        } else {
                            stringResource(R.string.settings_status_defaults, activeModLabel)
                        },
                        tone = if (state.rglConfigReady) WseStatusTone.Ready else WseStatusTone.Neutral
                    )
                }
            )

            WseCategoryStrip(
                tabs = categoryTabs,
                selectedIndex = categories.indexOf(selectedCategory).coerceAtLeast(0),
                onSelect = { idx -> selectedCategory = categories[idx] }
            )

            val animationsEnabled = rememberWseAnimationsEnabled()
            AnimatedContent(
                targetState = selectedCategory,
                transitionSpec = {
                    wsePageTransition(
                        animationsEnabled = animationsEnabled,
                        forward = targetState.ordinal > initialState.ordinal
                    )
                },
                label = "settings-category"
            ) { category ->
                Column(
                    modifier = Modifier.fillMaxWidth(),
                    verticalArrangement = Arrangement.spacedBy(14.dp)
                ) {
                    when (category) {
                        SettingsCategory.PERFORMANCE -> PerformanceSettingsSection(
                            state = state,
                            perf = perf,
                            enabled = enabled,
                            pictureSharpen = pictureSharpen,
                            pictureFxaa = pictureFxaa,
                            onQualityPresetChange = onQualityPresetChange,
                            onFrameRateCapChange = onFrameRateCapChange,
                            onPresentModeChange = onPresentModeChange,
                            onPictureSharpenChange = onPictureSharpenChange,
                            onPictureFxaaChange = onPictureFxaaChange,
                            onMaxTextureSizeChange = onMaxTextureSizeChange,
                            onThermalThrottlingChange = onThermalThrottlingChange,
                            onLodBiasScalingChange = onLodBiasScalingChange,
                            onBaseFontsChange = onBaseFontsChange,
                            onUiAspectChange = onUiAspectChange,
                            onUiScaleChange = onUiScaleChange,
                            onLanguageChange = onLanguageChange
                        )
                        SettingsCategory.GRAPHICS -> RglGraphicsSettingsSection(
                            rgl = rgl,
                            onUpdate = onUpdateRglConfig
                        )
                        SettingsCategory.WORLD -> RglBattleSettingsSection(
                            rgl = rgl,
                            selectedModule = selectedModule,
                            onUpdate = onUpdateRglConfig
                        )
                        SettingsCategory.GAMEPLAY -> RglGameplaySettingsSection(
                            rgl = rgl,
                            onUpdate = onUpdateRglConfig
                        )
                        SettingsCategory.AUDIO_INPUT -> AudioInputSettingsSection(
                            state = state,
                            perf = perf,
                            rgl = rgl,
                            perfEnabled = enabled,
                            onGyroAimChange = onGyroAimChange,
                            onPinchZoomChange = onPinchZoomChange,
                            onUpdateRgl = onUpdateRglConfig,
                            onOpenControlsEditor = onOpenControlsEditor
                        )
                        SettingsCategory.SYSTEM -> RglSystemSettingsSection(
                            state = state,
                            rgl = rgl,
                            onUpdate = onUpdateRglConfig,
                            onRequestReset = { showResetDialog = true }
                        )
                    }
                }
            }
        }
    }

    if (showResetDialog) {
        val activeModLabel = selectedModule?.displayName?.ifBlank { null }
            ?: selectedModule?.folderName?.ifBlank { null }
            ?: "Native"
        WseDialog(
            title = stringResource(R.string.settings_reset_dialog_title, activeModLabel),
            text = stringResource(R.string.settings_reset_dialog_text, activeModLabel),
            confirm = WseDialogAction(stringResource(R.string.common_reset)) {
                showResetDialog = false
                onResetRglConfig()
            },
            dismiss = WseDialogAction(stringResource(R.string.common_cancel)) { showResetDialog = false },
            onDismissRequest = { showResetDialog = false }
        )
    }
}

@Composable
private fun PerformanceSettingsSection(
    state: SettingsUiState,
    perf: PerformanceUiState,
    enabled: Boolean,
    pictureSharpen: Boolean,
    pictureFxaa: Boolean,
    onQualityPresetChange: (String) -> Unit,
    onFrameRateCapChange: (Int) -> Unit,
    onPresentModeChange: (String) -> Unit,
    onPictureSharpenChange: (Boolean) -> Unit,
    onPictureFxaaChange: (Boolean) -> Unit,
    onMaxTextureSizeChange: (Int) -> Unit,
    onThermalThrottlingChange: (Boolean) -> Unit,
    onLodBiasScalingChange: (Boolean) -> Unit,
    onBaseFontsChange: (Boolean) -> Unit,
    onUiAspectChange: (String) -> Unit,
    onUiScaleChange: (Int) -> Unit,
    onLanguageChange: (String) -> Unit
) {
    LauncherSectionHeader(title = stringResource(R.string.settings_section_performance_presets))
    LauncherGroupedCard {
        val presetIdx = LauncherDefaults.QUALITY_PRESET_KEYS
            .indexOf(perf.qualityPresetKey)
            .coerceAtLeast(0)
        val presetLabels = listOf(
            stringResource(R.string.settings_quality_low),
            stringResource(R.string.settings_quality_medium),
            stringResource(R.string.settings_quality_high),
            stringResource(R.string.settings_quality_very_high),
            stringResource(R.string.settings_quality_custom)
        )
        TileGridListItem(
            headline = stringResource(R.string.settings_quality_preset),
            supporting = stringResource(R.string.settings_quality_preset_supporting),
            options = presetLabels,
            selectedIndex = presetIdx,
            columns = 3,  // four cut "Very high" off on a phone held upright
            enabled = enabled,
            onSelected = { idx ->
                onQualityPresetChange(LauncherDefaults.QUALITY_PRESET_KEYS[idx])
            }
        )
        LauncherSectionDivider()

        // The game waits for the limit in its own file, which its in-game menu changes too.
        val capHz = when {
            !state.rglConfigReady -> perf.frameRateCapHz
            state.rglConfig.maxFramerate in 1..239 -> state.rglConfig.maxFramerate
            else -> 0  // `setFrameRateCap` writes 240 for no limit
        }
        val capIdx = state.frameRateValues
            .indexOf(capHz)  // none for a limit in between, set with the game's own slider
        val maxCapLabel = stringResource(R.string.settings_framerate_max)
        val compactCapLabels = state.frameRateValues.map { hz ->
            if (hz <= 0) maxCapLabel else "$hz"
        }
        val capReadout = if (capHz <= 0) {
            stringResource(R.string.settings_framerate_uncapped)
        } else {
            stringResource(R.string.common_fps_upper_value, capHz)
        }
        TileGridListItem(
            headline = stringResource(R.string.settings_framerate_cap),
            options = compactCapLabels,
            selectedIndex = capIdx,
            columns = compactCapLabels.size.coerceIn(1, 5),
            valueReadout = capReadout,
            enabled = enabled,
            onSelected = { idx ->
                onFrameRateCapChange(state.frameRateValues[idx])
            }
        )
        LauncherSectionDivider()

        SwitchListItem(
            headline = stringResource(R.string.settings_sharpen_title),
            supporting = stringResource(R.string.settings_sharpen_supporting),
            checked = pictureSharpen,
            enabled = enabled,
            onCheckedChange = onPictureSharpenChange
        )
        LauncherSectionDivider()

        SwitchListItem(
            headline = stringResource(R.string.settings_fxaa_title),
            checked = pictureFxaa,
            enabled = enabled,
            onCheckedChange = onPictureFxaaChange
        )
        LauncherSectionDivider()

        val texIdx = LauncherDefaults.TEXTURE_SIZE_VALUES
            .indexOf(perf.maxTextureSize)
            .coerceAtLeast(0)
        val noCapLabel = stringResource(R.string.settings_texture_no_cap)
        val textureLabels = LauncherDefaults.TEXTURE_SIZE_VALUES.map { v ->
            if (v <= 0) noCapLabel else "$v"
        }
        TileGridListItem(
            headline = stringResource(R.string.settings_texture_size_cap),
            supporting = stringResource(R.string.settings_texture_size_cap_supporting),
            options = textureLabels,
            selectedIndex = texIdx,
            columns = 3,
            enabled = enabled,
            onSelected = { idx ->
                onMaxTextureSizeChange(LauncherDefaults.TEXTURE_SIZE_VALUES[idx])
            }
        )
    }

    val stretchLabel = stringResource(R.string.settings_ui_aspect_stretch)
    val aspectDisplay = if (perf.uiAspectKey == "stretch") stretchLabel else perf.uiAspectKey
    ProgressiveDisclosureCard(
        title = stringResource(R.string.settings_display_language_title),
        subtitle = stringResource(
            R.string.settings_display_language_subtitle,
            aspectDisplay,
            perf.uiScalePercent,
            perf.language
        )
    ) {
        val aspectIdx = LauncherDefaults.UI_ASPECT_KEYS
            .indexOf(perf.uiAspectKey)
            .coerceAtLeast(0)
        val uiAspectLabels = listOf("4:3", "16:9", stretchLabel)
        SegmentedListItem(
            headline = stringResource(R.string.settings_ui_aspect),
            supporting = stringResource(R.string.settings_ui_aspect_supporting),
            options = uiAspectLabels,
            selectedIndex = aspectIdx,
            enabled = enabled,
            showSelectedIcon = true,
            onSelected = { idx ->
                onUiAspectChange(LauncherDefaults.UI_ASPECT_KEYS[idx])
            }
        )
        LauncherSectionDivider()
        SliderListItem(
            headline = stringResource(R.string.settings_ui_text_scale),
            persistedPercent = perf.uiScalePercent,
            minPercent = LauncherDefaults.UI_SCALE_MIN,
            maxPercent = LauncherDefaults.UI_SCALE_MAX,
            stepPercent = LauncherDefaults.SCALE_STEP,
            enabled = enabled,
            onCommitPercent = onUiScaleChange
        )
        LauncherSectionDivider()
        val context = LocalContext.current
        val currentAppLangTag = remember(context) { AppLanguage.getTag(context) }
        val systemDefaultLabel = stringResource(R.string.app_language_system)
        val appLangLabels = AppLanguage.OPTIONS.map { opt -> opt.nativeLabel ?: systemDefaultLabel }
        val appLangIdx = AppLanguage.OPTIONS.indexOfFirst { it.tag == currentAppLangTag }.coerceAtLeast(0)
        ExposedDropdownListItem(
            headline = stringResource(R.string.settings_app_language_title),
            options = appLangLabels,
            selectedIndex = appLangIdx,
            enabled = true,
            onSelected = { idx ->
                val nextTag = AppLanguage.OPTIONS[idx].tag
                if (nextTag != currentAppLangTag) {
                    AppLanguage.setTag(context, nextTag)
                    context.findActivity()?.recreate()
                }
            },
            supporting = stringResource(R.string.settings_app_language_supporting)
        )
        LauncherSectionDivider()
        val langOptions = state.languageOptions.ifEmpty { listOf("en") }
        val langIdx = langOptions.indexOf(perf.language).coerceAtLeast(0)
        ExposedDropdownListItem(
            headline = stringResource(R.string.settings_game_language),
            options = langOptions.map(::gameLanguageLabel),
            selectedIndex = langIdx,
            enabled = enabled,
            onSelected = { idx ->
                onLanguageChange(langOptions[idx])
            },
            supporting = if (perf.language in state.partialLanguages) {
                stringResource(R.string.settings_game_language_partial, perf.language)
            } else {
                stringResource(R.string.settings_game_language_supporting)
            }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_base_fonts),
            supporting = stringResource(R.string.settings_base_fonts_supporting),
            checked = perf.baseFontsEnabled,
            enabled = enabled,
            onCheckedChange = onBaseFontsChange
        )
    }

    ProgressiveDisclosureCard(
        title = stringResource(R.string.settings_adv_presentation_title),
        subtitle = stringResource(R.string.settings_adv_presentation_subtitle)
    ) {
        val modeIdx = state.presentModeKeys
            .indexOf(perf.presentModeKey)
            .coerceAtLeast(0)
        val presentModeLabels = state.presentModeKeys.map { key ->
            when (key) {
                "fifo" -> stringResource(R.string.settings_present_fifo)
                "mailbox" -> stringResource(R.string.settings_present_mailbox)
                "immediate" -> stringResource(R.string.settings_present_immediate)
                "fifo_relaxed" -> stringResource(R.string.settings_present_fifo_relaxed)
                else -> key
            }
        }
        ExposedDropdownListItem(
            headline = stringResource(R.string.settings_present_mode),
            options = presentModeLabels,
            selectedIndex = modeIdx,
            enabled = enabled,
            onSelected = { idx ->
                onPresentModeChange(state.presentModeKeys[idx])
            }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_thermal_throttling),
            supporting = stringResource(R.string.settings_thermal_throttling_supporting),
            checked = perf.thermalThrottlingEnabled,
            enabled = enabled,
            onCheckedChange = onThermalThrottlingChange
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_lod_bias_scaling),
            checked = perf.lodBiasScalingEnabled,
            enabled = enabled,
            onCheckedChange = onLodBiasScalingChange
        )
    }
}

@Composable
private fun RglGraphicsSettingsSection(
    rgl: RglConfigState,
    onUpdate: ((RglConfigState) -> RglConfigState) -> Unit
) {
    val context = LocalContext.current
    LauncherSectionHeader(title = stringResource(R.string.settings_section_picture))
    LauncherGroupedCard {
        SwitchListItem(
            headline = stringResource(R.string.settings_shadows),
            supporting = stringResource(R.string.settings_shadows_supporting),
            checked = rgl.shadows,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(shadows = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_character_shadows),
            checked = rgl.characterShadows,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(characterShadows = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_particles),
            supporting = stringResource(R.string.settings_particles_supporting),
            checked = rgl.particles,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(particles = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_water_waves),
            checked = rgl.waterWaves,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(waterWaves = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_character_detail),
            persistedValue = rgl.characterDetail,
            minValue = 0f,
            maxValue = 1f,
            step = 0.05f,
            enabled = true,
            formatValue = { "${(it * 100f).roundToInt()}%" },
            onCommitValue = { v -> onUpdate { it.copy(characterDetail = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_tree_detail_distance),
            supporting = stringResource(R.string.settings_tree_detail_distance_supporting),
            persistedValue = rgl.floraDegradeDistance,
            minValue = 20f,
            maxValue = 300f,
            step = 5f,
            enabled = true,
            formatValue = { context.getString(R.string.settings_meters_value, it.roundToInt()) },
            onCommitValue = { v -> onUpdate { it.copy(floraDegradeDistance = v) } }
        )
    }

    ProgressiveDisclosureCard(
        title = stringResource(R.string.settings_adv_rendering_title),
        subtitle = stringResource(R.string.settings_adv_rendering_subtitle)
    ) {
        FloatSliderListItem(
            headline = stringResource(R.string.settings_gamma),
            persistedValue = rgl.gamma,
            minValue = 1.0f,
            maxValue = 3.0f,
            step = 0.05f,
            enabled = true,
            formatValue = { String.format(Locale.US, "%.2f", it) },
            onCommitValue = { v -> onUpdate { it.copy(gamma = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_on_demand_textures),
            supporting = stringResource(R.string.settings_on_demand_textures_supporting),
            checked = rgl.useOnDemandTextures,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(useOnDemandTextures = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_instancing),
            supporting = stringResource(R.string.settings_instancing_supporting),
            checked = rgl.useInstancing,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(useInstancing = v) } }
        )
        LauncherSectionDivider()
        IntSliderListItem(
            headline = stringResource(R.string.settings_game_framerate_limit),
            supporting = stringResource(R.string.settings_game_framerate_limit_supporting),
            persistedValue = rgl.maxFramerate.coerceIn(30, 240),
            minValue = 30,
            maxValue = 240,
            step = 10,
            enabled = true,
            formatValue = { context.getString(R.string.common_fps_upper_value, it) },
            onCommitValue = { v -> onUpdate { it.copy(maxFramerate = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_vsync),
            checked = rgl.forceVsync,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(forceVsync = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_show_game_framerate),
            checked = rgl.showFramerate,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showFramerate = v) } }
        )
    }
}

@Composable
private fun RglBattleSettingsSection(
    rgl: RglConfigState,
    selectedModule: ModuleChoice?,
    onUpdate: ((RglConfigState) -> RglConfigState) -> Unit
) {
    val context = LocalContext.current
    val moduleRange = selectedModule?.battleSizeRange
    val moduleName = selectedModule?.displayName?.ifBlank { null } ?: selectedModule?.folderName
    val bounds = rgl.battleSizeTroopBounds(moduleRange)
    val currentTroops = rgl.battleSizeTroops(moduleRange).coerceIn(bounds.first, bounds.last)
    LauncherSectionHeader(title = stringResource(R.string.settings_section_battle_size))
    LauncherGroupedCard {
        IntSliderListItem(
            headline = stringResource(R.string.settings_battle_size),
            supporting = if (moduleName != null) {
                stringResource(R.string.settings_battle_size_module_range, moduleName, bounds.first, bounds.last)
            } else {
                stringResource(R.string.settings_battle_size_generic_range, bounds.first, bounds.last)
            },
            persistedValue = currentTroops,
            minValue = bounds.first,
            maxValue = bounds.last,
            step = 1,
            enabled = bounds.last > bounds.first,
            formatValue = { v -> context.getString(R.string.settings_soldiers_value, v) },
            onCommitValue = { troops -> onUpdate { it.withBattleSizeTroops(troops, moduleRange) } }
        )
    }

    val combatSpeedLabels = listOf(
        stringResource(R.string.settings_combat_speed_slowest),
        stringResource(R.string.settings_combat_speed_slower),
        stringResource(R.string.settings_combat_speed_normal),
        stringResource(R.string.settings_combat_speed_faster),
        stringResource(R.string.settings_combat_speed_fastest)
    )
    val damageLabels = listOf("1/4", "1/2", stringResource(R.string.settings_damage_full))
    val aiLevelLabels = listOf(
        stringResource(R.string.settings_ai_good),
        stringResource(R.string.settings_ai_average),
        stringResource(R.string.settings_ai_poor)
    )

    LauncherSectionHeader(title = stringResource(R.string.settings_section_battle_difficulty))
    LauncherGroupedCard {
        SwitchListItem(
            headline = stringResource(R.string.settings_blood),
            checked = rgl.enableBlood,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(enableBlood = v) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_combat_speed),
            options = combatSpeedLabels,
            selectedIndex = rgl.combatSpeed.coerceIn(0, 4),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(combatSpeed = idx) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_damage_to_you),
            options = damageLabels,
            selectedIndex = RglConfigOptions.nearestIndex(RglConfigOptions.DAMAGE_VALUES, rgl.damageToPlayer),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(damageToPlayer = RglConfigOptions.DAMAGE_VALUES[idx]) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_damage_to_troops),
            options = damageLabels,
            selectedIndex = RglConfigOptions.nearestIndex(RglConfigOptions.DAMAGE_VALUES, rgl.damageToFriends),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(damageToFriends = RglConfigOptions.DAMAGE_VALUES[idx]) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_battle_ai),
            options = aiLevelLabels,
            selectedIndex = rgl.reduceCombatAi.coerceIn(0, 2),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(reduceCombatAi = idx) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_look_at_head),
            supporting = stringResource(R.string.settings_look_at_head_supporting),
            checked = rgl.lookAtHead,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(lookAtHead = v) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_campaign_ai),
            options = aiLevelLabels,
            selectedIndex = rgl.reduceCampaignAi.coerceIn(0, 2),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(reduceCampaignAi = idx) } }
        )
    }
}

@Composable
private fun RglGameplaySettingsSection(
    rgl: RglConfigState,
    onUpdate: ((RglConfigState) -> RglConfigState) -> Unit
) {
    val attackControlLabels = listOf(
        stringResource(R.string.settings_ctrl_mouse_movement),
        stringResource(R.string.settings_ctrl_inverse_mouse),
        stringResource(R.string.settings_ctrl_relative_enemy),
        stringResource(R.string.settings_ctrl_movement_keys)
    )
    val defendControlLabels = listOf(
        stringResource(R.string.settings_ctrl_automatic),
        stringResource(R.string.settings_ctrl_mouse_movement),
        stringResource(R.string.settings_ctrl_inverse_mouse),
        stringResource(R.string.settings_ctrl_movement_keys)
    )
    val lanceControlLabels = listOf(
        stringResource(R.string.settings_ctrl_automatic),
        stringResource(R.string.settings_lance_manual_easy),
        stringResource(R.string.settings_lance_manual_hard)
    )
    val horseCameraLabels = listOf(
        stringResource(R.string.settings_horse_camera_never),
        stringResource(R.string.settings_horse_camera_on_horse),
        stringResource(R.string.settings_horse_camera_always)
    )
    LauncherSectionHeader(title = stringResource(R.string.settings_section_combat_controls))
    LauncherGroupedCard {
        ExposedDropdownListItem(
            headline = stringResource(R.string.settings_attack_direction),
            options = attackControlLabels,
            selectedIndex = rgl.attackDirectionControl.coerceIn(0, 3),
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(attackDirectionControl = idx) } }
        )
        LauncherSectionDivider()
        ExposedDropdownListItem(
            headline = stringResource(R.string.settings_block_direction),
            options = defendControlLabels,
            selectedIndex = rgl.defendDirectionControl.coerceIn(0, 3),
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(defendDirectionControl = idx) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_lance_control),
            options = lanceControlLabels,
            selectedIndex = rgl.lanceControl.coerceIn(0, 2),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(lanceControl = idx) } }
        )
        LauncherSectionDivider()
        TileGridListItem(
            headline = stringResource(R.string.settings_turn_camera_horse),
            options = horseCameraLabels,
            selectedIndex = rgl.horseCameraMode.coerceIn(0, 2),
            columns = 3,
            enabled = true,
            onSelected = { idx -> onUpdate { it.copy(horseCameraMode = idx) } }
        )
    }

    ProgressiveDisclosureCard(
        title = stringResource(R.string.settings_hud_messages_title),
        subtitle = stringResource(R.string.settings_hud_messages_subtitle)
    ) {
        SwitchListItem(
            headline = stringResource(R.string.settings_crosshair),
            checked = rgl.showCrosshair,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showCrosshair = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_aiming_reticle),
            checked = rgl.showReticle,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showReticle = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_attack_direction_arrow),
            checked = rgl.showAttackDirection,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showAttackDirection = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_damage_messages),
            checked = rgl.showDamage,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showDamage = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_shot_difficulty_messages),
            checked = rgl.showShotDifficulty,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showShotDifficulty = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_casualty_messages),
            checked = rgl.showCasualties,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showCasualties = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_experience_messages),
            checked = rgl.showExperienceGain,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showExperienceGain = v) } }
        )
    }
}

@Composable
private fun AudioInputSettingsSection(
    state: SettingsUiState,
    perf: PerformanceUiState,
    rgl: RglConfigState,
    perfEnabled: Boolean,
    onGyroAimChange: (Boolean) -> Unit,
    onPinchZoomChange: (Boolean) -> Unit,
    onUpdateRgl: ((RglConfigState) -> RglConfigState) -> Unit,
    onOpenControlsEditor: (() -> Unit)? = null
) {
    LauncherSectionHeader(title = stringResource(R.string.settings_section_audio))
    LauncherGroupedCard {
        SwitchListItem(
            headline = stringResource(R.string.settings_music),
            checked = rgl.music,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(music = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_music_volume),
            persistedValue = rgl.musicVolume,
            minValue = 0f,
            maxValue = 1f,
            step = 0.05f,
            enabled = rgl.music,
            formatValue = { "${(it * 100f).roundToInt()}%" },
            onCommitValue = { v -> onUpdateRgl { it.copy(musicVolume = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_sound_effects),
            checked = rgl.sound,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(sound = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_sound_effects_volume),
            persistedValue = rgl.soundVolume,
            minValue = 0f,
            maxValue = 1f,
            step = 0.05f,
            enabled = rgl.sound,
            formatValue = { "${(it * 100f).roundToInt()}%" },
            onCommitValue = { v -> onUpdateRgl { it.copy(soundVolume = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_same_pitch),
            supporting = stringResource(R.string.settings_same_pitch_supporting),
            checked = rgl.disableFrequencyVariation,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(disableFrequencyVariation = v) } }
        )
    }

    LauncherSectionHeader(title = stringResource(R.string.settings_section_touch_sensors))
    LauncherGroupedCard {
        if (onOpenControlsEditor != null) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 12.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                WseSecondaryButton(
                    text = stringResource(R.string.settings_open_controls_editor),
                    onClick = onOpenControlsEditor,
                    modifier = Modifier.fillMaxWidth()
                )
            }
            LauncherSectionDivider()
        }
        SwitchListItem(
            headline = stringResource(R.string.settings_gyro_aim_mission),
            supporting = if (state.hasPhoneGyro) {
                stringResource(R.string.settings_gyro_aim_phone_supporting)
            } else {
                stringResource(R.string.settings_gyro_aim_no_phone_supporting)
            },
            checked = perf.gyroAimEnabled,
            enabled = perfEnabled,
            onCheckedChange = onGyroAimChange
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_pinch_zoom_map),
            checked = perf.pinchZoomEnabled,
            enabled = perfEnabled,
            onCheckedChange = onPinchZoomChange
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_gamepad_vibration),
            checked = rgl.enableGamepadVibration,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(enableGamepadVibration = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_look_sensitivity),
            persistedValue = rgl.mouseSensitivity,
            minValue = 0.05f,
            maxValue = 3.0f,
            step = 0.05f,
            enabled = true,
            formatValue = { String.format(Locale.US, "%.2f", it) },
            onCommitValue = { v -> onUpdateRgl { it.copy(mouseSensitivity = v) } }
        )
        LauncherSectionDivider()
        FloatSliderListItem(
            headline = stringResource(R.string.settings_up_down_look_speed),
            persistedValue = rgl.mouseYScale,
            minValue = 0.25f,
            maxValue = 4.0f,
            step = 0.05f,
            enabled = true,
            formatValue = { String.format(Locale.US, "%.2fx", it) },
            onCommitValue = { v -> onUpdateRgl { it.copy(mouseYScale = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_invert_up_down_look),
            checked = rgl.invertMouseY,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(invertMouseY = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_framerate_independent_camera),
            checked = rgl.frameRateIndependentCamera,
            enabled = true,
            onCheckedChange = { v -> onUpdateRgl { it.copy(frameRateIndependentCamera = v) } }
        )
    }
}

@Composable
private fun RglSystemSettingsSection(
    state: SettingsUiState,
    rgl: RglConfigState,
    onUpdate: ((RglConfigState) -> RglConfigState) -> Unit,
    onRequestReset: () -> Unit
) {
    val colors = LocalWseColors.current
    LauncherSectionHeader(title = stringResource(R.string.settings_section_cheats))
    LauncherGroupedCard {
        SwitchListItem(
            headline = stringResource(R.string.settings_section_cheats),
            supporting = stringResource(R.string.settings_cheats_supporting),
            checked = rgl.cheatMode,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(cheatMode = v) } }
        )
    }

    ProgressiveDisclosureCard(
        title = stringResource(R.string.settings_dev_config_title),
        subtitle = if (state.rglConfigReady) {
            stringResource(R.string.settings_dev_config_subtitle_keys, rgl.ini.keyCount)
        } else {
            stringResource(R.string.settings_dev_config_subtitle_default)
        }
    ) {
        SwitchListItem(
            headline = stringResource(R.string.settings_edit_mode),
            supporting = stringResource(R.string.settings_edit_mode_supporting),
            checked = rgl.enableEditMode,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(enableEditMode = v) } }
        )
        LauncherSectionDivider()
        SwitchListItem(
            headline = stringResource(R.string.settings_rendering_diagnostics),
            supporting = stringResource(R.string.settings_rendering_diagnostics_supporting),
            checked = rgl.showRenderStats,
            enabled = true,
            onCheckedChange = { v -> onUpdate { it.copy(showRenderStats = v) } }
        )
        LauncherSectionDivider()
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            WseKeyValueGrid(
                items = listOf(
                    WseMetricItem(
                        label = stringResource(R.string.settings_metric_module_config),
                        value = if (state.rglConfigReady) {
                            stringResource(R.string.settings_metric_saved)
                        } else {
                            stringResource(R.string.settings_metric_first_start)
                        },
                        accentValue = state.rglConfigReady
                    ),
                    WseMetricItem(
                        label = stringResource(R.string.settings_metric_settings),
                        value = if (rgl.ini.keyCount > 0) {
                            stringResource(R.string.settings_metric_keys_in_file, rgl.ini.keyCount)
                        } else {
                            stringResource(R.string.settings_metric_none_yet)
                        }
                    )
                ),
                columns = 2
            )
            Text(
                text = state.rglConfigPath,
                style = MaterialTheme.typography.bodySmall.copy(fontFamily = FontFamily.Monospace),
                color = colors.onSurfaceVariant
            )
            WseSecondaryButton(
                text = stringResource(R.string.settings_reset_module_button),
                onClick = onRequestReset,
                modifier = Modifier.fillMaxWidth()
            )
        }
    }
}

@Composable
internal fun ProgressiveDisclosureCard(
    title: String,
    subtitle: String? = null,
    initiallyExpanded: Boolean = false,
    content: @Composable () -> Unit
) {
    val colors = LocalWseColors.current
    var expanded by rememberSaveable(title) { mutableStateOf(initiallyExpanded) }
    LauncherGroupedCard {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .wseFocusRing()
                .clickable { expanded = !expanded }
                .padding(horizontal = 16.dp, vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween
        ) {
            Column(
                modifier = Modifier.weight(1f).padding(end = 12.dp),
                verticalArrangement = Arrangement.spacedBy(2.dp)
            ) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.titleSmall,
                    color = colors.onSurface
                )
                if (!subtitle.isNullOrBlank()) {
                    Text(
                        text = subtitle,
                        style = MaterialTheme.typography.bodySmall,
                        color = colors.onSurfaceVariant
                    )
                }
            }
            Text(
                text = if (expanded) {
                    stringResource(R.string.common_hide_chevron)
                } else {
                    stringResource(R.string.common_show_chevron)
                },
                style = MaterialTheme.typography.labelMedium,
                color = colors.accent
            )
        }
        AnimatedVisibility(visible = expanded) {
            Column(modifier = Modifier.fillMaxWidth()) {
                LauncherSectionDivider()
                content()
            }
        }
    }
}

private fun previewSettingsState(): SettingsUiState = SettingsUiState(
    performance = PerformanceUiState(
        qualityPresetKey = "medium",
        frameRateCapHz = 60,
        presentModeKey = "fifo",
        maxTextureSize = 1024,
        thermalThrottlingEnabled = true,
        lodBiasScalingEnabled = true,
        uiAspectKey = "4:3",
        uiScalePercent = 100,
        gyroAimEnabled = false,
        pinchZoomEnabled = true,
        language = "en"
    ),
    isLoaded = true,
    languageOptions = listOf("en", "de", "fr", "pl"),
    hasPhoneGyro = true,
    rglConfig = RglConfigState(),
    rglConfigReady = true
)

@Preview(name = "Settings Performance Dark", showBackground = true, widthDp = 412, heightDp = 1280)
@Composable
private fun PreviewSettingsDark() {
    Wse2Theme(darkTheme = true, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            SettingsScreen(
                state = previewSettingsState(),
                onQualityPresetChange = {},
                onFrameRateCapChange = {},
                onPresentModeChange = {},
                onMaxTextureSizeChange = {},
                onThermalThrottlingChange = {},
                onLodBiasScalingChange = {},
                onBaseFontsChange = {},
                onUiAspectChange = {},
                onUiScaleChange = {},
                onGyroAimChange = {},
                onPinchZoomChange = {},
                onLanguageChange = {}
            )
        }
    }
}

@Preview(name = "Settings Graphics rgl_config", showBackground = true, widthDp = 412, heightDp = 1280)
@Composable
private fun PreviewSettingsRglGraphics() {
    Wse2Theme(darkTheme = true, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            SettingsScreen(
                state = previewSettingsState(),
                onQualityPresetChange = {},
                onFrameRateCapChange = {},
                onPresentModeChange = {},
                onMaxTextureSizeChange = {},
                onThermalThrottlingChange = {},
                onLodBiasScalingChange = {},
                onBaseFontsChange = {},
                onUiAspectChange = {},
                onUiScaleChange = {},
                onGyroAimChange = {},
                onPinchZoomChange = {},
                onLanguageChange = {},
                initialCategory = SettingsCategory.GRAPHICS
            )
        }
    }
}

/** A folder of the game's `languages/`, by the language's own name. Its codes are not all standard ones. */
internal fun gameLanguageLabel(code: String): String {
    val name = when (code.lowercase()) {
        "en" -> "English"
        "de" -> "Deutsch"
        "es" -> "Español"
        "fr" -> "Français"
        "it" -> "Italiano"
        "pt", "br" -> "Português"
        "pl" -> "Polski"
        "cz", "cs" -> "Čeština"
        "hu" -> "Magyar"
        "tr" -> "Türkçe"
        "ru" -> "Русский"
        "uk", "ua" -> "Українська"
        "ja", "jp" -> "日本語"
        "ko", "kr" -> "한국어"
        "cns" -> "简体中文"
        "cnt" -> "繁體中文"
        else -> return code
    }
    return "$name ($code)"
}
