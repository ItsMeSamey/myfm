package dev.myfm

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.os.Environment
import android.os.StatFs
import android.text.TextUtils
import android.text.format.Formatter
import android.view.Gravity
import android.view.View
import androidx.core.graphics.ColorUtils
import android.widget.LinearLayout
import kotlinx.coroutines.*
import org.json.JSONObject
import smallthingz.ui.components.NativeChoice
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import smallthingz.ui.icons.MaterialRoundedIconDrawable
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.text.NativeTypographyRole
import java.io.File
import java.text.NumberFormat
import java.util.concurrent.atomic.AtomicBoolean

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
    private val home: File, private val filesAllowed: () -> Boolean,
    private val openFolder: (File) -> Unit, private val openApps: () -> Unit,
    private val requestFiles: () -> Unit, private val requestApps: () -> Unit
) : LinearLayout(context) {
    private val colors = env.palette
    private val ui = ReverbApplicationWidgets(context,env.theme)
    private val density = resources.displayMetrics.density
    private fun dp(n: Int) = (n*density).toInt()
    private fun size(n: Long) = Formatter.formatShortFileSize(context,n)
    private var progress = 0f
    private val summary = LinearLayout(context).apply { orientation = VERTICAL }
    private val results = LinearLayout(context).apply { orientation = VERTICAL }
    private val tabs = ui.settingsSegments { isShown }
    private val options = listOf(NativeChoice("folders","Folders"),NativeChoice("apps","Apps"))
    private var selected = "folders"
    private var work: Job? = null
    private var cancel = AtomicBoolean()
    private data class Item(val name: String, val bytes: Long, val folder: File? = null, val icon: android.graphics.drawable.Drawable? = null)

    init {
        orientation = VERTICAL
        val refresh = ui.toolbarIcon(MaterialRoundedIconDrawable(Icon.RestartAlt,density,colors.muted),
            "Refresh storage") { load() }
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(ui.text("Internal storage",heading=true),LayoutParams(0,-2,1f))
            addView(android.widget.ImageView(context).apply {
                setImageResource(R.drawable.expand)
                setColorFilter(colors.ink)
                scaleType = android.widget.ImageView.ScaleType.CENTER
                contentDescription = "Show all sizes"
                indicatePress(colors.ink)
                setOnClickListener { expand() }
            },dp(48),dp(48))
            addView(refresh,dp(48),dp(48))
        })
        summary.contentDescription = "Expand disk usage"
        summary.indicatePress(colors.ink)
        summary.setOnClickListener { expand() }
        addView(summary,-1,-2)
        tabs.onSelectionRequest = { id ->
            if (selected != id) { selected = id; load() }
            true
        }
        addView(ui.selectorRow("Largest",tabs),LayoutParams(-1,-2).apply { topMargin = dp(12) })
        addView(results,LayoutParams(-1,-2).apply { topMargin = dp(12) })
    }

    private fun expand() = if (selected == "apps") openApps() else openFolder(home)

    private var updated = 0L
    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        refreshIfNeeded()
    }

    fun refreshIfNeeded() {
        if (updated == 0L || android.os.SystemClock.elapsedRealtime()-updated > 60000 ||
            !(if (selected == "apps") AppSizes.allowed(context) else filesAllowed())) load()
    }

    override fun onDetachedFromWindow() {
        cancel.set(true)
        work?.cancel()
        super.onDetachedFromWindow()
    }

    private fun capacity(total: Long, free: Long) {
        if (total <= 0) return
        summary.removeAllViews()
        val used = total-free
        val fraction = used.toFloat()/total
        val percent = NumberFormat.getPercentInstance().format(fraction)
        val gauge = object : View(context) {
            private val pen = Paint(Paint.ANTI_ALIAS_FLAG)
            private val empty = ColorUtils.blendARGB(colors.background,colors.muted,.30f)
            override fun onDraw(canvas: Canvas) {
                if (layoutDirection == LAYOUT_DIRECTION_RTL) canvas.scale(-1f,1f,width/2f,height/2f)
                val step = width/100f
                val filled = fraction*progress*100
                for (i in 0 until 100) {
                    val left = step*i
                    val right = left+step*.67f
                    val top = when {
                        i%10 == 0 -> 0f
                        i%5 == 0 -> height*.13f
                        else -> height*.24f
                    }
                    pen.color = empty
                    canvas.drawRect(left,top,right,height.toFloat(),pen)
                    if (i < filled) {
                        pen.color = colors.primary
                        canvas.drawRect(left,top,minOf(right,filled*step),height.toFloat(),pen)
                    }
                }
            }
        }
        summary.addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(ui.text("${size(used)} used",role=NativeTypographyRole.DISPLAY_SMALL).apply {
                contentDescription = "${size(used)} used"
            },LayoutParams(0,-2,1f))
            addView(ui.text(percent,role=NativeTypographyRole.HEADLINE_LARGE).apply {
                setTextColor(colors.primary)
                contentDescription = "$percent used"
            })
        })
        summary.addView(gauge,LayoutParams(-1,dp(40)).apply { topMargin = dp(6); bottomMargin = dp(8) })
        summary.addView(LinearLayout(context).apply {
            addView(ui.text("${size(total)} total",secondary=true),LayoutParams(0,-2,1f))
            addView(ui.text("${size(free)} free",secondary=true))
        })
        if (progress == 0f && android.animation.ValueAnimator.areAnimatorsEnabled()) {
            android.animation.ValueAnimator.ofFloat(0f,1f).apply {
                duration = 480
                interpolator = android.view.animation.PathInterpolator(.2f,0f,0f,1f)
                addUpdateListener {
                    progress = it.animatedFraction
                    gauge.invalidate()
                }
                start()
            }
        } else progress = 1f
    }

    private fun load() {
        cancel.set(true)
        work?.cancel()
        val token = AtomicBoolean()
        cancel = token
        val apps = selected == "apps"
        tabs.bind(options,selected,colors.settingsControls)
        results.removeAllViews()
        updated = 0L
        val status = android.widget.ProgressBar(context,null,android.R.attr.progressBarStyleHorizontal).apply {
            isIndeterminate = true
            indeterminateTintList = android.content.res.ColorStateList.valueOf(colors.primary)
            contentDescription = if (apps) "Measuring apps" else "Measuring folders"
        }
        results.addView(status,-1,dp(4))
        work = scope.launch(Dispatchers.Main.immediate) {
            try {
                val disk = withContext(Dispatchers.IO) { StatFs(Environment.getDataDirectory().path) }
                capacity(disk.totalBytes,disk.freeBytes)
                if (apps && !AppSizes.allowed(context) || !apps && !filesAllowed()) {
                    results.removeAllViews()
                    results.addView(if (apps) ui.button("Allow usage access",action=requestApps)
                        else ui.button("Allow file access",action=requestFiles))
                    return@launch
                }
                delay(260)
                var errors = 0
                val ranked = withContext(Dispatchers.IO) {
                    if (apps) AppSizes.scan(context).take(5).map { app ->
                        val icon = try { context.packageManager.getApplicationIcon(app.id) }
                            catch (_: android.content.pm.PackageManager.NameNotFoundException) { null }
                        Item(app.name,app.bytes,icon=icon)
                     }
                    else {
                        val scan = JSONObject(Scanner.scan(home.canonicalPath,token))
                        val rows = scan.getJSONArray("rows")
                        errors = scan.getInt("errors")
                        (0 until rows.length()).asSequence().mapNotNull { i ->
                            ensureActive()
                            val row = rows.getJSONArray(i)
                            val folder = File(home,row.getString(0))
                            if (folder.isDirectory) Item(folder.name,row.getLong(1),folder) else null
                        }.sortedByDescending { it.bytes }.take(5).toList()
                    }
                }
                results.removeAllViews()
                updated = android.os.SystemClock.elapsedRealtime()
                if (ranked.isEmpty()) signal(Icon.Folder,"No folders found")
                else {
                    val group = ui.settingsGroup()
                    val largest = ranked.first().bytes.coerceAtLeast(1)
                    for (item in ranked) group.addRow(rank(item,item.bytes.toFloat()/largest))
                    results.addView(group)
                }
                if (errors > 0) signal(Icon.Warning,"Partial sizes · $errors read errors")
            } catch (e: CancellationException) { throw e }
            catch (_: Exception) { results.removeAllViews(); signal(Icon.RestartAlt,"Retry scan") }
        }
    }

    private fun signal(icon: Icon, label: String) {
        results.addView(ui.icon(MaterialRoundedIconDrawable(icon,density,colors.muted),label) { load() },
            LayoutParams(dp(48),dp(48)).apply { gravity = Gravity.CENTER_HORIZONTAL })
    }

    private fun rank(item: Item, share: Float) = LinearLayout(context).apply {
        orientation = VERTICAL
        gravity = Gravity.CENTER_VERTICAL
        minimumHeight = dp(52)
        setPaddingRelative(dp(14),dp(8),dp(14),dp(8))
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(android.widget.ImageView(context).apply {
                setImageDrawable(item.icon ?: item.folder?.let { fileGlyph(context,colors,it,true) }
                    ?: MaterialRoundedIconDrawable(Icon.Devices,density,colors.primary))
            },LayoutParams(dp(20),dp(20)).apply { marginEnd = dp(10) })
            addView(ui.text(item.name,role=NativeTypographyRole.TITLE_SMALL).apply {
                setSingleLine()
                ellipsize = TextUtils.TruncateAt.END
                setPaddingRelative(0,0,dp(10),0)
            },LayoutParams(0,-2,1f))
            addView(ui.text(size(item.bytes),secondary=true))
        })
        addView(SizeBar(context,colors.primary,colors.border).apply { this.share = share },
            LayoutParams(-1,dp(3)).apply { marginStart = dp(30); topMargin = dp(6) })
        indicatePress(colors.ink)
        setOnClickListener { item.folder?.let(openFolder) ?: openApps() }
    }
}
