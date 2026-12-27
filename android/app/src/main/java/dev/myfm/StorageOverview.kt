package dev.myfm

import android.content.Context
import android.app.usage.StorageStatsManager
import android.os.Process
import android.os.SystemClock
import android.os.storage.StorageManager
import android.widget.ImageView
import android.graphics.Canvas
import android.graphics.Paint
import android.os.Environment
import android.os.StatFs
import android.text.format.Formatter
import android.view.Gravity
import android.view.View
import androidx.core.graphics.ColorUtils
import android.widget.LinearLayout
import kotlinx.coroutines.*
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.text.NativeTypographyRole

internal class SizeBar(context: Context, tint: Int, private val track: Int) : View(context) {
    private val pen = Paint().apply { color = tint }
    var share = 0f
        set(value) { field = value; invalidate() }
    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(track)
        val length = width*share
        val start = if (layoutDirection == LAYOUT_DIRECTION_RTL) width-length else 0f
        canvas.drawRect(start,0f,start+length,height.toFloat(),pen)
    }
}

internal class StorageOverview(
    context: Context, env: ReverbEnvironment, private val scope: CoroutineScope,
    openDisk: () -> Unit, openApps: () -> Unit
) : LinearLayout(context) {
    private val colors = env.palette
    private val ui = ReverbApplicationWidgets(context,env.theme)
    private fun dp(n: Int) = (n*resources.displayMetrics.density).toInt()
    private fun size(n: Long) = Formatter.formatShortFileSize(context,n)
    private val usage = ui.text(secondary=true,role=NativeTypographyRole.BODY_MEDIUM)
    private val apps = ui.text(secondary=true,role=NativeTypographyRole.BODY_MEDIUM)
    private var used = 0f
    private var updated = 0L
    private var work: Job? = null
    private var appParts = floatArrayOf()
    private val ticks = object : View(context) {
        private val pen = Paint(Paint.ANTI_ALIAS_FLAG)
        private val empty = ColorUtils.blendARGB(colors.background,colors.muted,.30f)
        override fun onDraw(canvas: Canvas) {
            if (layoutDirection == LAYOUT_DIRECTION_RTL) canvas.scale(-1f,1f,width/2f,height/2f)
            val step = width/100f
            for (i in 0 until 100) {
                val top = when {
                    i%10 == 0 -> 0f
                    i%5 == 0 -> height*.13f
                    else -> height*.24f
                }
                pen.color = if (i+.5f <= used*100) colors.primary else empty
                canvas.drawRect(i*step,top,(i+.67f)*step,height.toFloat(),pen)
            }
        }
    }
    private val segments = object : View(context) {
        private val pen = Paint(Paint.ANTI_ALIAS_FLAG)
        private val palette = intArrayOf(colors.primary,colors.tertiary,colors.muted)
        override fun onDraw(canvas: Canvas) {
            if (layoutDirection == LAYOUT_DIRECTION_RTL) canvas.scale(-1f,1f,width/2f,height/2f)
            if (appParts.isEmpty()) canvas.drawColor(colors.border)
            var start = 0f
            for (i in appParts.indices) {
                val end = start + appParts[i]*(width-dp(2)*2).coerceAtLeast(0)
                pen.color = palette[i]
                if (end > start) canvas.drawRect(start,0f,end,height.toFloat(),pen)
                start = end + dp(2)
            }
        }
    }

    private fun arrow() = ImageView(context).apply {
        setImageResource(R.drawable.mdi_chevron_right)
        setColorFilter(colors.muted)
        scaleType = ImageView.ScaleType.CENTER
    }

    private fun metric(label: String, icon: Int, value: View, graphic: View, h: Int, hint: String, open: () -> Unit) {
        val row = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            contentDescription = hint
            setPadding(0,dp(8),0,dp(10))
            addView(ImageView(context).apply {
                setImageResource(icon)
                setColorFilter(colors.primary)
            },LayoutParams(dp(24),dp(24)).apply { marginEnd = dp(12) })
            addView(LinearLayout(context).apply {
                orientation = VERTICAL
                addView(LinearLayout(context).apply {
                    gravity = Gravity.CENTER_VERTICAL
                    addView(ui.text(label,role=NativeTypographyRole.TITLE_MEDIUM),LayoutParams(0,-2,1f))
                    addView(value)
                })
                addView(graphic,LayoutParams(-1,dp(h)).apply { topMargin = dp(6) })
            },LayoutParams(0,-2,1f))
            addView(arrow(),LayoutParams(dp(24),dp(32)).apply { marginStart = dp(10) })
            indicatePress(colors.ink)
            setOnClickListener { open() }
        }
        addView(row,-1,-2)
    }

    init {
        orientation = VERTICAL
        metric("Storage",R.drawable.mdi_harddisk,usage,ticks,34,"Expand disk usage",openDisk)
        metric("Apps",R.drawable.mdi_apps,apps,segments,10,"Expand app sizes",openApps)
        setPadding(0,0,0,dp(8))
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        refreshIfNeeded()
    }

    override fun onDetachedFromWindow() {
        work?.cancel()
        super.onDetachedFromWindow()
    }

    fun refreshIfNeeded(force: Boolean = false) {
        if (!force && (work?.isActive == true || updated != 0L && SystemClock.elapsedRealtime()-updated < 60000)) return
        work?.cancel()
        work = scope.launch {
            val disk = withContext(Dispatchers.IO) {
                runCatching { StatFs(Environment.getDataDirectory().path) }.getOrNull()
            }
            if (disk != null && disk.totalBytes > 0) {
                val bytes = disk.totalBytes-disk.freeBytes
                used = bytes.toFloat()/disk.totalBytes
                usage.text = "${size(bytes)} / ${size(disk.totalBytes)}"
                ticks.invalidate()
            }
            val stats = withContext(Dispatchers.IO) {
                if (!AppSizes.allowed(context)) null else runCatching {
                    context.getSystemService(StorageStatsManager::class.java)
                        ?.queryStatsForUser(StorageManager.UUID_DEFAULT,Process.myUserHandle())
                }.getOrNull()
            }
            val total = (stats?.appBytes ?: 0L) + (stats?.dataBytes ?: 0L)
            if (stats != null && total > 0) {
                val cache = stats.cacheBytes.coerceIn(0,stats.dataBytes)
                appParts = floatArrayOf(stats.appBytes.toFloat()/total,
                    (stats.dataBytes-cache).toFloat()/total,cache.toFloat()/total)
                apps.text = size(total)
                segments.contentDescription = "${size(stats.appBytes)} apps, ${size(stats.dataBytes-cache)} data, ${size(cache)} cache"
            } else {
                appParts = floatArrayOf()
                apps.text = ""
                segments.contentDescription = null
            }
            segments.invalidate()
            updated = SystemClock.elapsedRealtime()
        }
    }
}
