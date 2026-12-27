package dev.myfm

import android.Manifest
import smallthingz.ui.components.NativeScreenTransition
import smallthingz.ui.components.NativeGroupLayout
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
                        var query: String = "", var scroll: Int = 0, var sort: Int = 0, var preview: List<Row> = emptyList())
private data class Row(val name: String, val info: String, val bytes: Long, val icon: Icon,
                       val entry: Entry? = null, val app: AppUsage? = null)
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
    private val access by lazy { Access(this) }
    private val deck by lazy { Panes(this) }
    private val list by lazy { RecyclerView(this) }
    private val layout by lazy { LinearLayoutManager(this) }
    private val adapter = Rows()
    private val title by lazy { label("", 19) }
    private val subtitle by lazy { label("", 12, muted) }
    private val position by lazy { ImageView(this) }
    private val entryMotion by lazy { NativeScreenTransition(list) }
    private val incomingRows = Rows()
    private val incomingTitle by lazy { label("",19) }
    private val incomingPath by lazy { label("",12,muted) }
    private val dots by lazy { PaneDots(this,ink,muted) }
    private val peekState by lazy { ImageView(this).apply { scaleType = ImageView.ScaleType.CENTER } }
    private val previewList by lazy { RecyclerView(this) }
    private val empty by lazy { ImageView(this) }
    private val progress by lazy { ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal) }
    private val search by lazy { widgets.input() }
    private val header by lazy { line() }
    private val searchHeader by lazy { line() }
    private val rowSurface get() = appearance.groupSurfaces.recordingRow.surface
    private val density get() = resources.displayMetrics.density
    private fun LinearLayout.control(drawable: android.graphics.drawable.Drawable, name: String, click: () -> Unit) {
        val side = dp(48)
        addView(ReverbToolbarActionView(context,density,colors,{ deck },name).apply {
            contentDescription = name
            tooltipText = name
            setGlyph(drawable,muted)
            bindToolbarAction(density,colors,true,NativeToolbarActionTone.MUTED,click)
        },side,side)
    }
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
    private fun Pane.path() = when {
        apps -> ""
        mode != Mode.Local -> "$mode  ·  $dir"
        dir == home -> home.path
        dir.startsWith(home) -> (dir.parentFile ?: home).path.replaceFirst(home.path,"Internal storage")
        else -> dir.parent ?: "/"
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        WindowInsetsControllerCompat(window,window.decorView).apply {
            isAppearanceLightStatusBars = !isDark()
            isAppearanceLightNavigationBars = !isDark()
        }
        if (!prefs.contains("panes") && !prefs.contains("intro")) prefs.edit().putInt("intro",0).apply()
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
        deck.onOverview = { fromBrowser = true; dismissModal(); overview() }
        deck.onSwitch = { offset ->
            switch(destination(index,panes.size,offset))
            help?.let { if (it.page == 2 || it.page == 3 && kotlin.math.abs(offset)>1) it.advance() }
        }
        deck.onOpened = { help?.let { if (it.page == 1) it.advance() } }
        deck.onClosed = {
            previewJob?.cancel()
            appPreview = null
            deck.overview.removeAllViews()
        }
        deck.onSlideEnd = { peeking?.cancel() }
        deck.onPeek = { peek(it) }
        val screen = line(true)
        deck.page.addView(screen)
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
        top.addView(Space(this),dp(5),1)
        top.control(getDrawable(R.drawable.more)!!,"More options") { tools() }
        screen.addView(FrameLayout(this).apply {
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
                if (current.query != it.toString()) {
                    current.query = it.toString()
                    current.scroll = 0
                    filter()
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
        screen.fill(FrameLayout(this).apply { addView(list); addView(progress,FrameLayout.LayoutParams(-1,dp(2))); addView(empty,FrameLayout.LayoutParams(dp(78),dp(78),Gravity.CENTER)) })
        setContentView(deck)
        onBackPressedDispatcher.addCallback {
            when {
                help != null -> help?.back()
                modal != null -> dismissModal()
                deck.expanded -> if (fromBrowser) deck.show(false) else finish()
                searchHeader.isVisible -> closeSearch()
                else -> up()
            }
        }
        reload()
        if (savedInstanceState?.getBoolean("home",true) != false) {
            deck.home()
            fromBrowser = savedInstanceState?.getBoolean("fromBrowser") ?: false
        }
        if (savedInstanceState?.containsKey("guide") == true) guide(savedInstanceState.getInt("guide"))
    }

    private var fromBrowser = false
    private val resumed get() = lifecycle.currentState == Lifecycle.State.RESUMED
    override fun onSaveInstanceState(outState: Bundle) {
        outState.putBoolean("home",deck.expanded)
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
        if (waiting || !resumed || isDestroyed || isFinishing || modal != null || help != null || !hasWindowFocus()) return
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
    override fun onResume() {
        super.onResume()
        if (waiting) { waiting = false; reload(); if (deck.expanded) overview() }
        deck.post { intro() }
    }
    override fun onDestroy() { dismissModal(); cancel.set(true); entryMotion.close(); access.close(); super.onDestroy() }
    private fun switch(i: Int) {
        dismissModal()
        remember()
        index = i
        reload()
        if (deck.expanded) deck.show(false)
    }
    private fun navigate(dir: File, mode: Mode = current.mode, apps: Boolean = false) {
        if (deck.expanded) deck.show(false)
        panes[index] = Pane(dir,mode,apps)
        reload()
    }
    private fun up() {
        val p = current
        when {
            p.apps -> navigate(p.dir,p.mode)
            p.dir == home && p.mode == Mode.Local -> { deck.show(true); fromBrowser = false }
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
            .onFailure {
                waiting = false
                if (action == Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION)
                    settings(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION)
                else { toast("Settings unavailable"); deck.post { intro() } }
            }
    }

    private val legacy = registerForActivityResult(
        androidx.activity.result.contract.ActivityResultContracts.RequestMultiplePermissions()
    ) { reload(); if (deck.expanded) overview(); deck.post { intro() } }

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
        showSearch(p.query.isNotEmpty(),false)
        rows = emptyList()
        adapter.submit(if (canPreview(p)) p.preview else emptyList())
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
                    readRows(p,scan,token)
                }
                list.isEnabled = true
                search.isEnabled = true
                val hadPreview = p.preview.isNotEmpty()
                filter()
                if (!hadPreview) entryMotion.transitionTo(p.dir to p.apps)
            } catch (e: CancellationException) { throw e }
            catch (e: Exception) { permission(e.message ?: "Retry") { reload() } }
            finally { if (cancel === token && !writing) progress.visibility = View.INVISIBLE }
        }
    }

    private suspend fun readRows(p: Pane, scan: Boolean, token: AtomicBoolean): List<Row> {
        return if (p.apps) AppSizes.scan(this@MainActivity).map {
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

    private fun matching(rows: List<Row>, q: String) =
        if (q.isBlank()) rows else rows.filter { it.name.contains(q,true) || it.app?.id?.contains(q,true) == true }

    private fun filter() {
        val q = current.query
        val data = matching(rows,q)
        if (list.isEnabled) current.preview = data.asSequence().drop(current.scroll).take(18).toList()
        adapter.submit(data)
        layout.scrollToPositionWithOffset(current.scroll.coerceAtMost(maxOf(0,data.lastIndex)),0)
        empty.setOnClickListener(null)
        empty.isClickable = false
        if (data.isEmpty()) indicate(if (q.isBlank()) Icon.Folder else Icon.VisibilityOff,
            if (q.isBlank()) "Empty" else "No matches",muted)
        else empty.isVisible = false
    }

    private fun Row.drawable() = entry?.let { fileGlyph(this@MainActivity,colors,it.file,it.directory) }
        ?: glyph(icon,colors.primary)

    private inner class Cell(val group: LinearLayout) : RecyclerView.ViewHolder(group) {
        val image = ImageView(this@MainActivity)
        private fun text(role: NativeTypographyRole, quiet: Boolean = false) =
            widgets.text(secondary=quiet,role=role).apply { isSingleLine = true; ellipsize = TextUtils.TruncateAt.END }
        val name = text(NativeTypographyRole.TITLE_MEDIUM)
        val info = text(NativeTypographyRole.BODY_MEDIUM,true)
        val bytes = text(NativeTypographyRole.LABEL_LARGE)
        init {
            group.layoutParams = RecyclerView.LayoutParams(-1,-2)
            group.minimumHeight = dp(56)
            group.setPadding(0,dp(6),0,dp(6))
            image.setPadding(dp(11),dp(5),dp(11),dp(5))
            group.addView(image,dp(58),dp(46))
            group.addView(line(true).apply {
                addView(name)
                addView(info)
            },LinearLayout.LayoutParams(0,-2,1f))
            bytes.setPadding(dp(8),0,dp(14),0)
            group.addView(bytes)
        }
    }
    private inner class Rows : RecyclerView.Adapter<Cell>() {
        private var data = listOf<Row>()
        fun preview(first: Int) = data.subList(first.coerceAtMost(data.size), minOf(data.size,first+18)).toList()
        fun submit(items: List<Row>) {
            data = items
            notifyDataSetChanged()
        }
        override fun getItemCount() = data.size
        override fun onCreateViewHolder(parent: ViewGroup, type: Int) = Cell(line())
        override fun onBindViewHolder(holder: Cell, i: Int) = with(holder) {
            val r = data[i]
            name.text = r.name
            info.text = r.info
            bytes.text = if (r.bytes < 0) "" else size(r.bytes)
            image.setImageDrawable(r.drawable())
            group.tap {
                if (!list.isEnabled) return@tap
                val e = r.entry
                when {
                    r.app != null -> settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,r.app.id)
                    e == null -> Unit
                    e.directory -> navigate(e.file)
                    Archives.supports(e.file) && current.mode == Mode.Local -> actions(e,group)
                    else -> open(e.file)
                }
            }
            group.setOnLongClickListener { if (list.isEnabled) r.entry?.let { actions(it,group) }; true }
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
    private fun toggleHidden() {
        hidden = !hidden
        panes.forEach { it.preview = emptyList() }
    }
    private fun tools() {
        val items = mutableListOf<Action>()
        if (!current.apps && current.mode == Mode.Local) {
            clipboard?.let { (file,move) ->
                items += Action(Icon.ContentCopy,"Paste ${file.name}") {
                    val parent = current.dir
                    write({ FileOps.paste(file,parent,move) }) { clipboard = null }
                }
            }
            items += Action(Icon.Add,"New") { create() }
            items += Action(Icon.GraphicEq,"Scan sizes") { scan() }
        }
        if (!current.apps) {
            items += Action(Icon.FormatListBulleted,"Sort") {
                choose(listOf("Name","Size","Modified").mapIndexed { n,s ->
                    Action(if (n == current.sort) Icon.Check else Icon.RadioButtonUnchecked,s) {
                        current.sort = n
                        reload()
                    }
                })
            }
            items += Action(if (hidden) Icon.Visibility else Icon.VisibilityOff,"Hidden files") {
                toggleHidden()
                reload()
            }
        }
        items += Action(Icon.Folder,"Locations") { locations() }
        items += Action(Icon.RestartAlt,"Refresh") { remember(); reload() }
        items += Action(Icon.Info,"How to use") { guide() }
        choose(items)
    }
    private fun scan() {
        if (current.apps || current.mode == Mode.Local) { current.scroll = 0; reload(!current.apps) }
        else toast("Scan a local folder")
    }
    private fun locations(anchor: View = title) {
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
        choose(options,anchor)
    }
    private var previewJob: Job? = null
    private var appPreview: Deferred<List<Row>>? = null
    private val previews = Dispatchers.IO.limitedParallelism(2)

    private fun canPreview(p: Pane) = if (p.apps) AppSizes.allowed(this) else p.mode in connected && (p.mode != Mode.Local || filesAllowed())

    private fun previewCard(i: Int, p: Pane): View {
        val active = i == index
        val surface = rowSurface.create(this)
        rowSurface.bindImmediately(surface,colors)
        val paint = appearance.groupSurfaces.recordingRow.target(colors,active)
        surface.setPaletteImmediately(rowSurface.fillColor(colors),paint.border)
        val body = line(true)
        body.isSelected = active
        body.tap {
            deck.focusPreview(surface)
            switch(i)
            help?.let { if (it.page == 0) it.advance() }
        }
        body.addView(line().apply {
            setPadding(dp(10),0,0,0)
            if (active) addView(ImageView(context).apply {
                setImageDrawable(glyph(Icon.Check,colors.primary))
            },dp(20),dp(20))
            fill(label(p.name(),15).apply { setPadding(dp(4),0,0,0) })
            if (panes.size > 1) button(Icon.Close,"Close ${p.name()}",muted) {
                remember()
                panes.removeAt(i)
                if (i < index || index == panes.size) index--
                reload()
                overview()
            }
        },-1,dp(48))
        val content = line(true).apply {
            contentDescription = "Preview ${i+1}"
            setPadding(dp(10),0,dp(10),dp(8))
        }
        body.addView(content,-1,dp(194))
        surface.addRow(body,NativeGroupLayout.LayoutParams(-1,-2))
        fun render(data: List<Row>, fallback: Icon) {
            content.removeAllViews()
            if (data.isEmpty()) content.addView(ImageView(this).apply {
                scaleType = ImageView.ScaleType.CENTER
                setImageDrawable(glyph(fallback,muted))
            },-1,-1)
            for (r in data.take(5)) content.addView(line().apply {
                addView(ImageView(context).apply {
                    setImageDrawable(r.drawable())
                },dp(22),dp(22))
                fill(label(r.name,13).apply { setPadding(dp(7),0,0,0) })
            },-1,dp(37))
        }
        val permitted = canPreview(p)
        render(if (permitted) p.preview else emptyList(),if (permitted) Icon.Loop else Icon.GppMaybe)
        if (permitted && p.preview.isEmpty()) {
            val owner = previewJob!!
            lifecycleScope.launch(owner) {
                try {
                    val result = if (p.apps) {
                        val shared = appPreview ?: async(previews + SupervisorJob(owner)) {
                            readRows(p,false,AtomicBoolean())
                        }.also { appPreview = it }
                        matching(shared.await(),p.query).asSequence().drop(p.scroll).take(18).toList()
                    } else previewRows(p)
                    p.preview = result
                    render(result,if (p.query.isBlank()) Icon.Folder else Icon.VisibilityOff)
                } catch (e: CancellationException) { throw e }
                catch (_: Exception) { render(emptyList(),Icon.Warning) }
            }
        }
        return surface
    }

    private var dashboard: StorageOverview? = null
    private fun overview() {
        remember()
        previewJob?.cancel()
        appPreview = null
        previewJob = SupervisorJob(lifecycleScope.coroutineContext[Job])
        search.clearFocus()
        WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
        deck.overview.removeAllViews()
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
            bindToolbarContent(density,colors) { switch(index) }
        },Slot.CENTER)
        action(Slot.END,getDrawable(R.drawable.more)!!,"More options") { anchor ->
            choose(listOf(
                Action(Icon.ContentCopy,"Duplicate pane") { addPane(current.copy()) },
                Action(Icon.Folder,"Locations") { locations(anchor) },
                Action(Icon.Devices,"App sizes") { openApps() },
                Action(Icon.Info,"How to use") { guide() }
            ),anchor)
        }
        column.addView(heading,-1,ReverbLibraryLayout.headerHeightPx(density))
        val stack = line(true)
        stack.gravity = Gravity.TOP
        val strip = line()
        val cardWidth = dp((resources.configuration.screenWidthDp * .60f).toInt().coerceIn(186,276))
        val pitch = cardWidth+dp(12)
        panes.forEachIndexed { i,p ->
            val card = previewCard(i,p)
            if (i == index) card.tag = "guide-preview"
            strip.addView(card,LinearLayout.LayoutParams(cardWidth,-2).apply { if (i > 0) marginStart = dp(12) })
        }
        stack.addView(HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            clipToPadding = false
            setPadding(dp(16),0,dp(16),0)
            addView(strip)
            doOnLayout { scrollTo((index*pitch - (it.width - cardWidth)/2 + dp(16)).coerceAtLeast(0),0) }
        },-1,-2)
        val storage = dashboard ?: StorageOverview(this,environment,lifecycleScope,home,::filesAllowed,
            ::openFolder,::openApps,::requestFiles) { settings(Settings.ACTION_USAGE_ACCESS_SETTINGS) }.also { dashboard = it }
        (storage.parent as? ViewGroup)?.removeView(storage)
        stack.addView(storage,LinearLayout.LayoutParams(-1,-2).apply { setMargins(dp(16),dp(16),dp(16),dp(16)) })
        column.fill(ScrollView(this).apply { addView(stack) })
        deck.overview.addView(column)
    }
    private fun openFolder(dir: File) {
        val existing = panes.indexOfFirst { !it.apps && it.mode == Mode.Local && it.dir == dir }
        if (existing >= 0) switch(existing) else addPane(Pane(dir))
    }
    private fun openApps() {
        val existing = panes.indexOfFirst { it.apps }
        if (existing >= 0) switch(existing) else addPane(Pane(home,apps=true))
    }
    private fun requestFiles() {
        if (Build.VERSION.SDK_INT >= 30) settings(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,packageName)
        else legacy.launch(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE,Manifest.permission.WRITE_EXTERNAL_STORAGE))
    }
    private fun addPane(p: Pane) { panes.add(p); switch(panes.lastIndex) }
    private fun prepareIncoming() {
        val sheet = line(true)
        sheet.background = appearance.backdrops.pageBackground(colors)
        sheet.addView(line().apply {
            setPadding(dp(70),0,dp(12),0)
            fill(line(true).apply {
                addView(incomingTitle)
                addView(incomingPath)
            })
            addView(dots,dp(136),dp(48))
        },-1,appearance.toolbars.compactHeightPx(resources.displayMetrics.density))
        previewList.layoutManager = LinearLayoutManager(this)
        previewList.adapter = incomingRows
        previewList.itemAnimator = null
        sheet.fill(FrameLayout(this).apply { addView(previewList); addView(peekState) })
        deck.next.addView(sheet)
        deck.next.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
    }

    private var peeking: Job? = null
    private suspend fun previewRows(p: Pane) = withContext(previews) {
        val data = readRows(p,false,AtomicBoolean())
        matching(data,p.query).asSequence().drop(p.scroll).take(18).toList()
    }
    private fun peek(step: Int) {
        peeking?.cancel()
        val target = destination(index,panes.size,step)
        val p = panes[target]
        incomingTitle.text = p.name()
        incomingPath.text = p.path()
        incomingPath.isVisible = !p.apps
        dots.bind(target,panes.size)
        fun bind(data: List<Row>, fallback: Icon) {
            incomingRows.submit(data)
            (previewList.layoutManager as LinearLayoutManager).scrollToPositionWithOffset(0,0)
            peekState.isVisible = data.isEmpty()
            if (data.isEmpty()) peekState.setImageDrawable(glyph(fallback,muted))
        }
        if (!canPreview(p)) return bind(emptyList(),Icon.GppMaybe)
        bind(p.preview,if (p.apps) Icon.Devices else Icon.Loop)
        if (p.preview.isEmpty() && !p.apps) peeking = lifecycleScope.launch {
            try {
                val result = previewRows(p)
                p.preview = result
                bind(result,if (p.query.isBlank()) Icon.Folder else Icon.VisibilityOff)
            } catch (e: CancellationException) { throw e }
            catch (_: Exception) { bind(emptyList(),Icon.Warning) }
        }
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
        choose(listOf(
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
            options += Action(Icon.ContentCopy,"Copy") { clipboard = f to false }
            options += Action(Icon.ContentCut,"Move") { clipboard = f to true }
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
