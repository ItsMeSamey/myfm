package dev.myfm

import android.content.Context
import android.view.*
import android.view.animation.PathInterpolator
import android.widget.FrameLayout
import kotlin.math.abs
import kotlin.math.hypot

internal fun destination(active: Int, count: Int, delta: Int) = Math.floorMod(active + delta, count)
internal fun skips(riseDp: Float, count: Int) = (1 + (riseDp / 56f).toInt()).coerceIn(1, maxOf(1, count - 1))

class Panes(context: Context) : FrameLayout(context) {
    val page = FrameLayout(context)
    val overview = FrameLayout(context)
    val next = FrameLayout(context)
    var count = 1
    var expanded = false
        private set
    var onOverview: () -> Unit = {}
    var onOpened: () -> Unit = {}
    var onClosed: () -> Unit = {}
    var onSlideEnd: () -> Unit = {}
    var onPeek: (Int) -> Unit = {}
    var onSwitch: (Int) -> Unit = {}
    private val ease = PathInterpolator(.2f, .82f, .14f, 1f)
    private val density = resources.displayMetrics.density
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private var x = 0f
    private var y = 0f
    private var span = 0f
    private var delta = 0
    private var vertical = false
    private var pinching = false
    private var sliding = false
    private var settling = false

    init {
        addView(overview)
        addView(page)
        addView(next)
        next.visibility = INVISIBLE
        overview.visibility = GONE
        isClickable = true
    }

    private fun distance(e: MotionEvent) = hypot(e.getX(1)-e.x, e.getY(1)-e.y)

    override fun onInterceptTouchEvent(e: MotionEvent): Boolean {
        if (settling) return true
        if (e.actionMasked == MotionEvent.ACTION_DOWN) {
            x = e.x
            y = e.y
            vertical = false
            delta = 0
        }
        if (e.actionMasked == MotionEvent.ACTION_POINTER_DOWN && e.pointerCount == 2) {
            span = distance(e).coerceAtLeast(1f)
            pinching = true
            if (!expanded) prepare()
            return true
        }
        if (expanded || vertical || count < 2 || e.actionMasked != MotionEvent.ACTION_MOVE) return false
        val dx = abs(e.x - x)
        val dy = abs(e.y - y)
        if (dy > slop && dy > dx) vertical = true
        sliding = dx > slop && dx > dy * 1.25f
        if (sliding) drag(e)
        return sliding
    }

    override fun dispatchTouchEvent(e: MotionEvent): Boolean {
        if (e.actionMasked == MotionEvent.ACTION_POINTER_DOWN) requestDisallowInterceptTouchEvent(false)
        return super.dispatchTouchEvent(e)
    }

    private fun View.layer(enable: Boolean) {
        if (isHardwareAccelerated) setLayerType(if (enable) LAYER_TYPE_HARDWARE else LAYER_TYPE_NONE,null)
    }

    private fun prepare() {
        page.layer(true)
        overview.layer(true)
        offsetX = 0f
        offsetY = 0f
        onOverview()
        overview.visibility = VISIBLE
        zoom(0f)
    }

    private var offsetX = 0f
    private var offsetY = 0f
    private val point = IntArray(2)
    fun focusPreview(card: View) {
        if (!card.isLaidOut) return
        card.getLocationInWindow(point)
        val cx = point[0]+card.width*.5f
        val cy = point[1]+card.height*.5f
        getLocationInWindow(point)
        offsetX = cx-point[0]-paddingLeft-(width-paddingLeft-paddingRight)*.5f
        offsetY = cy-point[1]-paddingTop-(height-paddingTop-paddingBottom)*.5f
        if (expanded) { page.translationX = offsetX; page.translationY = offsetY }
    }
    private fun zoom(t: Float) {
        if (t > 0 && !expanded && offsetY == 0f)
            overview.findViewWithTag<View>("guide-preview")?.let(::focusPreview)
        page.translationX = offsetX*t
        page.translationY = offsetY*t
        page.visibility = VISIBLE
        page.alpha = 1f-t
        page.scaleX = 1f-.32f*t
        page.scaleY = page.scaleX
        overview.alpha = t
        overview.scaleX = .9f+.1f*t
        overview.scaleY = overview.scaleX
    }

