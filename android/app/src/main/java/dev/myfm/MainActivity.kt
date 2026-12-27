package dev.myfm

import android.Manifest
import smallthingz.ui.components.NativeScreenTransition
import smallthingz.ui.components.NativeToolbarBackground
import smallthingz.ui.reverb.ReverbDesign
import smallthingz.ui.graphics.NoiseTexture
import smallthingz.ui.reverb.ReverbBrowserTabCountDrawable
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.*
import android.provider.Settings
import android.text.*
import android.text.format.Formatter
import android.view.*
import android.widget.*
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.core.view.*
import androidx.core.widget.doAfterTextChanged
import androidx.lifecycle.lifecycleScope
import androidx.recyclerview.widget.*
import kotlinx.coroutines.*
import org.json.*
import smallthingz.ui.icons.MaterialRoundedIcon as Icon
import smallthingz.ui.icons.MaterialRoundedIconDrawable
import java.io.File
import java.util.concurrent.atomic.AtomicBoolean

object Scanner {
    init { System.loadLibrary("myfm_android") }
    @JvmStatic external fun scan(path: String, cancel: AtomicBoolean): String
}

private data class Pane(var dir: File, var mode: Mode = Mode.Local, var apps: Boolean = false,
                        var query: String = "", var scroll: Int = 0, var sort: Int = 0, var preview: List<Row> = emptyList())
private data class Row(val name: String, val info: String, val bytes: Long, val icon: Icon,
                       val entry: Entry? = null, val app: AppUsage? = null)
private typealias Action = Triple<Icon,String,()->Unit>

