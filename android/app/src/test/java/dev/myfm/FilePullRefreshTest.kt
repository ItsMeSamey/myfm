package dev.myfm

import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancel
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi")
class FilePullRefreshTest {
    @Test fun onlyCommittedTopSingleFingerPullRefreshesTheSameOwner() {
        val app = RuntimeEnvironment.getApplication()
        val scope = CoroutineScope(Dispatchers.Unconfined + Job())
        var owner: Any? = Any()
        var top = true
        var count = 0
        var job: CompletableDeferred<Unit>? = null
        val view = FilePullRefresh(app,app.palette(),scope,{ owner },{ top }) {
            count++
            CompletableDeferred<Unit>().also { job = it }
        }
        val child = View(app).apply { isClickable = true }
        view.addView(child,FrameLayout.LayoutParams(-1,-1))
        view.attachIndicator()
        view.measure(View.MeasureSpec.makeMeasureSpec(360,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(600,View.MeasureSpec.EXACTLY))
        view.layout(0,0,360,600)
        lateinit var send: (Int,Float,Float) -> Unit
        fun begin() {
            val down = SystemClock.uptimeMillis()
            send = { action,x,y ->
                val e = MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0)
                e.source = InputDevice.SOURCE_TOUCHSCREEN
                try { view.dispatchTouchEvent(e) } finally { e.recycle() }
            }
            send(MotionEvent.ACTION_DOWN,150f,80f)
        }
        fun pull(end: Int = MotionEvent.ACTION_UP, delta: Float = 145f) {
            send(MotionEvent.ACTION_MOVE,150f,80f+delta/2)
            send(MotionEvent.ACTION_MOVE,150f,80f+delta)
            send(end,150f,80f+delta)
        }
        try {
            begin(); pull(delta=30f); assertEquals(0,count)
            begin(); send(MotionEvent.ACTION_MOVE,280f,83f); send(MotionEvent.ACTION_UP,280f,83f); assertEquals(0,count)
            begin(); pull(end=MotionEvent.ACTION_CANCEL); assertEquals(0,count)
            begin();send(MotionEvent.ACTION_MOVE,150f,150f)
            val multiDown=SystemClock.uptimeMillis()
            val props=Array(2){i->MotionEvent.PointerProperties().apply{id=i;toolType=MotionEvent.TOOL_TYPE_FINGER}}
            val coords=Array(2){i->MotionEvent.PointerCoords().apply{x=150f+i*25f;y=150f;pressure=1f}}
            val second=MotionEvent.obtain(multiDown,multiDown,MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,props,coords,0,0,1f,1f,0,0,InputDevice.SOURCE_TOUCHSCREEN,0)
            try{view.dispatchTouchEvent(second)}finally{second.recycle()}
            pull();assertEquals("A pinch cannot commit a refresh",0,count)
            top = false; begin(); pull(); assertEquals(0,count); top = true
            begin(); send(MotionEvent.ACTION_MOVE,150f,150f); owner = Any(); pull(); assertEquals(0,count)
            owner = null; begin(); pull(); assertEquals(0,count); owner = Any()
            begin(); pull(); assertEquals(1,count); assertTrue(job!!.isActive)
            begin(); pull(); assertEquals("No duplicate while refreshing",1,count)
            job!!.complete(Unit)
            begin(); pull(); assertEquals(2,count)
            job!!.complete(Unit)
        } finally { scope.cancel() }
    }

    @Test fun guideLessonsDoNotRequireOrCreateExtraPanes() {
        assertEquals(listOf(0,1),guideLessons(1))
        assertEquals(listOf(0,1,2),guideLessons(2))
        assertEquals(listOf(0,1,2,3),guideLessons(3))
        assertEquals(listOf(0,1,2,3),guideLessons(25))
    }

    @Test fun accessibilityRefreshIsAnActionOnExistingContentNotAVisibleButton() {
        val app = RuntimeEnvironment.getApplication()
        val scope = CoroutineScope(Dispatchers.Unconfined+Job())
        var owner: Any? = Any()
        var count = 0
        var job: CompletableDeferred<Unit>? = null
        val child = View(app).apply { isClickable = true }
        val empty = View(app).apply { contentDescription = "Empty folder" }
        val focusable = child.isFocusable
        val enabled = child.isEnabled
        val view = FilePullRefresh(app,app.palette(),scope,{ owner },{ false }) {
            count++
            CompletableDeferred<Unit>().also { job = it }
        }
        view.addView(child);view.addView(empty);view.attachIndicator(empty)
        try {
            val childAction=child.createAccessibilityNodeInfo().actionList.single{it.label=="Refresh"}
            val emptyAction=empty.createAccessibilityNodeInfo().actionList.single{it.label=="Refresh"}
            assertEquals(focusable,child.isFocusable);assertEquals(enabled,child.isEnabled)
            assertTrue(child.performAccessibilityAction(childAction.id,null));assertEquals(1,count)
            assertFalse(empty.performAccessibilityAction(emptyAction.id,null));assertEquals(1,count)
            job!!.complete(Unit)
            assertTrue(empty.performAccessibilityAction(emptyAction.id,null));assertEquals(2,count)
            job!!.complete(Unit);owner=null
            assertFalse(child.performAccessibilityAction(childAction.id,null));assertEquals(2,count)
        }finally{scope.cancel()}
    }
}
