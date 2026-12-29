package dev.myfm

import android.content.Context
import android.os.SystemClock
import android.widget.ImageView
import android.graphics.Canvas
import android.graphics.drawable.GradientDrawable
import android.graphics.Paint
import android.os.Environment
import android.os.StatFs
import android.text.format.Formatter
import android.view.Gravity
import android.view.View
import androidx.core.graphics.ColorUtils
import androidx.core.view.ViewCompat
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
    private val keys = listOf("Code","Data","Cache")
    private val tints = intArrayOf(colors.primary,ColorUtils.blendARGB(colors.tertiary,colors.background,.30f),
        ColorUtils.blendARGB(colors.muted,colors.background,.56f))
    private val amounts = keys.map { ui.text(role=NativeTypographyRole.LABEL_MEDIUM) }
    private val ring = object : View(context) {
        private val pen = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeWidth = dp(7).toFloat()
        }
        override fun onDraw(canvas: Canvas) {
            val inset = pen.strokeWidth/2
            var angle = -90f
            for (i in appParts.indices) {
                val sweep = 360f*appParts[i]
                val gap = if (sweep >= 360f) 0f else minOf(3f,sweep*.15f)
                pen.color = tints[i]
                canvas.drawArc(inset,inset,width-inset,height-inset,angle+gap/2,sweep-gap,false,pen)
                angle += sweep
            }
        }
    }
    private val breakdown = object : LinearLayout(context) {
        override fun onMeasure(widthSpec: Int, heightSpec: Int) {
            val labelSpace = dp(130)*resources.configuration.fontScale
            ring.visibility = if (MeasureSpec.getSize(widthSpec) >= dp(70)+labelSpace) VISIBLE else GONE
            super.onMeasure(widthSpec,heightSpec)
        }
    }.apply {
        gravity = Gravity.CENTER_VERTICAL
        visibility = GONE
        addView(ring,LayoutParams(dp(54),dp(54)).apply { marginEnd = dp(16) })
        addView(LinearLayout(context).apply {
            orientation = VERTICAL
            for (i in keys.indices) addView(LinearLayout(context).apply {
                gravity = Gravity.CENTER_VERTICAL
                minimumHeight = dp(19)
                addView(View(context).apply {
                    background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(tints[i]) }
                },LayoutParams(dp(7),dp(7)).apply { marginEnd = dp(7) })
                addView(ui.text(keys[i],secondary=true,role=NativeTypographyRole.BODY_SMALL),LayoutParams(0,-2,1f))
                addView(amounts[i])
            },-1,-2)
        },LayoutParams(0,-2,1f))
    }

    private fun arrow() = ImageView(context).apply {
        setImageResource(R.drawable.mdi_chevron_right)
        setColorFilter(colors.muted)
        scaleType = ImageView.ScaleType.CENTER
    }

    private fun metric(label: String, icon: Int, value: View, graphic: View, h: Int, hint: String, open: () -> Unit): View {
        val row = LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(48)
            contentDescription = hint
            setPadding(0,dp(8),0,dp(10))
            addView(ImageView(context).apply {
                setImageResource(icon)
                setColorFilter(colors.primary)
            },LayoutParams(dp(24),dp(24)).apply { marginEnd = dp(12) })
            addView(LinearLayout(context).apply {
                orientation = VERTICAL
                importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
                addView(LinearLayout(context).apply {
                    gravity = Gravity.CENTER_VERTICAL
                    addView(ui.text(label,role=NativeTypographyRole.TITLE_MEDIUM),LayoutParams(0,-2,1f))
                    addView(value)
                })
                addView(graphic,LayoutParams(-1,h).apply { topMargin = dp(6) })
            },LayoutParams(0,-2,1f))
            addView(arrow(),LayoutParams(dp(24),dp(32)).apply { marginStart = dp(10) })
            indicatePress(colors.ink)
            setOnClickListener { open() }
        }
        addView(row,-1,-2)
        return row
    }

    private val diskRow: View
    private val appRow: View
    init {
        orientation = VERTICAL
        diskRow = metric("Storage",R.drawable.mdi_harddisk,usage,ticks,dp(34),"Expand disk usage",openDisk)
        appRow = metric("Apps",R.drawable.mdi_apps,apps,breakdown,-2,"Expand app sizes",openApps)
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

    private fun showApps(packages: List<AppUsage>) {
        val total = packages.sumOf { it.bytes }
        if (total > 0) {
            val data = packages.sumOf { it.data }
            val cache = packages.sumOf { it.cache }
            val parts = longArrayOf(total-data-cache,data,cache)
            appParts = FloatArray(parts.size) { parts[it].toFloat()/total }
            apps.text = size(total)
            for (i in parts.indices) amounts[i].text = size(parts[i])
            ViewCompat.setStateDescription(appRow,keys.indices.joinToString(prefix="${apps.text}, ") {
                "${keys[it]} ${amounts[it].text}"
            })
            breakdown.visibility = VISIBLE
            ring.invalidate()
        } else {
            apps.text = ""
            breakdown.visibility = GONE
            ViewCompat.setStateDescription(appRow,null)
        }
    }

    private var access = false
    fun refresh(): Job? { refreshIfNeeded(true); return work }
    fun refreshIfNeeded(force: Boolean = false) {
        val permitted = AppSizes.allowed(context)
        if (!force && access == permitted && (work?.isActive == true || updated != 0L && SystemClock.elapsedRealtime()-updated < 60000)) return
        access = permitted
        if (!access) showApps(emptyList())
        work?.cancel()
        work = scope.launch {
            val disk = withContext(Dispatchers.IO) {
                runCatching { StatFs(Environment.getDataDirectory().path) }.getOrNull()
            }
            if (disk != null && disk.totalBytes > 0) {
                val bytes = disk.totalBytes-disk.freeBytes
                used = bytes.toFloat()/disk.totalBytes
                usage.text = "${size(bytes)} / ${size(disk.totalBytes)}"
                ViewCompat.setStateDescription(diskRow,usage.text)
                ticks.invalidate()
            }
            if (access && breakdown.visibility != VISIBLE) {
                val cached = withContext(Dispatchers.IO) { AppSizes.cached(context) }
                if (cached.isNotEmpty() && AppSizes.allowed(context)) showApps(cached)
            }
            val packages = try { withContext(Dispatchers.IO) { AppSizes.scan(context,force) } }
            catch (e: CancellationException) { throw e }
            catch (_: Exception) { emptyList() }
            if (!AppSizes.allowed(context)) showApps(emptyList())
            else if (packages.isNotEmpty()) showApps(packages)
            updated = SystemClock.elapsedRealtime()
        }
    }
}
