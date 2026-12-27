package dev.myfm

import android.Manifest
import smallthingz.ui.dsl.SettingsSection
import smallthingz.ui.components.NativeToggleRow
import smallthingz.ui.components.NativeScreenTransition
import smallthingz.ui.components.NativeToolbarContentAction
import smallthingz.ui.components.NativeToolbarActionTone
import smallthingz.ui.reverb.ReverbLibraryLayout
import smallthingz.ui.reverb.ReverbToolbarActionView
import smallthingz.ui.reverb.ReverbToolbarContentActionView
import smallthingz.ui.reverb.ReverbTopBarLayout
import smallthingz.ui.components.NativeTopBarLayout.Slot
import smallthingz.ui.reverb.ReverbDesign
import smallthingz.ui.graphics.NoiseTexture
import smallthingz.ui.reverb.ReverbBrowserTabCountDrawable
import smallthingz.ui.components.NativeMenuAction
import smallthingz.ui.components.NativeMenuActionRole
import smallthingz.ui.components.NativePopupMenu
import smallthingz.ui.platform.AndroidUiFrameClock
import smallthingz.ui.scroll.NativeVerticalScrollState
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbConfirmationSheet
import smallthingz.ui.reverb.ReverbRecordingRenameSheet
import smallthingz.ui.reverb.ReverbInformationDetailsSheet
import android.content.Intent
import android.net.Uri
import android.os.*
import android.provider.Settings
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import androidx.activity.result.contract.ActivityResultContracts
import app.smallthingz.mcp.provider.McpProviderService
import android.text.*
import android.text.format.Formatter
import android.view.*
import android.widget.*
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.core.view.*
import androidx.core.widget.doAfterTextChanged
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.Lifecycle
import smallthingz.ui.text.NativeTypographyRole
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
                        var query: String = "", var scroll: Int = 0, var sort: Int = 0, var offset: Int = 0, var analysis: Boolean = false, val mount: Mount? = null)
private data class Row(val name: String, val info: String, val bytes: Long, val icon: Icon,
                       val entry: Entry? = null, val app: AppUsage? = null, val remote: RemoteEntry? = null)
private typealias Action = Triple<Icon,String,()->Unit>

class MainActivity : ComponentActivity() {
    private val environment by lazy { ReverbEnvironment(this,isDark()) }
    private val colors get() = environment.palette
    private val widgets by lazy { ReverbApplicationWidgets(this,environment.theme) }
    private var modal: AutoCloseable? = null
    private fun dismissModal() { val old = modal; modal = null; old?.close() }
    private val ink get() = colors.ink
    private val muted get() = colors.muted
    private val home = Environment.getExternalStorageDirectory()
    private val prefs by lazy { getSharedPreferences("browser", MODE_PRIVATE) }
    private val panes = mutableListOf<Pane>()
    private var index = 0
    private val current get() = panes[index]
    private val access by lazy { Access(this) {
        if (connected.remove(Mode.Shizuku)) {
            preferences?.refresh()
            refreshLocations()
            reloadAll()
        }
    } }
    private val deck by lazy { Panes(this) }
    private val browsers = mutableListOf<Browser>()
    private val browser get() = browsers[index]
    private val list get() = browser.list
    private val layout get() = browser.layout
    private val header get() = browser.header
    private val title get() = browser.title
    private val search get() = browser.search
    private val searchHeader get() = browser.searchHeader
    private val progress get() = browser.progress
    private val reads = Dispatchers.IO.limitedParallelism(2)

