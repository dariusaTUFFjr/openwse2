package org.wse2.android.launcher

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RglConfigTest {

    private fun tempFilesDir(): java.io.File =
        java.nio.file.Files.createTempDirectory("rgl_store").toFile().also { it.deleteOnExit() }

    // A cut-down rgl_config.ini as WSE2 v1.1.5.6 and v1.1.5.8 write it: CRLF, sorted keys, typed prefixes.
    private val wse2Ini = listOf(
        "[Battle]",
        "bBlood=true",
        "fBattleSize=0.250000",
        "iBattleSizeMax=150",
        "iBattleSizeMin=30",
        "iCombatSpeed=2",
        "vStickItemToLeftHandOffset=0.000000,-0.370000,-0.040000",
        "[General]",
        "bCheatMode=false",
        "iMaxFrameRate=60",
        "sCoreResources=core_shaders,core_textures",
        "[Sound]",
        "bMusic=true",
        "fMusicVolume=0.400000"
    ).joinToString("\r\n", postfix = "\r\n")

    @Test
    fun loadingAMissingFileWritesNothing() {
        val dir = tempFilesDir()
        val (state, source) = RglConfigStore.load(dir)
        assertEquals(RglConfigSource.MISSING, source)
        assertEquals(RglConfigState(), state)
        assertFalse(RglConfigStore.configFile(dir).exists())
        dir.deleteRecursively()
    }

    @Test
    fun theInGameFrameRateLimitChangesOnlyItsOwnLine() {
        val dir = tempFilesDir()
        assertFalse(RglConfigStore.saveActiveFrameRateLimit(dir, 90))
        val file = RglConfigStore.configFile(dir)
        assertFalse(file.exists())
        file.parentFile!!.mkdirs()
        file.writeText(wse2Ini)
        assertTrue(RglConfigStore.saveActiveFrameRateLimit(dir, 90))
        assertEquals(wse2Ini.replace("iMaxFrameRate=60", "iMaxFrameRate=90"), file.readText())
        dir.deleteRecursively()
    }

    @Test
    fun theFileIsTheOneWse2Reads() {
        val path = RglConfigStore.configFile(java.io.File("x")).path.replace('\\', '/')
        assertTrue(path, path.endsWith("wse2/user/Documents/Mount&Blade Warband WSE2/rgl_config.ini"))
    }

    @Test
    fun readsWse2Keys() {
        val s = RglConfigCodec.parse(wse2Ini)
        assertEquals(0.25f, s.battleSize, 1e-6f)
        assertEquals(150, s.battleSizeMax)
        assertEquals(30, s.battleSizeMin)
        assertEquals(60, s.maxFramerate)
        assertTrue(s.music)
        assertFalse(s.cheatMode)
        assertEquals(0.4f, s.musicVolume, 1e-6f)
        // Not in the file: the default WSE2 would use.
        assertEquals(RglConfigState().gamma, s.gamma, 0f)
    }

    @Test
    fun anUnchangedStateWritesTheFileBackByteForByte() {
        val s = RglConfigCodec.parse(wse2Ini)
        assertEquals(wse2Ini, RglConfigCodec.serialize(s))
    }

    @Test
    fun aChangeRewritesOnlyItsOwnLine() {
        val s = RglConfigCodec.parse(wse2Ini).copy(battleSize = 1f, cheatMode = true)
        val out = RglConfigCodec.serialize(s)
        val expected = wse2Ini
            .replace("fBattleSize=0.250000", "fBattleSize=1.000000")
            .replace("bCheatMode=false", "bCheatMode=true")
        assertEquals(expected, out)
        assertEquals(s.copy(ini = RglIni.parse(out)), RglConfigCodec.parse(out))
    }

    @Test
    fun aMissingKeyGoesIntoItsSectionAndAMissingSectionIsAdded() {
        val s = RglConfigCodec.parse(wse2Ini).copy(soundVolume = 0.5f, gamma = 2.5f)
        val ini = RglConfigCodec.toIni(s)
        assertEquals("0.500000", ini.get("Sound", "fSoundVolume"))
        assertEquals("2.500000", ini.get("Graphics", "fGamma"))
        val lines = ini.lines
        val sound = lines.indexOf("[Sound]")
        assertTrue(lines.indexOf("fSoundVolume=0.500000") > sound)
        assertEquals("[Graphics]", lines[lines.size - 2])
        // Everything WSE2 wrote is still there, in order.
        val kept = lines.filter { it != "fSoundVolume=0.500000" && it != "[Graphics]" && it != "fGamma=2.500000" }
        assertEquals(RglIni.parse(wse2Ini).lines, kept)
    }

    @Test
    fun aNewFileHoldsOnlyWhatThePlayerChanged() {
        val dir = tempFilesDir()
        assertTrue(RglConfigStore.save(dir, RglConfigState().copy(battleSizeMax = 1000)))
        val text = RglConfigStore.configFile(dir).readText()
        assertEquals("[Battle]\r\niBattleSizeMax=1000\r\n", text)
        assertEquals(1000, RglConfigStore.load(dir).first.battleSizeMax)
        dir.deleteRecursively()
    }

    @Test
    fun keysAndSectionsMatchWithoutCase() {
        val ini = RglIni.parse("[battle]\nibattlesizemax = 600\n")
        assertEquals("600", ini.get("Battle", "iBattleSizeMax"))
        assertEquals(600, RglConfigCodec.fromIni(ini).battleSizeMax)
        assertNull(ini.get("General", "iBattleSizeMax"))
        // The file's own spelling of the key is kept on a rewrite; its LF endings too.
        val out = RglConfigCodec.serialize(RglConfigCodec.fromIni(ini).copy(battleSizeMax = 900))
        assertEquals("[battle]\nibattlesizemax=900\n", out)
    }

    @Test
    fun battleSizeFollowsTheModuleRange() {
        val s = RglConfigState(battleSize = 0.5f, battleSizeMin = 30, battleSizeMax = 150)
        assertEquals(90, s.battleSizeTroops())
        assertEquals(360, s.battleSizeTroops(120..600))
        assertEquals(6000, s.copy(battleSize = 1f).battleSizeTroops(100..6000))
        // WSE2 allows fBattleSize up to 10.0x the module's (max - min) span.
        assertEquals(30..1230, s.battleSizeTroopBounds())
        assertEquals(60..960, s.battleSizeTroopBounds(60..150))
        assertEquals(960, s.copy(battleSize = 10f).battleSizeTroops(60..150))
        val set510 = s.withBattleSizeTroops(510, 60..150)
        assertEquals(5.0f, set510.battleSize, 1e-4f)
        assertEquals(510, set510.battleSizeTroops(60..150))
        val persisted = RglConfigCodec.parse(RglConfigCodec.serialize(set510))
        assertEquals(5.0f, persisted.battleSize, 1e-4f)
        assertEquals(120..600, moduleBattleSizeRange(120, 600))
        assertNull(moduleBattleSizeRange(0, 0))
        assertNull(moduleBattleSizeRange(600, 120))
    }

    @Test
    fun savingKeepsAnUnreadableFile() {
        val dir = tempFilesDir()
        val file = RglConfigStore.configFile(dir)
        // A directory where the file should be stands in for a file that cannot be read.
        java.io.File(file, "inner").mkdirs()
        assertEquals(RglConfigSource.UNREADABLE, RglConfigStore.load(dir).second)
        assertTrue(RglConfigStore.save(dir, RglConfigState(maxFramerate = 90)))
        assertTrue(java.io.File(file.parentFile, file.name + ".unreadable").isDirectory)
        assertEquals(90, RglConfigStore.load(dir).first.maxFramerate)
        dir.deleteRecursively()
    }

    @Test
    fun resetMovesTheFileAsideForWse2ToRewrite() {
        val dir = tempFilesDir()
        val file = RglConfigStore.configFile(dir)
        file.parentFile!!.mkdirs()
        file.writeText(wse2Ini)
        assertTrue(RglConfigStore.reset(dir))
        assertFalse(file.exists())
        assertEquals(wse2Ini, java.io.File(file.parentFile, file.name + ".before_reset").readText())
        assertEquals(RglConfigSource.MISSING, RglConfigStore.load(dir).second)
        assertTrue(RglConfigStore.reset(dir))
        dir.deleteRecursively()
    }

    @Test
    fun qualityPresetsChangePictureSettingsOnly() {
        val base = RglConfigCodec.parse(wse2Ini)
        val low = base.withQualityPreset("low")
        val high = base.withQualityPreset("high")
        assertFalse(low.shadows)
        assertTrue(high.shadows && high.characterShadows && high.particles)
        assertTrue(low.characterDetail < high.characterDetail)
        assertEquals(base.battleSize, high.battleSize, 0f)
        assertEquals(base.battleSizeMax, low.battleSizeMax)
    }

    @Test
    fun qualityPresetsWriteWse2sOwnPresetValues() {
        val base = RglConfigCodec.parse(wse2Ini)
        val medium = RglIni.parse(RglConfigCodec.serialize(base.withQualityPreset("medium")))
        assertEquals("2", medium.get("Graphics", "iPreset"))
        assertEquals("1", medium.get("PostFx", "iHighDynamicRange"))
        assertEquals("2048", medium.get("ShadowMap", "iShadowMapTextureSize"))
        assertEquals("1", medium.get("Graphics", "iShaderQuality"))
        assertEquals("true", medium.get("ShadowMap", "bShadowMap"))
        assertEquals("true", medium.get("FakeCharacterShadows", "bFakeCharacterShadows"))
        assertEquals("0.700000", medium.get("Scene", "fCharacterDetail"))
        val veryHigh = RglIni.parse(RglConfigCodec.serialize(base.withQualityPreset("very_high")))
        assertEquals("4", veryHigh.get("Graphics", "iPreset"))
        assertEquals("2", veryHigh.get("PostFx", "iHighDynamicRange"))
        assertEquals("2", veryHigh.get("PostFx", "iSmaa"))
        assertEquals("0", veryHigh.get("Flora", "iFloraLod"))
        val noHighHdr = RglConfigCodec.parse(
            RglIni.parse(RglConfigCodec.serialize(base)).with("PostFx", "bDisableHighHDR", "true").serialize()
        )
        val capped = RglIni.parse(RglConfigCodec.serialize(noHighHdr.withQualityPreset("high")))
        assertEquals("1", capped.get("PostFx", "iHighDynamicRange"))
        // The launcher's frame-rate setting keeps [General] iMaxFrameRate.
        assertEquals(base.ini.get("General", "iMaxFrameRate"), veryHigh.get("General", "iMaxFrameRate"))
        // Low preset must still write its false/75 defaults on a fresh INI missing those keys.
        val low = RglIni.parse(RglConfigCodec.serialize(base.withQualityPreset("low")))
        assertEquals("1", low.get("Graphics", "iPreset"))
        assertEquals("false", low.get("ShadowMap", "bShadowMap"))
        assertEquals("false", low.get("FakeCharacterShadows", "bFakeCharacterShadows"))
        assertEquals("false", low.get("ParticleSystems", "bParticleSystems"))
        assertEquals("0.100000", low.get("Scene", "fCharacterDetail"))
        assertEquals("75.000000", low.get("Flora", "fFloraDegradeDistance"))
    }

    @Test
    fun duplicateKeysUseLastOccurrenceAndSkipComments() {
        val ini = RglIni.parse("[General]\n;iMaxFrameRate=10\niMaxFrameRate=60\niMaxFrameRate=120\n")
        assertEquals("120", ini.get("General", "iMaxFrameRate"))
        val updated = ini.with("General", "iMaxFrameRate", "90")
        assertEquals("90", updated.get("General", "iMaxFrameRate"))
        assertTrue(updated.lines.contains(";iMaxFrameRate=10"))
    }

    @Test
    fun everyEditedKeyIsDistinct() {
        val keys = RglConfigCodec.EDITED_KEYS.map { it.lowercase() }
        assertEquals(keys.size, keys.toSet().size)
    }

    @Test
    fun perModuleRglConfigFollowsSelectedModuleAndSyncsActive() {
        val dir = tempFilesDir()
        assertTrue(RglConfigStore.saveForModule(dir, "Native", RglConfigState(shadows = true, maxFramerate = 90)))
        assertTrue(RglConfigStore.saveForModule(dir, "Perisno", RglConfigState(shadows = false, maxFramerate = 45)))

        val (nativeCfg, nativeSrc) = RglConfigStore.loadForModule(dir, "Native")
        val (perisnoCfg, perisnoSrc) = RglConfigStore.loadForModule(dir, "Perisno")
        assertEquals(RglConfigSource.LOADED, nativeSrc)
        assertEquals(RglConfigSource.LOADED, perisnoSrc)
        assertTrue(nativeCfg.shadows)
        assertEquals(90, nativeCfg.maxFramerate)
        assertFalse(perisnoCfg.shadows)
        assertEquals(45, perisnoCfg.maxFramerate)

        // Switching back to Native syncs Native's config into WSE2's active rgl_config.ini.
        assertTrue(RglConfigStore.activateModuleConfig(dir, "Native"))
        assertEquals(90, RglConfigStore.load(dir).first.maxFramerate)

        // In-game Options changes reach Native's profile even if the launcher never saw the game
        // return (both processes killed): the next activation copies the active file back first.
        assertTrue(RglConfigStore.save(dir, RglConfigState(shadows = true, maxFramerate = 30)))
        assertTrue(RglConfigStore.activateModuleConfig(dir, "Perisno"))
        assertEquals(30, RglConfigStore.loadForModule(dir, "Native").first.maxFramerate)
        assertEquals(45, RglConfigStore.load(dir).first.maxFramerate)
        assertTrue(RglConfigStore.activateModuleConfig(dir, "Native"))

        // Resetting Perisno leaves Native intact.
        assertTrue(RglConfigStore.resetForModule(dir, "Perisno"))
        assertEquals(RglConfigSource.MISSING, RglConfigStore.loadForModule(dir, "Perisno").second)
        assertEquals(30, RglConfigStore.loadForModule(dir, "Native").first.maxFramerate)
        dir.deleteRecursively()
    }

    @Test
    fun activationLowersTooManyTaskThreadsOnly() {
        val dir = tempFilesDir()
        val file = RglConfigStore.moduleConfigFile(dir, "Native")
        file.parentFile!!.mkdirs()
        fun activated(threads: String, max: Int?): String {
            file.writeText("[Graphics]\r\niRenderBackend=1\r\n[Threads]\r\niNumTaskThreads=$threads\r\niOther=12\r\n")
            RglConfigStore.configFile(dir).delete()
            assertTrue(RglConfigStore.activateModuleConfig(dir, "Native", max))
            return RglConfigStore.configFile(dir).readText()
        }
        fun expected(threads: String) =
            "[Graphics]\r\niRenderBackend=0\r\n[Threads]\r\niNumTaskThreads=$threads\r\niOther=12\r\n"
        assertEquals(expected("3"), activated("12", 3))
        assertEquals(expected("2"), activated("2", 3))
        assertEquals(expected("12"), activated("12", null))
        dir.deleteRecursively()
    }

    @Test
    fun supportsWse2_1158KeysDefaultsAndClamping() {
        val defaults = RglConfigState()
        assertEquals(RglConfigOptions.RENDER_BACKEND_VULKAN, defaults.renderBackend)
        assertTrue(defaults.waterWaves)
        assertTrue(defaults.frameRateIndependentCamera)
        assertTrue(defaults.lookAtHead)
        assertEquals(0, defaults.numPhysicsThreads)

        val ini1158 = listOf(
            "[BattleAi]",
            "bLookAtHead=false",
            "[Graphics]",
            "bBorderlessFullscreen=true",
            "bFlipPresent=true",
            "bWaterWaves=false",
            "iRenderBackend=2",
            "[Input]",
            "bFrameRateIndependentCamera=false",
            "[Threads]",
            "iNumPhysicsThreads=99"
        ).joinToString("\r\n", postfix = "\r\n")

        val parsed = RglConfigCodec.parse(ini1158)
        assertFalse(parsed.lookAtHead)
        assertFalse(parsed.waterWaves)
        assertEquals(RglConfigOptions.RENDER_BACKEND_VULKAN, parsed.renderBackend)
        assertFalse(parsed.frameRateIndependentCamera)
        assertEquals(64, parsed.numPhysicsThreads)

        // Changing supported keys writes only those keys and keeps desktop-only keys verbatim.
        val updated = parsed.copy(
            waterWaves = true,
            lookAtHead = true,
            frameRateIndependentCamera = true,
            numPhysicsThreads = 4
        )
        val out = RglIni.parse(RglConfigCodec.serialize(updated))
        assertEquals("true", out.get("Graphics", "bBorderlessFullscreen"))
        assertEquals("true", out.get("Graphics", "bFlipPresent"))
        assertEquals("true", out.get("Graphics", "bWaterWaves"))
        assertEquals("0", out.get("Graphics", "iRenderBackend"))
        assertEquals("true", out.get("BattleAi", "bLookAtHead"))
        assertEquals("true", out.get("Input", "bFrameRateIndependentCamera"))
        assertEquals("4", out.get("Threads", "iNumPhysicsThreads"))
    }

    @Test
    fun renderBackendAlwaysNormalizesToZero() {
        // Every non-zero value (Windows default 1, DXVK 2 = 2, DXVK 3 = 3, garbage) parses and writes as 0.
        for (raw in listOf("1", "2", "3", "-1", "42", "invalid")) {
            val iniText = "[Graphics]\r\niRenderBackend=$raw\r\n"
            val parsed = RglConfigCodec.parse(iniText)
            assertEquals("raw=$raw should parse as 0", 0, parsed.renderBackend)
            val serialized = RglIni.parse(RglConfigCodec.serialize(parsed))
            assertEquals("raw=$raw should serialize as 0", "0", serialized.get("Graphics", "iRenderBackend"))
        }

        // Programmatic state updates with any non-zero value also write 0.
        for (v in listOf(1, 2, 3)) {
            val out = RglIni.parse(RglConfigCodec.serialize(RglConfigState(renderBackend = v)))
            assertEquals("renderBackend=$v should write 0", "0", out.get("Graphics", "iRenderBackend"))
        }

        // An existing file with iRenderBackend=0 stays byte-for-byte identical; iRenderBackend=2 is rewritten to 0.
        val zeroIni = "[Graphics]\r\niRenderBackend=0\r\n"
        assertEquals(zeroIni, RglConfigCodec.serialize(RglConfigCodec.parse(zeroIni)))
        val twoIni = "[Graphics]\r\niRenderBackend=2\r\n"
        assertEquals(zeroIni, RglConfigCodec.serialize(RglConfigCodec.parse(twoIni)))
    }

    @Test
    fun activateModuleConfigRewritesNonZeroRenderBackendAndLeavesMissingAlone() {
        val dir = tempFilesDir()
        try {
            val modFile = RglConfigStore.moduleConfigFile(dir, "Native")
            modFile.parentFile?.mkdirs()
            val windowsIni = listOf(
                "; Windows WSE2 1.1.5.8 config",
                "[Graphics]",
                "bBorderlessFullscreen=true",
                "iRenderBackend=1",
                "fGamma=2.200000",
                "[Battle]",
                "fBattleSize=1.000000"
            ).joinToString("\r\n", postfix = "\r\n")
            modFile.writeText(windowsIni, Charsets.UTF_8)

            assertTrue(RglConfigStore.activateModuleConfig(dir, "Native"))
            val activeFile = RglConfigStore.configFile(dir)
            assertTrue(activeFile.isFile)
            assertEquals(
                windowsIni.replace("iRenderBackend=1", "iRenderBackend=0"),
                activeFile.readText(Charsets.UTF_8)
            )

            // When a module has no config file, activateModuleConfig leaves the active file absent.
            assertTrue(RglConfigStore.activateModuleConfig(dir, "FreshModule"))
            assertFalse(activeFile.exists())
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun flippingOneNew1158SwitchIn1156FileAddsExactlyOneLineInRightSection() {
        val ini1156 = listOf(
            "[Graphics]",
            "fGamma=2.200000",
            "bInstancing=true",
            "",
            "[BattleAi]",
            "bUseNewAi=true",
            "",
            "[Input]",
            "fMouseSensitivity=0.500000"
        ).joinToString("\r\n", postfix = "\r\n")

        val parsed = RglConfigCodec.parse(ini1156)

        val waterExpected = listOf(
            "[Graphics]",
            "fGamma=2.200000",
            "bInstancing=true",
            "bWaterWaves=false",
            "",
            "[BattleAi]",
            "bUseNewAi=true",
            "",
            "[Input]",
            "fMouseSensitivity=0.500000"
        ).joinToString("\r\n", postfix = "\r\n")
        assertEquals(waterExpected, RglConfigCodec.serialize(parsed.copy(waterWaves = false)))

        val headExpected = listOf(
            "[Graphics]",
            "fGamma=2.200000",
            "bInstancing=true",
            "",
            "[BattleAi]",
            "bUseNewAi=true",
            "bLookAtHead=false",
            "",
            "[Input]",
            "fMouseSensitivity=0.500000"
        ).joinToString("\r\n", postfix = "\r\n")
        assertEquals(headExpected, RglConfigCodec.serialize(parsed.copy(lookAtHead = false)))

        val camExpected = listOf(
            "[Graphics]",
            "fGamma=2.200000",
            "bInstancing=true",
            "",
            "[BattleAi]",
            "bUseNewAi=true",
            "",
            "[Input]",
            "fMouseSensitivity=0.500000",
            "bFrameRateIndependentCamera=false"
        ).joinToString("\r\n", postfix = "\r\n")
        assertEquals(camExpected, RglConfigCodec.serialize(parsed.copy(frameRateIndependentCamera = false)))
    }

    @Test
    fun reportSettingsLineListsOnlyKnownSettings() {
        val line = RunDiagnostics.settingsLine(RglIni.parse(wse2Ini + "[Threads]\r\niNumTaskThreads=5\r\n"))
        assertTrue(line.contains("Battle.fBattleSize=0.250000"))
        assertTrue(line.contains("Sound.fMusicVolume=0.400000"))
        assertTrue(line.contains("Threads.iNumTaskThreads=5"))
        assertFalse(line.contains("sCoreResources"))
        assertFalse(line.contains("\r"))
    }

    @Test
    fun theSavedFrameRateLimitIsReadBack() {
        val dir = kotlin.io.path.createTempDirectory("limit").toFile()
        try {
            assertNull("no file yet", RglConfigStore.activeFrameRateLimit(dir))
            val file = RglConfigStore.configFile(dir)
            file.parentFile?.mkdirs()
            file.writeText("[General]\r\niMaxFrameRate=60\r\n")
            assertEquals(60, RglConfigStore.activeFrameRateLimit(dir))
            assertTrue(RglConfigStore.saveActiveFrameRateLimit(dir, 90))
            assertEquals(90, RglConfigStore.activeFrameRateLimit(dir))
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun reportStartTimeIsReadBack() {
        assertEquals(1700000000123L, RunDiagnostics.startedMs("app version: 1\nrun: now, module Native, started_ms=1700000000123\nx\n"))
        assertNull(RunDiagnostics.startedMs("app version: 1\n"))
    }
}
