package dev.myfm

import android.os.Bundle
import android.os.Looper
import android.view.ViewGroup
import androidx.core.view.descendants
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import smallthingz.ui.components.NativeToggleRow
import java.time.Duration

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35], qualifiers="w390dp-h844dp-night-mdpi")
class PreferencesTest {
    private fun settle() = shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(450))

    @Test fun restoresPageAndKeepsBrowser() {
        val prefs = RuntimeEnvironment.getApplication().getSharedPreferences("browser",0)
        prefs.edit().putInt("intro",3).putBoolean("hidden",false).remove("showHidden").remove("remoteThumbnails").commit()
        val controller = Robolectric.buildActivity(MainActivity::class.java)
            .setup(Bundle().apply { putBoolean("settings",true) })
        try {
            val activity = controller.get()
            val root = activity.findViewById<ViewGroup>(android.R.id.content)
            settle()
            val deck = root.getChildAt(0) as Panes
            val settings = root.getChildAt(1) as ViewGroup
            assertTrue(deck.overview.descendants.any { it.contentDescription == "Expand disk usage" })
            val labels = deck.overview.descendants.filterIsInstance<android.widget.TextView>().map { it.text.toString() }.toList()
            assertTrue(labels.containsAll(listOf("Internal storage","Linked devices")))
            assertTrue(labels.none { it in listOf("Downloads","Root","Devices","Mount device","Share folders") })
            assertEquals("Settings",settings.accessibilityPaneTitle)
            val rows = settings.descendants.filterIsInstance<NativeToggleRow>().toList()
            assertEquals(6,rows.size)
            val lock = shadowOf(activity.getSystemService(android.app.KeyguardManager::class.java))
            lock.setIsDeviceSecure(false)
            assertTrue(rows.last().performClick())
            assertFalse(prefs.getBoolean("unlockDisks",true))
            lock.setIsDeviceSecure(true)
            assertTrue(rows.last().performClick())
            assertTrue(prefs.getBoolean("unlockDisks",false))
            assertTrue(rows.all { it.width > 0 && it.height >= 48 })
            assertTrue(rows[0].performClick())
            assertTrue(rows[1].performClick())
            assertFalse(prefs.contains("remoteThumbnails"))
            assertTrue(rows[2].performClick())
            settle()
            assertTrue(prefs.contains("remoteThumbnails"))
            assertFalse(prefs.getBoolean("remoteThumbnails",true))
            assertFalse(prefs.getBoolean("showHidden",true))
            assertFalse(prefs.getBoolean("thumbnails",true))
            activity.onBackPressedDispatcher.onBackPressed()
            settle()
            assertEquals(1,root.childCount)
            assertSame(deck,root.getChildAt(0))
            assertTrue(deck.expanded)
        } finally { controller.pause().stop().destroy() }
    }

    @Test fun restoresDevicesPage() {
        RuntimeEnvironment.getApplication().getSharedPreferences("browser",0).edit().putInt("intro",3).commit()
        val controller = Robolectric.buildActivity(MainActivity::class.java)
            .setup(Bundle().apply { putBoolean("devices",true) })
        try {
            val activity = controller.get()
            val root = activity.findViewById<ViewGroup>(android.R.id.content)
            val deck = root.getChildAt(0)
            settle()
            assertEquals("Devices",root.getChildAt(1).accessibilityPaneTitle)
            activity.onBackPressedDispatcher.onBackPressed()
            settle()
            assertEquals(1,root.childCount)
            assertSame(deck,root.getChildAt(0))
        } finally { controller.pause().stop().destroy() }
    }
}
