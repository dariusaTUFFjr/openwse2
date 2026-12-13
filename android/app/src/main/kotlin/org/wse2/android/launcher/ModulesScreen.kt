@file:OptIn(androidx.compose.animation.ExperimentalSharedTransitionApi::class)

package org.wse2.android.launcher

import androidx.compose.animation.AnimatedVisibilityScope
import androidx.compose.animation.ExperimentalSharedTransitionApi
import androidx.compose.animation.SharedTransitionScope
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.grid.GridCells
import androidx.compose.foundation.lazy.grid.GridItemSpan
import androidx.compose.foundation.lazy.grid.LazyVerticalGrid
import androidx.compose.foundation.lazy.grid.itemsIndexed
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.tooling.preview.Preview
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import org.wse2.android.R
import org.wse2.android.launcher.art.ModuleArt
import org.wse2.android.launcher.theme.LocalWseColors
import org.wse2.android.launcher.theme.Wse2Theme
import org.wse2.android.launcher.theme.wseBackdrop
import org.wse2.android.launcher.ui.WseBannerCard
import org.wse2.android.launcher.ui.WseKeyValueGrid
import org.wse2.android.launcher.ui.WseMetricItem
import org.wse2.android.launcher.ui.WsePrimaryButton
import org.wse2.android.launcher.ui.WseScreenHeader
import org.wse2.android.launcher.ui.WseSecondaryButton
import org.wse2.android.launcher.ui.WseStatusChip
import org.wse2.android.launcher.ui.WseStatusDot
import org.wse2.android.launcher.ui.WseStatusTone
import org.wse2.android.launcher.ui.WseTextButton
import org.wse2.android.launcher.ui.rememberWseAnimationsEnabled
import org.wse2.android.launcher.ui.wseStaggeredEntrance

