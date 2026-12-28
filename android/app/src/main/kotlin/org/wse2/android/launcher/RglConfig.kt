package org.wse2.android.launcher

import java.io.File
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * WSE2's `rgl_config.ini` as its lines, kept verbatim. WSE2 v1.1.5.6, v1.1.5.8 and v1.1.5.9 read
 * `Documents/Mount&Blade Warband WSE2/rgl_config.ini` (`[Section]` headers, `key=value` lines,
 * `b`/`i`/`f`/`s`/`u`/`v` type prefixes) and never the old Warband `rgl_config.txt`.
 *
 * The file holds some 700 keys; the launcher edits a few dozen of them ([RglConfigState]) and
 * leaves every other line, its order and its line endings as WSE2 wrote them. Desktop-only
 * 1.1.5.8 window keys (`[Graphics] bBorderlessFullscreen`, `[Graphics] bFlipPresent`) are never
 * shown in the UI and stay verbatim in [RglIni].
 */
data class RglIni(val lines: List<String> = emptyList(), val lineEnding: String = "\r\n") {

    val keyCount: Int
        get() = lines.count { line ->
            val t = line.trim()
            t.isNotEmpty() && !t.startsWith("[") && !t.startsWith(";") && !t.startsWith("#") && t.indexOf('=') > 0
        }

    fun get(section: String, key: String): String? {
        var current = ""
        var found: String? = null
        for (line in lines) {
            val t = line.trim()
            if (t.isEmpty() || t.startsWith(";") || t.startsWith("#")) continue
            val header = sectionName(t)
            if (header != null) {
                current = header
                continue
            }
            if (!current.equals(section, ignoreCase = true)) continue
            val eq = t.indexOf('=')
            if (eq <= 0) continue
            if (t.substring(0, eq).trim().equals(key, ignoreCase = true)) {
                found = t.substring(eq + 1).trim()
            }
        }
        return found
    }

    // Replaces the last matching line in place (matching sequential INI parsers where the last
    // occurrence wins), or adds it at the end of its section (or a new section at the end).
    fun with(section: String, key: String, value: String): RglIni {
        var targetIndex = -1
        run {
            var current = ""
            for ((idx, line) in lines.withIndex()) {
                val t = line.trim()
                if (t.isEmpty() || t.startsWith(";") || t.startsWith("#")) continue
                val header = sectionName(t)
                if (header != null) {
                    current = header
                    continue
                }
                if (current.equals(section, ignoreCase = true)) {
                    val eq = t.indexOf('=')
                    if (eq > 0 && t.substring(0, eq).trim().equals(key, ignoreCase = true)) {
                        targetIndex = idx
                    }
                }
            }
        }
        val out = ArrayList<String>(lines.size + 2)
        var current = ""
        var sectionSeen = false
        var lastLineOfSection = -1
        for ((idx, line) in lines.withIndex()) {
            val t = line.trim()
            val header = sectionName(t)
            if (header != null) {
                current = header
                if (header.equals(section, ignoreCase = true)) {
                    sectionSeen = true
                    lastLineOfSection = out.size
                }
                out.add(line)
                continue
            }
            if (idx == targetIndex) {
                val eq = t.indexOf('=')
                out.add("${t.substring(0, eq).trim()}=$value")
                lastLineOfSection = out.size - 1
                continue
            }
            if (current.equals(section, ignoreCase = true) && t.isNotEmpty()) {
                lastLineOfSection = out.size
            }
            out.add(line)
        }
        if (targetIndex < 0) {
            if (sectionSeen) {
                out.add(lastLineOfSection + 1, "$key=$value")
            } else {
                while (out.isNotEmpty() && out.last().isBlank()) out.removeAt(out.size - 1)
                out.add("[$section]")
                out.add("$key=$value")
            }
        }
        return copy(lines = out)
    }

    fun serialize(): String {
        if (lines.isEmpty()) return ""
        return lines.joinToString(lineEnding, postfix = lineEnding)
    }

    companion object {
        private fun sectionName(trimmed: String): String? =
            if (trimmed.startsWith("[") && trimmed.endsWith("]") && trimmed.length > 2) {
                trimmed.substring(1, trimmed.length - 1).trim()
            } else {
                null
            }

        fun parse(text: String): RglIni {
            val ending = if (text.contains("\r\n")) "\r\n" else if (text.contains('\n')) "\n" else "\r\n"
            val body = text.removePrefix("\uFEFF")
            val lines = body.split("\r\n", "\n").toMutableList()
            if (lines.isNotEmpty() && lines.last().isEmpty()) lines.removeAt(lines.size - 1)
            return RglIni(lines, ending)
        }
    }
}

/**
 * The `rgl_config.ini` settings the launcher shows. Each field is one WSE2 key ([RglConfigCodec]).
 * The defaults (the values in a WSE2 v1.1.5.6 and v1.1.5.8 file on a Windows PC, except
 * `[Graphics] iRenderBackend` which defaults to `0` on Android so WSE2 never runs its Windows
 * DXVK auto-probe) are shown only until WSE2 has written the file, and are never written for a
 * key the player did not change. [ini] is the file as read, so a save changes only the keys the
 * player changed.
 */
