package dev.myfm

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import smallthingz.ui.components.NativeGroupLayout
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.reverb.onboarding.OnboardingFooterPresentation
import smallthingz.ui.reverb.onboarding.OnboardingFooterView

/** Gesture lessons that are actually possible with the current pane count. Lesson IDs are
 * stable across rotation and pane changes; footer dots only count the available lessons. */
internal fun guideLessons(panes: Int): List<Int> = (0..when {
    panes <= 1 -> 1
    panes == 2 -> 2
    else -> 3
}).toList()

internal class Guide(context: Context, private val env: ReverbEnvironment, initialPage: Int, paneCount: Int, private val finish: () -> Unit) :
    FrameLayout(context) {
    private val hints = listOf("Tap a preview to open it", "Pinch in to see all panes",
        "Swipe sideways to switch panes", "Swipe sideways, then slide up to skip panes")
    private val widgets = ReverbApplicationWidgets(context,env.theme)
    private val hint = widgets.text().apply { accessibilityLiveRegion = ACCESSIBILITY_LIVE_REGION_POLITE }
    private var lessons = guideLessons(paneCount)
    private var footer = createFooter()
    private val content = LinearLayout(context)
    private val palette = env.palette
    private val d = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { strokeWidth = 3*d; strokeCap = Paint.Cap.ROUND }
    private val bounds = Rect()
    private val origin = IntArray(2)
    private val motion = ValueAnimator.ofFloat(0f,1f).apply {
        duration = 2100
        repeatCount = ValueAnimator.INFINITE
        addUpdateListener { invalidate() }
    }
    var previewTarget: () -> View? = { null }
    var onPage: (Int) -> Unit = {}
    var page = initialPage.coerceIn(lessons.first(),lessons.last())
        private set

    private fun createFooter() = OnboardingFooterView(context,env.theme.controlTheme,lessons.size).apply {
        enableStandaloneAndroidAccessibility()
        connect(finish,::advance)
    }

    init {
        setWillNotDraw(false)
        val pad = (14*d).toInt()
        content.apply {
            orientation = LinearLayout.VERTICAL
            setPadding(pad,pad,pad,pad)
            addView(hint,-1,-2)
            addView(footer,-1,-2)
        }
        addView(widgets.settingsGroup().apply {
            addRow(content,NativeGroupLayout.LayoutParams(-1,-2))
        },LayoutParams(-1,-2,Gravity.BOTTOM))
        bind(page)
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        if (event.actionMasked == MotionEvent.ACTION_DOWN) {
            footer.getDrawingRect(bounds)
            offsetDescendantRectToMyCoords(footer,bounds)
            if (!bounds.contains(event.x.toInt(),event.y.toInt())) return false
        }
        return super.dispatchTouchEvent(event)
    }

    fun advance() { if (page == lessons.last()) finish() else bind(page+1) }
    fun back() { if (page == lessons.first()) finish() else bind(page-1) }

    fun updatePaneCount(count: Int) {
        val next = guideLessons(count)
        if (lessons == next) return
        lessons = next
        content.removeView(footer)
        footer.close()
        footer = createFooter()
        content.addView(footer,-1,-2)
        bind(page.coerceIn(lessons.first(),lessons.last()))
    }

    private fun bind(at: Int) {
        page = at
        (getChildAt(0).layoutParams as LayoutParams).gravity = if (page == 0) Gravity.TOP else Gravity.BOTTOM
        requestLayout()
        hint.text = hints[page]
        footer.bind(OnboardingFooterPresentation(lessons.indexOf(page),"Skip",
            if (page == lessons.last()) "Done" else "Next",true,true),palette)
        onPage(page)
        if (motion.isStarted) motion.currentPlayTime = 0
        invalidate()
    }

    override fun onWindowVisibilityChanged(visibility: Int) {
        super.onWindowVisibilityChanged(visibility)
        if (visibility == VISIBLE && ValueAnimator.areAnimatorsEnabled()) motion.start() else motion.cancel()
    }

    override fun onDetachedFromWindow() {
        motion.cancel()
        footer.close()
        super.onDetachedFromWindow()
    }

    override fun onDraw(canvas: Canvas) {
        val t = if (motion.isStarted) motion.animatedFraction else .75f
        val w = width - paddingLeft - paddingRight
        val h = (getChildAt(0).top - paddingTop).coerceAtLeast(0)
        val x = paddingLeft + w*.5f
        val y = paddingTop + h*.57f
        fun finger(cx: Float, cy: Float) {
            paint.color = palette.primary
            paint.alpha = 65
            canvas.drawCircle(cx,cy,22*d,paint)
            paint.color = palette.primary
            canvas.drawCircle(cx,cy,10*d,paint)
        }
        when (page) {
            0 -> {
                val target = previewTarget()
                var cx = paddingLeft + w*.25f
                var cy = paddingTop + minOf(h*.5f,176*d)
                if (target != null && target.getGlobalVisibleRect(bounds)) {
                    getLocationInWindow(origin)
                    cx = bounds.exactCenterX() - origin[0]
                    cy = bounds.exactCenterY() - origin[1]
                }
                finger(cx,cy)
                paint.style = Paint.Style.STROKE
                paint.alpha = (255*(1-t)).toInt()
                canvas.drawCircle(cx,cy,(14+28*t)*d,paint)
                paint.style = Paint.Style.FILL
            }
            1 -> {
                val span = w*(.32f-.24f*t)
                finger(x-span,y)
                finger(x+span,y)
            }
            else -> {
                val travel = if (page == 3) minOf(t*2,1f) else t
                val rise = if (page == 3) maxOf(t*2-1,0f) else 0f
                val start = x+w*.28f
                val cx = start-w*.56f*travel
                val cy = y-minOf(h*.32f,126*d)*rise
                paint.color = palette.primary
                paint.alpha = 150
                canvas.drawLine(start,y,cx,y,paint)
                canvas.drawLine(cx,y,cx,cy,paint)
                finger(cx,cy)
            }
        }
    }
}
