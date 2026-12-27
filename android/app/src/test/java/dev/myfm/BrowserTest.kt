package dev.myfm

import android.os.Looper
import android.view.ViewGroup
import android.view.MotionEvent
import android.widget.EditText
import androidx.core.view.descendants
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.time.Duration

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "w360dp-h800dp-mdpi")
class BrowserTest {
    private fun MainActivity.deck() = findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
    private fun settle() = shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(600))

    private fun verifyAppearance(dark: Boolean) {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val activity = controller.get()
            val deck = activity.deck()
            val colors = smallthingz.ui.reverb.ReverbDesign.appearance.resolveColorScheme(activity,dark)
            val search = deck.page.descendants.filterIsInstance<EditText>().first()
            assertEquals(dark,activity.isDark())
            assertEquals(colors.ink,search.currentTextColor)
            assertTrue(search is smallthingz.ui.components.NativeTextField)
            assertTrue(deck.background is smallthingz.ui.graphics.NoiseDrawable)
            assertTrue(deck.page.descendants.any { it is smallthingz.ui.components.NativeToolbarContentAction })
            assertTrue(deck.expanded)
            assertEquals(android.view.View.GONE,(search.parent as android.view.View).visibility)
            assertTrue(deck.overview.descendants.any { it is StorageOverview })
            settle()
            assertTrue(deck.overview.descendants.any { it.isSelected })
        } finally { controller.pause().stop().destroy() }
    }

    @Test @Config(qualifiers = "+night") fun darkPalette() = verifyAppearance(true)
    @Test @Config(qualifiers = "+notnight") fun lightPalette() = verifyAppearance(false)

    @Test fun swipeAndRestart() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        val activity = controller.get()
        val deck = activity.deck()
        settle()
        assertEquals(2,deck.count)
        assertTrue(deck.expanded)
        assertTrue(deck.overview.descendants.any { it is android.widget.HorizontalScrollView })
        deck.show(false)
        settle()
        // Pinch over the list, then release the second pointer.
        val props = Array(2) { i -> MotionEvent.PointerProperties().apply {
            id = i
            toolType = MotionEvent.TOOL_TYPE_FINGER
        } }
        fun pinch(action: Int, count: Int, radius: Float) {
            val coords = Array(2) { i -> MotionEvent.PointerCoords().apply {
                x = 180f + if (i == 0) -radius else radius
                y = 380f
                pressure = 1f
            } }
            val event = MotionEvent.obtain(0,0,action,count,props,coords,0,0,1f,1f,0,0,0,0)
            deck.dispatchTouchEvent(event)
            event.recycle()
        }
        pinch(MotionEvent.ACTION_DOWN,1,120f)
        pinch(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,120f)
        pinch(MotionEvent.ACTION_MOVE,2,60f)
        pinch(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,60f)
        pinch(MotionEvent.ACTION_UP,1,60f)
        settle()
        assertTrue(deck.expanded)
        deck.overview.descendants.first { it.contentDescription == "Add pane" }.performClick()
        settle()
        assertEquals(3,deck.count)
        assertFalse(deck.expanded)
        val search = deck.page.descendants.filterIsInstance<EditText>().first()
        search.setText("report")
        fun touch(action: Int, x: Float, y: Float) {
            val e = MotionEvent.obtain(0,0,action,x,y,0)
            deck.dispatchTouchEvent(e)
            e.recycle()
        }
        touch(MotionEvent.ACTION_DOWN,300f,420f)
        touch(MotionEvent.ACTION_MOVE,250f,420f)
        touch(MotionEvent.ACTION_MOVE,170f,345f)
        touch(MotionEvent.ACTION_UP,120f,345f)
        settle()
        assertEquals(1,activity.getSharedPreferences("browser",0).getInt("index",-1))
        controller.pause().stop().destroy()
        val second = Robolectric.buildActivity(MainActivity::class.java).setup()
        val restored = second.get().deck()
        assertEquals(3,restored.count)
        restored.onSwitch(1)
        assertEquals("report",restored.page.descendants.filterIsInstance<EditText>().first().text.toString())
        second.pause().stop().destroy()
    }
}