data class RglConfigState(
    // Graphics
    val renderBackend: Int = RglConfigOptions.RENDER_BACKEND_VULKAN,
    val shadows: Boolean = false,
    val characterShadows: Boolean = false,
    val particles: Boolean = false,
    val waterWaves: Boolean = true,
    val characterDetail: Float = 0.5f,
    val floraDegradeDistance: Float = 75f,
    val useOnDemandTextures: Boolean = true,
    val useInstancing: Boolean = false,
    val gamma: Float = 2.2f,
    val maxFramerate: Int = 60,
    val forceVsync: Boolean = false,
    val showFramerate: Boolean = false,

    // Battle
    val battleSize: Float = 1.0f,
    val battleSizeMin: Int = 30,
    val battleSizeMax: Int = 150,
    val enableBlood: Boolean = true,
    val combatSpeed: Int = 2,
    val damageToPlayer: Float = 0.5f,
    val damageToFriends: Float = 1.0f,
    val reduceCombatAi: Int = 2,
    val lookAtHead: Boolean = true,
    val reduceCampaignAi: Int = 2,
    val attackDirectionControl: Int = 2,
    val defendDirectionControl: Int = 0,
    val lanceControl: Int = 0,
    val horseCameraMode: Int = 2,
    val showCrosshair: Boolean = true,
    val showReticle: Boolean = true,
    val showAttackDirection: Boolean = true,
    val showDamage: Boolean = true,
    val showShotDifficulty: Boolean = true,
    val showCasualties: Boolean = true,
    val showExperienceGain: Boolean = true,

    // Audio and input
    val musicVolume: Float = 0.4f,
    val soundVolume: Float = 1.0f,
    val music: Boolean = true,
    val sound: Boolean = true,
    val disableFrequencyVariation: Boolean = false,
    val mouseSensitivity: Float = 0.5f,
    val invertMouseY: Boolean = false,
    val frameRateIndependentCamera: Boolean = true,
    val mouseYScale: Float = 1.5f,
    val enableGamepadVibration: Boolean = true,

    // System & Threads
    val cheatMode: Boolean = false,
    val enableEditMode: Boolean = false,
    // [General] bShowRenderStats: the game's render statistics, and a "CPU SKINNING mesh=..."
    // line in rgl_log.txt for each mesh the game animates on the CPU (the exe logs those only
    // with this on), for finding which meshes those are.
    val showRenderStats: Boolean = false,
    // [Threads] iNumPhysicsThreads (1.1.5.8, clamped 0..64 in rglConfig::load; 0 = automatic).
    // Parsed here so existing files round-trip cleanly; no screen shows it on purpose because the
    // engine decides the thread count itself.
    val numPhysicsThreads: Int = 0,

    // A chosen preset's other keys (`Section.key` to the file's text), written with the next save.
    val presetWrites: List<Pair<String, String>> = emptyList(),

    val ini: RglIni = RglIni()
) {
    /**
     * Soldiers on the field at the chosen battle size.
     *
     * WSE2 reads `[Battle] fBattleSize` in `[0.0, 10.0]` (`mb_warband_wse2.exe`: clamped to `10.0f`
     * on load and scaled across `iBattleSizeMax - iBattleSizeMin` in the Options battle-size spinbox),
     * where a module's `module.ini` `battle_size_min` / `battle_size_max` overrides `iBattleSizeMin`
     * / `iBattleSizeMax`.
     */
    fun battleSizeTroopBounds(moduleRange: IntRange? = null): IntRange {
        val lo = moduleRange?.first ?: battleSizeMin
        val hi = (moduleRange?.last ?: battleSizeMax).coerceAtLeast(lo)
        val maxTroops = lo + ((hi - lo) * RglConfigOptions.BATTLE_SIZE_MAX_MULTIPLIER).roundToInt()
        return lo..maxTroops
    }

    fun battleSizeTroops(moduleRange: IntRange? = null): Int {
        val lo = moduleRange?.first ?: battleSizeMin
        val hi = (moduleRange?.last ?: battleSizeMax).coerceAtLeast(lo)
        val mult = battleSize.coerceIn(0f, RglConfigOptions.BATTLE_SIZE_MAX_MULTIPLIER)
        return lo + (mult * (hi - lo)).roundToInt()
    }

    fun withBattleSizeTroops(troops: Int, moduleRange: IntRange? = null): RglConfigState {
        val lo = moduleRange?.first ?: battleSizeMin
        val hi = (moduleRange?.last ?: battleSizeMax).coerceAtLeast(lo)
        if (hi <= lo) return copy(battleSize = 0f)
        val span = hi - lo
        val clamped = troops.coerceIn(lo, lo + (span * RglConfigOptions.BATTLE_SIZE_MAX_MULTIPLIER).roundToInt())
        val mult = ((clamped - lo).toFloat() / span.toFloat())
            .coerceIn(0f, RglConfigOptions.BATTLE_SIZE_MAX_MULTIPLIER)
        return copy(battleSize = mult)
    }

    /**
     * WSE2's own graphics preset (Options > Graphics in the game): the same keys and values as
     * `mbOptionsWindowHelper::applyPreset` (0x14016A000 in v1.1.5.6, 0x14016FCC0 in v1.1.5.8), so
     * choosing Medium here gives the file the game writes when Medium is chosen there. Two
     * differences: `[General] iMaxFrameRate` stays with the launcher's frame-rate setting, and
     * battle settings are never touched (a picture preset never changes the size of the armies).
     */
    fun withQualityPreset(presetKey: String): RglConfigState {
        val level = RglConfigOptions.WSE2_PRESET_KEYS.indexOf(presetKey)
        if (level < 0) return this
        // High and Very high use HDR quality 2 unless `[PostFx] bDisableHighHDR` is set.
        val disableHighHdr = ini.get("PostFx", "bDisableHighHDR")?.trim()?.lowercase(Locale.US) in setOf("true", "1")
        val highHdr = if (disableHighHdr) "1" else "2"
        val shadows = level >= 1
        val characterShadows = level >= 1
        val particles = level >= 1
        val characterDetail = floatArrayOf(0.1f, 0.7f, 1.0f, 1.0f)[level]
        val floraDegradeDistance = floatArrayOf(75f, 100f, 125f, 150f)[level]
        val writes = RglConfigOptions.WSE2_PRESET_VALUES.mapNotNull { (key, values) ->
            val v = values[level] ?: return@mapNotNull null
            key to (if (v == "HDR") highHdr else v)
        } + listOf(
            "Graphics.iPreset" to (level + 1).toString(),
            "ShadowMap.bShadowMap" to if (shadows) "true" else "false",
            "FakeCharacterShadows.bFakeCharacterShadows" to if (characterShadows) "true" else "false",
            "ParticleSystems.bParticleSystems" to if (particles) "true" else "false",
            "Scene.fCharacterDetail" to String.format(Locale.US, "%.6f", characterDetail),
            "Flora.fFloraDegradeDistance" to String.format(Locale.US, "%.6f", floraDegradeDistance)
        )
        return copy(
            shadows = shadows,
            characterShadows = characterShadows,
            particles = particles,
            characterDetail = characterDetail,
            floraDegradeDistance = floraDegradeDistance,
            presetWrites = writes
        )
    }
}

