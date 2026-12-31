package dev.myfm

import android.annotation.SuppressLint
import android.content.Context
import android.view.Choreographer
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.widget.FrameLayout
import androidx.core.view.ViewCompat
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import smallthingz.ui.components.NativePullRefreshArrowView
import smallthingz.ui.components.NativePullRefreshSurface
import smallthingz.ui.components.NativeColorScheme
import smallthingz.ui.components.NativeCircularProgress
import smallthingz.ui.interaction.view.readCachedAnimatorDurationScale
import smallthingz.ui.platform.AndroidUiFrameClock
import kotlin.math.abs
import kotlin.math.roundToInt

/** Touch admission for one real listing. The shared UI library owns the indicator visuals. */
internal class FilePullRefresh(
    context: Context,
    private val palette: NativeColorScheme,
    private val scope: CoroutineScope,
    private val owner: () -> Any?,
    private val atTop: () -> Boolean,
    private val refresh: () -> Job?,
) : FrameLayout(context) {
    private val density = resources.displayMetrics.density
    private val slop = ViewConfiguration.get(context).scaledTouchSlop.toFloat()
    private val threshold = 88f * density
    private val style = appearance.listDecorations.refresh
    private val arrow = NativePullRefreshArrowView(context,density,style,style.tint(palette),0f,scope)
    private var spinner: NativeCircularProgress? = null
    private val indicator = NativePullRefreshSurface(context,density,style,style.fill(palette)).apply {
        visibility = INVISIBLE
        importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        addView(arrow)
    }
    private var pointer = -1
    private var startX = 0f
    private var startY = 0f
    private var admitted: Any? = null
    private var dragging = false
    private var fraction = 0f
    private var refreshing: Job? = null
    private var completion: Job? = null

    fun attachIndicator(vararg alternateTargets: View) {
        // The listing retains its ordinary accessibility focus, actions and scrolling.
        // TalkBack can refresh it even when the touch-only pull is not available.
        for (target in (listOf(getChildAt(0)) + alternateTargets).distinct()) {
            ViewCompat.addAccessibilityAction(target,"Refresh") { _,_ ->
                if (owner() == null || refreshing?.isActive == true) false
                else { startRefresh(); true }
            }
        }
        val side = (style.diameterDp*density).roundToInt()
        addView(indicator,LayoutParams(side,side,Gravity.TOP or Gravity.CENTER_HORIZONTAL))
    }

    private fun present() {
        val busy = refreshing?.isActive == true
        arrow.visibility = if (busy) GONE else VISIBLE
        if (busy && spinner == null) {
            spinner = NativeCircularProgress(context,style.tint(palette),
                AndroidUiFrameClock(Choreographer.getInstance()),scope,
                { readCachedAnimatorDurationScale(context) },strokeWidthDp=style.strokeDp).also(indicator::addView)
        } else if (!busy) {
            spinner?.let(indicator::removeView)
            spinner = null
        }
        indicator.visibility = if (busy || dragging && fraction > 0f) VISIBLE else INVISIBLE
        indicator.translationY = ((56f*(if (busy) 1f else fraction)-style.diameterDp)*density)
        indicator.elevation = if (indicator.visibility == VISIBLE) style.elevationDp*density else 0f
        arrow.bindProgress(fraction)
    }

    private fun begin(event: MotionEvent) {
        retireGesture()
        if (refreshing?.isActive == true || !atTop()) return
        admitted = owner() ?: return
        pointer = event.getPointerId(0)
        startX = event.x
        startY = event.y
    }

    private fun retireGesture() {
        if (admitted == null && !dragging) return
        if (dragging) parent?.requestDisallowInterceptTouchEvent(false)
        pointer = -1
        admitted = null
        if (!dragging) return
        dragging = false
        fraction = 0f
        present()
    }

    private fun update(event: MotionEvent): Boolean {
        if (admitted == null || admitted !== owner() || !atTop() || event.pointerCount != 1) {
            retireGesture()
            return false
        }
        val index = event.findPointerIndex(pointer)
        if (index < 0) { retireGesture(); return false }
        val dx = event.getX(index)-startX
        val dy = event.getY(index)-startY
        if (!dragging) {
            // A horizontal pane swipe, a normal upward scroll or a second finger wins.
            if (dy < -slop || abs(dx) > slop && abs(dx) >= abs(dy)) {
                retireGesture()
                return false
            }
            if (dy <= slop || dy <= abs(dx)*1.25f) return false
            dragging = true
            parent?.requestDisallowInterceptTouchEvent(true)
        }
        val next = ((dy-slop)/threshold).coerceIn(0f,1.25f)
        if (next == fraction) return true
        fraction = next
        present()
        return true
    }

    private fun startRefresh() {
        if (refreshing?.isActive == true) return
        val job = refresh() ?: return
        if (!job.isActive) return
        refreshing = job
        present()
        completion?.cancel()
        completion = scope.launch {
            job.join()
            if (refreshing === job) { refreshing = null; present() }
        }
    }

    override fun onInterceptTouchEvent(event: MotionEvent): Boolean = when(event.actionMasked) {
        MotionEvent.ACTION_DOWN -> { begin(event); false }
        MotionEvent.ACTION_MOVE -> update(event)
        MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_POINTER_DOWN,
        MotionEvent.ACTION_POINTER_UP -> { retireGesture(); false }
        else -> false
    }

    // This is a drag owner, not a clickable button. The real scroll content and alternate
    // empty-state targets expose the native accessibility action above; taps stay with them.
    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent): Boolean = when(event.actionMasked) {
        MotionEvent.ACTION_DOWN -> admitted != null
        MotionEvent.ACTION_MOVE -> update(event) || admitted != null
        MotionEvent.ACTION_UP -> {
            val handled = admitted != null || dragging
            if (dragging) update(event)
            val commit = dragging && fraction >= 1f && admitted === owner() && atTop()
            retireGesture()
            if (commit) startRefresh()
            handled
        }
        MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
            retireGesture(); true
        }
        else -> admitted != null
    }

    override fun onDetachedFromWindow() {
        completion?.cancel()
        completion = null
        refreshing = null // The actual read belongs to the listing, not this indicator.
        retireGesture()
        if (spinner != null) present()
        super.onDetachedFromWindow()
    }
}
