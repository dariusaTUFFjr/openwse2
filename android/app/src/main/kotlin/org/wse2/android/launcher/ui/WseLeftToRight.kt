package org.wse2.android.launcher.ui

import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.unit.LayoutDirection

/**
 * For drawings of real things (the game's screen, a keyboard, a controller, a mouse): their left
 * stays on the left in right-to-left languages, where the rest of the launcher is mirrored.
 */
@Composable
internal fun WseLeftToRight(content: @Composable () -> Unit) {
    CompositionLocalProvider(LocalLayoutDirection provides LayoutDirection.Ltr, content = content)
}