object RglConfigOptions {
    // WSE2 1.1.5.8 `[Graphics] iRenderBackend`: always 0 (built-in d3d9.dll -> our Vulkan layer)
    // on the phone because the Mali-G68 lacks the Vulkan features DXVK 2.7.1 needs (BC textures,
    // fillModeNonSolid and others). Every value, including 2, normalizes to 0.
    const val RENDER_BACKEND_VULKAN = 0
    const val PHYSICS_THREADS_MAX = 64

    fun normalizeRenderBackend(@Suppress("UNUSED_PARAMETER") value: Int): Int =
        RENDER_BACKEND_VULKAN

    val COMBAT_SPEED_LABELS = listOf("Slowest", "Slower", "Normal", "Faster", "Fastest")
    val DAMAGE_VALUES = listOf(0.25f, 0.5f, 1.0f)
    val DAMAGE_LABELS = listOf("1/4", "1/2", "Full")
    val AI_LEVEL_LABELS = listOf("Good", "Average", "Poor")
    val ATTACK_CONTROL_LABELS = listOf(
        "Mouse movement",
        "Inverse mouse",
        "Relative to enemy",
        "Movement keys"
    )
    val DEFEND_CONTROL_LABELS = listOf(
        "Automatic",
        "Mouse movement",
        "Inverse mouse",
        "Movement keys"
    )
    val LANCE_CONTROL_LABELS = listOf("Automatic", "Manual (Easy)", "Manual (Hard)")
    val HORSE_CAMERA_LABELS = listOf("Never", "On horse", "Always")
    const val BATTLE_SIZE_MAX_MULTIPLIER = 10.0f
    val BATTLE_SIZE_MAX_VALUES = listOf(150, 300, 500, 1000, 2000, 4000, 6000)

    // WSE2's presets in `[Graphics] iPreset` order (1 to 4); "custom" is the launcher's own.
    val WSE2_PRESET_KEYS = listOf("low", "medium", "high", "very_high")

