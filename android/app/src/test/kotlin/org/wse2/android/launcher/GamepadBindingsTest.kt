package org.wse2.android.launcher

import androidx.test.ext.junit.runners.AndroidJUnit4
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.annotation.Config
import java.io.File

@RunWith(AndroidJUnit4::class)
@Config(sdk = [34])
class GamepadBindingsTest {

    @get:Rule
    val tmp = TemporaryFolder()

    // Must stay the same as kPadActionNames / default_pad_bindings in engine/include/wse/recomp/input_hub.h.
    @Test
    fun defaultsMatchTheGameTable() {
        val spec = GamepadBindings().toNativeSpec()
        assertTrue(spec.startsWith("attack=RT;block=LT;jump=A;use=Y;kick=X;weapon_mode=B;next_weapon=RB;prev_weapon=NONE;orders_wheel=LB;zoom=R3;camera=L3;"))
        assertTrue(spec.contains("map_select=A;map_back=B;"))
        assertTrue(spec.contains("menu_click=A;menu_right_click=X;menu_back=B;menu_confirm=Y;menu_stack=LB;menu_ten=RB;"))
        assertTrue(spec.endsWith("swap_sticks=0;invert_look_y=0"))
        assertEquals(
            listOf(
                "attack", "block", "jump", "use", "kick", "weapon_mode", "next_weapon", "prev_weapon", "orders_wheel",
                "zoom", "camera", "orders_move", "orders_formation", "orders_fire", "select_all", "leave",
                "map_select", "map_back", "map_wait", "map_fast_wait", "map_center", "map_zoom_in", "map_zoom_out",
                "map_character", "map_inventory", "map_party", "map_quests",
                "menu_click", "menu_right_click", "menu_back", "menu_confirm", "menu_stack", "menu_ten"
            ),
            PadAction.entries.map { it.id }
        )
    }

    @Test
    fun assigningATakenButtonSwapsOnlyWithinTheSameScreen() {
        val b = GamepadBindings().assign(PadAction.JUMP, PadButton.Y)
        assertEquals(PadButton.Y, b.buttonFor(PadAction.JUMP))
        assertEquals(PadButton.A, b.buttonFor(PadAction.USE)) // Use had Y, takes Jump's old A
        assertEquals(PadButton.Y, b.buttonFor(PadAction.MAP_WAIT)) // world map untouched
        val cleared = b.assign(PadAction.KICK, null)
        assertNull(cleared.buttonFor(PadAction.KICK))
        assertTrue(cleared.toNativeSpec().contains("kick=NONE;"))
    }

    @Test
    fun savesAndLoadsPerModule() {
        val dir: File = tmp.newFolder()
        val b = GamepadBindings().assign(PadAction.ZOOM, PadButton.LB).copy(swapSticks = true, invertLookY = true)
        assertTrue(GamepadBindings.save(dir, "Vasnar", b))
        val loaded = GamepadBindings.load(dir, "Vasnar")
        assertEquals(b.toNativeSpec(), loaded.toNativeSpec())
        assertEquals(GamepadBindings().toNativeSpec(), GamepadBindings.load(dir, "Native").toNativeSpec())
    }

    @Test
    fun unknownOrMissingEntriesFallBackToDefaults() {
        val json = JSONObject().put("buttons", JSONObject().put("jump", "B").put("bogus", "A"))
        val b = GamepadBindings.fromJson(json)
        assertEquals(PadButton.B, b.buttonFor(PadAction.JUMP))
        assertEquals(PadButton.RT, b.buttonFor(PadAction.ATTACK))
    }
}