class MainActivity : ComponentActivity() {
    private val colors by lazy { palette() }
    private val ink get() = colors.ink
    private val muted get() = colors.muted
    private val home = Environment.getExternalStorageDirectory()
    private val prefs by lazy { getSharedPreferences("browser", MODE_PRIVATE) }
    private val panes = mutableListOf<Pane>()
    private var index = 0
    private val current get() = panes[index]
    private val access by lazy { Access(this) }
    private val deck by lazy { Panes(this) }
    private val list by lazy { RecyclerView(this) }
    private val layout by lazy { LinearLayoutManager(this) }
    private val adapter = Rows()
    private val title by lazy { label("", 17) }
    private val subtitle by lazy { label("", 12, muted) }
    private val position by lazy { ImageView(this) }
    private val entryMotion by lazy { NativeScreenTransition(list) }
    private val incomingRows = Rows()
    private val incomingTitle by lazy { label("",17) }
    private val incomingPath by lazy { label("",12,muted) }
    private val dots by lazy { PaneDots(this,ink,muted) }
    private val previewList by lazy { RecyclerView(this) }
    private val empty by lazy { ImageView(this) }
    private val progress by lazy { ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal) }
    private val search by lazy { EditText(this) }
    private val bar by lazy { line() }
    private var rows = listOf<Row>()
    private var load: Job? = null
    private var cancel = AtomicBoolean()
    private var clipboard: Pair<File,Boolean>? = null
    private var hidden = false
    private var waiting = false
    private var writing = false
    private val connected = mutableSetOf(Mode.Local)
    private fun dp(n: Int) = (n * resources.displayMetrics.density).toInt()
    private fun size(n: Long) = Formatter.formatShortFileSize(this,n)
    private fun toast(s: String) = Toast.makeText(this,s,Toast.LENGTH_SHORT).show()
    private fun line(vertical: Boolean = false) = LinearLayout(this).apply {
        orientation = if (vertical) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
    }
    private fun label(s: String, sp: Int, color: Int = ink) = TextView(this).apply {
        text = s
        textSize = sp.toFloat()
        setTextColor(color)
        isSingleLine = true
        ellipsize = TextUtils.TruncateAt.END
        gravity = Gravity.CENTER_VERTICAL
    }
    private fun View.tap(block: () -> Unit) {
        indicatePress(ink)
        setOnClickListener { block() }
    }
    private fun glyph(icon: Icon, color: Int) = MaterialRoundedIconDrawable(icon,resources.displayMetrics.density,color)
    private fun LinearLayout.button(icon: Icon, name: String, tint: Int = ink, action: () -> Unit) {
        val side = dp(appearance.toolbars.action.minimumTargetDp.toInt())
        addView(context.iconAction(icon,name,tint,action),side,side)
    }
    private fun LinearLayout.fill(v: View) = addView(v, LinearLayout.LayoutParams(
        if (orientation == LinearLayout.HORIZONTAL) 0 else -1,
        if (orientation == LinearLayout.HORIZONTAL) -1 else 0, 1f))
    private fun Pane.name() = if (apps) "Apps" else if (dir == home) "Internal storage" else dir.name.ifEmpty { "/" }
    private fun Pane.path() = if (apps) "" else if (mode == Mode.Local) dir.path else "$mode  ·  $dir"

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowInsetsControllerCompat(window,window.decorView).apply {
            isAppearanceLightStatusBars = !isDark()
            isAppearanceLightNavigationBars = !isDark()
        }
        hidden = prefs.getBoolean("hidden",false)
        val saved = JSONArray(prefs.getString("panes","[]"))
        repeat(saved.length()) {
            val p = saved.getJSONObject(it)
            panes += Pane(File(p.getString("dir")),Mode.valueOf(p.getString("mode")),
                p.getBoolean("apps"),p.getString("q"),p.getInt("scroll"),p.optInt("sort"))
        }
        if (panes.isEmpty()) panes.addAll(listOf(Pane(home),Pane(File(home,"Download"))))
        index = prefs.getInt("index",0).coerceIn(panes.indices)
        WindowCompat.setDecorFitsSystemWindows(window,false)
        ViewCompat.setOnApplyWindowInsetsListener(deck) { v, insets ->
            val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.ime() or WindowInsetsCompat.Type.displayCutout())
            v.setPadding(b.left,b.top,b.right,b.bottom)
            insets
        }
        NoiseTexture.prepare()
        deck.background = ReverbDesign.windowBackdrop(colors)
        prepareIncoming()
        deck.page.isClickable = true
        deck.overview.isClickable = true
        deck.onOverview = { overview() }
        deck.onSwitch = { switch(destination(index,panes.size,it)) }
        deck.onPeek = { peek(it) }
        val screen = line(true)
        deck.page.addView(screen)
        val top = line()
        top.button(Icon.ArrowBack,"Up") { up() }
        val path = line(true)
        path.addView(title)
        subtitle.ellipsize = TextUtils.TruncateAt.START
        path.addView(subtitle)
        path.tap { locations() }
        top.fill(path)
        position.setPadding(dp(12))
        position.contentDescription = "Panes"
        position.tap { deck.show(true) }
        top.addView(position,dp(48),dp(48))
        screen.addView(top,-1,appearance.toolbars.compactHeightPx(resources.displayMetrics.density))
        search.apply {
            contentDescription = "Search"
            setCompoundDrawablesRelativeWithIntrinsicBounds(R.drawable.search,0,0,0)
            compoundDrawablePadding = dp(8)
            textSize = 15f
            isSingleLine = true
            setBackgroundColor(colors.field)
            setTextColor(ink)
            compoundDrawableTintList = android.content.res.ColorStateList.valueOf(muted)
            setPadding(dp(12),0,dp(8),0)
            doAfterTextChanged {
                if (current.query != it.toString()) {
                    current.query = it.toString()
                    current.scroll = 0
                    filter()
                }
            }
        }
        screen.addView(search,LinearLayout.LayoutParams(-1,dp(40)).apply { setMargins(dp(10),0,dp(10),dp(5)) })
        progress.isIndeterminate = true
        progress.indeterminateTintList = android.content.res.ColorStateList.valueOf(ink)
        screen.addView(progress,-1,dp(3))
        list.layoutManager = layout
        list.adapter = adapter
        list.isVerticalScrollBarEnabled = true
        empty.setPadding(dp(15))
        screen.fill(FrameLayout(this).apply { addView(list); addView(empty,FrameLayout.LayoutParams(dp(78),dp(78),Gravity.CENTER)) })
        NativeToolbarBackground(bar,appearance.toolbars,colors)
        screen.addView(bar,-1,dp(52))
        setContentView(deck)
        onBackPressedDispatcher.addCallback {
            when {
                deck.expanded -> deck.show(false)
                search.text.isNotEmpty() -> search.text.clear()
                else -> up()
            }
        }
        reload()
    }

    private fun remember() {
        val first = layout.findFirstVisibleItemPosition()
        if (first >= 0 && list.isEnabled) {
            current.scroll = first
            current.preview = adapter.preview(first)
        }
    }
    private fun save() {
        val state = JSONArray()
        for (p in panes) state.put(JSONObject().put("dir",p.dir.path).put("mode",p.mode.name)
            .put("apps",p.apps).put("q",p.query).put("scroll",p.scroll).put("sort",p.sort))
        prefs.edit().putString("panes",state.toString()).putInt("index",index).putBoolean("hidden",hidden).apply()
    }
    override fun onPause() { remember(); save(); super.onPause() }
    override fun onResume() { super.onResume(); if (waiting) { waiting = false; reload() } }
    override fun onDestroy() { cancel.set(true); entryMotion.close(); access.close(); super.onDestroy() }
    private fun switch(i: Int) {
        remember()
        index = i
        reload()
        if (deck.expanded) deck.show(false)
    }
    private fun navigate(dir: File, mode: Mode = current.mode, apps: Boolean = false) {
        panes[index] = Pane(dir,mode,apps)
        reload()
    }
    private fun up() {
        val p = current
        when {
            p.apps -> navigate(p.dir,p.mode)
            p.dir == home && p.mode == Mode.Local -> finish()
            p.dir.parentFile != null -> navigate(p.dir.parentFile!!)
            else -> navigate(home,Mode.Local)
        }
    }

    private fun indicate(icon: Icon, description: String, tint: Int) {
        empty.contentDescription = description
        empty.tooltipText = description
        empty.setImageDrawable(glyph(icon,tint))
        empty.isVisible = true
        empty.alpha = 0f
        empty.scaleX = .8f
        empty.scaleY = .8f
        empty.animate().scaleX(1f).scaleY(1f).alpha(1f).setDuration(180).start()
    }

    private fun permission(message: String, grant: () -> Unit) {
        indicate(if (message.startsWith("Allow") || message.startsWith("Connect")) Icon.GppMaybe else Icon.Warning,message,ink)
        empty.tap(grant)
    }

    private fun settings(action: String, id: String? = null) {
        waiting = true
        runCatching { startActivity(Intent(action,id?.let { Uri.parse("package:$it") })) }
            .onFailure { toast("Settings unavailable") }
    }

    private val legacy = registerForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.RequestMultiplePermissions()
    ) { reload() }

    private fun reload(scan: Boolean = false) {
        cancel.set(true)
        load?.cancel()
        val token = AtomicBoolean()
        cancel = token
        val p = current
        save()
        deck.count = panes.size
        title.text = p.name()
        subtitle.text = p.path()
        subtitle.isVisible = !p.apps
        if (position.tag != panes.size) {
            position.tag = panes.size
            position.setImageDrawable(ReverbBrowserTabCountDrawable(panes.size,resources.displayMetrics.density,ink))
        }
        position.contentDescription = "Pane ${index+1} of ${panes.size}"
        if (search.text.toString() != p.query) search.setText(p.query)
        search.clearFocus()
        search.isEnabled = false
        toolbar()
        rows = emptyList()
        adapter.submit(p.preview)
        list.isEnabled = false
        layout.scrollToPositionWithOffset(0,0)
        empty.visibility = View.GONE
        progress.visibility = if (writing) View.VISIBLE else View.INVISIBLE
        if (p.apps && !AppSizes.allowed(this))
            return permission("Allow usage access") { settings(Settings.ACTION_USAGE_ACCESS_SETTINGS) }
        if (!p.apps && p.mode !in connected)
            return permission("Connect to ${p.mode}") { access.request(p.mode) { connected.add(p.mode); reload() } }
        if (!p.apps && p.mode == Mode.Local) {
            if (Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager(home))
                return permission("Allow file access") { settings(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,packageName) }
            if (Build.VERSION.SDK_INT < 30 && checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != android.content.pm.PackageManager.PERMISSION_GRANTED)
                return permission("Allow file access") { legacy.launch(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE,Manifest.permission.WRITE_EXTERNAL_STORAGE)) }
        }
        progress.visibility = View.VISIBLE
        load = lifecycleScope.launch {
            try {
                rows = withContext(Dispatchers.IO) {
                    if (p.apps) AppSizes.scan(this@MainActivity).map {
                        Row(it.name,it.id,it.bytes,Icon.Devices,app=it)
                    } else {
                        val dates = java.text.DateFormat.getDateTimeInstance(2,3)
                        val files = access.list(p.dir,p.mode)
                        val sizes = HashMap<String,Long>()
                        var errors = 0
                        if (scan) {
                            val result = JSONObject(Scanner.scan(p.dir.canonicalPath,token))
                            val items = result.getJSONArray("rows")
                            errors = result.getInt("errors")
                            repeat(items.length()) { val r = items.getJSONArray(it); sizes[r.getString(0)] = r.getLong(1) }
                        }
                        val data = files.filter { hidden || !it.file.name.startsWith('.') }.map {
                            val icon = when {
                                it.directory -> Icon.Folder
                                Archives.supports(it.file) -> Icon.Save
                                else -> when (Preview.mime(it.file).substringBefore('/')) {
                                    "audio" -> Icon.AudioFile
                                    "video" -> Icon.PlayArrow
                                    "image" -> Icon.Visibility
                                    else -> Icon.FormatListBulleted
                                }
                            }
                            Row(it.file.name,dates.format(java.util.Date(it.modified)),sizes[it.file.name] ?: if (it.directory) -1 else it.size,icon,it)
                        }
                        if (errors > 0) withContext(Dispatchers.Main) { toast("$errors scan errors") }
                        when {
                            scan || p.sort == 1 -> data.sortedByDescending { it.bytes }
                            p.sort == 2 -> data.sortedByDescending { it.entry!!.modified }
                            else -> data.sortedWith(compareBy<Row> { !it.entry!!.directory }.thenBy(String.CASE_INSENSITIVE_ORDER) { it.name })
                        }
                    }
                }
                list.isEnabled = true
                search.isEnabled = true
                filter()
                if (p.preview.isEmpty()) entryMotion.transitionTo(p.dir to p.apps)
            } catch (e: CancellationException) { throw e }
            catch (e: Exception) { permission(e.message ?: "Retry") { reload() } }
            finally { if (cancel === token && !writing) progress.visibility = View.INVISIBLE }
        }
    }

    private fun filter() {
        val q = current.query
        val data = if (q.isBlank()) rows else rows.filter { it.name.contains(q,true) || it.app?.id?.contains(q,true) == true }
        adapter.submit(data)
        layout.scrollToPositionWithOffset(current.scroll.coerceAtMost(maxOf(0,data.lastIndex)),0)
        empty.setOnClickListener(null)
        empty.isClickable = false
        if (data.isEmpty()) indicate(if (q.isBlank()) Icon.Folder else Icon.VisibilityOff,
            if (q.isBlank()) "Empty" else "No matches",muted)
        else empty.isVisible = false
    }

    private inner class Cell(val group: LinearLayout) : RecyclerView.ViewHolder(group) {
        val image = ImageView(this@MainActivity)
        val name = label("",15)
        val info = label("",11,muted)
        val bytes = label("",13,muted)
        var icon: Icon? = null
        init {
            group.layoutParams = RecyclerView.LayoutParams(-1,dp(54))
            image.setPadding(dp(10))
            group.addView(image,dp(48),dp(48))
            group.fill(line(true).apply { addView(name); addView(info) })
            bytes.setPadding(dp(8),0,dp(14),0)
            group.addView(bytes)
        }
    }
    private inner class Rows : RecyclerView.Adapter<Cell>() {
        private var data = listOf<Row>()
        fun preview(first: Int) = data.subList(first.coerceAtMost(data.size), minOf(data.size,first+18)).toList()
        fun submit(items: List<Row>) { data = items; notifyDataSetChanged() }
        override fun getItemCount() = data.size
        override fun onCreateViewHolder(parent: ViewGroup, type: Int) = Cell(line())
        override fun onBindViewHolder(holder: Cell, i: Int) = with(holder) {
            val r = data[i]
            name.text = r.name
            info.text = r.info
            bytes.text = if (r.bytes < 0) "" else size(r.bytes)
            if (icon != r.icon) {
                icon = r.icon
                image.setImageDrawable(glyph(r.icon,if (r.icon == Icon.Folder) ink else muted))
            }
            group.tap {
                if (!list.isEnabled) return@tap
                val e = r.entry
                when {
                    r.app != null -> settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,r.app.id)
                    e == null -> Unit
                    e.directory -> navigate(e.file)
                    Archives.supports(e.file) && current.mode == Mode.Local -> actions(e)
                    else -> open(e.file)
                }
            }
            group.setOnLongClickListener { if (list.isEnabled) r.entry?.let(::actions); true }
        }
    }

    private fun toolbar() {
        if (bar.childCount != 0 && bar.tag == clipboard) return
        bar.tag = clipboard
        bar.removeAllViews()
        bar.gravity = Gravity.CENTER
        bar.button(Icon.Folder,"Locations",ink) { locations() }
        bar.button(Icon.GraphicEq,"Scan sizes",ink) { scan() }
        bar.button(Icon.Add,"New") { create() }
        clipboard?.let { (file,move) ->
            bar.button(Icon.ContentCopy,"Paste ${file.name}",ink) {
                if (current.mode != Mode.Local || current.apps) toast("Choose a local folder")
                else {
                    val parent = current.dir
                    write({ FileOps.paste(file,parent,move) }) { clipboard = null }
                }
            }
        }
        bar.button(Icon.FormatListBulleted,"Sort") {
            choose("Sort",listOf("Name","Size","Modified").mapIndexed { n,s ->
                Action(if (n == current.sort) Icon.Check else Icon.RadioButtonUnchecked,s) {
                    current.sort = n
                    reload()
                }
            })
        }
        bar.button(Icon.RestartAlt,"Refresh") { remember(); reload() }
        bar.button(Icon.Devices,"Panes and tools",ink) { deck.show(true) }
    }
    private fun scan() {
        if (current.apps || current.mode == Mode.Local) { current.scroll = 0; reload(!current.apps) }
        else toast("Scan a local folder")
    }
    private fun locations() {
        val options = mutableListOf(
            Action(Icon.Folder,"Internal storage") { navigate(home,Mode.Local) },
            Action(Icon.Save,"Downloads") { navigate(File(home,"Download"),Mode.Local) },
            Action(Icon.Devices,"App sizes") { navigate(current.dir,current.mode,true) }
        )
        for (mode in listOf(Mode.Shizuku,Mode.Root)) options += Action(Icon.GppMaybe,mode.name) {
            access.request(mode) { connected.add(mode); navigate(File("/"),mode) }
        }
        options += Action(Icon.Edit,"Go to path") {
            ask("Path",current.dir.path) { if (File(it).isAbsolute) navigate(File(it)) else toast("Use an absolute path") }
        }
        choose("Locations",options)
    }
    private fun card(p: Pane, active: Boolean) = line().apply {
        isSelected = active
        setPadding(dp(12),dp(6),dp(6),dp(6))
        addView(ImageView(context).apply { setImageDrawable(glyph(when { active -> Icon.Check; p.apps -> Icon.Devices; else -> Icon.Folder },if (active) ink else muted)) },dp(32),dp(32))
        fill(line(true).apply {
            setPadding(dp(12),0,0,0)
            addView(label(p.name(),16))
            if (!p.apps) addView(label(p.path(),12,muted).apply { ellipsize = TextUtils.TruncateAt.START })
        })
    }
    private fun overview() {
        search.clearFocus()
        WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
        deck.overview.removeAllViews()
        val column = line(true)
        column.setPadding(dp(4))
        column.addView(line().apply {
            fill(PaneDots(this@MainActivity,ink,muted).apply { bind(index,panes.size) })
            button(Icon.Add,"Add pane",ink) { addPane(Pane(home)) }
            button(Icon.Close,"Close") { deck.show(false) }
        },-1,dp(56))
        val stack = line(true)
        panes.forEachIndexed { i,p ->
            val v = card(p,i == index)
            v.tap { switch(i) }
            if (panes.size > 1) v.button(Icon.Close,"Close ${p.name()}",muted) {
                remember()
                panes.removeAt(i)
                if (i < index || index == panes.size) index--
                reload()
                overview()
            }
            stack.addView(v,-1,dp(60))
            v.translationY = dp(16).toFloat()
            v.animate().translationY(0f).setStartDelay(22L * minOf(i,6)).setDuration(235).start()
        }
        column.fill(ScrollView(this).apply {
            addView(stack)
            post { scrollTo(0,maxOf(0,index*dp(60)-height/2)) }
        })
        column.addView(line().apply {
            gravity = Gravity.CENTER
            button(Icon.ContentCopy,"Duplicate",ink) { addPane(current.copy()) }
            button(Icon.Devices,"App sizes") { addPane(Pane(home,apps=true)) }
            button(Icon.GraphicEq,"Scan folder") { deck.show(false); scan() }
            button(if (hidden) Icon.Visibility else Icon.VisibilityOff,"Hidden files",if (hidden) ink else muted) {
                hidden = !hidden
                deck.show(false)
                reload()
            }
            button(Icon.GppMaybe,"Storage access") { deck.show(false); locations() }
        },-1,dp(54))
        deck.overview.addView(column)
    }
    private fun addPane(p: Pane) { panes.add(p); switch(panes.lastIndex) }
    private fun prepareIncoming() {
        val sheet = line(true)
        sheet.background = appearance.backdrops.pageBackground(colors)
        sheet.addView(line(true).apply {
            setPadding(dp(48),0,dp(12),0)
            addView(incomingTitle)
            addView(incomingPath)
        },-1,appearance.toolbars.compactHeightPx(resources.displayMetrics.density))
        sheet.addView(dots,-1,dp(48))
        previewList.layoutManager = LinearLayoutManager(this)
        previewList.adapter = incomingRows
        previewList.itemAnimator = null
        sheet.fill(previewList)
        deck.next.addView(sheet)
        deck.next.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
    }

    private fun peek(step: Int) {
        val target = destination(index,panes.size,step)
        val p = panes[target]
        incomingTitle.text = p.name()
        incomingPath.text = p.path()
        incomingPath.isVisible = !p.apps
        dots.bind(target,panes.size)
        incomingRows.submit(p.preview)
    }

    private fun choose(title: String, options: List<Action>) {
        val column = line(true)
        val dialog = AlertDialog.Builder(this).setTitle(title).setView(ScrollView(this).apply { addView(column) }).create()
        options.forEach { (icon,name,action) ->
            val item = line()
            item.addView(ImageView(this).apply {
                setImageDrawable(glyph(icon,if (icon == Icon.Delete) colors.error else ink))
                setPadding(dp(12))
            },dp(52),dp(48))
            item.fill(label(name,15))
            item.tap { dialog.dismiss(); action() }
            column.addView(item,-1,dp(48))
        }
        dialog.show()
    }

    private fun ask(label: String, value: String = "", secret: Boolean = false, submit: (String) -> Unit) {
        val field = EditText(this).apply {
            setSingleLine()
            if (secret) inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            setText(value)
            selectAll()
        }
        AlertDialog.Builder(this).setTitle(label).setView(field).setNegativeButton(android.R.string.cancel,null)
            .setPositiveButton(android.R.string.ok) { _,_ -> submit(field.text.toString()) }.show()
    }
    private fun create() {
        if (current.mode != Mode.Local || current.apps) return addPane(Pane(home))
        val parent = current.dir
        choose("New",listOf(
            Action(Icon.Folder,"Folder") { ask("Folder") { write { FileOps.create(parent,it,true) } } },
            Action(Icon.Edit,"File") { ask("File") { write { FileOps.create(parent,it,false) } } },
            Action(Icon.Add,"Pane") { addPane(Pane(home)) }
        ))
    }
    private fun open(file: File, external: Boolean = false) {
        val mode = current.mode
        lifecycleScope.launch {
            try {
                val source = withContext(Dispatchers.IO) { access.readable(file,mode) }
                if (external) Preview.external(this@MainActivity,source) else Preview.open(this@MainActivity,source)
            } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Cannot open") }
        }
    }
    private fun write(work: () -> Unit) = write(work,{})
    private fun write(work: () -> Unit, done: () -> Unit) {
        if (writing) return toast("Operation in progress")
        writing = true
        progress.visibility = View.VISIBLE
        lifecycleScope.launch {
            try { withContext(Dispatchers.IO) { work() }; done() }
            catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Operation failed") }
            finally { writing = false; if (!isDestroyed) { remember(); reload() } }
        }
    }
    private fun actions(entry: Entry) {
        val f = entry.file
        val options = mutableListOf<Action>()
        if (current.mode == Mode.Local) {
            if (!entry.directory && f.extension.lowercase() in setOf("apk","apks","apkm","xapk"))
                options += Action(Icon.Add,"Install") { write { Archives.install(this,f) } }
            if (!entry.directory && Archives.supports(f)) {
                options += Action(Icon.FormatListBulleted,"Contents") {
                    lifecycleScope.launch {
                        try {
                            val entries = withContext(Dispatchers.IO) { Archives.contents(f) }
                            AlertDialog.Builder(this@MainActivity).setTitle(f.name)
                                .setItems(entries.toTypedArray(),null).setNegativeButton(android.R.string.cancel,null).show()
                        } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Cannot list archive") }
                    }
                }
                options += Action(Icon.Folder,"Extract") { write { Archives.extract(f,null) } }
                options += Action(Icon.GppMaybe,"Extract with password") {
                    ask("Password",secret=true) { write { Archives.extract(f,it) } }
                }
            }
            options += Action(Icon.ContentCopy,"Copy") { clipboard = f to false; toolbar() }
            options += Action(Icon.ContentCut,"Move") { clipboard = f to true; toolbar() }
            options += Action(Icon.Edit,"Rename") { ask("Rename",f.name) { write { FileOps.rename(f,it) } } }
            options += Action(Icon.Save,"Compress") {
                choose("Format", Archives.writers.map { format ->
                    Action(Icon.Save,format) { write { Archives.compress(f,format) } }
                })
            }
            options += Action(Icon.Delete,"Delete") {
                AlertDialog.Builder(this).setTitle("Delete ${f.name}?").setNegativeButton(android.R.string.cancel,null)
                    .setPositiveButton("Delete") { _,_ -> write { FileOps.delete(f) } }.show()
            }
        }
        if (entry.directory) options += Action(Icon.Add,"Open in new pane") { addPane(Pane(f,current.mode)) }
        else options += Action(Icon.Share,"Open with") { open(f,true) }
        val panel = line(true).apply { setPadding(dp(12)) }
        val dialog = AlertDialog.Builder(this).setView(panel).create()
        val quick = setOf(Icon.ContentCopy,Icon.ContentCut,Icon.Edit,Icon.Delete,Icon.Share,Icon.Add)
        val strip = line().apply { gravity = Gravity.CENTER }
        for ((icon,name,action) in options) {
            if (icon in quick && name != "Install") {
                strip.button(icon,name,if (icon == Icon.Delete) colors.error else ink) { dialog.dismiss(); action() }
            } else {
                val row = line()
                row.button(icon,name,ink) { dialog.dismiss(); action() }
                row.fill(label(name,15))
                row.tap { dialog.dismiss(); action() }
                panel.addView(row,-1,dp(48))
            }
        }
        panel.addView(strip,-1,dp(48))
        dialog.show()
    }
}
