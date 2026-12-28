package org.wse2.android

/**
 * The screen mode to ask for so that [limit] frames per second (0 = no limit) can be shown: the
 * slowest that is fast enough, else the fastest. [rates] holds the refresh rate of each mode by its
 * id. 0 leaves the choice to the phone: at 60 and below every screen is fast enough.
 */
internal fun screenModeForLimit(limit: Int, rates: Map<Int, Float>): Int {
    if (limit in 1..60) return 0
    val best = rates.entries.filter { limit > 0 && it.value >= limit - 0.5f }.minByOrNull { it.value }
        ?: rates.entries.maxByOrNull { it.value }
    return best?.key ?: 0
}
