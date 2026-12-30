package dev.myfm

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import android.view.*
import smallthingz.ui.components.NativeGroupLayout
import android.view.animation.PathInterpolator
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt

internal fun destination(active: Int, count: Int, delta: Int) = Math.floorMod(active + delta, count)
internal fun skips(riseDp: Float, count: Int) = (1 + (riseDp / 56f).toInt()).coerceIn(1, maxOf(1, count - 1))

/** The strip owns scrolling and hit targets. The browser surfaces stay in Panes at full resolution. */
internal class Recents(context: Context) : HorizontalScrollView(context) {
    private val strip = LinearLayout(context)
    private val density = resources.displayMetrics.density
    private val gap = (12*density).roundToInt()
    var viewportHeight = 0
    private var pitch = 1
    private var pending = 0
    private var flung = false
    var close: (Int) -> Unit = {}
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private var startX = 0f
    private var startY = 0f
    private var candidate = -1
    private var lifting = false
    private var dismissing = false
    val liftingCard get() = lifting || dismissing
    private var tracker: VelocityTracker? = null

    override fun onInterceptTouchEvent(event: MotionEvent): Boolean {
        if (dismissing) return true
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                startX = event.x
                startY = event.y
                candidate = if (strip.childCount > 1) (0 until strip.childCount).firstOrNull {
                    val card = strip.getChildAt(it)
                    event.x + scrollX in card.left.toFloat()..card.right.toFloat()
                } ?: -1 else -1
            }
            MotionEvent.ACTION_MOVE -> if (candidate >= 0) {
                val dy = startY-event.y
                val dx = abs(event.x-startX)
                if (dy > slop && dy > dx*1.2f) {
                    lifting = true
                    tracker = VelocityTracker.obtain()
                    parent.requestDisallowInterceptTouchEvent(true)
                    return true
                }
                if (dx > slop) candidate = -1
            }
        }
        return super.onInterceptTouchEvent(event)
    }

    private fun lift(event: MotionEvent): Boolean {
        val card = strip.getChildAt(candidate)
        tracker?.addMovement(event)
        card.translationY = (event.y-startY).coerceIn(-height.toFloat(),0f)
        changed()
        if (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL) {
            tracker?.computeCurrentVelocity(1000)
            val remove = event.actionMasked == MotionEvent.ACTION_UP &&
                (-card.translationY > height*.27f || (tracker?.yVelocity ?: 0f) < -850*density)
            tracker?.recycle()
            tracker = null
            val index = candidate
            lifting = false
            dismissing = true
            card.animate().translationY(if (remove) -height.toFloat() else 0f)
                .setDuration(if (remove) 210 else 165).setUpdateListener { changed() }
                .withEndAction {
                    dismissing = false
                    changed()
                    if (remove && strip.getChildAt(index) === card) close(index)
                }.start()
        }
        return true
    }

    var changed: () -> Unit = {}
    val centered get() = (scrollX.toFloat()/pitch).roundToInt().coerceIn(0,maxOf(strip.childCount-1,0))

    init {
        isHorizontalScrollBarEnabled = false
        overScrollMode = OVER_SCROLL_NEVER
        layoutDirection = LAYOUT_DIRECTION_LTR
        addView(strip)
    }

    fun bind(cards: List<View>, selected: Int) {
        strip.removeAllViews()
        for (card in cards) strip.addView(card,LinearLayout.LayoutParams(0,-1))
        pending = selected
        requestLayout()
    }

    fun center(index: Int) {
        if (!isLaidOut || isLayoutRequested) pending = index
        else scrollTo(index*pitch,0)
    }

    override fun onMeasure(w: Int, h: Int) {
        val available = MeasureSpec.getSize(w)
        val height = viewportHeight.coerceAtLeast(1)
        val scale = if (available > height) .43f else .39f
        val card = (available*scale).roundToInt()
        if (pitch != card+gap && pending < 0) pending = centered
        pitch = card+gap
        val side = ((available-pitch)/2).coerceAtLeast(0)
        if (strip.paddingLeft != side) strip.setPadding(side,0,available-pitch-side,0)
        for (i in 0 until strip.childCount) {
            val params = strip.getChildAt(i).layoutParams as LinearLayout.LayoutParams
            params.width = card
            params.leftMargin = gap/2
            params.rightMargin = gap-gap/2
        }
        val desired = (height*scale + 52*density).roundToInt()
        super.onMeasure(w,MeasureSpec.makeMeasureSpec(minOf(desired,MeasureSpec.getSize(h)),MeasureSpec.EXACTLY))
    }

    override fun onLayout(changed: Boolean,l: Int,t: Int,r: Int,b: Int) {
        super.onLayout(changed,l,t,r,b)
        if (pending >= 0) {
            scrollTo(pending*pitch,0)
            pending = -1
        }
        this.changed()
    }

    override fun onScrollChanged(l: Int,t: Int,oldL: Int,oldT: Int) {
        super.onScrollChanged(l,t,oldL,oldT)
        changed()
    }

    override fun fling(velocityX: Int) {
        flung = true
        val travel = (velocityX*.16f).coerceIn(-2f*pitch,2f*pitch)
        snap(((scrollX+travel)/pitch).roundToInt())
    }

    private fun snap(index: Int) {
        smoothScrollTo(index.coerceIn(0,maxOf(strip.childCount-1,0))*pitch,0)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (dismissing) return true
        if (lifting) return lift(event)
        flung = false
        val handled = super.onTouchEvent(event)
        if (!flung && (event.actionMasked == MotionEvent.ACTION_UP || event.actionMasked == MotionEvent.ACTION_CANCEL))
            snap(centered)
        return handled
    }
}