    // `mbOptionsWindowHelper::applyPreset` (v1.1.5.6 and v1.1.5.8): each key's text for Low, Medium,
    // High, Very high; null where that preset leaves the key alone, "HDR" for the high HDR quality.
    // The five keys the Settings screen shows (bShadowMap, bFakeCharacterShadows, bParticleSystems,
    // fCharacterDetail, fFloraDegradeDistance) are set through their fields.
    val WSE2_PRESET_VALUES: List<Pair<String, List<String?>>> = listOf(
        "Battle.iBloodStains" to listOf("0", "1", "2", "2"),
        "Battle.iMaxNumCorpses" to listOf("0", "20", "50", "100"),
        "Battle.iMaxNumRagdolls" to listOf("0", "5", "10", "50"),
        "Battle.iWeaponTrails" to listOf("0", "0", "2", "2"),
        "FakeCharacterShadows.fFakeCharacterShadowDetail" to listOf("0.100000", "0.700000", "1.000000", "1.000000"),
        "Flora.bFloraWind" to listOf("false", null, null, null),
        "Flora.fGrassDensity" to listOf("0.000000", "0.500000", "1.000000", "1.000000"),
        "Flora.fGrassDrawDistance" to listOf("50.000000", "50.000000", "75.000000", "100.000000"),
        "Flora.iFloraLod" to listOf("3", "2", "1", "0"),
        "Flora.iFloraShadows" to listOf("0", "1", "2", "2"),
        "Graphics.bDynamicLighting" to listOf("false", "false", "true", "true"),
        "Graphics.iAnisotropicFiltering" to listOf("0", "4", "8", "16"),
        "Graphics.iMultisampleType" to listOf("0", "0", null, null),
        "Graphics.iShaderQuality" to listOf("0", "1", "2", "3"),
        "Graphics.iSkyCubeProbes" to listOf("1", "2", "4", "4"),
        "Graphics.iTextureQuality" to listOf("1", "2", "3", "3"),
        "ParticleSystems.fParticleSystemDegradeDistance" to listOf("10.000000", "15.000000", "40.000000", "60.000000"),
        "PostFx.bAutoExposure" to listOf("false", "false", "true", "true"),
        "PostFx.bDepthEffects" to listOf("false", "false", "false", "true"),
        "PostFx.bGodRays" to listOf("false", "false", "false", "true"),
        "PostFx.iFxaa" to listOf("0", "0", "1", "0"),
        "PostFx.iHighDynamicRange" to listOf("0", "1", "HDR", "HDR"),
        "PostFx.iPostProcess" to listOf("0", "0", null, null),
        "PostFx.iSmaa" to listOf("0", "0", "0", "2"),
        "PostFx.iSsao" to listOf("0", "0", "0", "2"),
        "Reflections.iReflectionsMode" to listOf("0", "1", "2", "2"),
        "Reflections.iReflectionsTextureSize" to listOf("128", "128", "256", "512"),
        "Scene.bSunFlare" to listOf("false", "false", "true", "true"),
        "ShadowMap.bSoftShadows" to listOf("false", "false", "true", "true"),
        "ShadowMap.iShadowMapTextureSize" to listOf("1024", "2048", "4096", "4096")
    )

    fun nearestIndex(values: List<Float>, v: Float): Int =
        values.indices.minByOrNull { abs(values[it] - v) } ?: 0
}

object RglConfigCodec {
    private fun parseBool(raw: String?, default: Boolean): Boolean {
        val v = raw?.trim()?.lowercase(Locale.US) ?: return default
        return when (v) {
            "true", "1", "yes" -> true
            "false", "0", "no" -> false
            else -> default
        }
    }

    private fun parseInt(raw: String?, default: Int, min: Int, max: Int): Int {
        val v = raw?.trim()?.toIntOrNull() ?: return default
        return v.coerceIn(min, max)
    }

    private fun parseFloat(raw: String?, default: Float, min: Float, max: Float): Float {
        val v = raw?.trim()?.toFloatOrNull() ?: return default
        if (!v.isFinite()) return default
        return v.coerceIn(min, max)
    }

    // WSE2's own formats: `true`/`false`, integers, six-decimal floats.
    private fun b(v: Boolean): String = if (v) "true" else "false"
    private fun f(v: Float): String = String.format(Locale.US, "%.6f", v)

    private class Key<T>(
        val section: String,
        val key: String,
        val parse: (String?) -> T,
        val get: (RglConfigState) -> T,
        val set: (RglConfigState, T) -> RglConfigState,
        val format: (T) -> String
    ) {
        fun read(ini: RglIni, into: RglConfigState): RglConfigState = set(into, parse(ini.get(section, key)))
        fun changed(a: RglConfigState, b: RglConfigState): Boolean = get(a) != get(b)
        fun write(ini: RglIni, from: RglConfigState): RglIni = ini.with(section, key, format(get(from)))
    }

    private val D = RglConfigState()

    private fun bool(
        section: String,
        key: String,
        get: (RglConfigState) -> Boolean,
        set: (RglConfigState, Boolean) -> RglConfigState
    ) = Key(section, key, { parseBool(it, get(D)) }, get, set, ::b)

    private fun int(
        section: String,
        key: String,
        min: Int,
        max: Int,
        get: (RglConfigState) -> Int,
        set: (RglConfigState, Int) -> RglConfigState
    ) = Key(section, key, { parseInt(it, get(D), min, max) }, get, set) { it.toString() }

    private fun float(
        section: String,
        key: String,
        min: Float,
        max: Float,
        get: (RglConfigState) -> Float,
        set: (RglConfigState, Float) -> RglConfigState
    ) = Key(section, key, { parseFloat(it, get(D), min, max) }, get, set, ::f)

