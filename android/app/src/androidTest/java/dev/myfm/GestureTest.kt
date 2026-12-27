package dev.myfm

import android.app.Activity
import android.content.Intent
import android.os.*
import android.view.*
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.util.Collections

@RunWith(AndroidJUnit4::class)
class GestureTest {
    private val runner = InstrumentationRegistry.getInstrumentation()
    private val app = runner.targetContext
    private lateinit var activity: Activity
    private val root get() = activity.window.decorView
    private fun settle() { SystemClock.sleep(430); runner.waitForIdleSync() }

    private fun find(view: View, label: String): View? {
        if (!view.isShown) return null
        if (view.contentDescription == label) return view
        if (view is ViewGroup) for (i in 0 until view.childCount)
            find(view.getChildAt(i),label)?.let { return it }
        return null
    }

    private fun gesture(pinch: Boolean = false, direction: Int = 1, skip: Boolean = false, spread: Boolean = false) {
        val down = SystemClock.uptimeMillis()
        val fingers = Array(2) { i -> MotionEvent.PointerProperties().apply {
            id = i
            toolType = MotionEvent.TOOL_TYPE_FINGER
        } }
        fun event(action: Int, count: Int, t: Float) {
            val coords = Array(2) { i -> MotionEvent.PointerCoords().apply {
                pressure = 1f
                size = .1f
                x = root.width * (.5f + if (pinch) (2*i-1)*(if (spread) .11f+.2f*t else .31f-.2f*t) else direction*(.31f-.62f*t))
                y = root.height*.61f - if (skip) (t-.45f).coerceAtLeast(0f)*145*app.resources.displayMetrics.density else 0f
            } }
            val e = MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,count,fingers,coords,
                0,0,1f,1f,0,0,InputDevice.SOURCE_TOUCHSCREEN,0)
            runner.sendPointerSync(e)
            e.recycle()
        }
        event(MotionEvent.ACTION_DOWN,1,0f)
        if (pinch) event(MotionEvent.ACTION_POINTER_DOWN or 256,2,0f)
        for (i in 1..24) {
            SystemClock.sleep(10)
            event(MotionEvent.ACTION_MOVE,if (pinch) 2 else 1,i/24f)
        }
        if (pinch) event(MotionEvent.ACTION_POINTER_UP or 256,2,1f)
        event(MotionEvent.ACTION_UP,1,1f)
        settle()
    }

    @Test fun pinchSwipeSkipAndRestore() {
        val prefs = app.getSharedPreferences("browser",0)
        val old = prefs.all
        val missed = java.util.concurrent.atomic.AtomicInteger()
        val frames = Collections.synchronizedList(mutableListOf<Long>())
        val listener = Window.OnFrameMetricsAvailableListener { _, frame, _ ->
            val duration = frame.getMetric(FrameMetrics.TOTAL_DURATION)
            if (Build.VERSION.SDK_INT >= 31 && duration > frame.getMetric(FrameMetrics.DEADLINE))
                missed.incrementAndGet()
            frames.add(duration)
        }
        fun launch() {
            activity = runner.startActivitySync(Intent().setClassName(app.packageName,"dev.myfm.MainActivity")
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
            runner.runOnMainSync {
                activity.window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
            }
            settle()
        }
        fun position(expected: Int) = runner.runOnMainSync {
            assertNotNull(find(root,"Pane $expected of 4"))
        }
        try {
            prefs.edit().putInt("intro",3).remove("panes").remove("index").commit()
            fun enterPane(number: Int) {
                runner.runOnMainSync {
                    val card = requireNotNull(find(root,"Preview $number"))
                    check((card.parent as View).performClick())
                }
                settle()
            }
            launch()
            enterPane(1)
            repeat(2) {
                gesture(pinch=true,spread=it==1)
                runner.runOnMainSync { requireNotNull(find(root,"Add pane")) { "Pinch did not open overview" }.performClick() }
                settle()
            }
            position(4)
            runner.runOnMainSync { activity.window.addOnFrameMetricsAvailableListener(listener,Handler(Looper.getMainLooper())) }
            repeat(2) {
                gesture()
                position(1)
                gesture(direction=-1)
                position(4)
                gesture(skip=true)
                position(2)
                gesture(skip=true)
                position(4)
                gesture(pinch=true)
                runner.runOnMainSync { requireNotNull(find(root,"Preview 4")); requireNotNull(find(root,"Add pane")); activity.onBackPressed() }
                settle()
                position(4)
            }
            runner.runOnMainSync { activity.window.removeOnFrameMetricsAvailableListener(listener) }
            val samples = frames.sorted()
            fun percentile(p: Int) = samples[samples.size*p/100]/1e6
            runner.sendStatus(0,Bundle().apply {
                putString("timings","frames=${samples.size} missed=${missed.get()} median=${percentile(50)} p95=${percentile(95)} p99=${percentile(99)} over16ms=${samples.count { it>16666667 }} over32ms=${samples.count { it>32000000 }}")
            })
            runner.runOnMainSync { activity.finish() }
            settle()
            launch()
            runner.runOnMainSync {
                assertTrue((requireNotNull(find(root,"Preview 4")).parent as View).isSelected)
            }
            enterPane(4)
            position(4)
        } finally {
            if (::activity.isInitialized) runner.runOnMainSync { activity.finish() }
            settle()
            val edit = prefs.edit().clear()
            old.forEach { (key,value) -> when (value) {
                is String -> edit.putString(key,value)
                is Int -> edit.putInt(key,value)
                is Boolean -> edit.putBoolean(key,value)
            } }
            edit.commit()
        }
    }
}