class Panes(context: Context) : FrameLayout(context) {
    val overview = FrameLayout(context)
    internal val recents = Recents(context)
    private val pages = object : FrameLayout(context) {
        private val depth = resources.displayMetrics.density * 14
        private val shadow = Paint().apply {
            shader = LinearGradient(0f,0f,0f,depth, androidx.core.graphics.ColorUtils.setAlphaComponent(context.palette().scrim,112),android.graphics.Color.TRANSPARENT,Shader.TileMode.CLAMP)
        }
        private var edge = -1
        private var clipLift = false

        fun setEdge(top: Int, lifting: Boolean) {
            if (edge == top && clipLift == lifting) return
            edge = top
            clipLift = lifting
            invalidate()
        }

        private fun shade(canvas: Canvas) {
            canvas.save()
            canvas.translate(0f,edge.toFloat())
            canvas.drawRect(0f,0f,width.toFloat(),depth,shadow)
            canvas.restore()
        }

        override fun dispatchDraw(canvas: Canvas) {
            // Captions already clip in Recents. Clip their live surfaces at that same seam
            // only on dismissal, so a pinch can still expand through it to full screen.
            if (clipLift) {
                canvas.save()
                canvas.clipRect(0,edge,width,height)
                super.dispatchDraw(canvas)
                canvas.restore()
                shade(canvas)
            } else {
                if (edge >= 0) shade(canvas)
                super.dispatchDraw(canvas)
            }
        }

        override fun dispatchTouchEvent(event: MotionEvent) =
            !expanded && !settling && backFocus < 0 && super.dispatchTouchEvent(event)
    }
    private var active = 0
    val page: ViewGroup get() = pages.getChildAt(active) as ViewGroup
    val count get() = pages.childCount
    var expanded = false
        private set
    var onOverview: () -> Unit = {}
    var onOpened: () -> Unit = {}
    var onInteractiveOpened: () -> Unit = {}
    var onBrowserSettled: () -> Unit = {}
    var onSwitch: (Int) -> Unit = {}
    var onFocus: (Int) -> Unit = {}
    internal var onPaneWillShow: (Int) -> Unit = {}
    internal fun paneVisible(index: Int) = pages.getChildAt(index)?.visibility == VISIBLE
    private val ease = PathInterpolator(.2f,.82f,.14f,1f)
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
    private var progress = 0f
    private var backFocus = -1
    private var animator: ValueAnimator? = null
    private var targets = emptyList<View>()
    private val point = IntArray(2)
    private val origin = IntArray(2)

    init {
        addView(overview)
        addView(pages)
        overview.visibility = INVISIBLE
        recents.changed = { if (progress > 0f) render(progress) }
        isClickable = true
    }

    private val recipe = appearance.groupSurfaces.recordingRow
    private val colors = context.palette()
    private val fill = recipe.surface.fillColor(colors)
    private val outline = recipe.target(colors,true).border
    private val inactive = recipe.target(colors,false).border

