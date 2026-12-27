package dev.myfm

import android.os.Bundle
import android.os.Looper
import android.view.ViewGroup
import androidx.activity.BackEventCompat
import androidx.core.view.descendants
import java.time.Duration
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w390dp-h844dp-mdpi")
@org.robolectric.annotation.GraphicsMode(org.robolectric.annotation.GraphicsMode.Mode.NATIVE)
class BackTest {
    private fun settle() = shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(600))

    @Test fun previewCancelAndCommit() {
        val prefs = RuntimeEnvironment.getApplication().getSharedPreferences("browser",0)
        prefs.edit().putInt("intro",3).putInt("index",1).commit()
        val controller = Robolectric.buildActivity(MainActivity::class.java)
            .setup(Bundle().apply { putBoolean("home",false); putBoolean("devices",true) })
        try {
            val activity = controller.get()
            val back = activity.onBackPressedDispatcher
            val root = activity.findViewById<ViewGroup>(android.R.id.content)
            settle()
            val deck = root.getChildAt(0) as Panes
            fun start() {
                back.dispatchOnBackStarted(BackEventCompat(0f,400f,0f,0))
                back.dispatchOnBackProgressed(BackEventCompat(120f,400f,.5f,0))
                shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(32))
            }
            fun finish(commit: Boolean) {
                if (commit) back.onBackPressed() else back.dispatchOnBackCancelled()
                settle()
            }
            val devices = root.getChildAt(1)
            controller.visible().windowFocusChanged(true)
            settle()
            start()
            assertTrue(devices.translationX > 0)
            finish(false)
            assertEquals(0f,devices.translationX,0f)
            start()
            finish(true)
            assertEquals(1,root.childCount)
            val original = deck.page.descendants.filterIsInstance<androidx.recyclerview.widget.RecyclerView>().first()
            start()
            assertTrue(deck.translationX > 0)
            finish(false)
            assertEquals(1,root.childCount)
            assertTrue(deck.page.descendants.any { it === original })
            start()
            finish(true)
            assertEquals(1,root.childCount)
            assertTrue(deck.page.descendants.none { it === original })
            assertFalse(deck.expanded)
            start()
            assertTrue(deck.page.scaleX in .3f.. .95f)
            finish(false)
            assertEquals(1f,deck.page.scaleX,0f)
            start()
            finish(true)
            assertTrue(deck.expanded)
        } finally { controller.pause().stop().destroy() }
    }
}
