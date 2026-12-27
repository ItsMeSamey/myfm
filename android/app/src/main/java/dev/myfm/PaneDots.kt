package dev.myfm

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.view.View

class PaneDots(context: Context, private val accent: Int, private val muted: Int) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val dp = resources.displayMetrics.density
    private var selected = 0
    private var count = 0
    fun bind(index: Int, total: Int) {
        selected = index
        count = total
        contentDescription = "Pane ${index+1} of $total"
        invalidate()
    }
    override fun onDraw(canvas: Canvas) {
        val shown = minOf(count,9)
        val start = (selected - 4).coerceIn(0,count-shown)
        var x = (width - (shown*12+8)*dp)/2
        val y = height/2f
        repeat(shown) {
            val active = start+it == selected
            val w = if (active) 13*dp else 5*dp
            paint.color = if (active) accent else muted
            canvas.drawRoundRect(x,y-2.5f*dp,x+w,y+2.5f*dp,3*dp,3*dp,paint)
            x += w + 7*dp
        }
    }
}