    fun attach(screen: View) {
        val frame = recipe.surface.create(context)
        recipe.surface.bindImmediately(frame,colors)
        frame.addRow(screen, NativeGroupLayout.LayoutParams(-1,-1))
        pages.addView(frame)
    }
    fun remove(index: Int) { pages.removeViewAt(index) }
    fun bind(index: Int, cards: List<View>, slots: List<View>) {
        active = index
        targets = slots
        recents.bind(cards,index)
        render(progress)
    }
    fun select(index: Int) {
        active = index
        if (!expanded) recents.center(index)
        render(progress)
    }

    override fun onMeasure(w: Int,h: Int) {
        recents.viewportHeight = MeasureSpec.getSize(h)-paddingTop-paddingBottom
        super.onMeasure(w,h)
    }

    override fun onLayout(changed: Boolean,l: Int,t: Int,r: Int,b: Int) {
        super.onLayout(changed,l,t,r,b)
        if (!sliding && !settling) render(progress)
    }

    private fun render(t: Float) {
        progress = t
        if (count == 0 || targets.size != count) return
        pages.getLocationInWindow(origin)
        recents.getLocationInWindow(point)
        pages.setEdge(if (t > 0f) point[1]-origin[1] else -1, t == 1f && recents.liftingCard)
        val focus = if (backFocus >= 0) backFocus else active
        val w = pages.width.coerceAtLeast(1)
        val h = pages.height.coerceAtLeast(1)
        for (i in targets.indices) {
            val surface = pages.getChildAt(i) as NativeGroupLayout
            val slot = targets[i]
            val selected = i == focus
            if (!selected && t == 0f) {
                surface.visibility = INVISIBLE
                continue
            }
            slot.getLocationInWindow(point)
            val cx = point[0]-origin[0]+slot.width*.5f
            val cy = point[1]-origin[1]+slot.height*.5f
            val distance = abs(cx-w*.5f)/w
            val scale = minOf(slot.width.toFloat()/w,slot.height.toFloat()/h).coerceIn(.01f,1f)
            if (!selected && distance > .85f) {
                surface.visibility = INVISIBLE
                continue
            }
            if(surface.visibility!=VISIBLE)onPaneWillShow(i)
            surface.visibility = VISIBLE
            val size = if (selected) 1f+(scale-1f)*t else scale
            val roundness = if (selected) t else 1f
            surface.setCornerRadiusDp(recipe.surface.cornerRadiusDp*roundness/size)
            surface.setPaletteImmediately(fill,when {
                !selected -> inactive
                t == 0f -> android.graphics.Color.TRANSPARENT
                else -> outline
            })
            surface.scaleX = size
            surface.scaleY = size
            surface.translationX = (cx-w*.5f)*if (selected) t else 1f
            surface.translationY = (cy-h*.5f)*if (selected) t else 1f
            surface.translationZ = if (selected) 1f else 0f
        }
    }

    private fun prepare(notify: Boolean = true) {
        if (notify) onOverview()
        recents.center(active)
        overview.visibility = VISIBLE
        pages.importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        render(0f)
    }

    fun home() {
        prepare()
        expanded = true
        render(1f)
    }

    fun beginBack(): Boolean {
        if (settling || sliding || pinching || backFocus >= 0 || recents.liftingCard ||
            count == 0 || targets.size != count) return false
        backFocus = if (expanded) recents.centered else active
        if (!expanded) prepare(notify = false)
        return true
    }

    fun seekBack(fraction: Float) {
        if (backFocus < 0 || settling) return
        val t = fraction.coerceIn(0f,1f)
        render(if (expanded) 1f-t else t)
    }

    fun endBack(commit: Boolean) {
        if (backFocus < 0 || settling) return
        if (commit) {
            if (expanded) onFocus(backFocus) else onOverview()
        }
        settle(if (commit) !expanded else expanded,commit)
    }

    fun show(open: Boolean, interactive: Boolean = true) {
        if (settling || backFocus >= 0 || count == 0) return
        settle(open,true,interactiveOpened=open && interactive && !expanded)
    }

    private fun settle(open: Boolean, notify: Boolean, interactiveOpened: Boolean = false) {
        if (open && overview.visibility != VISIBLE) prepare()
        val end = if (open) 1f else 0f
        expanded = open
        settling = true
        animator = ValueAnimator.ofFloat(progress,end).apply {
            duration = (125+abs(end-progress)*175).toLong()
            interpolator = ease
            addUpdateListener { render(it.animatedValue as Float) }
            addListener(object : android.animation.AnimatorListenerAdapter() {
                override fun onAnimationEnd(animation: android.animation.Animator) {
                    if (animator !== animation) return
                    animator = null
                    settling = false
                    backFocus = -1
                    if (open) {
                        render(1f)
                        if (interactiveOpened) onInteractiveOpened()
                        if (notify) onOpened()
                    } else {
                        overview.visibility = INVISIBLE
                        pages.importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_AUTO
                        recents.center(active)
                        // Transform-only overview dismissal may not trigger a RecyclerView layout.
                        // Notify the stable browser surface exactly once, including a canceled predictive return.
                        onBrowserSettled()
                    }
                }
            })
        }
        animator!!.start()
    }

