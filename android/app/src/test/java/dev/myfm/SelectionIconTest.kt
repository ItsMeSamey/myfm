package dev.myfm

import android.graphics.Color
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import androidx.core.view.ViewCompat
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.Shadows

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35])
class SelectionIconTest {
    @Test fun physicalIconTapSelectsFileOrFolderWithoutOpeningRow() {
        for (name in listOf("document.txt","Folder")) {
            val context=RuntimeEnvironment.getApplication()
            val row=FrameLayout(context)
            val target=FrameLayout(context)
            val marker=View(context)
            target.addView(marker,FrameLayout.LayoutParams(15,15))
            row.addView(target,FrameLayout.LayoutParams(60,60))
            var selected=false
            var opens=0
            row.setOnClickListener { opens++ }
            fun bind() {
                bindSelectionIcon(target,marker,row,name,selected,Color.BLUE) {
                    selected=!selected
                    bind()
                }
            }
            bind()
            row.measure(View.MeasureSpec.makeMeasureSpec(240,View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(60,View.MeasureSpec.EXACTLY))
            row.layout(0,0,240,60)
            fun tap(x:Float) {
                val now=SystemClock.uptimeMillis()
                val down=MotionEvent.obtain(now,now,MotionEvent.ACTION_DOWN,x,30f,0)
                val up=MotionEvent.obtain(now,now+30,MotionEvent.ACTION_UP,x,30f,0)
                try { assertTrue(row.dispatchTouchEvent(down)); assertTrue(row.dispatchTouchEvent(up)) }
                finally { down.recycle(); up.recycle() }
                Shadows.shadowOf(android.os.Looper.getMainLooper()).idle()
            }
            tap(25f)
            assertTrue(selected)
            assertTrue(row.isSelected)
            assertEquals(View.VISIBLE,marker.visibility)
            assertEquals("Deselect $name",target.contentDescription)
            assertEquals("Selected",ViewCompat.getStateDescription(target))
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
            assertNull(target.contentDescription)
            tap(25f)
            assertEquals(2,opens)
        }
    }
}
