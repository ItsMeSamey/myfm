package dev.myfm

import android.app.Activity
import android.graphics.Color
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.widget.FrameLayout
import androidx.core.view.ViewCompat
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Robolectric
import org.robolectric.annotation.Config
import org.robolectric.Shadows
import java.time.Duration

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35])
class SelectionIconTest {
    @Test fun physicalIconTapSelectsFileOrFolderWithoutOpeningRow() {
        for (name in listOf("document.txt","Folder")) {
            val controller=Robolectric.buildActivity(Activity::class.java).setup()
            val context=controller.get()
            val row=FrameLayout(context)
            val target=FrameLayout(context)
            val marker=View(context)
            target.addView(marker,FrameLayout.LayoutParams(15,15))
            row.addView(target,FrameLayout.LayoutParams(60,60))
            var selected=false
            var opens=0
            var contexts=0
            row.setOnClickListener { opens++ }
            val contextMenu = { contexts++; true }
            row.setOnLongClickListener { contextMenu() }
            fun bind() {
                bindSelectionIcon(target,marker,row,name,selected,Color.BLUE,longPress=contextMenu) {
                    selected=!selected
                    bind()
                }
            }
            bind()
            context.setContentView(row)
            Shadows.shadowOf(android.os.Looper.getMainLooper()).idle()
            assertTrue(row.isAttachedToWindow)
            row.measure(View.MeasureSpec.makeMeasureSpec(240,View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(60,View.MeasureSpec.EXACTLY))
            row.layout(0,0,240,60)
            fun tap(x:Float, holdMillis:Long=30L) {
                val now=SystemClock.uptimeMillis()
                val main=Shadows.shadowOf(android.os.Looper.getMainLooper())
                val down=MotionEvent.obtain(now,now,MotionEvent.ACTION_DOWN,x,30f,0)
                down.source=InputDevice.SOURCE_TOUCHSCREEN
                try { assertTrue(row.dispatchTouchEvent(down)) } finally { down.recycle() }
                main.idleFor(Duration.ofMillis(holdMillis))
                val up=MotionEvent.obtain(now,SystemClock.uptimeMillis(),MotionEvent.ACTION_UP,x,30f,0)
                up.source=InputDevice.SOURCE_TOUCHSCREEN
                try { assertTrue(row.dispatchTouchEvent(up)) } finally { up.recycle() }
                main.idleFor(Duration.ofMillis(100))
            }
            tap(25f)
            assertTrue(selected)
            assertTrue(row.isSelected)
            assertEquals(View.VISIBLE,marker.visibility)
            assertEquals("Deselect $name",target.contentDescription)
            assertEquals("Selected",ViewCompat.getStateDescription(target))
            assertEquals(0,opens)
            assertEquals(0,contexts)
            tap(25f,ViewConfiguration.getLongPressTimeout().toLong()+100)
            assertEquals(1,contexts)
            assertTrue(selected)
            assertEquals(0,opens)
            tap(150f)
            assertEquals(1,opens)
            assertTrue(selected)
            tap(25f)
            assertFalse(selected)
            assertEquals(View.GONE,marker.visibility)
            assertEquals("Select $name",target.contentDescription)
            assertEquals(1,opens)
            bindSelectionIcon(target,marker,row,null,false,Color.BLUE) { fail("Recycled non-file icon toggled") }
            assertFalse(target.isClickable)
            assertFalse(target.isLongClickable)
            assertNull(target.contentDescription)
            tap(25f)
            assertEquals(2,opens)
            assertEquals(1,contexts)
            controller.pause().stop().destroy()
        }
    }
}