@OptIn(ExperimentalSharedTransitionApi::class)
@Composable
fun ModulesScreen(
    state: ModulesUiState,
    installFolder: InstallFolderState,
    scanState: ScanState,
    moduleArt: Map<String, ModuleArt>,
    onChooseFolder: () -> Unit,
    onRescan: () -> Unit,
    onCancelScan: () -> Unit,
    onSelectModule: (Int) -> Unit,
    onShowMissingFiles: (ModuleChoice, List<String>) -> Unit,
    modifier: Modifier = Modifier,
    onPlay: () -> Unit = {},
    topContentPadding: Dp = 0.dp,
    sharedTransitionScope: SharedTransitionScope? = null,
    animatedVisibilityScope: AnimatedVisibilityScope? = null
) {
    val colors = LocalWseColors.current
    val hasFolder = installFolder.treeUri != null ||
        !installFolder.displayName.isNullOrBlank()
    val folderLabel = installFolder.displayName?.takeIf { it.isNotBlank() }

    // Reveals the Modules grid cards once per screen entry (staggered), matching HomeScreen.
    val revealedKeys = remember { mutableSetOf<Any>() }
    val animationsEnabled = rememberWseAnimationsEnabled()

    LazyVerticalGrid(
        columns = GridCells.Adaptive(180.dp),
        modifier = modifier.fillMaxSize(),
        contentPadding = PaddingValues(
            start = 16.dp,
            end = 16.dp,
            top = topContentPadding + 16.dp,
            bottom = 24.dp
        ),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        item(key = "modules-header", span = { GridItemSpan(maxLineSpan) }) {
            Column(
                modifier = Modifier.wseStaggeredEntrance(
                    key = "modules-header",
                    order = 0,
                    revealedKeys = revealedKeys,
                    animationsEnabled = animationsEnabled
                ),
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                WseScreenHeader(
                    title = stringResource(R.string.tab_modules),
                    trailing = if (state.modules.isNotEmpty()) {
                        {
                            Text(
                                text = stringResource(R.string.modules_installed_count, state.modules.size),
                                style = MaterialTheme.typography.bodySmall.copy(
                                    fontWeight = FontWeight.SemiBold
                                ),
                                color = colors.onSurfaceVariant
                            )
                        }
                    } else {
                        null
                    }
                )

                LauncherGroupedCard {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = 14.dp, vertical = 12.dp),
                        verticalArrangement = Arrangement.spacedBy(10.dp)
                    ) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp)
                        ) {
                            Column(
                                modifier = Modifier.weight(1f),
                                verticalArrangement = Arrangement.spacedBy(1.dp)
                            ) {
                                Text(
                                    text = stringResource(R.string.modules_install_folder),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = colors.onSurfaceVariant
                                )
                                Text(
                                    text = folderLabel ?: stringResource(R.string.modules_no_folder_selected),
                                    style = MaterialTheme.typography.bodyMedium.copy(
                                        fontWeight = FontWeight.SemiBold
                                    ),
                                    color = colors.onSurface,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis
                                )
                            }
                            WseTextButton(
                                text = stringResource(R.string.common_change),
                                onClick = onChooseFolder,
                                enabled = !scanState.inProgress
                            )
                            WseSecondaryButton(
                                text = stringResource(R.string.common_rescan),
                                onClick = onRescan,
                                enabled = hasFolder && !scanState.inProgress
                            )
                        }

                        if (scanState.inProgress) {
                            val label = scanState.folderLabel?.takeIf { it.isNotBlank() }
                                ?: stringResource(R.string.common_folder_generic)
                            LinearProgressIndicator(
                                color = colors.accent,
                                trackColor = colors.surfaceContainerHigh,
                                modifier = Modifier.fillMaxWidth()
                            )
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically
                            ) {
                                CircularProgressIndicator(
                                    color = colors.accent,
                                    trackColor = colors.surfaceContainerHigh,
                                    modifier = Modifier.size(16.dp),
                                    strokeWidth = 2.dp
                                )
                                Spacer(Modifier.width(10.dp))
                                Text(
                                    text = stringResource(R.string.modules_scanning_short, label),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = colors.onSurfaceVariant,
                                    modifier = Modifier.weight(1f)
                                )
                                WseTextButton(
                                    text = stringResource(R.string.common_cancel),
                                    onClick = onCancelScan
                                )
                            }
                        }
                    }
                }
            }
        }

        if (scanState.inProgress) {
            item(key = "modules-scanning", span = { GridItemSpan(maxLineSpan) }) {
                val label = scanState.folderLabel?.takeIf { it.isNotBlank() }
                    ?: stringResource(R.string.common_folder_generic)
                LauncherGroupedCard(
                    modifier = Modifier.wseStaggeredEntrance(
                        key = "modules-scanning",
                        order = 1,
                        revealedKeys = revealedKeys,
                        animationsEnabled = animationsEnabled
                    )
                ) {
                    Text(
                        text = stringResource(R.string.modules_scanning_detail, label),
                        style = MaterialTheme.typography.bodyMedium,
                        color = colors.onSurfaceVariant,
                        modifier = Modifier.padding(16.dp)
                    )
                }
            }
        } else if (state.modules.isEmpty()) {
            item(key = "modules-empty", span = { GridItemSpan(maxLineSpan) }) {
                LauncherGroupedCard(
                    modifier = Modifier.wseStaggeredEntrance(
                        key = "modules-empty",
                        order = 1,
                        revealedKeys = revealedKeys,
                        animationsEnabled = animationsEnabled
                    )
                ) {
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(20.dp),
                        verticalArrangement = Arrangement.spacedBy(12.dp)
                    ) {
                        Text(
                            text = if (hasFolder) {
                                stringResource(R.string.modules_empty_title_with_folder)
                            } else {
                                stringResource(R.string.modules_empty_title_no_folder)
                            },
                            style = MaterialTheme.typography.headlineSmall,
                            color = colors.onSurface
                        )
                        Text(
                            text = state.emptyMessage.ifBlank { stringResource(R.string.modules_empty_default) },
                            style = MaterialTheme.typography.bodyMedium,
                            color = colors.onSurfaceVariant
                        )
                        WsePrimaryButton(
                            text = stringResource(R.string.common_choose_folder),
                            onClick = onChooseFolder
                        )
                    }
                }
            }
        } else {
            itemsIndexed(
                items = state.modules,
                key = { index, mod -> "${mod.modulePath}|$index" }
            ) { index, mod ->
                val isSelected = index == state.selectedIndex
                val status = state.installStatuses[mod.modulePath]
                val art = moduleArt[mod.modulePath]
                val sharedArtModifier = if (
                    sharedTransitionScope != null && animatedVisibilityScope != null
                ) {
                    with(sharedTransitionScope) {
                        Modifier.sharedElement(
                            rememberSharedContentState(key = "module-art-${mod.modulePath}"),
                            animatedVisibilityScope
                        )
                    }
                } else {
                    Modifier
                }

                ModuleGridCard(
                    module = mod,
                    art = art,
                    status = status,
                    selected = isSelected,
                    artModifier = sharedArtModifier,
                    onClick = { onSelectModule(index) },
                    onShowMissingFiles = {
                        if (status?.state == InstallCheckState.MISSING) {
                            onShowMissingFiles(mod, status.missingFiles)
                        }
                    },
                    modifier = Modifier.wseStaggeredEntrance(
                        key = "mod-${mod.modulePath}|$index",
                        order = index + 1,
                        revealedKeys = revealedKeys,
                        animationsEnabled = animationsEnabled
                    )
                )
            }

            val selectedMod = state.selectedModule
            if (selectedMod != null) {
                item(key = "modules-details", span = { GridItemSpan(maxLineSpan) }) {
                    val scriptsLabel = if (selectedMod.hasScriptsTxt) {
                        stringResource(R.string.modules_scripts_present)
                    } else {
                        stringResource(R.string.modules_scripts_missing)
                    }
                    val st = state.installStatuses[selectedMod.modulePath]
                    val installLabel = when (st) {
                        null -> stringResource(R.string.common_checking)
                        else -> when (st.state) {
                            InstallCheckState.CHECKING -> stringResource(R.string.common_checking)
                            InstallCheckState.READY -> stringResource(R.string.common_ready)
                            InstallCheckState.MISSING -> if (st.missingFiles.isNotEmpty()) {
                                stringResource(R.string.modules_install_files_missing, st.missingFiles.size)
                            } else {
                                stringResource(R.string.modules_install_check_failed)
                            }
                        }
                    }
                    Column(
                        modifier = Modifier.wseStaggeredEntrance(
                            key = "modules-details",
                            order = (state.modules.size + 1).coerceAtMost(8),
                            revealedKeys = revealedKeys,
                            animationsEnabled = animationsEnabled
                        ),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        LauncherSectionHeader(
                            title = stringResource(R.string.modules_selected_section),
                            badge = selectedMod.displayName.ifBlank { selectedMod.folderName }
                        )
                        LauncherGroupedCard {
                            Column(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .padding(16.dp),
                                verticalArrangement = Arrangement.spacedBy(14.dp)
                            ) {
                                WseKeyValueGrid(
                                    items = listOf(
                                        WseMetricItem(stringResource(R.string.modules_metric_path), selectedMod.modulePath),
                                        WseMetricItem(
                                            stringResource(R.string.modules_metric_install_check),
                                            installLabel,
                                            accentValue = st?.state == InstallCheckState.READY
                                        ),
                                        WseMetricItem("scripts.txt", scriptsLabel),
                                        WseMetricItem(
                                            stringResource(R.string.modules_metric_brf_resources),
                                            stringResource(
                                                R.string.modules_brf_resources_value,
                                                selectedMod.loadResourceCount,
                                                selectedMod.loadModResourceCount
                                            )
                                        )
                                    ),
                                    columns = 2
                                )
                                if (st?.state == InstallCheckState.MISSING) {
                                    WseSecondaryButton(
                                        text = stringResource(R.string.modules_view_missing_files),
                                        onClick = { onShowMissingFiles(selectedMod, st.missingFiles) },
                                        modifier = Modifier.fillMaxWidth()
                                    )
                                } else {
                                    WsePrimaryButton(
                                        text = stringResource(
                                            R.string.modules_play_module,
                                            selectedMod.displayName.ifBlank { selectedMod.folderName }
                                        ),
                                        onClick = onPlay,
                                        enabled = st?.state == InstallCheckState.READY,
                                        modifier = Modifier.fillMaxWidth()
                                    )
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ModuleGridCard(
    module: ModuleChoice,
    art: ModuleArt?,
    status: ModuleInstallStatus?,
    selected: Boolean,
    artModifier: Modifier,
    onClick: () -> Unit,
    onShowMissingFiles: () -> Unit,
    modifier: Modifier = Modifier
) {
    val displayTitle = module.displayName.ifBlank { module.folderName }
    val isMissing = status?.state == InstallCheckState.MISSING
    val missingLabel = if (isMissing) {
        val count = status?.missingFiles?.size ?: 0
        when {
            count == 1 -> stringResource(R.string.common_missing_file_one)
            count > 1 -> stringResource(R.string.common_missing_files_many, count)
            else -> stringResource(R.string.common_missing_files_generic)
        }
    } else {
        null
    }

    WseBannerCard(
        art = art?.bitmap,
        fallbackSeed = displayTitle,
        title = displayTitle,
        subtitle = module.folderName,
        chip = {
            if (isMissing && missingLabel != null) {
                WseStatusChip(
                    text = missingLabel,
                    tone = WseStatusTone.Error,
                    onClick = onShowMissingFiles
                )
            } else if (status?.state == InstallCheckState.READY) {
                WseStatusDot(
                    text = stringResource(R.string.common_ready),
                    tone = WseStatusTone.Ready
                )
            } else {
                WseStatusDot(
                    text = stringResource(R.string.common_checking),
                    tone = WseStatusTone.Neutral
                )
            }
        },
        selected = selected,
        onClick = onClick,
        modifier = modifier,
        artModifier = artModifier
    )
}

private fun previewModulesState(): ModulesUiState {
    val modules = listOf(
        ModuleChoice(
            folderName = "Native",
            modulePath = "Modules/Native",
            displayName = "Native",
            hasScriptsTxt = true,
            loadResourceCount = 221,
            loadModResourceCount = 0
        ),
        ModuleChoice(
            folderName = "Prophesy_of_Pendor",
            modulePath = "Modules/Prophesy_of_Pendor",
            displayName = "Prophesy of Pendor",
            hasScriptsTxt = true,
            loadResourceCount = 221,
            loadModResourceCount = 64
        ),
        ModuleChoice(
            folderName = "Broken_Mod",
            modulePath = "Modules/Broken_Mod",
            displayName = "Broken Mod",
            hasScriptsTxt = false,
            loadResourceCount = 221,
            loadModResourceCount = 12
        )
    )
    return ModulesUiState(
        modules = modules,
        selectedIndex = 0,
        installStatuses = mapOf(
            "Modules/Native" to ModuleInstallStatus(InstallCheckState.READY),
            "Modules/Prophesy_of_Pendor" to ModuleInstallStatus(InstallCheckState.CHECKING),
            "Modules/Broken_Mod" to ModuleInstallStatus(
                state = InstallCheckState.MISSING,
                missingFiles = listOf("Modules/Broken_Mod/scripts.txt", "CommonRes/")
            )
        )
    )
}

@Preview(name = "Modules Dark", showBackground = true, widthDp = 412, heightDp = 844)
@Composable
private fun PreviewModulesDark() {
    Wse2Theme(darkTheme = true, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            ModulesScreen(
                state = previewModulesState(),
                installFolder = InstallFolderState(displayName = "Mount & Blade - Warband"),
                scanState = ScanState(),
                moduleArt = emptyMap(),
                onChooseFolder = {},
                onRescan = {},
                onCancelScan = {},
                onSelectModule = {},
                onShowMissingFiles = { _, _ -> }
            )
        }
    }
}

@Preview(name = "Modules Empty Dark", showBackground = true, widthDp = 412, heightDp = 640)
@Composable
private fun PreviewModulesEmptyDark() {
    Wse2Theme(darkTheme = true, dynamicColor = false) {
        Box(modifier = Modifier.wseBackdrop(LocalWseColors.current.accent)) {
            ModulesScreen(
                state = ModulesUiState(),
                installFolder = InstallFolderState(),
                scanState = ScanState(),
                moduleArt = emptyMap(),
                onChooseFolder = {},
                onRescan = {},
                onCancelScan = {},
                onSelectModule = {},
                onShowMissingFiles = { _, _ -> }
            )
        }
    }
}