    private fun distance(e: MotionEvent) = hypot(e.getX(1)-e.x,e.getY(1)-e.y)

    override fun dispatchTouchEvent(e: MotionEvent): Boolean {
        if (e.actionMasked == MotionEvent.ACTION_POINTER_DOWN) requestDisallowInterceptTouchEvent(false)
        return super.dispatchTouchEvent(e)
    }

    override fun onInterceptTouchEvent(e: MotionEvent): Boolean {
        if (settling || backFocus >= 0) return true
        if (e.actionMasked == MotionEvent.ACTION_DOWN) {
            x = e.x
            y = e.y
            vertical = false
            delta = 0
        }
        if (e.actionMasked == MotionEvent.ACTION_POINTER_DOWN && e.pointerCount == 2) {
            span = distance(e).coerceAtLeast(1f)
            pinching = true
            if (!expanded) prepare() else onFocus(recents.centered)
            return true
        }
        if (expanded || vertical || count < 2 || e.actionMasked != MotionEvent.ACTION_MOVE) return false
        val dx = abs(e.x-x)
        val dy = abs(e.y-y)
        if (dy > slop && dy > dx) vertical = true
        sliding = dx > slop && dx > dy*1.25f
        if (sliding) drag(e)
        return sliding
    }

    private fun neighbor(step: Int) = pages.getChildAt(destination(active,count,step))
    private fun drag(e: MotionEvent) {
        val dx = (e.x-x).coerceIn(-width.toFloat(),width.toFloat())
        val rise = (y-e.y)/density
        val bias = if (abs(delta)>1 && rise < (abs(delta)-1)*56f) 5f else 0f
        val step = skips(rise+bias,count)*if (dx < 0) 1 else -1
        if (step != delta) {
            if (delta != 0) {
                neighbor(delta).visibility = INVISIBLE
                performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
            }
            delta = step
        }
        page.translationX = dx
        neighbor(step).apply {
            if(visibility!=VISIBLE)onPaneWillShow(destination(active,count,step))
            (this as NativeGroupLayout).setCornerRadiusDp(0f)
            setPaletteImmediately(fill,android.graphics.Color.TRANSPARENT)
            visibility = VISIBLE
            scaleX = 1f
            scaleY = 1f
            translationY = 0f
            translationX = dx + if (dx < 0) width.toFloat() else -width.toFloat()
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (settling || backFocus >= 0) return true
        val cancel = e.actionMasked == MotionEvent.ACTION_CANCEL
        if (pinching) {
            if (e.actionMasked == MotionEvent.ACTION_MOVE && e.pointerCount >= 2) {
                val change = distance(e)/span-1f
                render((if (expanded) 1f-change*1.65f else abs(change)*1.65f).coerceIn(0f,1f))
            }
            if (cancel || e.actionMasked == MotionEvent.ACTION_POINTER_UP || e.actionMasked == MotionEvent.ACTION_UP) {
                pinching = false
                val open = if (cancel) expanded else progress > .40f
                settle(open,true,interactiveOpened = !cancel && !expanded && open)
            }
        } else if (sliding) {
            if (e.actionMasked == MotionEvent.ACTION_MOVE) drag(e)
            if (cancel || e.actionMasked == MotionEvent.ACTION_UP) {
                sliding = false
                val dx = e.x-x
                val commit = !cancel && abs(dx)>48*density && dx*delta<0
                val side = if (delta > 0) width.toFloat() else -width.toFloat()
                settling = true
                val next = neighbor(delta)
                next.animate().translationX(if (commit) 0f else side).setDuration(190).setInterpolator(ease).start()
                page.animate().translationX(if (commit) -side else 0f)
                    .setDuration(190).setInterpolator(ease).withEndAction {
                        next.animate().cancel()
                        if (commit) onSwitch(delta)
                        render(0f)
                        settling = false
                    }.start()
            }
        }
        return true
    }
}
