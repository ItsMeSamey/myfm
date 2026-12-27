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
import android.widget.FrameLayout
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
    private var progress = 1f
    private val summary = LinearLayout(context).apply { gravity = Gravity.CENTER_VERTICAL }
    private val results = LinearLayout(context).apply { orientation = VERTICAL }
    private val tabs = ui.settingsSegments { isShown }
    private val options = listOf(NativeChoice("folders","Folders"),NativeChoice("apps","Apps"))
    private var selected = "folders"
    private var work: Job? = null
    private var cancel = AtomicBoolean()
    private data class Item(val name: String, val bytes: Long, val folder: File? = null)

    init {
        orientation = VERTICAL
        val refresh = ui.toolbarIcon(MaterialRoundedIconDrawable(Icon.RestartAlt,density,colors.muted),
            "Refresh storage") { load() }
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(ui.text("Internal storage",heading=true),LayoutParams(0,-2,1f))
            addView(refresh,dp(48),dp(48))
        })
        addView(summary,-1,-2)
        tabs.onSelectionRequest = { id ->
            if (selected != id) { selected = id; load() }
            true
        }
        addView(ui.selectorRow("Largest",tabs),LayoutParams(-1,-2).apply { topMargin = dp(12) })
        addView(results,LayoutParams(-1,-2).apply { topMargin = dp(12) })
    }

    private var updated = 0L
    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        if (updated == 0L || android.os.SystemClock.elapsedRealtime()-updated > 60000 ||
            !(if (selected == "apps") AppSizes.allowed(context) else filesAllowed())) load()
    }

    override fun onDetachedFromWindow() {
        cancel.set(true)
        work?.cancel()
        super.onDetachedFromWindow()
    }

    private fun capacity(total: Long, free: Long) {
        val animate = summary.childCount == 0
        summary.removeAllViews()
        if (total <= 0) return
        val used = total-free
        val fraction = used.toFloat()/total
        val percent = NumberFormat.getPercentInstance().format(fraction)
        summary.addView(FrameLayout(context).apply {
            addView(object : View(context) {
                private val pen = Paint(Paint.ANTI_ALIAS_FLAG).apply {
                    style = Paint.Style.STROKE
                    strokeWidth = dp(8).toFloat()
                }
                override fun onDraw(canvas: Canvas) {
                    val inset = pen.strokeWidth/2
                    pen.color = colors.border
                    canvas.drawArc(inset,inset,width-inset,height-inset,0f,360f,false,pen)
                    pen.color = colors.primary
                    canvas.drawArc(inset,inset,width-inset,height-inset,-90f,360f*fraction*progress,false,pen)
                }
            })
            addView(ui.text(percent,role=NativeTypographyRole.TITLE_MEDIUM).apply {
                gravity = Gravity.CENTER
                contentDescription = "$percent used"
            })
        },dp(88),dp(88))
        summary.addView(LinearLayout(context).apply {
            orientation = VERTICAL
            setPaddingRelative(dp(20),0,0,0)
            addView(ui.text("${size(used)} used",role=NativeTypographyRole.TITLE_LARGE))
            addView(ui.text("${size(free)} free of ${size(total)}",secondary=true))
        },LayoutParams(0,-2,1f))
        if (animate && android.animation.ValueAnimator.areAnimatorsEnabled()) {
            android.animation.ValueAnimator.ofFloat(0f,1f).apply {
                duration = 420
                interpolator = android.view.animation.PathInterpolator(.2f,0f,0f,1f)
                addUpdateListener {
                    progress = it.animatedFraction
                    (summary.getChildAt(0) as? FrameLayout)?.getChildAt(0)?.invalidate()
                }
                start()
            }
        }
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
                    if (apps) AppSizes.scan(context).take(5).map { Item(it.name,it.bytes) }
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
        setPaddingRelative(dp(16),dp(8),dp(16),dp(8))
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(android.widget.ImageView(context).apply {
                setImageDrawable(MaterialRoundedIconDrawable(if (item.folder == null) Icon.Devices else Icon.Folder,density,colors.primary))
            },LayoutParams(dp(20),dp(20)).apply { marginEnd = dp(10) })
            addView(ui.text(item.name).apply {
                setSingleLine()
                ellipsize = TextUtils.TruncateAt.END
                setPaddingRelative(0,0,dp(10),0)
            },LayoutParams(0,-2,1f))
            addView(ui.text(size(item.bytes),secondary=true))
        })
        addView(object : View(context) {
            private val pen = Paint().apply { color = colors.primary }
            override fun onDraw(canvas: Canvas) {
                canvas.drawColor(colors.border)
                val length = width*share
                val start = if (layoutDirection == LAYOUT_DIRECTION_RTL) width-length else 0f
                canvas.drawRect(start,0f,start+length,height.toFloat(),pen)
            }
        },LayoutParams(-1,dp(4)).apply { topMargin = dp(5) })
        indicatePress(colors.ink)
        setOnClickListener { item.folder?.let(openFolder) ?: openApps() }
    }
}