    private fun parseRenderBackend(raw: String?): Int {
        val v = raw?.trim()?.toIntOrNull() ?: return RglConfigOptions.RENDER_BACKEND_VULKAN
        return RglConfigOptions.normalizeRenderBackend(v)
    }

    private fun formatRenderBackend(v: Int): String =
        RglConfigOptions.normalizeRenderBackend(v).toString()

    // One entry per edited key. `bMusic` / `bSound` are "on" switches in the file.
    private val KEYS: List<Key<*>> = listOf(
        Key(
            "Graphics",
            "iRenderBackend",
            ::parseRenderBackend,
            { it.renderBackend },
            { s, v -> s.copy(renderBackend = v) },
            ::formatRenderBackend
        ),
        bool("ShadowMap", "bShadowMap", { it.shadows }) { s, v -> s.copy(shadows = v) },
        bool("FakeCharacterShadows", "bFakeCharacterShadows", { it.characterShadows }) { s, v -> s.copy(characterShadows = v) },
        bool("ParticleSystems", "bParticleSystems", { it.particles }) { s, v -> s.copy(particles = v) },
        bool("Graphics", "bWaterWaves", { it.waterWaves }) { s, v -> s.copy(waterWaves = v) },
        float("Scene", "fCharacterDetail", 0f, 1f, { it.characterDetail }) { s, v -> s.copy(characterDetail = v) },
        float("Flora", "fFloraDegradeDistance", 20f, 300f, { it.floraDegradeDistance }) { s, v -> s.copy(floraDegradeDistance = v) },
        bool("Graphics", "bOnDemandTextures", { it.useOnDemandTextures }) { s, v -> s.copy(useOnDemandTextures = v) },
        bool("Graphics", "bInstancing", { it.useInstancing }) { s, v -> s.copy(useInstancing = v) },
        float("Graphics", "fGamma", 1.0f, 3.0f, { it.gamma }) { s, v -> s.copy(gamma = v) },
        int("General", "iMaxFrameRate", 0, 1000, { it.maxFramerate }) { s, v -> s.copy(maxFramerate = v) },
        bool("Graphics", "bForceVSync", { it.forceVsync }) { s, v -> s.copy(forceVsync = v) },
        bool("General", "bShowFrameRate", { it.showFramerate }) { s, v -> s.copy(showFramerate = v) },

        float("Battle", "fBattleSize", 0f, RglConfigOptions.BATTLE_SIZE_MAX_MULTIPLIER, { it.battleSize }) { s, v -> s.copy(battleSize = v) },
        int("Battle", "iBattleSizeMin", 1, 100000, { it.battleSizeMin }) { s, v -> s.copy(battleSizeMin = v) },
        int("Battle", "iBattleSizeMax", 1, 100000, { it.battleSizeMax }) { s, v -> s.copy(battleSizeMax = v) },
        bool("Battle", "bBlood", { it.enableBlood }) { s, v -> s.copy(enableBlood = v) },
        int("Battle", "iCombatSpeed", 0, 4, { it.combatSpeed }) { s, v -> s.copy(combatSpeed = v) },
        float("Battle", "fDamageToSelf", 0f, 1f, { it.damageToPlayer }) { s, v -> s.copy(damageToPlayer = v) },
        float("Battle", "fDamageToFriends", 0f, 1f, { it.damageToFriends }) { s, v -> s.copy(damageToFriends = v) },
        int("BattleAi", "iReduceBattleAi", 0, 2, { it.reduceCombatAi }) { s, v -> s.copy(reduceCombatAi = v) },
        bool("BattleAi", "bLookAtHead", { it.lookAtHead }) { s, v -> s.copy(lookAtHead = v) },
        int("CampaignAi", "iReduceCampaignAi", 0, 2, { it.reduceCampaignAi }) { s, v -> s.copy(reduceCampaignAi = v) },
        int("Battle", "iAttackControl", 0, 3, { it.attackDirectionControl }) { s, v -> s.copy(attackDirectionControl = v) },
        int("Battle", "iDefendControl", 0, 3, { it.defendDirectionControl }) { s, v -> s.copy(defendDirectionControl = v) },
        int("Battle", "iLanceControl", 0, 2, { it.lanceControl }) { s, v -> s.copy(lanceControl = v) },
        int("Battle", "iHorseCameraMode", 0, 2, { it.horseCameraMode }) { s, v -> s.copy(horseCameraMode = v) },
        bool("Battle", "bShowCrosshair", { it.showCrosshair }) { s, v -> s.copy(showCrosshair = v) },
        bool("Battle", "bShowReticle", { it.showReticle }) { s, v -> s.copy(showReticle = v) },
        bool("Battle", "bShowAttackDirection", { it.showAttackDirection }) { s, v -> s.copy(showAttackDirection = v) },
        bool("Messages", "bShowDamage", { it.showDamage }) { s, v -> s.copy(showDamage = v) },
        bool("Messages", "bShowShotDifficulty", { it.showShotDifficulty }) { s, v -> s.copy(showShotDifficulty = v) },
        bool("Messages", "bShowCasualties", { it.showCasualties }) { s, v -> s.copy(showCasualties = v) },
        bool("Messages", "bShowExperienceGain", { it.showExperienceGain }) { s, v -> s.copy(showExperienceGain = v) },

        float("Sound", "fMusicVolume", 0f, 1f, { it.musicVolume }) { s, v -> s.copy(musicVolume = v) },
        float("Sound", "fSoundVolume", 0f, 1f, { it.soundVolume }) { s, v -> s.copy(soundVolume = v) },
        bool("Sound", "bMusic", { it.music }) { s, v -> s.copy(music = v) },
        bool("Sound", "bSound", { it.sound }) { s, v -> s.copy(sound = v) },
        bool("Sound", "bDisableFrequencyVariation", { it.disableFrequencyVariation }) { s, v -> s.copy(disableFrequencyVariation = v) },
        float("Input", "fMouseSensitivity", 0.05f, 3f, { it.mouseSensitivity }) { s, v -> s.copy(mouseSensitivity = v) },
        bool("Input", "bInvertMouseY", { it.invertMouseY }) { s, v -> s.copy(invertMouseY = v) },
        bool("Input", "bFrameRateIndependentCamera", { it.frameRateIndependentCamera }) { s, v -> s.copy(frameRateIndependentCamera = v) },
        float("Input", "fMouseYScale", 0.25f, 4f, { it.mouseYScale }) { s, v -> s.copy(mouseYScale = v) },
        bool("Input", "bEnableGamepadVibration", { it.enableGamepadVibration }) { s, v -> s.copy(enableGamepadVibration = v) },

        bool("General", "bCheatMode", { it.cheatMode }) { s, v -> s.copy(cheatMode = v) },
        bool("General", "bEditMode", { it.enableEditMode }) { s, v -> s.copy(enableEditMode = v) },
        bool("General", "bShowRenderStats", { it.showRenderStats }) { s, v -> s.copy(showRenderStats = v) },
        int("Threads", "iNumPhysicsThreads", 0, RglConfigOptions.PHYSICS_THREADS_MAX, { it.numPhysicsThreads }) { s, v -> s.copy(numPhysicsThreads = v) }
    )