    fun home() {
        onOverview()
        expanded = true
        overview.visibility = VISIBLE
        zoom(1f)
        page.visibility = GONE
    }

    fun show(open: Boolean) {
        if (settling) return
        if (open && overview.visibility != VISIBLE) prepare()
        page.layer(true)
        overview.layer(true)
        expanded = open
        settling = true
        page.visibility = VISIBLE
        val scale = if (open) .68f else 1f
        page.animate().translationX(if (open) offsetX else 0f).translationY(if (open) offsetY else 0f).scaleX(scale).scaleY(scale).alpha(if (open) 0f else 1f)
            .setDuration(245).setInterpolator(ease).withEndAction {
                page.layer(false)
                overview.layer(false)
                if (open) page.visibility = GONE else { overview.visibility = GONE; onClosed() }
                settling = false
                if (open) onOpened()
            }.start()
        val zoom = if (open) 1f else .9f
        overview.animate().alpha(if (open) 1f else 0f).scaleX(zoom).scaleY(zoom)
            .setDuration(230).setInterpolator(ease).start()
    }

    private fun drag(e: MotionEvent) {
        val dx = (e.x - x).coerceIn(-width.toFloat(), width.toFloat())
        val rise = (y-e.y)/density
        val previous = abs(delta)
        val bias = if (previous <= 1) 0f else if (rise < (previous-1)*56f) 5f else 0f
        val step = skips(rise+bias,count) * if (dx < 0) 1 else -1
        if (step != delta) {
            if (delta == 0) { page.layer(true); next.layer(true) }
            if (delta != 0) performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
            delta = step
            onPeek(step)
            next.visibility = VISIBLE
            next.alpha = .84f
            next.animate().alpha(1f).setDuration(115).start()
        }
        val t = abs(dx) / width
        page.translationX = dx * .82f
        page.alpha = 1f - .46f*t
        page.scaleX = 1f - .055f*t
        page.scaleY = page.scaleX
        next.translationX = dx + if (dx < 0) width.toFloat() else -width.toFloat()
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (settling) return true
        val cancel = e.actionMasked == MotionEvent.ACTION_CANCEL
        if (pinching) {
            if (e.actionMasked == MotionEvent.ACTION_MOVE && e.pointerCount >= 2)
                zoom((if (expanded) 1f - (distance(e)/span-1f)*2.5f else abs(1f-distance(e)/span)*2.5f).coerceIn(0f,1f))
            if (cancel || e.actionMasked == MotionEvent.ACTION_POINTER_UP || e.actionMasked == MotionEvent.ACTION_UP) {
                pinching = false
                show(if (cancel) expanded else overview.alpha > .36f)
            }
        } else if (sliding) {
            val dx = (e.x - x).coerceIn(-width.toFloat(),width.toFloat())
            if (e.actionMasked == MotionEvent.ACTION_MOVE) drag(e)
            if (cancel || e.actionMasked == MotionEvent.ACTION_UP) {
                sliding = false
                val commit = !cancel && abs(dx) > 48*density && delta != 0 && dx*delta < 0
                val side = if (delta > 0) width.toFloat() else -width.toFloat()
                settling = true
                val remaining = if (commit) 1f-abs(dx)/width else abs(dx)/width
                val duration = (125 + remaining * 125).toLong()
                next.animate().translationX(if (commit) 0f else side).setDuration(duration).setInterpolator(ease).start()
                page.animate().translationX(if (commit) -side*.82f else 0f).alpha(if (commit) 0f else 1f)
                    .scaleX(1f).scaleY(1f).setDuration(duration).setInterpolator(ease).withEndAction {
                        page.layer(false)
                        next.layer(false)
                        onSlideEnd()
                        if (commit) onSwitch(delta)
                        page.translationX = 0f
                        page.alpha = 1f
                        next.visibility = INVISIBLE
                        settling = false
                    }.start()
            }
        }
        return true
    }
}
