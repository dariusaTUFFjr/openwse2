package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.annotation.Config
import java.io.File

/** Copying one module's touch layout to another (issue 24). */
@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class CopyTouchLayoutTest {

    @get:Rule
    val tmp = TemporaryFolder()

    private fun modKey(id: String, dik: Int) = ModKeybindDef(id = id, label = id, dikCode = dik)

    @Test
    fun copiesGameAndPlayerButtonsAndKeepsThisModsOwnKeys() {
        val sourceButtons = ControlsEditorCodec.defaultButtons().map {
            if (it.id == "attack") it.copy(nx = 0.5f, ny = 0.6f, sizeShort = 0.2f, label = "Hit") else it
        }.let { it + ControlsEditorCodec.newUserButton(it, EditorScene.BATTLE, "Potion", 0x19) } +
            ControlsEditorCodec.modButtonsFromCatalog(listOf(modKey("source_key", 0x20)))
        val source = ControlsEditorCodec.serializeLayout(
            sourceButtons, ControlsEditorCodec.THEME_PRESETS[1], wheelLabels = emptyMap()
        )
        // This module has a key button of its own and a player's button that the source replaces.
        val own = ControlsEditorCodec.defaultButtons().let {
            it + ControlsEditorCodec.newUserButton(it, EditorScene.BATTLE, "Old", 0x30)
        } + ControlsEditorCodec.modButtonsFromCatalog(listOf(modKey("own_key", 0x21)))

        val copied = ControlsEditorCodec.copyLayout(source, own)
        assertNotNull(copied)
        val byId = copied!!.buttons.associateBy { it.id }
        val attack = byId.getValue("attack")
        assertEquals(0.5f, attack.nx, 0.001f)
        assertEquals(0.2f, attack.sizeShort, 0.001f)
        assertEquals("Hit", attack.label)
        val players = copied.buttons.filter { it.isUserButton }
        assertEquals(listOf("Potion" to 0x19), players.map { it.label to it.dikCode })
        assertTrue("this module's key stays", "own_key" in byId)
        assertFalse("the other module's key is not taken over", "source_key" in byId)
        assertFalse("own_key" in copied.copiedIds)
        assertEquals(copied.buttons.size, copied.buttons.map { it.id }.toSet().size)
        assertEquals(ControlsEditorCodec.THEME_PRESETS[1].fill, copied.theme.fill)

        // What is saved reads back the same.
        val base = ControlsEditorCodec.baseAfterCopy(
            ControlsEditorCodec.serializeLayout(own, TouchThemeSpec(), wheelLabels = emptyMap())
        )
        val saved = ControlsEditorCodec.serializeLayout(copied.buttons, copied.theme, existingJson = base)
        assertFalse("the other module's key is not saved either", "source_key" in saved)
        val (again, _) = ControlsEditorCodec.parseLayout(saved, listOf(modKey("own_key", 0x21)))
        assertEquals("Hit", again.first { it.id == "attack" }.label)
        assertTrue(again.any { it.id == "own_key" })
    }

    @Test
    fun aDamagedLayoutIsNotCopied() {
        assertNull(ControlsEditorCodec.copyLayout("not json", emptyList()))
        assertNull(ControlsEditorCodec.copyLayout("{}", emptyList()))
    }

    @Test
    fun listsOtherModulesWithALayoutUnderTheirRealNames() {
        val files = tmp.newFolder("files")
        val native = "Native"
        val spaced = "Persistent Kingdoms"
        val russian = "Русский мод"
        for (m in listOf(native, spaced, russian)) {
            assertTrue(ModuleProfileStore.saveTouchLayoutJson(files, m, "{\"buttons\":{}}"))
        }
        ModuleProfileStore.saveControlsPrefs(files, "No Layout", ModuleControlsPrefs())
        assertEquals(
            listOf(spaced, russian),
            ModuleProfileStore.touchLayoutSources(files, native).map { it.name }
        )
        // A profile of an older version has no name file: the installed modules give the name.
        assertTrue(File(UserStorage.moduleProfileDir(files, spaced), "module_name.txt").delete())
        assertTrue(File(UserStorage.moduleProfileDir(files, russian), "module_name.txt").delete())
        assertEquals(
            listOf(spaced, russian),
            ModuleProfileStore.touchLayoutSources(files, native, listOf(native, spaced, russian)).map { it.name }
        )
    }

    @Test
    fun theLauncherNotesTheNamesOfOlderLayouts() {
        val files = tmp.newFolder("files")
        val russian = "Русский мод"
        ModuleProfileStore.saveTouchLayoutJson(files, russian, "{\"buttons\":{}}")
        assertTrue(File(UserStorage.moduleProfileDir(files, russian), "module_name.txt").delete())
        ModuleProfileStore.rememberModuleNames(files, listOf("Native", russian))
        assertEquals(listOf(russian), ModuleProfileStore.touchLayoutSources(files, "Native").map { it.name })
        assertFalse("no profile is made for a module without one", UserStorage.moduleProfileDir(files, "Native").exists())
    }

    @Test
    fun picturesFollowTheCopiedButtonsOnly() {
        val files = tmp.newFolder("files")
        ModuleProfileStore.saveTouchLayoutJson(files, "A", "{\"buttons\":{}}")
        ModuleProfileStore.saveTouchLayoutJson(files, "B", "{\"buttons\":{}}")
        fun icon(module: String, id: String, bytes: ByteArray) {
            val f = ModuleProfileStore.buttonIconFile(files, module, id)
            f.parentFile!!.mkdirs()
            f.writeBytes(bytes)
        }
        icon("A", "attack", byteArrayOf(1, 2))
        icon("B", "attack", byteArrayOf(9))
        icon("B", "jump", byteArrayOf(8))
        icon("B", "own_key", byteArrayOf(7))
        val source = ModuleProfileStore.touchLayoutSources(files, "B").single()
        assertTrue(ModuleProfileStore.copyButtonIcons(files, source, "B", listOf("attack", "jump")))
        assertArrayEquals(byteArrayOf(1, 2), ModuleProfileStore.buttonIconFile(files, "B", "attack").readBytes())
        assertFalse(ModuleProfileStore.buttonIconFile(files, "B", "jump").exists())
        assertTrue(ModuleProfileStore.buttonIconFile(files, "B", "own_key").exists())
        assertTrue(ModuleProfileStore.buttonIconFile(files, "A", "attack").exists())
    }
}