    /** `Section.key` of every key the launcher edits, in the file's own spelling. */
    val EDITED_KEYS: List<String> get() = KEYS.map { "${it.section}.${it.key}" }

    fun parse(text: String): RglConfigState = fromIni(RglIni.parse(text))

    fun fromIni(ini: RglIni): RglConfigState =
        KEYS.fold(RglConfigState(ini = ini)) { state, key -> key.read(ini, state) }

    // The file as read, with only the settings that differ from it rewritten. A key the file
    // does not have yet is added only when the player changed it, so WSE2 keeps choosing the rest.
    // Exception: if `[Graphics] iRenderBackend` is already present with a value other than 0
    // (such as WSE2 1.1.5.8's Windows default 1, DXVK 2 = 2, or DXVK 3 = 3), rewrite it to 0 so
    // the game never attempts DXVK on the phone.
    fun toIni(state: RglConfigState): RglIni {
        val before = fromIni(state.ini)
        var ini = state.ini
        for (key in KEYS) {
            if (key.changed(state, before)) ini = key.write(ini, state)
        }
        val rawBackend = ini.get("Graphics", "iRenderBackend")
        if (rawBackend != null) {
            val formatted = formatRenderBackend(state.renderBackend)
            if (rawBackend.trim() != formatted) {
                ini = ini.with("Graphics", "iRenderBackend", formatted)
            }
        }
        for ((sectionKey, value) in state.presetWrites) {
            val dot = sectionKey.indexOf('.')
            ini = ini.with(sectionKey.substring(0, dot), sectionKey.substring(dot + 1), value)
        }
        return ini
    }

    fun serialize(state: RglConfigState): String = toIni(state).serialize()
}

/** `battle_size_min` / `battle_size_max` from a module's `module.ini`, or null when it sets none. */
fun moduleBattleSizeRange(min: Int, max: Int): IntRange? =
    if (min > 0 && max >= min) min..max else null

// Where the R4 run's exe reads its config: the writable `user` layer maps C:\Users\Player, and
// SHGetFolderPath(CSIDL_PERSONAL) returns its Documents (engine/include/wse/recomp/shim_files.h).
//
// The launcher never writes the file just because it opened: with no file, WSE2 makes its own on
// first start, as on Windows, and the Settings screen shows the defaults it would pick. The file
// is written only when the player changes a setting. A file that exists but cannot be read is
// never overwritten: `save` first moves it to `rgl_config.ini.unreadable`, and refuses if it cannot.
internal enum class RglConfigSource { MISSING, LOADED, UNREADABLE }

internal object RglConfigStore {
    private const val RELATIVE_PATH = "wse2/user/Documents/Mount&Blade Warband WSE2/rgl_config.ini"
    private const val MODULE_FILE_NAME = "rgl_config.ini"
    private const val UNREADABLE_SUFFIX = ".unreadable"
    private const val RESET_SUFFIX = ".before_reset"

