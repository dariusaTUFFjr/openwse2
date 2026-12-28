package org.wse2.android.launcher.ui

import android.provider.Settings
import androidx.compose.animation.AnimatedContentTransitionScope
import androidx.compose.animation.ContentTransform
import androidx.compose.animation.EnterTransition
import androidx.compose.animation.ExitTransition
import androidx.compose.animation.SizeTransform
import androidx.compose.animation.core.Animatable
import androidx.compose.animation.core.Easing
import androidx.compose.animation.core.FastOutSlowInEasing
import androidx.compose.animation.core.FiniteAnimationSpec
import androidx.compose.animation.core.snap
import androidx.compose.animation.core.spring
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.togetherWith
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalInspectionMode
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.delay

@Composable
internal fun rememberWseAnimationsEnabled(): Boolean {
    if (LocalInspectionMode.current) {
        return false
    }
    val context = LocalContext.current
    return remember(context) {
        val scale = try {
            Settings.Global.getFloat(
                context.contentResolver,
                Settings.Global.ANIMATOR_DURATION_SCALE,
                1.0f
            )
        } catch (_: Throwable) {
            1.0f
        }
        scale > 0f
    }
}

internal fun <T> wseAnimationSpec(
    animationsEnabled: Boolean,
    durationMillis: Int = 180,
    delayMillis: Int = 0,
    easing: Easing = FastOutSlowInEasing
): FiniteAnimationSpec<T> = if (animationsEnabled) {
    tween(durationMillis = durationMillis, delayMillis = delayMillis, easing = easing)
} else {
    snap()
}

/** For things that move with the finger's choice (indicators): keeps its speed when retargeted mid-way. */
internal fun <T> wseSpringSpec(animationsEnabled: Boolean): FiniteAnimationSpec<T> = if (animationsEnabled) {
    spring(dampingRatio = 0.82f, stiffness = 420f)
} else {
    snap()
}

/**
 * The change between neighbouring pages: both move a short way in the same direction while they
 * fade into each other, so the screen is never empty in between. [forward] is towards a later page;
 * [vertical] follows a rail, otherwise a bar or strip (mirrored in right-to-left languages).
 */
internal fun <S> AnimatedContentTransitionScope<S>.wsePageTransition(
    animationsEnabled: Boolean,
    forward: Boolean,
    vertical: Boolean = false
): ContentTransform {
    if (!animationsEnabled) {
        return EnterTransition.None togetherWith ExitTransition.None
    }
    val direction = when {
        vertical && forward -> AnimatedContentTransitionScope.SlideDirection.Up
        vertical -> AnimatedContentTransitionScope.SlideDirection.Down
        forward -> AnimatedContentTransitionScope.SlideDirection.Start
        else -> AnimatedContentTransitionScope.SlideDirection.End
    }
    val enter = slideIntoContainer(
        towards = direction,
        animationSpec = tween(durationMillis = 280, easing = FastOutSlowInEasing),
        initialOffset = { full -> full / 14 }
    ) + fadeIn(animationSpec = tween(durationMillis = 200, delayMillis = 40))
    val exit = slideOutOfContainer(
        towards = direction,
        animationSpec = tween(durationMillis = 280, easing = FastOutSlowInEasing),
        targetOffset = { full -> full / 14 }
    ) + fadeOut(animationSpec = tween(durationMillis = 120))
    return (enter togetherWith exit).using(SizeTransform(clip = false))
}

@Composable
internal fun Modifier.wseStaggeredEntrance(
    key: Any,
    order: Int,
    revealedKeys: MutableSet<Any>,
    animationsEnabled: Boolean,
    slideDistance: Dp = 12.dp,
    staggerMs: Int = 40,
    durationMs: Int = 220
): Modifier {
    val alreadyRevealed = remember(key) { key in revealedKeys }
    if (!animationsEnabled || alreadyRevealed) {
        revealedKeys.add(key)
        return this
    }
    val progress = remember(key) { Animatable(0f) }
    LaunchedEffect(key) {
        if (revealedKeys.add(key)) {
            val delayMs = (order.coerceIn(0, 8) * staggerMs).toLong()
            if (delayMs > 0L) {
                delay(delayMs)
            }
            progress.animateTo(
                targetValue = 1f,
                animationSpec = tween(durationMillis = durationMs, easing = FastOutSlowInEasing)
            )
        } else {
            progress.snapTo(1f)
        }
    }
    return this.graphicsLayer {
        val t = progress.value
        alpha = t
        translationY = slideDistance.toPx() * (1f - t)
    }
}