    private inner class Browser {
        val screen = line(true).apply { isClickable = true; background = ReverbDesign.windowBackdrop(colors) }
        val list = RecyclerView(this@MainActivity)
        val layout = LinearLayoutManager(this@MainActivity)
        val adapter = Rows()
        val title = label("",19)
        val subtitle = label("",12,muted)
        val position = ImageView(this@MainActivity)
        val entryMotion = NativeScreenTransition(list)
        val empty = ImageView(this@MainActivity)
        val progress = ProgressBar(this@MainActivity,null,android.R.attr.progressBarStyleHorizontal)
        val search = widgets.input()
        val header = line()
        val searchHeader = line()
        var rows = emptyList<Row>()
        var canCreate = false
        var load: Job? = null
        var cancel = AtomicBoolean()
        fun close() {
            cancel.set(true)
            load?.cancel()
            entryMotion.close()
        }
        init {
            val top = header
            top.setPadding(dp(12),0,dp(12),0)
            top.control(glyph(Icon.ArrowBack,muted),"Up") { up() }
            val path = line(true)
            path.setPadding(dp(10),0,0,0)
            path.addView(title.apply { typeface = android.graphics.Typeface.create("sans-serif-medium",android.graphics.Typeface.NORMAL) })
            subtitle.ellipsize = TextUtils.TruncateAt.START
            path.addView(subtitle)
            path.tap { locations() }
            top.fill(path)
            position.setPadding(dp(12))
            position.contentDescription = "Panes"
            position.tap { deck.show(true) }
            top.addView(position,dp(48),dp(48))
            top.control(getDrawable(R.drawable.search)!!,"Search") { showSearch(true) }
            top.addView(Space(this@MainActivity),dp(5),1)
            top.control(getDrawable(R.drawable.more)!!,"More options") { tools() }
            screen.addView(FrameLayout(this@MainActivity).apply {
                addView(top)
                addView(searchHeader)
            },-1,ReverbLibraryLayout.headerHeightPx(density))
            search.apply {
                contentDescription = "Search"
                setCompoundDrawablesRelativeWithIntrinsicBounds(R.drawable.search,0,0,0)
                compoundDrawablePadding = dp(8)
                textSize = 15f
                isSingleLine = true
                compoundDrawableTintList = android.content.res.ColorStateList.valueOf(muted)
                setPadding(dp(12),0,dp(8),0)
                doAfterTextChanged {
                    if (this@Browser === browser && current.query != it.toString()) {
                        current.query = it.toString()
                        current.scroll = 0
                        current.offset = 0
                        filter(this@Browser,current)
                    }
                }
            }
            searchHeader.apply {
                setPadding(dp(12),dp(5),dp(12),dp(5))
                fill(search)
                control(glyph(Icon.Close,muted),"Close search") { closeSearch() }
            }
            progress.isIndeterminate = true
            progress.indeterminateTintList = android.content.res.ColorStateList.valueOf(ink)
            list.layoutManager = layout
            list.adapter = adapter
            list.isVerticalScrollBarEnabled = true
            empty.setPadding(dp(15))
            screen.fill(FrameLayout(this@MainActivity).apply { addView(list); addView(progress,FrameLayout.LayoutParams(-1,dp(2))); addView(empty,FrameLayout.LayoutParams(dp(78),dp(78),Gravity.CENTER)) })
            deck.attach(screen)
        }
    }
    private val density get() = resources.displayMetrics.density
    private fun LinearLayout.control(drawable: android.graphics.drawable.Drawable, name: String, click: () -> Unit) {
        val side = dp(48)
        val image = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER
            setImageDrawable(drawable.mutate().also { it.setTint(muted) })
        }
        addView(NativeToolbarContentAction(context,image,name,null,density,48f,muted,true).apply {
            contentDescription = name
            tooltipText = name
            bindAction(density,48f,muted,click)
        },side,side)
    }
    private data class Clip(val source: Any, val name: String, val move: Boolean)
    private var clipboard: Clip? = null
    private val remote by lazy { RemoteFiles(contentResolver) }
    private val mounts by lazy { Mounts(this) }
    private val thumbnails by lazy { Thumbnails(this,lifecycleScope) }
    private var hidden = false
    private var showThumbnails = true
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
    private fun Pane.name() = mount?.current?.name ?: if (apps) "Apps" else if (analysis && dir == home) "Disk usage" else if (dir == home) "Internal storage" else dir.name.ifEmpty { "/" }
    private fun Pane.path() = when {
        mount != null -> mount.path.dropLast(1).joinToString(" / ") { it.name }.ifEmpty { "Devices" }
        apps -> ""
        mode != Mode.Local -> "$mode  ·  $dir"
        dir == home -> home.path
        dir.startsWith(home) -> (dir.parentFile ?: home).path.replaceFirst(home.path,"Internal storage")
        else -> dir.parent ?: "/"
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        sending = savedInstanceState?.getString("sending")?.let(::File)
        WindowInsetsControllerCompat(window,window.decorView).apply {
            isAppearanceLightStatusBars = !isDark()
            isAppearanceLightNavigationBars = !isDark()
        }
        if (!prefs.contains("panes") && !prefs.contains("intro")) prefs.edit().putInt("intro",0).apply()
        showThumbnails = prefs.getBoolean("thumbnails",true)
        hidden = prefs.getBoolean("hidden",false)
        val saved = JSONArray(prefs.getString("panes","[]"))
        repeat(saved.length()) {
            val p = saved.getJSONObject(it)
            panes += Pane(File(p.getString("dir")),Mode.valueOf(p.getString("mode")),
                p.getBoolean("apps"),p.getString("q"),p.getInt("scroll"),p.optInt("sort"),p.optInt("offset"),p.optBoolean("analysis"),Mount.decode(p.optJSONArray("mount")))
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
        repeat(panes.size) { browsers += Browser() }
        deck.overview.isClickable = true
        deck.onOverview = {
            fromBrowser = true
            dismissModal()
            remember()
            search.clearFocus()
            WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
            dashboard?.refreshIfNeeded()
        }
        deck.onSwitch = { offset ->
            switch(destination(index,panes.size,offset))
            help?.let { if (it.page == 2 || it.page == 3 && kotlin.math.abs(offset)>1) it.advance() }
        }
        deck.onOpened = { help?.let { if (it.page == 1) it.advance() } }
        deck.onFocus = { select(it) }
        overview()
        setContentView(deck)
        onBackPressedDispatcher.addCallback {
            when {
                help != null -> help?.back()
                modal != null -> dismissModal()
                preferences != null -> hidePreferences()
                deck.expanded -> if (fromBrowser) switch(deck.recents.centered) else finish()
                searchHeader.isVisible -> closeSearch()
                else -> up()
            }
        }
        reloadAll()
        if (savedInstanceState?.getBoolean("home",true) != false) {
            deck.home()
            fromBrowser = savedInstanceState?.getBoolean("fromBrowser") ?: false
        }
        if (savedInstanceState?.getBoolean("settings") == true) showPreferences()
        if (savedInstanceState?.containsKey("guide") == true) guide(savedInstanceState.getInt("guide"))
    }

    private var fromBrowser = false
    private val resumed get() = lifecycle.currentState == Lifecycle.State.RESUMED
    override fun onSaveInstanceState(outState: Bundle) {
        outState.putBoolean("settings",preferences != null)
        outState.putBoolean("home",deck.expanded)
        outState.putString("sending",sending?.path)
        outState.putBoolean("fromBrowser",fromBrowser)
        help?.let { outState.putInt("guide",it.page) }
        super.onSaveInstanceState(outState)
    }
    private var help: Guide? = null
    private fun guide(page: Int = 0) {
        dismissModal()
        val view = Guide(this,environment,page) {
            (help?.parent as? ViewGroup)?.removeView(help)
            help = null
            prefs.edit().putInt("intro",3).apply()
        }
        help = view
        view.previewTarget = { deck.overview.findViewWithTag<View>("guide-preview") }
        view.onPage = { step ->
            val homePage = step == 0
            if (deck.expanded != homePage) deck.show(homePage)
        }
        view.onPage(page)
        ViewCompat.setOnApplyWindowInsetsListener(view) { v, insets ->
            val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.setPadding(b.left+dp(24),b.top,b.right+dp(24),b.bottom+dp(20))
            insets
        }
        addContentView(view,ViewGroup.LayoutParams(-1,-1))
        view.requestApplyInsets()
    }

    private fun filesAllowed() = if (Build.VERSION.SDK_INT >= 30) Environment.isExternalStorageManager(home)
        else checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == android.content.pm.PackageManager.PERMISSION_GRANTED

    private fun intro() {
        if (preferences != null || waiting || !resumed || isDestroyed || isFinishing || modal != null || help != null || !hasWindowFocus()) return
        val step = prefs.getInt("intro",3)
        if (step >= 3) return
        if (step == 2) return guide()
        val files = step == 0
        fun advance() { prefs.edit().putInt("intro",step+1).apply() }
        if (if (files) filesAllowed() else AppSizes.allowed(this)) {
            advance()
            return intro()
        }
        val sheet = ReverbConfirmationSheet(deck,environment.theme,
            if (files) "All files access" else "Usage access",
            if (files) "Browse and manage files in shared storage." else "Measure installed apps and their data.",
            "Skip","Allow",false,{
                dismissModal()
                advance()
                deck.post { intro() }
            },{
                dismissModal()
                advance()
                if (!files) settings(Settings.ACTION_USAGE_ACCESS_SETTINGS)
                else if (Build.VERSION.SDK_INT >= 30) settings(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,packageName)
                else legacy.launch(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE,Manifest.permission.WRITE_EXTERNAL_STORAGE))
            })
        modal = sheet
        sheet.show()
    }
    override fun onWindowFocusChanged(focused: Boolean) {
        super.onWindowFocusChanged(focused)
        if (focused) deck.post { intro() }
    }

    private fun remember() {
        list.stopScroll()
        val first = layout.findFirstVisibleItemPosition()
        if (first >= 0 && list.isEnabled) {
            current.scroll = first
            current.offset = layout.findViewByPosition(first)?.top ?: 0
        }
    }
    private fun save() {
        val state = JSONArray()
        for (p in panes) state.put(JSONObject().put("dir",p.dir.path).put("mode",p.mode.name)
            .put("apps",p.apps).put("q",p.query).put("scroll",p.scroll).put("sort",p.sort).put("offset",p.offset).put("analysis",p.analysis).put("mount",p.mount?.encode()))
        prefs.edit().putString("panes",state.toString()).putInt("index",index).putBoolean("hidden",hidden).apply()
    }
    override fun onPause() { remember(); save(); super.onPause() }
    override fun onResume() {
        super.onResume()
        preferences?.refresh()
        refreshLocations()
        if (waiting) { waiting = false; reloadAll(); dashboard?.refreshIfNeeded(true) }
        deck.post { intro() }
    }
    override fun onDestroy() { dismissModal(); browsers.forEach { it.close() }; access.close(); super.onDestroy() }
    private fun select(i: Int) {
        dismissModal()
        remember()
        index = i
        deck.select(i)
        markSelection()
        save()
    }
    private fun switch(i: Int) {
        select(i)
        if (deck.expanded) deck.show(false)
    }
    private fun navigate(dir: File, mode: Mode = current.mode, apps: Boolean = false) {
        if (deck.expanded) deck.show(false)
        panes[index] = Pane(dir,mode,apps,analysis=current.analysis && !apps && mode == Mode.Local && dir.startsWith(home))
        reload()
    }
    private fun up() {
        val p = current
        when {
            p.mount != null -> p.mount.parent()?.let { browse(it) } ?: deck.show(true)
            p.apps -> navigate(p.dir,p.mode)
            p.dir == home && p.mode == Mode.Local -> { deck.show(true); fromBrowser = false }
            p.dir.parentFile != null -> navigate(p.dir.parentFile!!)
            else -> navigate(home,Mode.Local)
        }
    }

    private fun Browser.indicate(icon: Icon, description: String, tint: Int) {
        empty.contentDescription = description
        empty.tooltipText = description
        empty.setImageDrawable(glyph(icon,tint))
        empty.isVisible = true
        empty.alpha = 0f
        empty.scaleX = .8f
        empty.scaleY = .8f
        empty.animate().scaleX(1f).scaleY(1f).alpha(1f).setDuration(180).start()
    }

    private fun Browser.permission(message: String, grant: () -> Unit) {
        indicate(if (message.startsWith("Allow") || message.startsWith("Connect")) Icon.GppMaybe else Icon.RestartAlt,message,ink)
        empty.tap(grant)
    }

    private fun settings(action: String, id: String? = null) {
        waiting = true
        runCatching { startActivity(Intent(action,id?.let { Uri.parse("package:$it") })) }
            .onFailure {
                waiting = false
                if (action == Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION)
                    settings(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)
                else { toast("Settings unavailable"); deck.post { intro() } }
            }
    }

    private val legacy = registerForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.RequestMultiplePermissions()
    ) { reloadAll(); dashboard?.refreshIfNeeded(); deck.post { intro() } }

    private fun reloadAll() {
        save()
        for (i in panes.indices) browsers[i].loadPane(panes[i],false)
    }

    private fun reload(scan: Boolean = false) {
        save()
        browser.loadPane(current,scan)
    }

    private fun updateCounters() {
        browsers.forEachIndexed { i, b ->
            b.position.setImageDrawable(ReverbBrowserTabCountDrawable(panes.size,density,ink))
            b.position.contentDescription = "Pane ${i+1} of ${panes.size}"
        }
    }

    private fun Browser.loadPane(p: Pane, scan: Boolean) {
        cancel.set(true)
        load?.cancel()
        val token = AtomicBoolean()
        cancel = token
        val card = cards[browsers.indexOf(this)]
        (card.getChildAt(0) as TextView).text = p.name()
        card.contentDescription = "Open ${p.name()}"
        title.text = p.name()
        subtitle.text = p.path()
        subtitle.isVisible = !p.apps
        if (search.text.toString() != p.query) search.setText(p.query)
        search.clearFocus()
        search.isEnabled = false
        header.isVisible = p.query.isEmpty()
        searchHeader.isVisible = !header.isVisible
        rows = emptyList()
        canCreate = false
        adapter.submit(emptyList())
        list.isEnabled = false
        empty.isVisible = false
        progress.visibility = View.INVISIBLE
        if (p.apps && !AppSizes.allowed(this@MainActivity))
            return permission("Allow usage access") { settings(Settings.ACTION_USAGE_ACCESS_SETTINGS) }
        if (!p.apps && p.mode !in connected)
            return permission("Connect to ${p.mode}",::showPreferences)
        if (p.mount == null && !p.apps && p.mode == Mode.Local && !filesAllowed())
            return permission("Allow file access",::requestFiles)
        progress.visibility = View.VISIBLE
        load = lifecycleScope.launch {
            try {
                val (entries, writable) = withContext(reads) {
                    val allow = p.mount == null || (contentResolver.persistedUriPermissions.any {
                        it.uri == p.mount.tree && it.isWritePermission
                    } && remote.stat(p.mount.current.uri).flags and Doc.FLAG_DIR_SUPPORTS_CREATE != 0)
                    readRows(p,scan || p.analysis,token) to allow
                }
                rows = entries
                canCreate = writable
                list.isEnabled = true
                search.isEnabled = true
                filter(this@loadPane,p)
                if (p === current && !deck.expanded) entryMotion.transitionTo(p.mount?.current?.uri ?: (p.dir to p.apps))
            } catch (e: CancellationException) { throw e }
            catch (e: Exception) { permission(e.message ?: "Retry") { reload() } }
            finally { if (cancel === token) progress.visibility = View.INVISIBLE }
        }
    }

    private suspend fun readRows(p: Pane, scan: Boolean, token: AtomicBoolean): List<Row> {
        p.mount?.let { mount ->
            val entries = remote.list(mount.current.uri).filter { hidden || !it.name.startsWith('.') }
            val ordered = if (p.sort == 1) entries.sortedByDescending { it.size } else
                entries.sortedWith(compareBy<RemoteEntry> { !it.directory }.thenBy(String.CASE_INSENSITIVE_ORDER) { it.name })
            return ordered.map {
                Row(it.name,"",it.size,if (it.directory) Icon.Folder else Icon.FormatListBulleted,remote=it)
            }
        }
        return if (p.apps) AppSizes.scan(this@MainActivity).map {
            Row(it.name,"${size(it.bytes-it.data-it.cache)} app · ${size(it.data)} data · ${size(it.cache)} cache",it.bytes,Icon.Devices,app=it)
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

    private fun matching(rows: List<Row>, q: String) =
        if (q.isBlank()) rows else rows.filter { it.name.contains(q,true) || it.app?.id?.contains(q,true) == true }

    private fun filter(b: Browser, p: Pane) = with(b) {
        val q = p.query
        val data = matching(rows,q)
        val chart = p.analysis || p.apps
        adapter.direct = p.mode == Mode.Local
        adapter.submit(data,chart)
        if (chart) {
            subtitle.isVisible = true
            subtitle.text = "${data.size} · ${size(data.sumOf { it.bytes.coerceAtLeast(0) })}"
        }
        layout.scrollToPositionWithOffset(p.scroll.coerceIn(0,maxOf(0,data.lastIndex)),p.offset)
        empty.setOnClickListener(null)
        empty.isClickable = false
        if (data.isEmpty()) indicate(if (q.isBlank()) Icon.Folder else Icon.VisibilityOff,
            if (q.isBlank()) "Empty" else "No matches",muted)
        else empty.isVisible = false
    }

    private fun Row.drawable() = entry?.let { fileGlyph(this@MainActivity,colors,it.file,it.directory) }
        ?: remote?.let { fileGlyph(this@MainActivity,colors,File(it.name),it.directory) }
        ?: glyph(icon,colors.primary)

    private inner class Cell(val group: LinearLayout) : RecyclerView.ViewHolder(group) {
        val image = ImageView(this@MainActivity)
        private fun text(role: NativeTypographyRole, quiet: Boolean = false) =
            widgets.text(secondary=quiet,role=role).apply { isSingleLine = true; ellipsize = TextUtils.TruncateAt.END }
        val name = text(NativeTypographyRole.TITLE_MEDIUM)
        val info = text(NativeTypographyRole.BODY_MEDIUM,true)
        val bytes = text(NativeTypographyRole.LABEL_LARGE)
        val bar = SizeBar(this@MainActivity,colors.primary,colors.border)
        init {
            group.layoutParams = RecyclerView.LayoutParams(-1,-2)
            group.minimumHeight = dp(56)
            group.setPadding(0,dp(6),0,dp(6))
            image.setPadding(dp(11),dp(5),dp(11),dp(5))
            group.addView(image,dp(58),dp(46))
            group.addView(line(true).apply {
                addView(name)
                addView(info)
                addView(bar,LinearLayout.LayoutParams(-1,dp(3)).apply { topMargin = dp(5) })
            },LinearLayout.LayoutParams(0,-2,1f))
            bytes.setPadding(dp(8),0,dp(14),0)
            group.addView(bytes)
        }
    }
    private inner class Rows : RecyclerView.Adapter<Cell>() {
        private var data = listOf<Row>()
        private var maximum = 0L
        var direct = false
        fun submit(items: List<Row>, chart: Boolean = false) {
            maximum = if (chart) (items.maxOfOrNull { it.bytes } ?: 0L).coerceAtLeast(1) else 0L
            data = items
            notifyDataSetChanged()
        }
        override fun onViewRecycled(holder: Cell) { thumbnails.clear(holder.image) }
        override fun getItemCount() = data.size
        override fun onCreateViewHolder(parent: ViewGroup, type: Int) = Cell(line())
        override fun onBindViewHolder(holder: Cell, i: Int) = with(holder) {
            val r = data[i]
            name.text = r.name
            bar.isVisible = maximum > 0
            if (maximum > 0) bar.share = r.bytes.coerceAtLeast(0).toFloat()/maximum
            info.isVisible = r.remote == null && (maximum == 0L || r.app != null)
            info.text = r.info
            bytes.text = if (r.bytes < 0) "" else size(r.bytes)
            image.setImageDrawable(r.drawable())
            if (showThumbnails) thumbnails.bind(image,r.entry.takeIf { direct },r.app,r.remote)
            else thumbnails.clear(image)
            group.tap {
                if (!list.isEnabled) return@tap
                val e = r.entry
                when {
                    r.remote != null -> if (r.remote.directory) browse(requireNotNull(current.mount).enter(r.remote))
                        else openDocument(r.remote)
                    r.app != null -> settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,r.app.id)
                    e == null -> Unit
                    e.directory -> navigate(e.file)
                    Archives.supports(e.file) && current.mode == Mode.Local -> actions(e,group)
                    else -> open(e.file)
                }
            }
            group.setOnLongClickListener {
                if (list.isEnabled) {
                    r.entry?.let { actions(it,group) }
                    r.remote?.let { documentActions(it,group) }
                }
                true
            }
        }
    }

    private fun showSearch(open: Boolean, focus: Boolean = true) {
        header.isVisible = !open
        searchHeader.isVisible = open
        val ime = WindowInsetsControllerCompat(window,search)
        if (open && focus && search.requestFocus()) ime.show(WindowInsetsCompat.Type.ime())
        else ime.hide(WindowInsetsCompat.Type.ime())
    }
    private fun closeSearch() {
        search.text.clear()
        showSearch(false)
    }
    private var preferences: Preferences? = null
    private var connecting: Mode? = null

    private fun showPreferences() {
        dismissModal()
        if (preferences != null) return
        remember()
        search.clearFocus()
        WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
        deck.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        val page = Preferences()
        preferences = page
        addContentView(page,ViewGroup.LayoutParams(-1,-1))
        page.requestApplyInsets()
    }

    private fun hidePreferences() {
        val page = preferences ?: return
        preferences = null
        (page.parent as? ViewGroup)?.removeView(page)
        deck.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_AUTO
    }

    private fun setAccess(mode: Mode, enabled: Boolean) {
        if (connecting != null) return
        fun update(active: Boolean) {
            connecting = null
            if (active) connected.add(mode) else connected.remove(mode)
            preferences?.refresh()
            refreshLocations()
            for (i in panes.indices) if (panes[i].mode == mode) browsers[i].loadPane(panes[i],false)
        }
        if (!enabled) {
            access.disconnect(mode)
            update(false)
            return
        }
        connecting = mode
        preferences?.refresh()
        access.request(mode,::update)
    }

    private inner class Preferences : LinearLayout(this@MainActivity) {
        private val body = line(true)
        private val advanced = mutableMapOf<Mode,NativeToggleRow>()
        private val permissions = mutableListOf<() -> Unit>()

        private fun section(label: String) = SettingsSection(context,colors,appearance.groupSurfaces.settingsGroup).also {
            body.addView(widgets.sectionLabel(label,body.childCount > 0))
            body.addView(it.view,-1,-2)
        }

        private fun permission(group: SettingsSection, label: String, allowed: () -> Boolean, open: () -> Unit) {
            val row = group.row(label,onClick=open)
            permissions += {
                val granted = allowed()
                row.bind(label,icon=glyph(if (granted) Icon.CheckCircle else Icon.RadioButtonUnchecked,
                    if (granted) colors.primary else muted),onClick=open)
            }
        }

        fun refresh() {
            permissions.forEach { it() }
            for ((mode,row) in advanced) widgets.bindToggle(row,mode in connected,connecting == null)
        }

        init {
            orientation = VERTICAL
            isClickable = true
            accessibilityPaneTitle = "Settings"
            background = ReverbDesign.windowBackdrop(colors)
            ViewCompat.setOnApplyWindowInsetsListener(this) { v,insets ->
                val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
                v.setPadding(b.left,b.top,b.right,b.bottom)
                insets
            }
            val bar = line()
            bar.setPaddingRelative(dp(12),0,dp(12),0)
            bar.control(glyph(Icon.ArrowBack,muted),"Back",::hidePreferences)
            bar.fill(widgets.text("Settings",heading=true).apply {
                gravity = Gravity.CENTER
                setPaddingRelative(0,0,dp(48),0)
            })
            addView(bar,-1,ReverbLibraryLayout.headerHeightPx(density))
            body.setPaddingRelative(dp(16),dp(8),dp(16),dp(20))
            fill(ScrollView(context).apply { addView(body,-1,-2) })

            val browsing = section("Browsing")
            lateinit var files: NativeToggleRow
            files = browsing.append(widgets.toggle("Hidden files") { value ->
                hidden = value
                widgets.bindToggle(files,value)
                reloadAll()
            })
            widgets.bindToggle(files,hidden)
            lateinit var previews: NativeToggleRow
            previews = browsing.append(widgets.toggle("Thumbnails") { value ->
                showThumbnails = value
                widgets.bindToggle(previews,value)
                prefs.edit().putBoolean("thumbnails",value).apply()
                thumbnails.invalidate()
                browsers.forEach { it.adapter.notifyDataSetChanged() }
            })
            widgets.bindToggle(previews,showThumbnails)
            val storage = section("Permissions")
            permission(storage,"All files access",::filesAllowed) {
                if (Build.VERSION.SDK_INT < 30 && filesAllowed())
                    settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,packageName)
                else requestFiles()
            }
            permission(storage,"Usage access",{ AppSizes.allowed(context) }) {
                settings(Settings.ACTION_USAGE_ACCESS_SETTINGS)
            }
            val elevated = section("File system access")
            for (mode in listOf(Mode.Shizuku,Mode.Root)) {
                advanced[mode] = elevated.append(widgets.toggle(mode.name) { setAccess(mode,it) })
            }
            val connections = section("Connections")
            connections.row("Connected apps",icon=glyph(Icon.Devices,muted)) { approvals(bar) }
            packageManager.getLaunchIntentForPackage(syncPackage)?.let { intent ->
                connections.row("Shared folders",icon=glyph(Icon.Share,muted)) { startActivity(intent) }
            }
            refresh()
        }
    }

    private fun tools() {
        val items = mutableListOf<Action>()
        if (!current.apps && current.mode == Mode.Local) {
            val mount = current.mount
            if (mount == null || browser.canCreate) clipboard?.let { clip ->
                items += Action(if (clip.move) Icon.ContentCut else Icon.ContentCopy,"Paste ${clip.name}") {
                    paste(clip,mount?.current?.uri ?: current.dir)
                }
            }
            if (mount == null || browser.canCreate) items += Action(Icon.Add,"New") { create() }
            if (mount == null) items += Action(Icon.GraphicEq,if (current.analysis) "File view" else "Scan sizes") { scan() }
        }
        if (!current.apps) {
            items += Action(Icon.FormatListBulleted,"Sort") {
                choose(listOf("Name","Size","Modified").take(if (current.mount == null) 3 else 2).mapIndexed { n,s ->
                    Action(if (n == current.sort) Icon.Check else Icon.RadioButtonUnchecked,s) {
                        current.analysis = false
                        current.sort = n
                        reload()
                    }
                })
            }
        }
        current.mount?.let { mount ->
            items += Action(Icon.Close,"Unmount ${mount.path.first().name}") { unmount(mount) }
        }
        items += Action(Icon.Folder,"Locations") { locations() }
        items += Action(Icon.RestartAlt,"Refresh") { thumbnails.invalidate(); remember(); reload() }
        items += Action(Icon.Settings,"Settings",::showPreferences)
        items += Action(Icon.Info,"How to use") { guide() }
        choose(items)
    }
    private fun scan() {
        current.analysis = !current.analysis
        current.scroll = 0
        current.offset = 0
        reload()
    }
    private fun locations(anchor: View = title) {
        val options = mutableListOf(
            Action(Icon.Folder,"Internal storage") { navigate(home,Mode.Local) },
            Action(Icon.Save,"Downloads") { navigate(File(home,"Download"),Mode.Local) },
            Action(Icon.Devices,"App sizes") { navigate(current.dir,current.mode,true) }
        )
        for (mount in mounts.all()) options += Action(Icon.Devices,mount.current.name) { browse(mount) }
        options += Action(Icon.Devices,"Devices") { devices(anchor) }
        for (mode in connected) if (mode != Mode.Local) options += Action(Icon.Folder,"/ · ${mode.name}") {
            navigate(File("/"),mode)
        }
        options += Action(Icon.Edit,"Go to path") {
            ask("Path",current.dir.path) { if (File(it).isAbsolute) navigate(File(it)) else toast("Use an absolute path") }
        }
        choose(options,anchor)
    }
    private var dashboard: StorageOverview? = null
    private val slots = mutableListOf<View>()
    private val cards = mutableListOf<FrameLayout>()

    private fun markSelection() {
        for (i in slots.indices) {
            val selected = i == index
            slots[i].tag = if (selected) "guide-preview" else null
            cards[i].isSelected = selected
        }
    }

    private fun closePane(i: Int) {
        if (panes.size < 2 || i !in panes.indices) return
        remember()
        browsers.removeAt(i).close()
        deck.remove(i)
        panes.removeAt(i)
        if (i < index || index == panes.size) index--
        bindCards()
        deck.recents.center(i.coerceAtMost(panes.lastIndex))
        save()
    }

    private fun bindCards() {
        updateCounters()
        slots.clear()
        cards.clear()
        panes.forEachIndexed { i,p ->
            val card = FrameLayout(this)
            val slot = View(this)
            slot.contentDescription = "Preview ${i+1}"
            val caption = widgets.text(p.name(),role=NativeTypographyRole.LABEL_LARGE).apply {
                isSingleLine = true
                ellipsize = TextUtils.TruncateAt.END
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(6),0,0,0)
            }
            card.addView(caption,FrameLayout.LayoutParams(-1,dp(44)).apply { marginEnd = dp(42) })
            card.contentDescription = "Open ${p.name()}"
            card.addView(slot,FrameLayout.LayoutParams(-1,-1).apply { topMargin = dp(44); bottomMargin = dp(8) })
            card.setOnClickListener {
                switch(i)
                help?.let { if (it.page == 0) it.advance() }
            }
            if (panes.size > 1) card.addView(iconAction(Icon.Close,"Close ${p.name()}",muted) {
                closePane(i)
            },FrameLayout.LayoutParams(dp(44),dp(44),Gravity.TOP or Gravity.END))
            slots += slot
            cards += card
        }
        markSelection()
        deck.bind(index,cards,slots)
    }

    private val locationsHost by lazy { FrameLayout(this) }
    private var locationState: Pair<List<Mount>,List<Mode>>? = null

    private fun refreshLocations() {
        val state = mounts.all() to connected.toList()
        if (locationState == state) return
        locationState = state
        val locations = SettingsSection(this,colors,appearance.groupSurfaces.settingsGroup)
        fun icon(id: Int) = getDrawable(id)!!.mutate().apply { setTint(colors.primary) }
        fun open(path: File, mode: Mode = Mode.Local) {
            val i = panes.indexOfFirst { it.dir == path && it.mode == mode && !it.apps && !it.analysis && it.mount == null }
            if (i < 0) addPane(Pane(path,mode)) else switch(i)
        }
        locations.row("Internal storage",icon=icon(R.drawable.mdi_cellphone)) { open(home) }
        locations.row("Downloads",icon=icon(R.drawable.mdi_folder_download)) { open(File(home,"Download")) }
        for (mode in state.second) if (mode != Mode.Local) {
            locations.row("/ · ${mode.name}",icon=icon(R.drawable.mdi_harddisk)) { open(File("/"),mode) }
        }
        for (mount in state.first) {
            locations.row(mount.current.name,icon=icon(R.drawable.mdi_monitor)) { browse(mount) }
        }
        locations.row("Mount device",icon=icon(R.drawable.mdi_devices)) { mountDevice() }
        locations.row("Share folders",icon=icon(R.drawable.mdi_share_variant)) { shareFolders() }
        locationsHost.removeAllViews()
        locationsHost.addView(locations.view,-1,-2)
    }

    private fun mountDevice() {
        runCatching { pickMount.launch(picker(Intent.ACTION_OPEN_DOCUMENT_TREE)) }
            .onFailure { toast("No folder picker available") }
    }

    private fun shareFolders() {
        val intent = packageManager.getLaunchIntentForPackage(syncPackage)
        if (intent != null) startActivity(intent)
        else toast("Install MySync and link your devices in Centeral")
    }

    private fun overview() {
        val column = line(true)
        column.gravity = Gravity.TOP
        val heading = ReverbTopBarLayout(this,density,colors)
        fun action(slot: Slot, icon: android.graphics.drawable.Drawable, name: String, click: (View) -> Unit) {
            val button = ReverbToolbarActionView(this,density,colors,{ deck },name,rolePresent=true)
            button.contentDescription = name
            button.setOnClickListener { click(button) }
            button.accessibilityAction.tooltipText = name
            button.setGlyph(icon,muted)
            button.bindToolbarAction(density,colors,true,NativeToolbarActionTone.MUTED) { click(button) }
            heading.addToolbarSlot(button,slot)
        }
        action(Slot.START,glyph(Icon.Add,muted),"Add pane") { addPane(Pane(home)) }
        val mark = ImageView(this).apply { setImageResource(R.mipmap.launcher); setPadding(dp(3)) }
        heading.addToolbarSlot(ReverbToolbarContentActionView(this,mark,"Open current pane",deck,density,colors,true).apply {
            bindToolbarContent(density,colors) { switch(deck.recents.centered) }
        },Slot.CENTER)
        action(Slot.END,getDrawable(R.drawable.more)!!,"More options") { anchor ->
            choose(listOf(
                Action(Icon.ContentCopy,"Duplicate pane") { addPane(current.copy()) },
                Action(Icon.Info,"How to use") { guide() },
                Action(Icon.Devices,"Copy from device") { pickFile.launch(picker(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")) },
                Action(Icon.Settings,"Settings",::showPreferences)
            ),anchor)
        }
        column.addView(heading,-1,ReverbLibraryLayout.headerHeightPx(density))
        val storage = StorageOverview(this,environment,lifecycleScope,{ openFolder(home) },::openApps)
        dashboard = storage
        val content = line(true)
        content.addView(storage,-1,-2)
        content.addView(widgets.sectionLabel("Locations",false))
        content.addView(locationsHost,-1,-2)
        refreshLocations()
        column.fill(object : ScrollView(this) {
            override fun getTopFadingEdgeStrength() = 0f
        }.apply {
            isVerticalFadingEdgeEnabled = true
            setFadingEdgeLength(dp(38))
            isVerticalScrollBarEnabled = false
            setPadding(dp(16),0,dp(16),0)
            addView(content)
        })
        deck.recents.close = ::closePane
        column.addView(deck.recents,-1,-2)
        bindCards()
        deck.overview.addView(column)
    }
    private fun openFolder(dir: File) {
        val existing = panes.indexOfFirst { it.analysis && it.dir == dir }
        if (existing >= 0) switch(existing) else addPane(Pane(dir,analysis=true))
    }
    private fun openApps() {
        val existing = panes.indexOfFirst { it.apps }
        if (existing >= 0) switch(existing) else addPane(Pane(home,apps=true))
    }
    private fun requestFiles() {
        if (Build.VERSION.SDK_INT >= 30) settings(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,packageName)
        else legacy.launch(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE,Manifest.permission.WRITE_EXTERNAL_STORAGE))
    }
    private fun addPane(p: Pane) {
        remember()
        panes.add(p)
        browsers += Browser()
        bindCards()
        deck.recents.center(panes.lastIndex)
        browsers.last().loadPane(p,false)
        switch(panes.lastIndex)
    }

    private fun choose(options: List<Action>, anchor: View = header.getChildAt(header.childCount-1)) {
        dismissModal()
        val theme = environment.theme
        lateinit var menu: NativePopupMenu<Icon>
        val target = if (anchor.isShown) anchor else searchHeader
        menu = NativePopupMenu(target,theme.density,appearance.typography,theme.fontResolver,colors,
            NativeVerticalScrollState(),AndroidUiFrameClock(Choreographer.getInstance()),lifecycleScope,
            MenuIcons,appearance.modals.anchoredPanel,{ menu.expanded(false) },{
                if (modal === menu) dismissModal()
            })
        modal = menu
        menu.bindActions(options.map { (icon,name,action) ->
            val role = if (icon == Icon.Delete) NativeMenuActionRole.DESTRUCTIVE else NativeMenuActionRole.MUTED_ICON
            NativeMenuAction(name,icon,role) { if (menu.acceptAction()) action() }
        })
        menu.show()
    }

    private fun ask(label: String, value: String = "", submit: (String) -> Unit) {
        dismissModal()
        var draft = value
        lateinit var sheet: ReverbRecordingRenameSheet
        sheet = ReverbRecordingRenameSheet(deck,environment,label,"Cancel",value,null,{ draft },{ true },
            { draft = it; sheet.bind(it,null,it.isNotEmpty()) },::dismissModal,{
                if (draft.isNotEmpty()) { dismissModal(); submit(draft) }
            })
        modal = sheet
        sheet.bind(value,null,value.isNotEmpty())
        sheet.show()
    }

    private fun password(file: File) {
        dismissModal()
        val field = widgets.input().apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
            isSingleLine = true
            hint = "Password"
            isSaveEnabled = false
            imeOptions = android.view.inputmethod.EditorInfo.IME_ACTION_DONE or
                android.view.inputmethod.EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING
        }
        val editor = line()
        val host = header.parent as FrameLayout
        header.isVisible = false
        searchHeader.isVisible = false
        host.addView(editor)
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        modal = AutoCloseable {
            field.text.clear()
            host.removeView(editor)
            window.clearFlags(WindowManager.LayoutParams.FLAG_SECURE)
            showSearch(current.query.isNotEmpty(),false)
        }
        fun extract() {
            val key = field.text.toString()
            dismissModal()
            write { Archives.extract(file,key) }
        }
        editor.control(glyph(Icon.Close,muted),"Cancel",::dismissModal)
        editor.fill(field)
        editor.control(glyph(Icon.Check,ink),"Extract",::extract)
        field.setOnEditorActionListener { _,_,_ -> extract(); true }
        field.requestFocus()
        WindowInsetsControllerCompat(window,field).show(WindowInsetsCompat.Type.ime())
    }
    private fun create() {
        if (current.mode != Mode.Local || current.apps) return addPane(Pane(home))
        val parent = current.dir
        val target = current.mount?.current?.uri
        choose(listOf(
            Action(Icon.Folder,"Folder") { ask("Folder") { write { if (target != null) remote.create(target,it,true) else FileOps.create(parent,it,true) } } },
            Action(Icon.Edit,"File") { ask("File") { write { if (target != null) remote.create(target,it,false) else FileOps.create(parent,it,false) } } },
            Action(Icon.Add,"Pane") { addPane(Pane(home)) }
        ))
    }
    private fun browse(mount: Mount) {
        if (deck.expanded) {
            val existing = panes.indexOfFirst { it.mount == mount }
            if (existing < 0) addPane(Pane(home,mount=mount)) else switch(existing)
        } else {
            panes[index] = Pane(home,mount=mount)
            reload()
        }
    }

    private fun paste(clip: Clip, target: Any) {
        write({
            if (clip.source is File && target is File) FileOps.paste(clip.source,target,clip.move)
            else remote.paste(clip.source,target,clip.move)
        }) { if (clipboard === clip) clipboard = null }
    }

    private fun unmount(mount: Mount) {
        if (writing) return toast("Transfer in progress")
        try { mounts.forget(mount.tree) } catch (_: SecurityException) { /* Already revoked. */ }
        for (i in panes.indices) if (panes[i].mount?.tree == mount.tree) panes[i] = Pane(home)
        if (clipboard?.source is Uri) clipboard = null
        thumbnails.invalidate()
        refreshLocations()
        reloadAll()
    }

    private val syncPackage = "dev.itsmesamey.mysync"
    private fun picker(action: String) = Intent(action).apply {
        putExtra(Docs.EXTRA_INITIAL_URI,Docs.buildRootUri("$syncPackage.documents","devices"))
        if (action != Intent.ACTION_OPEN_DOCUMENT_TREE) addCategory(Intent.CATEGORY_OPENABLE)
    }

    private val pickMount = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val intent = result.data
        val tree = intent?.data
        if (result.resultCode == RESULT_OK && tree != null && Docs.isTreeUri(tree)) lifecycleScope.launch {
            try {
                val entry = withContext(Dispatchers.IO) { remote.stat(remote.root(tree)) }
                require(entry.directory)
                val flags = intent.flags and (Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
                contentResolver.takePersistableUriPermission(tree,flags)
                mounts.add(tree,entry.name)
                refreshLocations()
                browse(Mount(tree,listOf(Location(entry.uri,entry.name))))
            } catch (e: Exception) { if (e !is CancellationException) toast("Cannot mount folder") }
        }
    }

    private val pickFile = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val file = result.data?.data
        if (result.resultCode == RESULT_OK && file != null) lifecycleScope.launch {
            try {
                val doc = withContext(Dispatchers.IO) { remote.stat(file) }
                clipboard = Clip(file,doc.name,false)
                toast("Copied to clipboard")
            } catch (e: Exception) { if (e !is CancellationException) toast("Cannot read file") }
        }
    }

    private var sending: File? = null
    private val send = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val source = sending
        sending = null
        val target = result.data?.data
        if (result.resultCode == RESULT_OK && source != null && target != null)
            write { remote.export(source,target,false) }
    }
    private fun sendFile(file: File) {
        sending = file
        send.launch(picker(Intent.ACTION_CREATE_DOCUMENT).setType(Preview.mime(file)).putExtra(Intent.EXTRA_TITLE,file.name))
    }

    private fun devices(anchor: View) {
        val actions = mounts.all().map { mount ->
            Action(Icon.Devices,mount.current.name) { browse(mount) }
        }.toMutableList()
        actions += Action(Icon.Add,"Mount device",::mountDevice)
        actions += Action(Icon.ContentCopy,"Copy from device") { pickFile.launch(picker(Intent.ACTION_OPEN_DOCUMENT).setType("*/*")) }
        actions += Action(Icon.Share,"Share folders",::shareFolders)
        choose(actions,anchor)
    }

    private fun approvals(anchor: View) {
        lifecycleScope.launch {
            val clients = withContext(Dispatchers.IO) {
                McpProviderService.approvedClients(this@MainActivity,MyFmProvider::class.java)
            }
            if (!anchor.isShown) return@launch
            if (clients.isEmpty()) return@launch toast("No connected apps")
            choose(clients.map { client ->
                Action(Icon.Close,client.packageName) {
                    dismissModal()
                    val sheet = ReverbConfirmationSheet(deck,environment.theme,"Disconnect ${client.packageName}?",
                        client.scopeNames.joinToString(", "),"Cancel","Disconnect",true,::dismissModal,{
                            dismissModal()
                            lifecycleScope.launch(Dispatchers.IO) {
                                McpProviderService.revokeClient(this@MainActivity,MyFmProvider::class.java,client.installationKey)
                            }
                        })
                    modal = sheet
                    sheet.show()
                }
            },anchor)
        }
    }

    private fun openDocument(doc: RemoteEntry) {
        val intent = Intent(Intent.ACTION_VIEW).setDataAndType(doc.uri,doc.mime)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        runCatching { startActivity(intent) }.onFailure { toast("Cannot open file") }
    }

    private fun documentActions(doc: RemoteEntry, anchor: View) {
        val mount = requireNotNull(current.mount)
        val actions = mutableListOf(Action(Icon.ContentCopy,"Copy") { clipboard = Clip(doc.uri,doc.name,false) })
        val editable = contentResolver.persistedUriPermissions.any { it.uri == mount.tree && it.isWritePermission }
        if (editable && doc.flags and Doc.FLAG_SUPPORTS_DELETE != 0) {
            actions += Action(Icon.ContentCut,"Move") { clipboard = Clip(doc.uri,doc.name,true) }
            actions += Action(Icon.Delete,"Delete") {
                dismissModal()
                val sheet = ReverbConfirmationSheet(deck,environment.theme,"Delete?",doc.name,"Cancel","Delete",true,
                    ::dismissModal,{ dismissModal(); write { remote.delete(doc.uri) } })
                modal = sheet
                sheet.show()
            }
        }
        if (editable && doc.flags and Doc.FLAG_SUPPORTS_RENAME != 0)
            actions += Action(Icon.Edit,"Rename") {
                ask("Rename",doc.name) { write { remote.rename(mount.current.uri,doc.uri,it) } }
            }
        if (doc.directory) actions += Action(Icon.Add,"Open in new pane") { addPane(Pane(home,mount=mount.enter(doc))) }
        else actions += Action(Icon.Share,"Open with") { openDocument(doc) }
        choose(actions,anchor)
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
            finally { writing = false; if (!isDestroyed) { remember(); reloadAll() } }
        }
    }
    private fun actions(entry: Entry, anchor: View) {
        val f = entry.file
        val options = mutableListOf<Action>()
        if (current.mode == Mode.Local) {
            if (!entry.directory && f.extension.lowercase() in setOf("apk","apks","apkm","xapk"))
                options += Action(Icon.Add,"Install") { write { Archives.install(this,f) } }
            if (!entry.directory && Archives.supports(f)) {
                options += Action(Icon.FormatListBulleted,"Contents") {
                    dismissModal()
                    val source = current
                    lifecycleScope.launch {
                        try {
                            val entries = withContext(Dispatchers.IO) { Archives.contents(f) }
                            if (current !== source || modal != null || !resumed || !header.isAttachedToWindow || deck.expanded || help != null) return@launch
                            val sheet = ReverbInformationDetailsSheet(deck,environment.theme,f.name,
                                entries.joinToString("\n"),"Close",::dismissModal)
                            modal = sheet
                            sheet.show()
                        } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Cannot list archive") }
                    }
                }
                options += Action(Icon.Folder,"Extract") { write { Archives.extract(f,null) } }
                options += Action(Icon.GppMaybe,"Extract with password") {
                    password(f)
                }
            }
            options += Action(Icon.ContentCopy,"Copy") { clipboard = Clip(f,f.name,false) }
            options += Action(Icon.ContentCut,"Move") { clipboard = Clip(f,f.name,true) }
            if (!entry.directory) options += Action(Icon.Devices,"Send to device") { sendFile(f) }
            options += Action(Icon.Edit,"Rename") { ask("Rename",f.name) { write { FileOps.rename(f,it) } } }
            options += Action(Icon.Save,"Compress") {
                choose(Archives.writers.map { format ->
                    Action(Icon.Save,format) { write { Archives.compress(f,format) } }
                },anchor)
            }
            options += Action(Icon.Delete,"Delete") {
                dismissModal()
                val sheet = ReverbConfirmationSheet(deck,environment.theme,"Delete?",f.name,"Cancel","Delete",
                    true,::dismissModal,{ dismissModal(); write { FileOps.delete(f) } })
                modal = sheet
                sheet.show()
            }
        }
        if (entry.directory) options += Action(Icon.Add,"Open in new pane") { addPane(Pane(f,current.mode)) }
        else options += Action(Icon.Share,"Open with") { open(f,true) }
        choose(options,anchor)
    }
}