    fun configFile(filesDir: File): File = File(filesDir, RELATIVE_PATH)

    fun moduleConfigFile(filesDir: File, moduleName: String): File =
        File(UserStorage.moduleProfileDir(filesDir, moduleName), MODULE_FILE_NAME)

    // Reads the active file; writes nothing unless migrating an existing legacy `recomp/r4/user` tree.
    fun load(filesDir: File): Pair<RglConfigState, RglConfigSource> {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        return loadFile(configFile(filesDir))
    }

    /**
     * Loads the selected module's own `rgl_config.ini` under `profiles/<module>/rgl_config.ini`.
     * On first migration from a legacy single-file install (when no module has its own config yet),
     * seeds from the legacy global `rgl_config.ini` so existing settings are preserved.
     */
    fun loadForModule(filesDir: File, moduleName: String): Pair<RglConfigState, RglConfigSource> {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val modFile = moduleConfigFile(filesDir, moduleName)
        if (modFile.exists()) {
            return loadFile(modFile)
        }
        val activeFile = configFile(filesDir)
        if (activeFile.exists() && !anyModuleConfigExists(filesDir)) {
            if (copyAtomic(activeFile, modFile)) {
                return loadFile(modFile)
            }
            return loadFile(activeFile)
        }
        return RglConfigState() to RglConfigSource.MISSING
    }

