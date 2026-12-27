package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.wse2.android.AppLanguage
import org.wse2.android.R
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class Wave2To4UnitTest {

    @get:Rule
    val tmp = TemporaryFolder()

    private fun makeValidSaveBytes(saveName: String, playerName: String, level: Int, day: Int): ByteArray {
        val sn = saveName.toByteArray(Charsets.UTF_8)
        val pn = playerName.toByteArray(Charsets.UTF_8)
        val bb = ByteBuffer.allocate(12 + 4 + sn.size + 4 + pn.size + 8).order(ByteOrder.LITTLE_ENDIAN)
        bb.putInt(0x52445257) // "WRDR"
        bb.putInt(1174)       // save version
        bb.putInt(1174)       // module version
        bb.putInt(sn.size)
        bb.put(sn)
        bb.putInt(pn.size)
        bb.put(pn)
        bb.putInt(level)
        bb.putFloat(((day - 1).coerceAtLeast(0) * 24).toFloat())
        return bb.array()
    }

    private fun makeZip(entries: Map<String, ByteArray>): ByteArray {
        val baos = ByteArrayOutputStream()
        ZipOutputStream(baos).use { zos ->
            for ((name, bytes) in entries) {
                zos.putNextEntry(ZipEntry(name))
                zos.write(bytes)
                zos.closeEntry()
            }
        }
        return baos.toByteArray()
    }

    @Test
    fun userStorageMigration_writesNothingWhenLegacyMissing() {
        val filesDir = tmp.newFolder("fresh_files")
        val copied = UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        assertEquals(0, copied)
        assertFalse(UserStorage.userDir(filesDir).exists())
    }

    @Test
    fun userStorageMigration_copiesOnceWithoutOverwritingExisting() {
        val filesDir = tmp.newFolder("mig_files")
        val legacySav = File(filesDir, "recomp/r4/user/Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav")
        legacySav.parentFile!!.mkdirs()
        legacySav.writeText("LEGACY_SAVE")

        val existingCfg = File(filesDir, "wse2/user/Documents/Mount&Blade Warband/rgl_config.txt")
        existingCfg.parentFile!!.mkdirs()
        existingCfg.writeText("NEWER_CONFIG")
        val legacyCfg = File(filesDir, "recomp/r4/user/Documents/Mount&Blade Warband/rgl_config.txt")
        legacyCfg.parentFile!!.mkdirs()
        legacyCfg.writeText("OLDER_CONFIG")

        val copied = UserStorage.migrateLegacyUserDirIfNeeded(filesDir)
        assertEquals(1, copied)
        val migratedSav = File(filesDir, "wse2/user/Documents/Mount&Blade Warband WSE2/Native/Savegames/sg00.sav")
        assertTrue(migratedSav.isFile)
        assertEquals("LEGACY_SAVE", migratedSav.readText())
        assertEquals("NEWER_CONFIG", existingCfg.readText())
        // Idempotent second call copies 0.
        assertEquals(0, UserStorage.migrateLegacyUserDirIfNeeded(filesDir))
    }

    @Test
    fun saveManager_headerParseAtomicRotationAndRestore() {
        val filesDir = tmp.newFolder("saves_files")
        val target = File(SaveManager.primarySaveDir(filesDir, "Native"), "sg00.sav")
        val v1 = makeValidSaveBytes("Slot 1", "Harlaus", 12, 5)
        val v2 = makeValidSaveBytes("Slot 1", "Harlaus", 14, 10)
        val v3 = makeValidSaveBytes("Slot 1", "Harlaus", 16, 15)
        val v4 = makeValidSaveBytes("Slot 1", "Harlaus", 18, 20)

        assertTrue(SaveManager.writeAtomicWithBackup(target, v1))
        assertTrue(SaveManager.writeAtomicWithBackup(target, v2))
        assertTrue(SaveManager.writeAtomicWithBackup(target, v3))
        assertTrue(SaveManager.writeAtomicWithBackup(target, v4))

        val listed = SaveManager.listSaves(filesDir, "Native")
        assertEquals(1, listed.size)
        val slot = listed.first()
        assertTrue(slot.header.valid)
        assertEquals("Harlaus", slot.header.playerName)
        assertEquals(18, slot.header.playerLevel)
        assertEquals(20, slot.header.day)
        assertEquals(3, slot.backups.size)
        assertTrue(SaveManager.backupBytesUsed(filesDir) > 0L)

        // Restore .bak1 (which holds v3: level 16, day 15)
        val (ok, _) = SaveManager.restoreBackup(slot.backups.first().file, slot.file, RuntimeEnvironment.getApplication())
        assertTrue(ok)
        val afterRestore = SaveManager.inspectSaveFile(slot.file)
        assertTrue(afterRestore.valid)
        assertEquals(16, afterRestore.playerLevel)
        assertEquals(15, afterRestore.day)

        val cleared = SaveManager.clearAllBackups(filesDir)
        assertEquals(3, cleared)
        assertEquals(0L, SaveManager.backupBytesUsed(filesDir))
    }

    @Test
    fun saveManager_deleteKeepsTheSaveRestorable() {
        val filesDir = tmp.newFolder("saves_delete")
        val target = File(SaveManager.primarySaveDir(filesDir, "Native"), "sg01.sav")
        assertTrue(SaveManager.writeAtomicWithBackup(target, makeValidSaveBytes("Slot 2", "Ymira", 7, 3)))

        assertTrue(SaveManager.deleteSlotKeepingBackup(target))
        assertFalse(target.exists())

        // The deleted slot is still listed, with its backup, so the player can bring it back.
        val listed = SaveManager.listSaves(filesDir, "Native")
        assertEquals(1, listed.size)
        val slot = listed.first()
        assertTrue(slot.deleted)
        assertEquals("sg01.sav", slot.fileName)
        assertEquals(1, slot.backups.size)
        assertEquals("Ymira", slot.header.playerName)

        val (ok, _) = SaveManager.restoreBackup(slot.backups.first().file, slot.file, RuntimeEnvironment.getApplication())
        assertTrue(ok)
        assertTrue(target.isFile)
        assertEquals(7, SaveManager.inspectSaveFile(target).playerLevel)
        assertFalse(SaveManager.listSaves(filesDir, "Native").first().deleted)
    }

    @Test
    fun preparedZipVerifier_acceptsValidAndRefusesMissingOrTamperedManifest() {
        val soDir = tmp.newFolder("so_dir")
        val texDir = tmp.newFolder("tex_dir")

        val soBytes = "FAKE_ARM64_SO_PAYLOAD".toByteArray()
        val keyBytes = "FAKE_KEY_V1".toByteArray()
        val manifestJson = JSONObject()
            .put("format", 1)
            .put("created_utc", "2026-11-26T00:00:00Z")
            .put("translator_fingerprint", "testfp")
            .put(
                "files",
                JSONObject()
                    .put("exe_w000.so", PreparedZipVerifier.sha256Hex(soBytes))
                    .put("exe_w000.key", PreparedZipVerifier.sha256Hex(keyBytes))
            )
            .toString()

        // 1. Missing manifest.json -> refused cleanly, nothing installed.
        val noManifestZip = makeZip(mapOf("exe_w000.so" to soBytes, "exe_w000.key" to keyBytes))
        val r1 = PreparedZipVerifier.verifyAndExtract(ByteArrayInputStream(noManifestZip), soDir, texDir)
        assertFalse(r1.ok)
        assertFalse(File(soDir, "exe_w000.so").exists())

        // 2. Tampered .so payload -> refused cleanly, nothing installed.
        val tamperedZip = makeZip(
            mapOf(
                "manifest.json" to manifestJson.toByteArray(),
                "exe_w000.so" to "TAMPERED_BYTES".toByteArray(),
                "exe_w000.key" to keyBytes
            )
        )
        val r2 = PreparedZipVerifier.verifyAndExtract(ByteArrayInputStream(tamperedZip), soDir, texDir)
        assertFalse(r2.ok)
        assertTrue(r2.error.contains("SHA-256"))
        assertFalse(File(soDir, "exe_w000.so").exists())

        // 3. Valid archive -> verified and committed.
        val validZip = makeZip(
            mapOf(
                "manifest.json" to manifestJson.toByteArray(),
                "exe_w000.so" to soBytes,
                "exe_w000.key" to keyBytes
            )
        )
        val r3 = PreparedZipVerifier.verifyAndExtract(ByteArrayInputStream(validZip), soDir, texDir)
        assertTrue(r3.error, r3.ok)
        assertEquals(1, r3.partsImported)
        assertTrue(File(soDir, "exe_w000.so").isFile)
        assertTrue(File(soDir, "exe_w000.key").isFile)
    }

    @Test
    fun moduleProfileStore_roundTripsPerModuleProfiles() {
        val filesDir = tmp.newFolder("profile_files")
        assertNull(ModuleProfileStore.loadTouchLayoutJson(filesDir, "Prophesy of Pendor"))

        val layoutJson = """{"v":1,"buttons":{"attack":[0.85,0.72,0.14,1]}}"""
        assertTrue(ModuleProfileStore.saveTouchLayoutJson(filesDir, "Prophesy of Pendor", layoutJson))
        assertEquals(layoutJson, ModuleProfileStore.loadTouchLayoutJson(filesDir, "Prophesy of Pendor"))
        assertNull(ModuleProfileStore.loadTouchLayoutJson(filesDir, "Native"))

        val pic = ModulePicturePrefs(sharpen = false, fxaa = true, targetFps = 90)
        assertTrue(ModuleProfileStore.savePicturePrefs(filesDir, "Prophesy of Pendor", pic))
        val loadedPic = ModuleProfileStore.loadPicturePrefs(filesDir, "Prophesy of Pendor")
        assertEquals(pic, loadedPic)

        // Legacy saved picture_prefs.json carrying removed `resolutionIndex` still loads cleanly.
        val legacyFile = File(UserStorage.moduleProfileDir(filesDir, "LegacyMod"), "picture_prefs.json")
        legacyFile.parentFile?.mkdirs()
        legacyFile.writeText("""{"resolutionIndex":3,"sharpen":false,"fxaa":true,"targetFps":90}""")
        assertEquals(pic, ModuleProfileStore.loadPicturePrefs(filesDir, "LegacyMod"))

        // Legacy performance.json with removed render_scale / dynamic_resolution_enabled still parses cleanly.
        val legacyPerf = PerformanceUiState.fromJson(
            """{"version":"1","frame_rate_cap":"90","render_scale":"0.75","dynamic_resolution_enabled":"true","min_resolution_scale":"0.65","max_texture_size":"1024"}"""
        )
        assertEquals(90, legacyPerf.frameRateCapHz)
        assertEquals(1024, legacyPerf.maxTextureSize)

        val ctrl = ModuleControlsPrefs(touchOpacity = 0.8f, buttonScale = 1.2f, gyroEnabled = true, hapticStrength = 85)
        assertTrue(ModuleProfileStore.saveControlsPrefs(filesDir, "Prophesy of Pendor", ctrl))
        val loadedCtrl = ModuleProfileStore.loadControlsPrefs(filesDir, "Prophesy of Pendor")
        assertEquals(0.8f, loadedCtrl.touchOpacity, 0.001f)
        assertEquals(1.2f, loadedCtrl.buttonScale, 0.001f)
        assertTrue(loadedCtrl.gyroEnabled)
        assertEquals(85, loadedCtrl.hapticStrength)
        assertNotNull(UserStorage.moduleProfileDir(filesDir, "Prophesy of Pendor"))
    }

    @Test
    fun moduleProfileDir_keepsNonLatinModuleNamesApart() {
        val filesDir = tmp.newFolder("nonlatin_profiles")
        // Both were "__" up to v0.1.18; what was saved there stays with each of them.
        val shared = File(UserStorage.profilesRoot(filesDir), "__")
        shared.mkdirs()
        File(shared, "touch_layout.json").writeText("old")
        assertEquals("old", ModuleProfileStore.loadTouchLayoutJson(filesDir, "\u5979\u57CE"))
        assertEquals("old", ModuleProfileStore.loadTouchLayoutJson(filesDir, "\u4E09\u56FD"))
        assertTrue(ModuleProfileStore.saveTouchLayoutJson(filesDir, "\u5979\u57CE", "new"))
        assertEquals("new", ModuleProfileStore.loadTouchLayoutJson(filesDir, "\u5979\u57CE"))
        assertEquals("old", ModuleProfileStore.loadTouchLayoutJson(filesDir, "\u4E09\u56FD"))
        assertEquals("Prophesy_of_Pendor", UserStorage.moduleProfileDir(filesDir, "Prophesy of Pendor").name)
    }

    @Test
    fun importSlot_neverReplacesASaveWhileAnotherSlotIsFree() {
        fun slot(i: Int, deleted: Boolean = false) = SaveSlotEntry(
            "Native", File("sg0$i.sav"), "sg0$i.sav", 1L, 1L, SaveHeaderInfo(valid = true), emptyList(), deleted
        )
        assertEquals("sg01.sav", SaveManager.importSlot(listOf(slot(0), slot(2, deleted = true))))
        assertEquals("sg05.sav", SaveManager.importSlot((0..8).map { slot(it, deleted = it == 5) }))
        assertEquals("sg00.sav", SaveManager.importSlot((0..8).map { slot(it) }))
    }

    @Test
    fun userStorage_pgoAndCrashReportPathsStayInsideUserDir() {
        val filesDir = tmp.newFolder("diag_files")
        val pgo = UserStorage.pgoProfileFile(filesDir)
        val crash = UserStorage.crashReportFile(filesDir)
        assertTrue(pgo.absolutePath.startsWith(UserStorage.userDir(filesDir).absolutePath))
        assertTrue(crash.absolutePath.startsWith(UserStorage.userDir(filesDir).absolutePath))
        assertEquals("wse_pgo.txt", pgo.name)
        assertEquals("crash_report.txt", crash.name)
    }

    @Test
    fun preparedZipVerifier_acceptsPgoHotBatchesAndProfile() {
        fun buildZip(manifestPgoHashOverride: String? = null): ByteArray {
            val soBytes = byteArrayOf(0x7F, 'E'.code.toByte(), 'L'.code.toByte(), 'F'.code.toByte())
            val keyBytes = "lifter 961e7bb2d5a391e4\n".toByteArray(Charsets.UTF_8)
            val pgoBytes = "# WSE2 PGO v1\n0x140001000 42\n".toByteArray(Charsets.UTF_8)
            val filesObj = JSONObject()
                .put("exe_hot_0.so", PreparedZipVerifier.sha256Hex(soBytes))
                .put("exe_hot_0.key", PreparedZipVerifier.sha256Hex(keyBytes))
                .put(
                    PreparedZipVerifier.PGO_PROFILE_NAME,
                    manifestPgoHashOverride ?: PreparedZipVerifier.sha256Hex(pgoBytes)
                )
            val manifestJson = JSONObject()
                .put("format", 1)
                .put("created_utc", "2026-11-27T00:00:00Z")
                .put("translator_fingerprint", "lifter 961e7bb2d5a391e4")
                .put("files", filesObj)
                .toString()
                .toByteArray(Charsets.UTF_8)
            val baos = ByteArrayOutputStream()
            ZipOutputStream(baos).use { z ->
                for ((name, bytes) in listOf(
                    PreparedZipVerifier.MANIFEST_NAME to manifestJson,
                    "exe_hot_0.so" to soBytes,
                    "exe_hot_0.key" to keyBytes,
                    PreparedZipVerifier.PGO_PROFILE_NAME to pgoBytes
                )) {
                    z.putNextEntry(ZipEntry(name))
                    z.write(bytes)
                    z.closeEntry()
                }
            }
            return baos.toByteArray()
        }

        val root = tmp.newFolder("pgo_zip_ok")
        val soDir = File(root, "so")
        val texDir = File(root, "tex")
        val pgoDest = File(root, "user/wse_pgo.txt")
        val okRes = PreparedZipVerifier.verifyAndExtract(
            zipStream = ByteArrayInputStream(buildZip()),
            soDir = soDir,
            texDir = texDir,
            pgoProfileDest = pgoDest
        )
        assertTrue(okRes.error, okRes.ok)
        assertEquals(1, okRes.partsImported)
        assertTrue(File(soDir, "exe_hot_0.so").isFile)
        assertTrue(File(soDir, "exe_hot_0.key").isFile)
        assertTrue(pgoDest.isFile)
        assertTrue(pgoDest.readText().contains("0x140001000 42"))

        val badRoot = tmp.newFolder("pgo_zip_bad")
        val badPgoDest = File(badRoot, "user/wse_pgo.txt")
        val badRes = PreparedZipVerifier.verifyAndExtract(
            zipStream = ByteArrayInputStream(buildZip("0".repeat(64))),
            soDir = File(badRoot, "so"),
            texDir = File(badRoot, "tex"),
            pgoProfileDest = badPgoDest
        )
        assertFalse(badRes.ok)
        assertFalse(badPgoDest.exists())
    }

    @Test
    fun controlsEditorCodecRoundTripsCustomNamesIconsThemeAndPreservesUnknownButtons() {
        val seedJson = """
            {
              "version": 2,
              "buttons": {
                "mod_shield_bash": {"nx": 0.72, "ny": 0.44, "size": 0.11, "label": "Bash", "icon": "warcry"}
              },
              "meta": {"custom_extra": "keep_me"}
            }
        """.trimIndent()
        val (initialBtns, _) = ControlsEditorCodec.parseLayout(seedJson)
        val modified = initialBtns.map { b ->
            if (b.id == "attack") {
                b.copy(label = "Strike", icon = "warcry", customIcon = true, customFillHex = "#112233", customRimHex = "#DDEEFF")
            } else {
                b
            }
        }
        val theme = ControlsEditorCodec.THEME_PRESETS[1] // Midnight
        val json = ControlsEditorCodec.serializeLayout(modified, theme, existingJson = seedJson)
        val (parsedBtns, parsedTheme) = ControlsEditorCodec.parseLayout(json)
        val atk = parsedBtns.first { it.id == "attack" }
        assertEquals("Strike", atk.label)
        assertEquals("warcry", atk.icon)
        assertTrue(atk.customIcon)
        assertEquals("#112233", atk.customFillHex)
        assertEquals("#DDEEFF", atk.customRimHex)
        assertEquals(theme.fill, parsedTheme.fill)
        assertEquals(theme.wheelActive, parsedTheme.wheelActive)
        // Unknown buttons (like detected mod_* buttons) and unknown meta keys survive round-trip.
        val root = org.json.JSONObject(json)
        val modBtn = root.getJSONObject("buttons").optJSONObject("mod_shield_bash")
        assertTrue(modBtn != null && modBtn.optString("label") == "Bash")
        assertEquals("keep_me", root.getJSONObject("meta").optString("custom_extra"))
    }

    @Test
    fun controlsEditorExposesSecondaryMenuButtonsAndMultilingualLabels() {
        val defaults = ControlsEditorCodec.defaultButtons()
        val ids = defaults.map { it.id }.toSet()
        for (expected in listOf(
            "orders_up", "orders_choose", "orders_down", "orders_back",
            "cheat_menu", "cheat_heal", "cheat_teleport", "cheat_gold", "cheat_party_xp",
            "mod_menu", "next_shield", "chat", "orders_more", "soft_keyboard"
        )) {
            assertTrue("Expected secondary/optional button $expected in ControlsEditorCodec", ids.contains(expected))
        }
        val renamed = defaults.map { b ->
            when (b.id) {
                "orders_up" -> b.copy(label = "上移")
                "orders_choose" -> b.copy(label = "Выбор")
                "cheat_heal" -> b.copy(label = "الشفاء")
                "soft_keyboard" -> b.copy(label = "キーボード")
                else -> b
            }
        }
        val json = ControlsEditorCodec.serializeLayout(renamed, ControlsEditorCodec.THEME_PRESETS.first())
        val (reparsed, _) = ControlsEditorCodec.parseLayout(json)
        assertEquals("上移", reparsed.first { it.id == "orders_up" }.label)
        assertEquals("Выбор", reparsed.first { it.id == "orders_choose" }.label)
        assertEquals("الشفاء", reparsed.first { it.id == "cheat_heal" }.label)
        assertEquals("キーボード", reparsed.first { it.id == "soft_keyboard" }.label)
    }

    @Test
    fun controlsEditorAddsChangesAndDeletesUserButtons() {
        val theme = ControlsEditorCodec.THEME_PRESETS.first()
        val base = ControlsEditorCodec.defaultButtons()
        assertTrue(ControlsEditorCodec.canAddUserButton(base, EditorScene.BATTLE))
        assertFalse(ControlsEditorCodec.canAddUserButton(base, EditorScene.CHEATS))
        val first = ControlsEditorCodec.newUserButton(base, EditorScene.BATTLE, "", 0x0E)
        assertEquals("Backspace", first.label)
        val second = ControlsEditorCodec.newUserButton(base + first, EditorScene.CAMPAIGN_MAP, "兵力", 0x30, needCtrl = true)
        assertEquals("Ctrl+B", second.keyDescription)

        val json = ControlsEditorCodec.serializeLayout(base + first.copy(nx = 0.5f) + second, theme)
        val (parsed, _) = ControlsEditorCodec.parseLayout(json)
        val p1 = parsed.first { it.id == first.id }
        val p2 = parsed.first { it.id == second.id }
        assertEquals(0x0E, p1.dikCode)
        assertEquals(0.5f, p1.nx, 0.001f)
        assertEquals(EditorScene.BATTLE, p1.scene)
        assertEquals("兵力", p2.label)
        assertEquals(EditorScene.CAMPAIGN_MAP, p2.scene)
        assertTrue(p2.needCtrl && !p2.needShift && !p2.needAlt)

        // Deleting one keeps it deleted, though the old file still lists it.
        val after = ControlsEditorCodec.serializeLayout(parsed.filter { it.id != first.id }, theme, existingJson = json)
        val ids = ControlsEditorCodec.parseLayout(after).first.map { it.id }
        assertFalse(ids.contains(first.id))
        assertTrue(ids.contains(second.id))
    }

    @Test
    fun touchIconCatalogExposesAllBuiltInIconsIncludingOldIcons() {
        val keys = TouchIconCatalog.ALL.map { it.key }
        assertEquals(79 + TouchIconExtras.ICONS.size, keys.size)
        assertTrue(TouchIconExtras.ICONS.size >= 100)
        assertEquals(TouchIconExtras.ICONS.map { it.key }.toSet(), TouchIconExtras.STEPS.keys)
        for ((key, steps) in TouchIconExtras.STEPS) {
            assertTrue("Bad steps for $key", steps.isNotEmpty() && steps.size % 7 == 0)
        }
        assertEquals(keys.size, keys.toSet().size)
        assertEquals(TouchIconCatalog.ALL.size, ControlsEditorCodec.BUILTIN_ICON_CHOICES.size)
        for (legacyKey in listOf("leave", "cancel", "give_all", "up", "down", "left", "right", "select", "orders_more", "keyboard", "chat")) {
            assertTrue("Missing built-in icon $legacyKey", keys.contains(legacyKey))
        }
        assertEquals("leave", TouchIconCatalog.canonicalKey("door_exit"))
        assertEquals("cancel", TouchIconCatalog.canonicalKey("cancel_x"))
        assertEquals("orders", TouchIconCatalog.canonicalKey("banner_orders"))
        for (cat in TouchIconCategory.entries.filter { it != TouchIconCategory.ALL }) {
            assertTrue("Empty category $cat", TouchIconCatalog.ALL.any { it.category == cat })
        }
    }

    @Test
    fun classifyInputDeviceIgnoresVirtualAndInternalKeyboards() {
        // Android's built-in Virtual keyboard (id=-1) must NOT report "Keyboard connected".
        val virtualKbd = classifyInputDevice(
            isVirtual = true,
            isExternal = false,
            sources = android.view.InputDevice.SOURCE_KEYBOARD,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC,
            hasAlphaKeys = true
        )
        assertFalse(virtualKbd.hasKeyboard)
        assertFalse(virtualKbd.hasController)
        assertFalse(virtualKbd.hasMouse)

        // Internal non-external vendor keypad/sensor node with ALPHABETIC type must NOT trigger.
        val internalKbd = classifyInputDevice(
            isVirtual = false,
            isExternal = false,
            sources = android.view.InputDevice.SOURCE_KEYBOARD,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC,
            hasAlphaKeys = true
        )
        assertFalse(internalKbd.hasKeyboard)

        // External USB/BT alphabetic keyboard with real letter keys MUST trigger.
        val usbKbd = classifyInputDevice(
            isVirtual = false,
            isExternal = true,
            sources = android.view.InputDevice.SOURCE_KEYBOARD,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC,
            hasAlphaKeys = true
        )
        assertTrue(usbKbd.hasKeyboard)

        // External non-alphabetic device (e.g. headset media buttons) must NOT trigger keyboard.
        val mediaBtns = classifyInputDevice(
            isVirtual = false,
            isExternal = true,
            sources = android.view.InputDevice.SOURCE_KEYBOARD,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_NON_ALPHABETIC,
            hasAlphaKeys = false
        )
        assertFalse(mediaBtns.hasKeyboard)

        // External mouse and non-virtual gamepad (including built-in handheld pads) MUST trigger.
        val extMouse = classifyInputDevice(
            isVirtual = false,
            isExternal = true,
            sources = android.view.InputDevice.SOURCE_MOUSE,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_NONE,
            hasAlphaKeys = false
        )
        assertTrue(extMouse.hasMouse)
        val builtInPad = classifyInputDevice(
            isVirtual = false,
            isExternal = false,
            sources = android.view.InputDevice.SOURCE_GAMEPAD,
            keyboardType = android.view.InputDevice.KEYBOARD_TYPE_NONE,
            hasAlphaKeys = false
        )
        assertTrue(builtInPad.hasController)
    }

    @Test
    fun appLanguage_orderPersistsAndWrapsLocale() {
        assertEquals(
            listOf("", "en", "ru", "zh-CN", "es", "pt-BR", "de", "ja", "ar"),
            AppLanguage.OPTIONS.map { it.tag }
        )
        assertEquals("Русский", AppLanguage.OPTIONS[2].nativeLabel)

        val app = RuntimeEnvironment.getApplication()
        AppLanguage.setTag(app, "")
        assertEquals("", AppLanguage.getTag(app))

        AppLanguage.setTag(app, "ru")
        assertEquals("ru", AppLanguage.getTag(app))
        val wrappedRu = AppLanguage.wrap(app)
        assertEquals("ru", wrappedRu.resources.configuration.locales[0].language)
        assertEquals("Главная", wrappedRu.getString(R.string.tab_home))
        assertEquals("Главная", AppLanguage.getString(app, R.string.tab_home))

        AppLanguage.setTag(app, "zh-CN")
        assertEquals("zh-CN", AppLanguage.getTag(app))
        val wrappedZh = AppLanguage.wrap(app)
        assertEquals("zh", wrappedZh.resources.configuration.locales[0].language)
        assertEquals("CN", wrappedZh.resources.configuration.locales[0].country)

        // Unknown tags normalize back to system default.
        AppLanguage.setTag(app, "xx-INVALID")
        assertEquals("", AppLanguage.getTag(app))
    }

    @Test
    fun saveManager_sanitizeAndListCharacters() {
        assertEquals("aono.txt", SaveManager.sanitizeCharacterFileName("aono.txt"))
        assertEquals("aono.txt", SaveManager.sanitizeCharacterFileName("/storage/emulated/0/Download/aono.txt"))
        assertEquals("بطل.txt", SaveManager.sanitizeCharacterFileName("بطل.txt"))
        assertEquals("Hero.txt", SaveManager.sanitizeCharacterFileName("Hero .txt"))
        assertNull(SaveManager.sanitizeCharacterFileName("Hero"))
        assertNull(SaveManager.sanitizeCharacterFileName("foo.sav"))
        assertNull(SaveManager.sanitizeCharacterFileName("../evil.txt"))
        assertNull(SaveManager.sanitizeCharacterFileName("foo..bar.txt"))
        assertNull(SaveManager.sanitizeCharacterFileName(".txt"))
        assertNull(SaveManager.sanitizeCharacterFileName(""))

        val filesDir = tmp.newFolder("chars_files")
        val wse2Dir = SaveManager.primaryCharacterDir(filesDir).apply { mkdirs() }
        val legacyDir = SaveManager.characterDirs(filesDir)[1].apply { mkdirs() }
        File(legacyDir, "legacy.txt").writeText("name = Legacy\n")
        File(wse2Dir, "aono.txt").writeText("name = Aono\n")
        File(wse2Dir, "ignore.sav").writeText("not a character")

        val listed = SaveManager.listCharacters(filesDir)
        assertEquals(listOf("aono.txt", "legacy.txt"), listed.map { it.fileName })
    }

    @Test
    fun characterFileNames_keepThePlayersName() {
        // As the game saved them up to 0.1.24, with the game in English and in Russian.
        fun scrambled(name: String, codePage: String): String =
            name.toByteArray(Charsets.UTF_8).map { b ->
                String(byteArrayOf(b), charset(codePage)).first()
                    .let { if (it == '\uFFFD') (b.toInt() and 0xFF).toChar() else it }
            }.joinToString("")

        val names = listOf("\u0418\u0432\u0430\u043D", "\u041C\u0430\u0440\u0438\u044F", "\u5F20\u4E09", "Ye\u015Fim G\u00FCl")
        for (name in names) {
            for (page in listOf("windows-1252", "windows-1251")) {
                assertEquals(name, CharacterFileNames.unscramble(scrambled(name, page)))
                assertEquals("$name.txt", SaveManager.sanitizeCharacterFileName(scrambled(name, page) + ".txt"))
            }
            assertEquals(name, CharacterFileNames.unscramble(name))
            assertEquals("$name.txt", SaveManager.sanitizeCharacterFileName("$name.txt"))
        }
        assertEquals("Sir D'Arc.txt", SaveManager.sanitizeCharacterFileName("Sir D'Arc.txt"))
        // The name inside the file decides what a second copy or a short name really is.
        assertEquals("Hero.txt", SaveManager.sanitizeCharacterFileName("Hero (1).txt", "Hero"))
        assertEquals("Hero (1).txt", SaveManager.sanitizeCharacterFileName("Hero (1).txt", "Hero_(1)"))
        assertEquals("Hero (1).txt", SaveManager.sanitizeCharacterFileName("Hero (1).txt"))
        val copy = scrambled(names[0], "windows-1251") + " (2).txt"
        assertEquals(names[0] + ".txt", SaveManager.sanitizeCharacterFileName(copy, names[0]))
        val umlaut = "J\u00F6rg"
        assertEquals("$umlaut.txt", SaveManager.sanitizeCharacterFileName(scrambled(umlaut, "windows-1252") + ".txt", umlaut))
        // Real names that look scrambled.
        val lookalikes = listOf("\u041B\u0456", "\u041A\u0451", "R\u00D3\u017BA", "J\u00D3\u0179EF")
        for (name in lookalikes) {
            assertEquals("$name.txt", SaveManager.sanitizeCharacterFileName("$name.txt"))
            assertEquals("$name.txt", SaveManager.sanitizeCharacterFileName("$name.txt", name))
        }
        assertEquals("My_Hero", CharacterFileNames.nameInside(" charfile_version = 1\r\nname = My_Hero\r\nxp = 5\r\n"))
        assertNull(CharacterFileNames.nameInside("xp = 5\n"))
        assertEquals("Hero.txt", SaveManager.sanitizeCharacterFileName("He?ro.txt"))

        val filesDir = tmp.newFolder("chars_scrambled")
        val dir = SaveManager.primaryCharacterDir(filesDir).apply { mkdirs() }
        File(dir, scrambled(names[0], "windows-1252") + ".txt").apply { writeText("old") }.setLastModified(1_000_000L)
        File(dir, scrambled(names[0], "windows-1251") + ".txt").apply { writeText("new") }.setLastModified(2_000_000L)
        File(dir, scrambled(names[1], "windows-1251") + ".txt").writeText("scrambled")
        File(dir, names[1] + ".txt").writeText("real")
        File(dir, lookalikes[0] + ".txt").writeText("name = ${lookalikes[0]}\n")
        File(dir, scrambled(umlaut, "windows-1252") + ".txt").writeText("charfile_version = 1\nname = $umlaut\n")
        SaveManager.repairCharacterNames(filesDir)
        assertTrue(File(dir, lookalikes[0] + ".txt").isFile)
        assertTrue(File(dir, "$umlaut.txt").isFile)
        assertEquals("new", File(dir, names[0] + ".txt").readText())
        assertEquals("real", File(dir, names[1] + ".txt").readText())
        assertEquals(6, dir.listFiles()?.size)
    }

    @Test
    fun characterFileCodec_roundTripsLosslesslyAndEditsTargetedFields() {
        val raw = listOf(
            "charfile_version = 1",
            "name = Aono",
            "money = 500",
            "# mod comment",
            "strength = 12",
            "path-finding = 3",
            "one_handed_weapons = 120",
            "custom_mod_flag = 7",
            "face_key_1 = 0x0000000000000000"
        ).joinToString("\r\n") + "\r\n"

        val doc = CharacterFileCodec.parse(raw)
        assertEquals("\r\n", doc.lineEnding)
        assertTrue(doc.trailingNewline)
        assertEquals(raw, CharacterFileCodec.serialize(doc, emptyMap()))

        val byKey = doc.fields.associateBy { it.key }
        assertEquals(CharacterSection.PROFILE, byKey.getValue("money").section)
        assertEquals(CharacterSection.ATTRIBUTES, byKey.getValue("strength").section)
        assertEquals(CharacterSection.SKILLS, byKey.getValue("path-finding").section)
        assertEquals(CharacterSection.WEAPONS, byKey.getValue("one_handed_weapons").section)
        assertEquals(CharacterSection.OTHER, byKey.getValue("custom_mod_flag").section)
        assertFalse(byKey.getValue("face_key_1").isNumeric)

        val edited = CharacterFileCodec.serialize(
            doc,
            mapOf(
                byKey.getValue("name").lineIndex to "Sir Aono\r\nevil = 1",
                byKey.getValue("money").lineIndex to "99999",
                byKey.getValue("strength").lineIndex to "30"
            )
        )
        assertTrue(edited.contains("name = Sir Aonoevil = 1\r\n"))
        assertTrue(edited.contains("money = 99999\r\n"))
        assertTrue(edited.contains("strength = 30\r\n"))
        assertTrue(edited.contains("# mod comment\r\n"))
        assertTrue(edited.contains("custom_mod_flag = 7\r\n"))
    }
}