    fun save(filesDir: File, state: RglConfigState): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        return saveToFile(configFile(filesDir), state)
    }

    /** Saves to the selected module's `rgl_config.ini` and syncs to WSE2's active path. */
    fun saveForModule(filesDir: File, moduleName: String, state: RglConfigState): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val modFile = moduleConfigFile(filesDir, moduleName)
        if (!saveToFile(modFile, state)) return false
        if (!copyAtomic(modFile, configFile(filesDir))) return false
        setActiveOwner(filesDir, moduleName)
        return true
    }

    /**
     * Prepares WSE2's active `rgl_config.ini` to match [moduleName] before launch or after module switch.
     * If the module has its own config, copies it into WSE2's active path; otherwise removes any
     * other module's stale active file so WSE2 initializes fresh defaults for [moduleName].
     * [maxTaskThreads], when known, caps `[Threads] iNumTaskThreads` ([fitToPhone]).
     */
    fun activateModuleConfig(filesDir: File, moduleName: String, maxTaskThreads: Int? = null): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        // The game writes in-game Options changes to the active file. If the launcher never saw the
        // game return (both processes were killed), they were not copied back yet: do it now.
        captureActiveIntoOwner(filesDir)
        val modFile = moduleConfigFile(filesDir, moduleName)
        val activeFile = configFile(filesDir)
        val ok = when {
            modFile.isFile -> copyAtomic(modFile, activeFile)
            // Legacy upgrade: keep existing active config and seed this module with it.
            activeFile.exists() && !anyModuleConfigExists(filesDir) -> copyAtomic(activeFile, modFile)
            else -> !activeFile.exists() || activeFile.delete()
        }
        if (ok && activeFile.isFile && !fitToPhone(activeFile, maxTaskThreads)) return false
        if (ok) setActiveOwner(filesDir, moduleName)
        return ok
    }

    // Rewrite `[Graphics] iRenderBackend` to 0 when the active file carries a non-zero value
    // (e.g. a Windows copy with 1/2/3), leaving every other byte and line ending untouched.
    // When there is no file or no `iRenderBackend` key, leave it alone: WSE2 falls back to the
    // built-in d3d9.dll when the DXVK dll does not load.
    // `[Threads] iNumTaskThreads` above [maxTaskThreads] is lowered to it: WSE2 picks the number on
    // its first run only and never limits it, so a file from a PC (12, say) would keep more workers
    // than WSE2 itself picks here, and the main thread waits for the slowest one every frame.
    private fun fitToPhone(file: File, maxTaskThreads: Int?): Boolean {
        return try {
            if (!file.isFile) return true
            val text = file.readText(Charsets.UTF_8)
            val before = RglIni.parse(text)
            var ini = before
            val zero = RglConfigOptions.RENDER_BACKEND_VULKAN.toString()
            val backend = ini.get("Graphics", "iRenderBackend")
            if (backend != null && backend.trim() != zero) ini = ini.with("Graphics", "iRenderBackend", zero)
            val threads = ini.get("Threads", "iNumTaskThreads")?.trim()?.toIntOrNull()
            if (threads != null && maxTaskThreads != null && threads > maxTaskThreads) {
                ini = ini.with("Threads", "iNumTaskThreads", maxTaskThreads.toString())
            }
            if (ini == before) return true
            val updated = ini.serialize()
            val tmp = File(file.parentFile, "${file.name}.tmp")
            tmp.writeText(updated, Charsets.UTF_8)
            if (!tmp.renameTo(file)) {
                tmp.copyTo(file, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    /**
     * Stores the frame-rate limit picked in the running game in WSE2's active file, so it stays when
     * Android ends the game before WSE2 saves its options. Changes only that line, and only in a file
     * that exists. The active file goes back to the module's own copy like any in-game change.
     */
    fun saveActiveFrameRateLimit(filesDir: File, fps: Int): Boolean = try {
        val file = configFile(filesDir)
        file.isFile && ModuleProfileStore.writeAtomicText(
            file,
            RglIni.parse(file.readText(Charsets.UTF_8)).with("General", "iMaxFrameRate", fps.toString()).serialize()
        )
    } catch (_: Throwable) {
        false
    }

    /** The frame-rate limit in WSE2's active file (0 = none); null when it is not there. */
    fun activeFrameRateLimit(filesDir: File): Int? = try {
        configFile(filesDir).takeIf { it.isFile }
            ?.let { RglIni.parse(it.readText(Charsets.UTF_8)).get("General", "iMaxFrameRate") }
            ?.trim()?.toIntOrNull()?.takeIf { it >= 0 }
    } catch (_: Throwable) {
        null
    }

    // Which module the active `rgl_config.ini` belongs to (`profiles/.active_rgl_owner`).
    private fun activeOwnerFile(filesDir: File): File =
        File(UserStorage.profilesRoot(filesDir), ".active_rgl_owner")

    private fun setActiveOwner(filesDir: File, moduleName: String) {
        try {
            val f = activeOwnerFile(filesDir)
            f.parentFile?.mkdirs()
            f.writeText(moduleName, Charsets.UTF_8)
        } catch (_: Throwable) {
        }
    }

    private fun captureActiveIntoOwner(filesDir: File) {
        val owner = try {
            activeOwnerFile(filesDir).takeIf { it.isFile }?.readText(Charsets.UTF_8)?.trim().orEmpty()
        } catch (_: Throwable) {
            ""
        }
        if (owner.isNotEmpty()) captureActiveConfigForModule(filesDir, owner)
    }

    /** Captures any changes WSE2 wrote to its active `rgl_config.ini` back into [moduleName]'s profile. */
    fun captureActiveConfigForModule(filesDir: File, moduleName: String): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val activeFile = configFile(filesDir)
        if (!activeFile.isFile) return false
        return copyAtomic(activeFile, moduleConfigFile(filesDir, moduleName))
    }

    // WSE2 writes a complete file of its own defaults when none exists, so a reset moves the file
    // aside (`rgl_config.ini.before_reset`, replacing an older one) instead of guessing defaults.
    fun reset(filesDir: File): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        return resetFile(configFile(filesDir))
    }

    /** Resets only [moduleName]'s `rgl_config.ini` and clears the active copy so WSE2 writes fresh defaults. */
    fun resetForModule(filesDir: File, moduleName: String): Boolean {
        UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        val ok = resetFile(moduleConfigFile(filesDir, moduleName))
        val active = configFile(filesDir)
        if (active.exists()) active.delete()
        return ok
    }

    private fun anyModuleConfigExists(filesDir: File): Boolean {
        val profilesDir = UserStorage.profilesRoot(filesDir)
        val children = profilesDir.listFiles() ?: return false
        return children.any { it.isDirectory && File(it, MODULE_FILE_NAME).isFile }
    }

    private fun loadFile(file: File): Pair<RglConfigState, RglConfigSource> {
        if (!file.exists()) return RglConfigState() to RglConfigSource.MISSING
        return try {
            RglConfigCodec.parse(file.readText(Charsets.UTF_8)) to RglConfigSource.LOADED
        } catch (_: Throwable) {
            RglConfigState() to RglConfigSource.UNREADABLE
        }
    }

    private fun saveToFile(file: File, state: RglConfigState): Boolean {
        return try {
            file.parentFile?.mkdirs()
            if (file.exists() && !readable(file)) {
                val kept = File(file.parentFile, file.name + UNREADABLE_SUFFIX)
                if (kept.exists() && !kept.deleteRecursively()) return false
                if (!file.renameTo(kept)) return false
            }
            val tmp = File(file.parentFile, "${file.name}.tmp")
            tmp.writeText(RglConfigCodec.serialize(state), Charsets.UTF_8)
            if (!tmp.renameTo(file)) {
                tmp.copyTo(file, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    private fun resetFile(file: File): Boolean {
        return try {
            if (!file.exists()) return true
            val kept = File(file.parentFile, file.name + RESET_SUFFIX)
            if (kept.exists() && !kept.deleteRecursively()) return false
            file.renameTo(kept)
        } catch (_: Throwable) {
            false
        }
    }

    private fun copyAtomic(src: File, dst: File): Boolean {
        return try {
            if (!src.isFile) return false
            dst.parentFile?.mkdirs()
            val tmp = File(dst.parentFile, "${dst.name}.tmp")
            src.copyTo(tmp, overwrite = true)
            if (!tmp.renameTo(dst)) {
                tmp.copyTo(dst, overwrite = true)
                tmp.delete()
            }
            true
        } catch (_: Throwable) {
            false
        }
    }

    private fun readable(file: File): Boolean = try {
        file.isFile && file.readBytes().let { true }
    } catch (_: Throwable) {
        false
    }
}
