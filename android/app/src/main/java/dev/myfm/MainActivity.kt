package dev.myfm

import android.Manifest
import app.smallthingz.trash.SharedTrash
import app.smallthingz.trash.TrashItem
import app.smallthingz.trash.TrashPath
import smallthingz.ui.dsl.SettingsSection
import smallthingz.ui.components.NativeToggleRow
import smallthingz.ui.components.NativeScreenTransition
import smallthingz.ui.components.NativeToolbarContentAction
import smallthingz.ui.components.NativeToolbarActionTone
import smallthingz.ui.reverb.ReverbLibraryLayout
import smallthingz.ui.reverb.ReverbToolbarActionView
import smallthingz.ui.reverb.ReverbToolbarContentActionView
import smallthingz.ui.reverb.ReverbTopBarLayout
import smallthingz.ui.reverb.ReverbSelectionToolbar
import smallthingz.ui.components.NativeTopBarLayout.Slot
import smallthingz.ui.reverb.ReverbDesign
import smallthingz.ui.graphics.NoiseTexture
import smallthingz.ui.reverb.ReverbBrowserTabCountDrawable
import smallthingz.ui.components.NativeMenuAction
import smallthingz.ui.components.NativeMenuActionRole
import smallthingz.ui.components.NativeMenuOrigin
import smallthingz.ui.components.NativePopupMenu
import smallthingz.ui.components.NativeOneShotOwner
import smallthingz.ui.components.NativeOwnedActivityResult
import smallthingz.ui.platform.AndroidUiFrameClock
import smallthingz.ui.scroll.NativeVerticalScrollState
import smallthingz.ui.reverb.ReverbEnvironment
import smallthingz.ui.reverb.ReverbApplicationWidgets
import smallthingz.ui.reverb.ReverbConfirmationSheet
import smallthingz.ui.reverb.ReverbInformationDetailsSheet
import smallthingz.ui.reverb.ReverbRecordingRenameSheet
import android.content.Intent
import android.net.Uri
import android.os.*
import android.provider.Settings
import dev.myfm.centeral.Centeral
import dev.myfm.centeral.LinkedIdentityChanged
import dev.myfm.centeral.SafShareRegistry
import dev.myfm.centeral.SafShareSelection
import dev.myfm.centeral.inspectLinkedIdentity
import dev.myfm.centeral.exactLinkedIdentity
import android.provider.DocumentsContract.Document as Doc
import androidx.activity.result.contract.ActivityResultContracts
import app.smallthingz.mcp.provider.McpProviderService
import android.text.*
import android.text.format.Formatter
import android.view.*
import android.widget.*
import androidx.activity.ComponentActivity
import smallthingz.ui.components.NativeGroupLayout
import smallthingz.ui.components.NativePageTransition.Panels
import smallthingz.ui.components.NativePageTransition.Direction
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

private val scannerUsed = AtomicBoolean()
private fun expireSizes() { if (scannerUsed.get()) Scanner.invalidate() }

object Scanner {
    @JvmStatic external fun invalidate()
    init { System.loadLibrary("myfm_android") }
    @JvmStatic external fun scan(path: String, cancel: AtomicBoolean): String
}

private data class Pane(var dir: File, var mode: Mode = Mode.Local, var apps: Boolean = false,
                        var query: String = "", var scroll: Int = 0, var sort: Int = 0, var offset: Int = 0, var analysis: Boolean = false, val device: DevicePath? = null,
                        val archive: ArchiveLocation? = null, val previous: Pane? = null, val trash: Boolean = false, val trashPath: TrashPath? = null) {
    // A grant route belongs to this pane instance; data-class copy must not inherit it.
    var folderGrantRoute: String? = null
}
private data class Row(val name: String, val info: String, val bytes: Long, val icon: Icon,
                       val entry: Entry? = null, val app: AppUsage? = null, val remote: RemoteEntry? = null, val discarded: TrashItem? = null, val folder: Boolean = false, val partial: Boolean = false, val approximate: Boolean = false)
private typealias Action = Triple<Icon,String,()->Unit>

class MainActivity : ComponentActivity() {
    private val environment by lazy { ReverbEnvironment(this,isDark()) }
    private val colors get() = environment.palette
    private val widgets by lazy { ReverbApplicationWidgets(this,environment.theme) }
    private var modal: AutoCloseable? = null
    private fun dismissModal() {
        val old = modal; modal = null; old?.close()
        if(old is OperationPanel)refreshOperationsPresentation()
    }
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
    private companion object {
        val history = SizeHistory()
        private val selectionPayload = Any()
        @Volatile var localRootEnabled = false
    }
    private var stopped = false
    private val recent by lazy { ListingCache<Uri,RemoteEntry>(lifecycleScope,SystemClock::elapsedRealtime) }
    private val reads = Dispatchers.IO.limitedParallelism(2)
    private val folderCountReads = Dispatchers.IO.limitedParallelism(2)

    private inner class Browser(attach: Boolean = true) {
        val screen = line(true).apply { isClickable = true; background = ReverbDesign.windowBackdrop(colors) }
        val list = object : RecyclerView(this@MainActivity) {
            override fun onLayout(changed: Boolean,left: Int,top: Int,right: Int,bottom: Int) {
                super.onLayout(changed,left,top,right,bottom)
                // The actual RecyclerView layout has now assigned current holder positions.
                this@Browser.scheduleFolderCounts()
            }
        }
        val layout = LinearLayoutManager(this@MainActivity)
        val adapter = Rows(this)
        val title = label("",19)
        val subtitle = label("",12,muted)
        val position = ImageView(this@MainActivity)
        val entryMotion = NativeScreenTransition(list)
        val empty = ImageView(this@MainActivity)
        val progress = ProgressBar(this@MainActivity,null,android.R.attr.progressBarStyleHorizontal)
        // A directory read, archive preview and transfer can overlap. Each
        // completion only releases its own demand on this pane's indicator.
        private var listingProgress = false
        private var activeTasks = 0
        private fun renderProgress() {
            progress.visibility = if (listingProgress || activeTasks > 0) View.VISIBLE else View.INVISIBLE
        }
        fun listingProgress(visible: Boolean) {
            listingProgress = visible
            renderProgress()
        }
        fun beginTask() { activeTasks++; renderProgress() }
        fun endTask() { check(activeTasks > 0); activeTasks--; renderProgress() }

        val search = widgets.input()
        val header = line()
        val searchHeader = line()
        val pasteHeader = pasteControl { pasteCurrent() }
        val pasteSearch = pasteControl { pasteCurrent() }
        val newHeader = headerTextAction("New","New") { create(this@Browser) }
        val emptyTrashText = label("Empty",14,ink).apply { gravity = Gravity.CENTER }
        val emptyTrashHeader = headerTextAction("Empty Trash",emptyTrashText) {
            if (this@Browser === browser && boundPane === current) requestEmptyTrash()
        }
        var localCreateReceipt: LocalFileReceipt? = null
        var localCountRoute = false
        var countAdmission: Runnable? = null
        lateinit var searchAction: View
        lateinit var moreAction: View
        val operationIndicator = this@MainActivity.iconAction(Icon.FormatListBulleted,"File operations",ink) {
            if (this@Browser === browser && header.isShown) showOperations(operationIndicatorAnchor())
        }.apply { isVisible = false }
        private fun operationIndicatorAnchor(): View = operationIndicator
        var rows = emptyList<Row>()
        var scanStatus = ""
        var scanDetail = ""
        var boundPane: Pane? = null
        val selection = PaneSelection<Pane,FileSelectionKey,Row> { p,row -> row.copyKind(p) != null }
        var selectionReady = false
        var searchOpen = false
        var headerEditor = false
        val selectionMore = this@MainActivity.iconAction(requireNotNull(getDrawable(R.drawable.more)),"Selected actions",ink) { groupActions(selectionMoreAnchor()) }
        private fun selectionMoreAnchor(): View = selectionMore
        val selectionCopy = this@MainActivity.iconAction(Icon.ContentCopy,"Copy selected",ink) {
            copySelection()
        }
        val selectionClear = this@MainActivity.iconAction(Icon.Close,"Clear selection",ink) {
            if (browsers.getOrNull(index) === this@Browser && boundPane === panes.getOrNull(index) && !deck.expanded) {
                boundPane?.let(selection::clear)
                adapter.selectionChanged()
                updateSelection()
            }
        }
        val selectionBar = ReverbSelectionToolbar(this@MainActivity,environment.theme,
            selectionClear,listOf(selectionCopy,selectionMore)).apply { isVisible = false }
        var canCreate = false
        var hasSizes = false
        var load: Job? = null
        var linkedReloadPending=false
        var operationReloadPending=false
        var resumeReloadPending=false
        var cancel = AtomicBoolean()
        fun close() {
            cancel.set(true)
            load?.cancel()
            entryMotion.close()
            adapter.stopPresentation(list)
            selection.close()
            boundPane = null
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
            top.addView(pasteHeader,dp(48),dp(48))
            top.addView(newHeader,dp(48),dp(48))
            top.addView(emptyTrashHeader,dp(48),dp(48))
            top.addView(operationIndicator,dp(48),dp(48))
            position.setPadding(dp(12))
            position.scaleType = ImageView.ScaleType.CENTER
            position.contentDescription = "Panes"
            position.tap { deck.show(true) }
            top.addView(position,dp(48),dp(48))
            searchAction = top.control(getDrawable(R.drawable.search)!!,"Search") { showSearch(true) }
            top.addOnLayoutChangeListener { _,left,_,right,_,oldLeft,_,oldRight,_ ->
                if (right-left != oldRight-oldLeft) updatePaste()
            }
            moreAction = top.control(getDrawable(R.drawable.more)!!,"More options") { tools() }
            screen.addView(FrameLayout(this@MainActivity).apply {
                addView(top)
                addView(searchHeader)
                addView(selectionBar,FrameLayout.LayoutParams(-1,-1))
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
                        if (list.isEnabled) filter(this@Browser,current)
                    }
                }
            }
            searchHeader.apply {
                setPadding(dp(12),dp(5),dp(12),dp(5))
                fill(search)
                addView(pasteSearch,dp(48),dp(48))
                control(glyph(Icon.Close,muted),"Close search") { closeSearch() }
            }
            progress.isIndeterminate = true
            progress.indeterminateTintList = android.content.res.ColorStateList.valueOf(ink)
            list.layoutManager = layout
            list.adapter = adapter
            list.addOnScrollListener(object:RecyclerView.OnScrollListener(){
                override fun onScrolled(recyclerView:RecyclerView,dx:Int,dy:Int) { adapter.remoteVisible(recyclerView) }
            })
            list.addOnLayoutChangeListener { _,_,_,_,_,_,_,_,_ -> adapter.remoteVisible(list) }
            list.isVerticalScrollBarEnabled = true
            empty.setPadding(dp(15))
            screen.fill(FilePullRefresh(this@MainActivity,colors,lifecycleScope,
                { boundPane?.takeIf { this@Browser === browsers.getOrNull(index) && it === panes.getOrNull(index) && !deck.expanded && preferences == null && help == null && modal == null } },
                { !list.canScrollVertically(-1) },{ refreshListing(this@Browser) }).apply {
                addView(list,FrameLayout.LayoutParams(-1,-1))
                addView(progress,FrameLayout.LayoutParams(-1,dp(2)))
                addView(empty,FrameLayout.LayoutParams(dp(78),dp(78),Gravity.CENTER))
                attachIndicator(empty)
            })
            if (attach) deck.attach(screen)
        }
    }
    private val density get() = resources.displayMetrics.density
    private fun LinearLayout.control(drawable: android.graphics.drawable.Drawable, name: String, click: () -> Unit): View {
        val side = dp(48)
        val image = ImageView(context).apply {
            scaleType = ImageView.ScaleType.CENTER
            setImageDrawable(drawable.mutate().also { it.setTint(muted) })
        }
        return NativeToolbarContentAction(context,image,name,null,density,48f,muted,true).apply {
            contentDescription = name
            tooltipText = name
            bindAction(density,48f,muted,click)
        }.also { addView(it,side,side) }
    }
    private fun pasteControl(click: () -> Unit) = headerTextAction("Paste","Paste",click)
    private fun headerTextAction(description: String, text: String, click: () -> Unit) =
        headerTextAction(description,label(text,14,ink).apply { gravity = Gravity.CENTER },click)
    private fun headerTextAction(description: String, text: TextView, click: () -> Unit) =
        NativeToolbarContentAction(this,text,description,null,density,48f,ink,true).apply {
        contentDescription = description
        tooltipText = description
        bindAction(density,48f,ink,click)
        isVisible = false
    }
    private data class Clip(val source: Any, val name: String, val move: Boolean, val receipt: LocalFileReceipt? = null)
    private data class PasteAdmission(val target: Any, val localReceipt: LocalFileReceipt?)
    // Identity, not structural equality: a replacement clipboard is a new
    // user action even when it contains the same displayed paths.
    private val queuedMoveClipboards = java.util.Collections.newSetFromMap(
        java.util.IdentityHashMap<List<Clip>,Boolean>())
    private class ClipboardPolicy(clips: List<Clip>) {
        val exactLocal: Boolean
        val trashMove: Boolean
        val anyMove: Boolean
        val allMove: Boolean
        init {
            var exact = true
            var trash = false
            var move = false
            var copy = false
            for (clip in clips) {
                if (clip.source !is File || clip.receipt == null) exact = false
                if (clip.move) {
                    move = true
                    if (clip.source is TrashItem) trash = true
                } else copy = true
            }
            exactLocal = exact
            trashMove = trash
            anyMove = move
            allMove = !copy
        }
    }
    // The immutable snapshot is shared by all panes. Cache only its shape,
    // never filesystem authorization or a destination receipt.
    private var clipboardPolicy: ClipboardPolicy? = null
    private fun policyFor(clips: List<Clip>): ClipboardPolicy {
        check(clips === clipboard)
        return clipboardPolicy ?: ClipboardPolicy(clips).also { clipboardPolicy = it }
    }
    private var clipboard: List<Clip>? = null
        set(value) {
            field = value
            clipboardPolicy = null
            browsers.forEach { it.updatePaste() }
        }
    private val remote by lazy { RemoteFiles(contentResolver,packageName+".centeral",Centeral(applicationContext)) }
    private val catalog by lazy { DeviceCatalog(this) }
    private val thumbnails by lazy { Thumbnails(this,lifecycleScope) }
    private var hidden = true
    private var showThumbnails = true
    private var showRemoteThumbnails = true
    private var waiting = false
    private val operations = FileOperationQueue()
    private var lastCreateDirectory: Boolean? = null
    private var operationDrain: Job? = null
    private val writing get() = operations.hasRunnableWork
    private val connected = mutableSetOf(Mode.Local).apply { if (localRootEnabled) add(Mode.Root) }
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
    private fun Pane.androidFolder() = if (mode == Mode.Local && device == null && archive == null && !apps && !trash && Build.VERSION.SDK_INT >= 30) AndroidFolder.find(home,dir) else null
    private fun Pane.name() = archive?.name ?: device?.current?.name ?: if (trash) trashPath?.relative?.substringAfterLast('/')?.takeIf { it.isNotEmpty() } ?: trashPath?.rootName ?: "Trash" else if (apps) "Apps" else if (analysis && dir == home) "Disk usage" else if (dir == home) "Internal storage" else dir.name.ifEmpty { "/" }
    private fun Pane.path() = when {
        archive != null -> if (archive.folder.isEmpty() && archive.source.outer == null) dir.path
            else (archive.source.label() + "/" + archive.folder).trimEnd('/').substringBeforeLast('/')
        device != null -> device.path.dropLast(1).joinToString(" / ") { it.name }.ifEmpty { "Devices" }
        trash -> trashPath?.let { "Trash / ${it.rootName}/${it.relative.substringBeforeLast('/',"")}".trimEnd('/',' ') } ?: "30 days"
        apps -> ""
        mode != Mode.Local -> "$mode  ·  $dir"
        dir == home -> home.path
        dir.startsWith(home) -> (dir.parentFile ?: home).path.replaceFirst(home.path,"Internal storage")
        else -> dir.parent ?: "/"
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        pendingShare=SafShareSelection.restore(savedInstanceState?.getBundle("pendingLinkedShare"))
        WindowInsetsControllerCompat(window,window.decorView).apply {
            isAppearanceLightStatusBars = !isDark()
            isAppearanceLightNavigationBars = !isDark()
        }
        if (!prefs.contains("panes") && !prefs.contains("intro")) prefs.edit().putInt("intro",0).apply()
        showThumbnails = prefs.getBoolean("thumbnails",true)
        showRemoteThumbnails = prefs.getBoolean("remoteThumbnails",true)
        // Older versions wrote "hidden" even when the user had never chosen a setting.
        hidden = prefs.getBoolean("showHidden",true)
        val saved = JSONArray(prefs.getString("panes","[]"))
        repeat(saved.length()) {
            val p = saved.getJSONObject(it)
            panes += Pane(File(p.getString("dir")),Mode.valueOf(p.getString("mode")),
                p.getBoolean("apps"),p.getString("q"),p.getInt("scroll"),p.optInt("sort"),p.optInt("offset"),p.optBoolean("analysis"),DevicePath.decode(p.optJSONArray("device") ?: p.optJSONArray("mount")),ArchiveLocation.decode(p.optJSONArray("archive")),trash=p.optBoolean("trash"),trashPath=TrashPath.decode(p.optJSONArray("trashPath"))).apply {
                folderGrantRoute=p.optString("folderGrantRoute").takeIf{it.isNotEmpty()}
            }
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
        // Both overview/predictive transforms and horizontal swipe can
        // reveal a live pane before focus changes. Admit its retired listing
        // before making that surface visible.
        deck.onPaneWillShow = { i -> refreshVisiblePane(i) }
        deck.onOverview = {
            browsers.forEach { it.adapter.stopPresentation(it.list) }
            fromBrowser = true
            dismissModal()
            remember()
            search.clearFocus()
            WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
            dashboard?.refreshIfNeeded()
            refreshPeers()
        }
        deck.onSwitch = { offset ->
            switch(destination(index,panes.size,offset))
            help?.let { if (it.page == 2 || it.page == 3 && kotlin.math.abs(offset)>1) it.advance() }
        }
        deck.onInteractiveOpened = { help?.let { if (it.page == 1) it.advance() } }
        deck.onOpened = { syncBack(); browser.list.post { browser.adapter.remoteVisible(browser.list) }; syncGuideSurface() }
        deck.onBrowserSettled = { syncBack(); browser.scheduleFolderCounts(); browser.list.post { browser.adapter.remoteVisible(browser.list) }; syncGuideSurface() }
        deck.onFocus = { select(it) }
        overview()
        setContentView(deck)
        onBackPressedDispatcher.addCallback(this,navigation)
        reloadAll()
        if (savedInstanceState?.getBoolean("home",true) != false) {
            deck.home()
            fromBrowser = savedInstanceState?.getBoolean("fromBrowser") ?: false
        }
        if (savedInstanceState?.getBoolean("devices") == true) showDevices()
        else if (savedInstanceState?.getBoolean("settings") == true) showPreferences()
        if (savedInstanceState?.containsKey("guide") == true) guide(savedInstanceState.getInt("guide"))
        syncBack()
        restoreAndroidGrant(savedInstanceState?.getBundle("pendingAndroidGrant"))
    }

    private val content get() = findViewById<FrameLayout>(android.R.id.content)
    private val transitions by lazy { Panels(content,Gravity.END) }
    private val navigation = BackNavigation(::previewBack) {
        when {
            help != null -> help?.back()
            modal != null -> dismissModal()
            preferences != null -> hidePreferences()
            deck.expanded -> if (fromBrowser) switch(deck.recents.centered) else finish()
            browser.selection.size > 0 -> browser.clearSelection()
            searchHeader.isVisible -> closeSearch()
            else -> up()
        }
    }

    private fun syncBack() {
        navigation.isEnabled = !deck.expanded || fromBrowser || preferences != null || help != null || modal != null
    }

    private fun previewBack(): BackMotion? {
        help?.let { guide ->
            val hint = guide.getChildAt(0)
            val sign = if (guide.page == 0) -1f else 1f
            return BackMotion({ hint.translationY = sign*it*hint.height }) { commit ->
                if (commit) guide.back()
                hint.animate().translationY(0f).setDuration(160).start()
            }
        }
        if (modal != null) return null
        preferences?.let { page ->
            return if (transitions.preview(deck,page,Direction.BACK,{ removePage(page) }))
                transitions.backMotion() else null
        }
        if (!deck.expanded) {
            if (browser.selection.size > 0) {
                val owner = browser
                return BackMotion({ owner.selectionBar.previewSelectionBack(it,1f) }) { commit ->
                    owner.selectionBar.previewSelectionBack(0f,1f)
                    if (commit && owner === browser) owner.clearSelection()
                }
            }
            if (searchHeader.isVisible) {
                header.isVisible = true
                searchHeader.background = ReverbDesign.windowBackdrop(colors)
                val field = searchHeader
                return BackMotion({ field.translationX = it*field.width }) { commit ->
                    field.animate().translationX(if (commit) field.width.toFloat() else 0f).setDuration(140)
                        .withEndAction {
                            field.translationX = 0f
                            field.background = null
                            if (commit) closeSearch() else header.isVisible = false
                        }.start()
                }
            }
            parentPane()?.let { return changeFolder(it,true) }
        }
        val home = !deck.expanded
        if (!deck.beginBack()) return null
        return BackMotion(deck::seekBack) { commit ->
            deck.endBack(commit)
            if (home && commit) fromBrowser = false
            syncBack()
        }
    }

    private fun parentPane(): Pane? {
        val pane = current
        pane.archive?.let { return pane.previous ?: Pane(pane.dir,archive=it.parent()) }
        pane.previous?.let { return it }
        if (pane.device != null) return pane.device.parent()?.let { Pane(home,device=it) }
        pane.trashPath?.let { val parent = it.parent(); return Pane(if (parent == null) home else pane.dir.parentFile ?: home,trash=true,trashPath=parent) }
        if (pane.trash || pane.apps || pane.dir == home && pane.mode == Mode.Local) return null
        return pane.dir.parentFile?.let { Pane(it,pane.mode,analysis=pane.analysis && (it.startsWith(home) || it.path.startsWith("/storage/"))) }
    }

    // The preview owns a separate list. Cancelling leaves the live pane and its scroll offset intact.
    private fun changeFolder(destination: Pane, predictive: Boolean): BackMotion? {
        transitions.cancel()
        val next = Browser(false)
        val host = FrameLayout(this).apply {
            background = ReverbDesign.windowBackdrop(colors)
            setPadding(deck.paddingLeft,deck.paddingTop,deck.paddingRight,deck.paddingBottom)
            addView(next.screen,-1,-1)
        }
        content.addView(host,-1,-1)
        next.loadPane(destination,false)
        val frame = deck.page as NativeGroupLayout
        val old = browser
        fun discard() {
            next.close()
            content.removeView(host)
        }
        fun adopt() {
            old.close()
            frame.removeRow(old.screen)
            host.removeView(next.screen)
            frame.addRow(next.screen,NativeGroupLayout.LayoutParams(-1,-1))
            browsers[index] = next
            panes[index] = destination
            updateCard(index,destination)
            updateCounters()
            content.removeView(host)
            deck.visibility = View.VISIBLE
            save()
        }
        if (!predictive) transitions.show(host,deck,Direction.BACK,::adopt)
        else if (transitions.preview(host,deck,Direction.BACK,::adopt)) return transitions.backMotion(::discard)
        else discard()
        return null
    }

    private var fromBrowser = false
    private val resumed get() = lifecycle.currentState == Lifecycle.State.RESUMED
    override fun onSaveInstanceState(outState: Bundle) {
        pendingShare?.let { outState.putBundle("pendingLinkedShare",it.save()) }
        pendingAndroidGrant?.takeIf(::ownsAndroidGrant)?.let { receipt ->
            outState.putBundle("pendingAndroidGrant",Bundle().apply {
                putString("request",receipt.request);putInt("pane",index);putString("folder",receipt.folder.id)
                putString("root",receipt.folder.root)
            })
        }
        outState.putBoolean("settings",preferences != null)
        outState.putBoolean("devices",preferences?.devices == true)
        outState.putBoolean("home",deck.expanded)
        outState.putBoolean("fromBrowser",fromBrowser)
        help?.let { outState.putInt("guide",it.page) }
        super.onSaveInstanceState(outState)
    }
    private var help: Guide? = null
    private fun guide(page: Int = 0) {
        dismissModal()
        if (help != null) return
        val view = Guide(this,environment,page,panes.size) {
            (help?.parent as? ViewGroup)?.removeView(help)
            help = null
            browser.list.post { browser.adapter.remoteVisible(browser.list) }
            syncBack()
            prefs.edit().putInt("intro",3).apply()
        }
        help = view
        browsers.forEach { it.adapter.stopPresentation(it.list) }
        syncBack()
        view.previewTarget = { deck.overview.findViewWithTag<View>("guide-preview") }
        view.onPage = { syncGuideSurface() }
        syncGuideSurface()
        ViewCompat.setOnApplyWindowInsetsListener(view) { v, insets ->
            val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            v.setPadding(b.left+dp(24),b.top,b.right+dp(24),b.bottom+dp(20))
            insets
        }
        addContentView(view,ViewGroup.LayoutParams(-1,-1))
        view.requestApplyInsets()
    }

    // A Next tap can arrive while the preceding pane animation is still settling.
    private fun syncGuideSurface() {
        val step = help?.page ?: return
        val overview = step == 0
        if (deck.expanded != overview) deck.show(overview,interactive=false)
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
        pendingAndroidGrant?.takeUnless(::ownsAndroidGrant)?.let { it.retired=true;it.pane.folderGrantRoute=null }
        val state = JSONArray()
        for (p in panes) state.put(JSONObject().put("dir",p.dir.path).put("mode",p.mode.name)
            .put("trash",p.trash).put("trashPath",p.trashPath?.encode()).put("apps",p.apps).put("q",p.query).put("scroll",p.scroll).put("sort",p.sort).put("offset",p.offset).put("analysis",p.analysis).put("device",p.device?.encode()).put("archive",p.archive?.encode()).put("folderGrantRoute",p.folderGrantRoute))
        prefs.edit().putString("panes",state.toString()).putInt("index",index).apply()
    }
    override fun onStop() {
        stopped = true
        peerRequests.retire()
        browsers.forEach {
            it.adapter.stopPresentation(it.list)
            if(it.boundPane?.device!=null)it.linkedReloadPending=true
        }
        recent.clear()
        super.onStop()
    }
    override fun onPause() { remember(); save(); super.onPause() }
    override fun onResume() {
        super.onResume()
        preferences?.refresh()
        refreshLocations()
        // Devices preferences refresh their own visible roster. The overview
        // refreshes on entry; neither a hidden overview nor ordinary Settings
        // needs an additional roster read when a folder resumes.
        if (preferences == null && deck.expanded) refreshPeers()
        if (stopped) expireSizes()
        if (waiting) { waiting = false; reloadAll(); dashboard?.refreshIfNeeded(true) }
        else if (stopped) {
            // The shared scanner cache is still invalidated on every actual
            // return from stopped. Retire hidden analysis/app listings now,
            // but admit work only when their surface can be seen or focused.
            for (i in panes.indices) {
                val owner=browsers[i]
                if(panes[i].analysis || panes[i].apps || owner.hasSizes) {
                    if(!owner.resumeReloadPending) {
                        owner.resumeReloadPending=true
                        owner.retirePendingListing()
                    }
                }
            }
            for(i in panes.indices) if(i==index || deck.paneVisible(i))refreshVisiblePane(i,resumeAdmission=true)
        }
        stopped = false
        deck.post { intro(); browser.scheduleFolderCounts(); browser.adapter.remoteVisible(browser.list) }
    }
    override fun onDestroy() { if(androidGrantBinding.isInitialized())androidGrantBinding.value.close();peerRequests.retire(); transitions.close(); dismissModal(); browsers.forEach { it.close() }; access.close(); super.onDestroy() }
    private fun select(i: Int) {
        if (i!=index) pendingAndroidGrant?.let { it.retired=true;it.pane.folderGrantRoute=null }
        dismissModal()
        remember()
        browser.adapter.stopPresentation(browser.list)
        index = i
        refreshVisiblePane(i)
        deck.select(i)
        browser.scheduleFolderCounts()
        browser.list.post { browser.adapter.remoteVisible(browser.list) }
        markSelection()
        save()
    }
    private fun switch(i: Int) {
        select(i)
        if (deck.expanded) deck.show(false)
        syncBack()
    }
    private fun navigate(dir: File, mode: Mode = current.mode, apps: Boolean = false) {
        if (deck.expanded) deck.show(false)
        val analyze = current.analysis && !apps && mode == Mode.Local && (dir.startsWith(home) || dir.path.startsWith("/storage/"))
        val parent = current.takeIf { analyze && dir.parentFile == it.dir }?.also { remember() }
        panes[index] = Pane(dir,mode,apps,analysis=analyze,previous=parent)
        reload()
    }
    private fun up() {
        val parent = parentPane()
        when {
            parent != null -> changeFolder(parent,false)
            else -> { deck.show(true); fromBrowser = false; syncBack() }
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

    private fun reload(scan: Boolean = false, refreshArchive: Boolean = false) {
        save()
        browser.loadPane(current,scan,refreshArchive)
    }

    private fun refreshLinkedCache(reloading: Browser? = null) {
        // Clearing the shared cache cancels reads on other panes too. Retire
        // their original callbacks before cancellation and retry on exposure.
        for (owner in browsers) {
            if (owner === reloading || owner.boundPane?.device == null || owner.load?.isActive != true) continue
            owner.linkedReloadPending = true
            owner.retirePendingListing()
        }
        recent.clear()
        for (i in browsers.indices) {
            val owner = browsers[i]
            if (owner !== reloading && owner.linkedReloadPending && deck.paneVisible(i)) refreshVisiblePane(i)
        }
    }

    private fun refreshListing(owner: Browser): Job? {
        val pane = owner.boundPane ?: return null
        if (owner !== browsers.getOrNull(index) || pane !== panes.getOrNull(index) || deck.expanded) return null
        expireSizes()
        thumbnails.invalidate()
        refreshLinkedCache(owner)
        remember()
        reload(pane.apps,refreshArchive=true)
        return owner.load
    }

    private fun updateCounters() {
        browsers.forEachIndexed { i, b ->
            b.position.setImageDrawable(ReverbBrowserTabCountDrawable(panes.size,density,ink))
            b.position.contentDescription = "Pane ${i+1} of ${panes.size}"
        }
    }

    private fun Browser.loadPane(p: Pane, scan: Boolean, refreshArchive: Boolean = false) {
        linkedReloadPending=false
        operationReloadPending=false
        resumeReloadPending=false
        cancel.set(true)
        load?.cancel()
        val token = AtomicBoolean()
        cancel = token
        adapter.clearFolderCounts()
        val i = browsers.indexOf(this)
        if (i >= 0) updateCard(i,p)
        bindFolder(p,scan,token,refreshArchive)
    }

    private fun updateCard(i: Int,p: Pane) {
        val card = cards[i]
        (card.getChildAt(0) as TextView).text = p.name()
        card.contentDescription = "Open ${p.name()}"
    }

    private fun Browser.bindFolder(p: Pane, scan: Boolean, token: AtomicBoolean, refreshArchive: Boolean) {
        if (boundPane !== p) searchOpen = p.query.isNotEmpty()
        boundPane = p
        selection.bind(p)
        selectionReady = false
        title.text = p.name()
        subtitle.text = p.path()
        scanStatus = ""; scanDetail = ""
        subtitle.setOnClickListener(null);subtitle.isClickable=false;subtitle.contentDescription=null
        subtitle.isVisible = !p.apps
        if (search.text.toString() != p.query) search.setText(p.query)
        search.clearFocus()
        search.isEnabled = false
        renderHeader()
        rows = emptyList()
        canCreate = false
        localCreateReceipt = null
        localCountRoute = false
        hasSizes = false
        adapter.submit(emptyList())
        list.isEnabled = false
        updateSelection()
        empty.isVisible = false
        listingProgress(false)
        if (p.apps && !AppSizes.allowed(this@MainActivity))
            return permission("Allow usage access") { settings(Settings.ACTION_USAGE_ACCESS_SETTINGS) }
        if (!p.apps && p.mode !in connected)
            return permission("Connect to ${p.mode}",::showPreferences)
        if (p.device == null && !p.apps && p.mode == Mode.Local && !filesAllowed())
            return permission("Allow file access",::requestFiles)
        val scoped = p.androidFolder()
        localCountRoute = scoped == null && p.mode == Mode.Local && p.device == null && p.archive == null && !p.trash && !p.apps && !p.analysis
        val readers = if (scoped == null) emptySet() else connected.toSet()
        val device = p.device
        val key = device?.current?.uri
        val sort=p.sort;val showHidden=hidden
        val cachedPage = key?.let(recent::peek)
        val cached = cachedPage?.let { deviceRows(it,sort,showHidden) }
        fun display(data: List<Row>) {
            if (list.isEnabled && p === current) remember()
            rows = data
            hasSizes = data.any { it.entry?.directory == true && it.bytes >= 0 }
            list.isEnabled = true
            search.isEnabled = true
            filter(this,p)
        }
        if (cached != null) display(cached) else listingProgress(true)
        val loadingBrowser = this
        load = lifecycleScope.launch {
            try {
                val entries = if (key != null) recent.getMapped(key,{ signal ->
                    RemoteFiles(contentResolver,centeralAuthority=packageName+".centeral",queryCancellation=signal).list(key)
                }) { observed ->
                    // A warm lease returns the same immutable observation. Reuse
                    // its preview only after the cache revalidates the generation.
                    if (cached != null && observed === cachedPage) cached
                    else withContext(reads) { deviceRows(observed,sort,showHidden) }
                }
                else withContext(reads) {
                    // Opening nested archives can hold their index monitor; do not wait on UI.
                    if (refreshArchive) p.archive?.source?.refresh()
                    readRows(p,scan,token,scoped,readers,diagnostic={ status,detail ->
                        withContext(Dispatchers.Main) {
                            if(cancel === token && !token.get() && boundPane === p) { scanStatus=status;scanDetail=detail }
                        }
                    }) { snapshot ->
                        withContext(Dispatchers.Main) {
                            if (cancel === token && !token.get() && (!p.apps || AppSizes.allowed(this@MainActivity))) {
                                display(snapshot)
                                listingProgress(false)
                            }
                        }
                    }
                }
                if (cancel !== token || token.get() || boundPane !== p) return@launch
                val pruned = selection.reconcile(p,entries.asSequence().mapNotNull { row ->
                    row.selectionKey()?.let { it to row }
                }) { !hidden && it.name.startsWith('.') }
                selectionReady = true
                if (!list.isEnabled || rows != entries) display(entries)
                else if (pruned) adapter.selectionChanged()
                updateSelection()
                val createAllowed = p.archive == null && (device == null || device.path.size > 1 &&
                    (device.current.flags ?: providerRead { signal ->
                        RemoteFiles(contentResolver,centeralAuthority=packageName+".centeral",
                            queryCancellation=signal).stat(device.current.uri).flags
                    }) and Doc.FLAG_DIR_SUPPORTS_CREATE != 0)
                if (cancel !== token || token.get() || boundPane !== p) return@launch
                val createReceipt = if (createAllowed && device == null && scoped == null &&
                    p.mode == Mode.Local && !p.trash && !p.apps && p.archive == null) withContext(Dispatchers.IO) {
                    p.dir.takeIf { it.canWrite() && it.absoluteFile == it.canonicalFile }
                        ?.let(LocalFileReceipt::read)?.takeIf { it.directory }
                } else null
                if (cancel !== token || token.get() || boundPane !== p) return@launch
                canCreate = createAllowed
                localCreateReceipt = createReceipt
                updatePaste()
                scheduleFolderCounts()
                if (p === current && !deck.expanded) entryMotion.transitionTo(p.archive ?: p.device?.current?.uri ?: (p.dir to p.apps))
            } catch (e: Exception) {
                // Retiring a pane cancels its own job. An independently retired
                // provider may instead leave a live pane needing an explicit retry.
                currentCoroutineContext().ensureActive()
                if (cancel === token && !token.get() && boundPane === p && !linkedReloadPending) {
                    rows = emptyList(); adapter.submit(rows); list.isEnabled = false; selectionReady = false
                    search.isEnabled = false
                    canCreate = false
                    localCreateReceipt = null
                    updateSelection()
                    if (scoped != null && e is ScopedFolderReadFailure) {
                        fun stillCurrent()=loadingBrowser===browser && boundPane===p && cancel===token && !token.get() && !deck.expanded
                        if (e.accessDenied) permission("Allow folder access: "+requireNotNull(e.message)) {
                            if(stillCurrent())folderOptions(scoped,empty)
                        }
                        else permission(requireNotNull(e.message)) { if(stillCurrent())reload(refreshArchive=true) }
                    } else if (device!=null && e is LinkedIdentityChanged) {
                        // The old opaque handles belong to a retired owner.
                        // Offer a fresh roster and explicit selection, never
                        // silently replay the old route under a new epoch.
                        permission(requireNotNull(e.message)) {
                            if(loadingBrowser===browser && boundPane===p && cancel===token && !token.get())
                                showPage(true,forcePeerRefresh=true)
                        }
                    } else permission(if (e.isOperationCancellation()) "Retry" else e.message ?: "Retry") {
                        if (loadingBrowser === browser && boundPane === p && cancel === token && !token.get())
                            reload(refreshArchive=true)
                    }
                }
            }
            finally { if (cancel === token) listingProgress(false) }
        }
    }

    private fun deviceRows(entries:List<RemoteEntry>,sort:Int,hidden:Boolean): List<Row> {
        return presentLinkedEntries(entries,sort,hidden).map {
            val disk = it.partition
            val info = disk?.let { part -> "${part.device} · ${part.filesystem}" } ?: ""
            Row(it.name,info,disk?.bytes ?: if(it.directory) -1 else it.size,if (it.directory) Icon.Folder else Icon.FormatListBulleted,remote=it)
        }
    }

    private suspend fun readRows(p: Pane, scan: Boolean, token: AtomicBoolean, scoped: AndroidFolder?, readers: Set<Mode>,
                                 diagnostic: suspend (String,String) -> Unit,
                                 preview: suspend (List<Row>) -> Unit): List<Row> {
        if (p.trash) {
            return (p.trashPath?.let { SharedTrash.children(this,it) } ?: SharedTrash.displayed(this)).map {
                val dir = it.file.isDirectory
                Row(it.originalName,if(it.receipt == null) "Unavailable" else "",if (dir || it.receipt == null) -1 else it.file.length(),
                    if (dir) Icon.Folder else Icon.Delete,discarded=it,folder=dir)
            }
        }
        if (p.apps) {
            fun appRows(packages: List<AppUsage>) = packages.map {
                Row(it.name,"${size(it.bytes-it.data-it.cache)} app · ${size(it.data)} data · ${size(it.cache)} cache",it.bytes,Icon.Devices,app=it)
            }
            val saved = AppSizes.cached(this)
            if (saved.isNotEmpty()) preview(appRows(saved))
            return appRows(AppSizes.scan(this,scan))
        }
        val files = when {
            scoped != null -> androidEntries(readers,{ scoped.granted(contentResolver,p.dir) }) {
                if (it == Mode.Local) access.listScopedLocal(p.dir) else access.list(p.dir,it)
            }
            p.archive != null -> p.archive.source.tree(archiveCache).list(p.archive.folder)
            else -> access.list(p.dir,p.mode)
        }
        val path = if (p.analysis && p.mode == Mode.Local && scoped == null && p.archive == null) p.dir.canonicalPath else null
        val saved = path?.let { history.read(it,files) }
        fun format(sizes: Map<String,Long>, partial: Set<String> = emptySet(), approximate: Boolean = false, details: Map<String,String> = emptyMap()): List<Row> {
            val data = files.filter { !it.file.name.equals(".MyFM-Trash",true) && (hidden || !it.file.name.startsWith('.')) }.map {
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
                Row(it.file.name,details[it.file.name].orEmpty(),if (it.directory) sizes[it.file.name] ?: -1 else it.size,icon,it,partial=it.file.name in partial,
                    approximate=approximate && it.directory && it.file.name in sizes)
            }
            return when {
                p.analysis || p.sort == 1 -> data.sortedByDescending { it.bytes }
                p.sort == 2 -> data.sortedByDescending { it.entry!!.modified }
                else -> data.sortedWith(compareBy<Row> { !it.entry!!.directory }.thenBy(String.CASE_INSENSITIVE_ORDER) { it.name })
            }
        }
        // Ordinary file browsing never starts the recursive usage scanner, even with old history.
        if (path == null) return format(emptyMap())
        if (saved != null) preview(format(saved.sizes,saved.partial,approximate=true))
        currentCoroutineContext().ensureActive()
        scannerUsed.set(true)
        val result = JSONObject(Scanner.scan(path,token))
        currentCoroutineContext().ensureActive()
        val items = result.getJSONArray("rows")
        val sizes = HashMap<String,Long>()
        val partial = mutableSetOf<String>()
        val details = HashMap<String,String>()
        val issues = result.optJSONObject("diagnostics")
        val status = result.optString("status",if(result.optInt("errors")>0) "partial" else "complete")
        val report = result.optString("message", "").takeUnless { it=="null" }.orEmpty()
        diagnostic(status,report)
        repeat(items.length()) {
            val row = items.getJSONArray(it)
            val name = row.getString(0)
            sizes[name] = row.getLong(1)
            val errors=row.optLong(2)
            if (errors > 0) { partial += name; details[name] = issues?.optString(name)?.takeIf { it.isNotEmpty() } ?: "$errors scan error(s); details not individually displayed" }
        }
        if(status!="error") history.save(path,files,sizes,partial,token)
        return format(sizes,partial,details=details)
    }

    private fun matching(rows: List<Row>, q: String) =
        if (q.isBlank()) rows else rows.filter { it.name.contains(q,true) || it.app?.id?.contains(q,true) == true }

    private fun filter(b: Browser, p: Pane) = with(b) {
        val q = p.query
        val data = matching(rows,q)
        val chart = p.analysis && p.androidFolder() == null || p.apps
        adapter.direct = p.mode == Mode.Local && p.archive == null
        adapter.submit(data,chart)
        if (chart) {
            subtitle.isVisible = true
            val incomplete=scanStatus=="partial"||scanStatus=="error"||data.any { it.partial }
            val prefix=if(data.any { it.approximate }) "≈ " else if(incomplete) "≥ " else ""
            subtitle.text = "${data.size} · $prefix${size(data.sumOf { it.bytes.coerceAtLeast(0) })}"+if(scanStatus=="partial"||scanStatus=="error") " !" else ""
            subtitle.setOnClickListener(if(scanDetail.isNotBlank()) View.OnClickListener { scanDetails(scanDetail) } else null)
            subtitle.isClickable=scanDetail.isNotBlank()
            subtitle.contentDescription=if(scanDetail.isNotBlank()) "${subtitle.text}, scan details" else null
        }
        layout.scrollToPositionWithOffset(p.scroll.coerceIn(0,maxOf(0,data.lastIndex)),p.offset)
        empty.setOnClickListener(null)
        empty.isClickable = false
        if (data.isEmpty()) indicate(if (q.isBlank()) Icon.Folder else Icon.VisibilityOff,
            if (q.isBlank()) "Empty" else "No matches",muted)
        else empty.isVisible = false
        updatePaste()
    }

    private val RemoteEntry.bin get() = android.provider.DocumentsContract.getDocumentId(uri).endsWith(".trash")
    private fun Row.drawable() = discarded?.let { fileGlyph(this@MainActivity,colors,it.file,folder) }
        ?: entry?.let { fileGlyph(this@MainActivity,colors,it.file,it.directory) }
        ?: remote?.let {
            if (it.bin) glyph(Icon.Delete,colors.primary)
            else if (it.partition != null) getDrawable(R.drawable.mdi_harddisk)!!.mutate().apply { setTint(colors.primary) }
            else fileGlyph(this@MainActivity,colors,File(it.name),it.directory,it.mime)
        }
        ?: glyph(icon,colors.primary)

    private fun Row.selectionKey(): FileSelectionKey? = when {
        discarded != null && discarded.receipt != null -> discarded.receipt.let { r ->
            FileSelectionKey("trash", "${discarded.volume.path}/${discarded.id}/${discarded.relative}",folder,"${r.root}\u0000${r.info}\u0000${r.leaf}")
        }
        remote != null && remote.partition == null && !remote.bin ->
            FileSelectionKey("remote",remote.uri.toString(),remote.directory)
        entry != null -> FileSelectionKey(
            if (entry.document == null) "file:${entry.reader}" else "document",
            entry.document?.toString() ?: entry.file.absolutePath,entry.directory,entry.localReceipt?.key)
        else -> null
    }

    private enum class CopyKind { REMOTE, ARCHIVE, LOCAL, TRASH }

    /** Same compatibility rules for the toolbar and actual Copy, without allocating any clips. */
    private fun Row.copyKind(p: Pane): CopyKind? {
        val doc = remote
        val e = entry
        return when {
            discarded != null && discarded.receipt != null -> CopyKind.TRASH
            doc != null && !doc.trashed && !doc.bin && doc.partition == null -> CopyKind.REMOTE
            e != null && p.archive != null -> CopyKind.ARCHIVE
            e != null && p.mode == Mode.Local && e.reader == Mode.Local && e.document == null -> CopyKind.LOCAL
            else -> null
        }
    }

    private fun Row.copyClip(p: Pane, move: Boolean): Clip? = when (copyKind(p)) {
        CopyKind.TRASH -> requireNotNull(discarded).let { Clip(it,it.originalName,move) }
        CopyKind.REMOTE -> requireNotNull(remote).let { Clip(it.uri,it.name,move) }
        CopyKind.ARCHIVE -> requireNotNull(entry).let {
            Clip(ArchiveLocation(requireNotNull(p.archive).source,it.file.path),it.file.name,move)
        }
        CopyKind.LOCAL -> requireNotNull(entry).let { Clip(it.file,it.file.name,move,it.localReceipt) }
        null -> null
    }

    private fun Browser.canCopySelection(): Boolean {
        val p = boundPane ?: return false
        return selectionReady && list.isEnabled && selection.canMapAvailable(p)
    }

    private fun PasteAdmission.canQueueLocal(clips: List<Clip>): Boolean =
        target is File && localReceipt?.directory == true &&
            policyFor(clips).exactLocal

    private fun Browser.pasteTarget(clips: List<Clip>): PasteAdmission? {
        val p = boundPane ?: return null
        if (clips !== clipboard || clips.isEmpty() || clips in queuedMoveClipboards || !selectionReady || !list.isEnabled || !canCreate ||
            p.trash || p.apps || p.archive != null || p.mode != Mode.Local || p.androidFolder() != null) return null
        val device = p.device
        if (device != null && policyFor(clips).trashMove) return null
        val admission = PasteAdmission(device?.current?.uri ?: p.dir,localCreateReceipt.takeIf { device == null })
        // Exact ordinary local files can join the existing FIFO. Other
        // foreground-owned transports keep their original immediate path.
        return admission.takeIf { !writing || it.canQueueLocal(clips) }
    }

    private fun Browser.createTarget(): Any? {
        val p = boundPane ?: return null
        if (!selectionReady || !list.isEnabled || !canCreate || p.mode != Mode.Local ||
            p.trash || p.apps || p.archive != null || p.androidFolder() != null) return null
        return p.device?.current?.uri?.takeUnless { writing } ?: p.dir.takeIf { p.device == null && localCreateReceipt != null }
    }

    private fun Browser.updatePaste() {
        val eligible = clipboard?.let { pasteTarget(it) } != null
        val p = boundPane
        val emptyLocal = p != null && p.query.isBlank() && !searchOpen && rows.isEmpty() && createTarget() is File
        val emptyTrash = p?.trash == true && selectionReady && list.isEnabled && !searchOpen
        val width = if (header.width > 0) header.width else dp(resources.configuration.screenWidthDp)
        val both = width >= dp(410)
        pasteHeader.isVisible = eligible
        pasteSearch.isVisible = eligible
        newHeader.isVisible = emptyLocal && (!eligible || both)
        emptyTrashHeader.isVisible = emptyTrash
        val direct = eligible || newHeader.isVisible || emptyTrash
        val ownsTaskPanel=(modal as? OperationPanel)?.anchor===operationIndicator
        // A narrow header can retain existing direct file commands; task history remains
        // available in overflow, and an open panel keeps its exact original anchor.
        operationIndicator.isVisible=ownsTaskPanel || (operations.busy && width>=dp(if(direct)400 else 340))
        searchAction.isVisible = !direct || width >= dp(350)
        val size = dp(if (width >= dp(400)) 64 else 48)
        for (action in listOf(pasteHeader,pasteSearch)) if (action.layoutParams?.width != null && action.layoutParams.width != size)
            action.layoutParams = action.layoutParams.apply { this.width = size }
        val trashWide = width >= dp(430)
        val trashLabel = if (trashWide) "Empty Trash" else "Empty"
        if(emptyTrashText.text.toString()!=trashLabel) emptyTrashText.text=trashLabel
        val trashSize = dp(if (trashWide) 96 else 48)
        if (emptyTrashHeader.layoutParams?.width != null && emptyTrashHeader.layoutParams.width != trashSize)
            emptyTrashHeader.layoutParams = emptyTrashHeader.layoutParams.apply { this.width = trashSize }
        val centerNew = emptyLocal && eligible && !both
        if (centerNew && empty.contentDescription != "New") {
            indicate(Icon.Add,"New",ink)
            empty.tap { if (this === browser && boundPane === current) create(this) }
        } else if (!centerNew && empty.contentDescription == "New") {
            empty.setOnClickListener(null); empty.isClickable = false
            if (p != null && p.query.isBlank() && rows.isEmpty() && list.isEnabled) indicate(Icon.Folder,"Empty",muted)
            else empty.isVisible = false
        }
    }

    private fun Browser.pasteCurrent() {
        val clips = clipboard ?: return
        val target = pasteTarget(clips) ?: return
        pasteFrom(this,clips,target)
    }

    private fun pasteFrom(owner: Browser, clips: List<Clip>, admission: PasteAdmission) {
        if (owner !== browser || owner.boundPane !== current || deck.expanded ||
            clipboard !== clips || owner.pasteTarget(clips) != admission) return toast("Paste destination changed")
        if (admission.canQueueLocal(clips)) queueExactLocalPaste(clips,admission)
        else paste(clips,admission.target)
    }

    private fun Browser.renderHeader() {
        val selected = selection.size > 0
        header.isVisible = !headerEditor && !selected && !searchOpen
        searchHeader.isVisible = !headerEditor && !selected && searchOpen
        selectionBar.isVisible = !headerEditor && selected
        updatePaste()
        if (selected && search.hasFocus()) {
            search.clearFocus()
            WindowInsetsControllerCompat(window,search).hide(WindowInsetsCompat.Type.ime())
        }
    }

    private fun Browser.clearSelection() {
        boundPane?.let(selection::clear)
        adapter.selectionChanged()
        updateSelection()
    }

    private fun Browser.updateSelection() {
        val n = selection.size
        renderHeader()
        selectionMore.isEnabled = selectionReady && list.isEnabled
        if (n > 0) selectionBar.bindSelectionToolbar(environment.theme,"$n selected")
        selectionCopy.isEnabled = canCopySelection()
        selectionCopy.alpha = if (selectionCopy.isEnabled) 1f else .4f
    }

    private fun Browser.copySelection() = stageSelection(move=false)

    private fun Browser.stageSelection(move: Boolean) {
        val p = boundPane ?: return
        if (browsers.getOrNull(index) !== this || p !== panes.getOrNull(index) || deck.expanded ||
            !selectionReady || !list.isEnabled) return
        // Stage all clips before retiring the current selection. The normal/search header
        // then exposes Paste immediately without changing any other pane's selection.
        if (!selection.stageAvailable(p,{ row -> row.copyClip(p,move) }) {
                clipboard = it
            }) return
        adapter.selectionChanged()
        updateSelection()
        val clips = requireNotNull(clipboard)
        toast(if (move) "Selected ${clips.size} items to move"
            else if (clips.size == 1) "Copied ${clips.first().name}" else "Copied ${clips.size} items")
    }

    private fun Browser.groupActions(anchor: View, origin: NativeMenuOrigin? = null) {
        val p = boundPane ?: return
        if (this !== browser || p !== current || !selectionReady || !list.isEnabled || deck.expanded) return
        val selected = selection.available(p) ?: return toast("Refresh selection")
        val revision = selection.revision
        fun stillCurrent() = this === browser && p === current && selectionReady && list.isEnabled && !deck.expanded && selection.revision == revision
        fun guarded(block: () -> Unit): () -> Unit = { if (stillCurrent()) block() else toast("Selection changed") }
        val options = mutableListOf<Action>()
        val copyBounds = android.graphics.Rect()
        val visibleToolbarCopy = anchor === selectionMore && selectionCopy.isEnabled &&
            selectionCopy.isShown && selectionCopy.isAttachedToWindow &&
            selectionCopy.width > 0 && selectionCopy.height > 0 &&
            selectionCopy.getGlobalVisibleRect(copyBounds) &&
            copyBounds.width() == selectionCopy.width && copyBounds.height() == selectionCopy.height
        // A row context menu retains Copy. Toolbar overflow omits it only while the
        // equivalent dedicated action is fully visible; clipped/hidden controls must not strand it.
        if (canCopySelection() && !visibleToolbarCopy)
            options += Action(Icon.ContentCopy,"Copy",guarded { copySelection() })
        val local = selected.mapNotNull { r -> r.entry?.takeIf { p.archive == null && p.mode == Mode.Local && it.reader == Mode.Local && it.document == null } }
        val trash = selected.mapNotNull { it.discarded?.takeIf { item -> item.receipt != null } }
        val docs = selected.mapNotNull { it.remote?.takeIf { d -> !d.bin && d.partition == null } }
        val allLocal = local.size == selected.size
        val checkedLocal = allLocal && local.all { it.localReceipt != null }
        val allTrash = trash.size == selected.size
        val allDocs = docs.size == selected.size
        val editableDocs = allDocs && docs.all { !it.trashed && it.flags and Doc.FLAG_SUPPORTS_DELETE != 0 }
        val label = if (selected.size == 1) selected.single().name else "${selected.size} items"
        if (checkedLocal || allTrash || editableDocs) options += Action(Icon.ContentCut,"Move",guarded {
            stageSelection(move=true)
        })
        if (checkedLocal) {
            options += Action(Icon.Save,"Compress",guarded {
                choose(Archives.writers.map { format -> Action(Icon.Save,format,guarded {
                    queueLocal("Compress $label") { Archives.compressGroup(local.map { it.file },format,local.map { requireNotNull(it.localReceipt) }) }
                }) },anchor,origin)
            })
            options += Action(Icon.Delete,"Move to Trash",guarded { queueLocal("Trash $label") { validateLocal(local); groupWork(local) { validateLocal(listOf(it)); SharedTrash.trash(this@MainActivity,it.file) } } })
            options += permanentGroup("Delete permanently?",label) { if (stillCurrent()) queueLocal("Delete $label") { validateLocal(local); groupWork(local) { validateLocal(listOf(it)); FileOps.delete(it.file) } } }
        }
        if (allTrash) {
            options += Action(Icon.RestartAlt,"Restore",guarded { queueLocal("Restore $label") { trash.forEach(SharedTrash::readable); groupWork(trash) { SharedTrash.restoreChecked(it) } } })
            options += permanentGroup("Delete permanently?",label) { if (stillCurrent()) queueLocal("Delete $label") { trash.forEach(SharedTrash::readable); groupWork(trash,SharedTrash::deleteChecked) } }
        }
        if (editableDocs) {
            if (docs.all { it.trashable }) options += Action(Icon.Delete,"Move to Trash",guarded { write { groupWork(docs) { trashRequest("trash",it) } } })
            options += permanentGroup("Delete permanently?",label) { if (stillCurrent()) write { groupWork(docs) { remote.delete(it.uri) } } }
        }
        if (allDocs && docs.all { it.trashed }) {
            options += Action(Icon.RestartAlt,"Restore",guarded { write { groupWork(docs) { trashRequest("restore",it) } } })
            options += permanentGroup("Delete permanently?",label) { if (stillCurrent()) write { groupWork(docs) { trashRequest("delete",it) } } }
        }
        if (selected.size == 1) addSingletonActions(p,selected.single(),options,::stillCurrent)
        if (options.isEmpty()) toast("No common actions") else choose(options,anchor,origin)
    }

    private fun addSingletonActions(p: Pane,row: Row,options: MutableList<Action>,stillCurrent: () -> Boolean) {
        fun guarded(action: () -> Unit): () -> Unit = { if (stillCurrent()) action() else toast("Selection changed") }
        fun checkedRead(verify: () -> Unit, action: () -> Unit) {
            if (!stillCurrent()) return toast("Selection changed")
            lifecycleScope.launch {
                try {
                    withContext(Dispatchers.IO) { verify() }
                    if (stillCurrent() && resumed) action() else toast("Selection changed")
                } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Selection changed") }
            }
        }
        val item = row.discarded
        if (item != null && item.receipt != null) {
            val verify = { SharedTrash.readable(item); Unit }
            if (row.folder) options += Action(Icon.Add,"Open in new pane",guarded { checkedRead(verify) { enterTrash(item,true) } })
            else options += Action(Icon.Share,"Open with",guarded { openTrash(item,true,stillCurrent) })
            return
        }
        val doc = row.remote
        if (doc != null && !doc.trashed && !doc.bin && doc.partition == null && p.device != null) {
            val device = requireNotNull(p.device)
            val parent = device.current.uri
            val verify = { check(remote.stat(doc.uri) == doc) { "Document changed" } }
            if (doc.flags and Doc.FLAG_SUPPORTS_RENAME != 0) options += Action(Icon.Edit,"Rename",guarded {
                ask("Rename",doc.name) { name -> if (stillCurrent()) write { remote.rename(parent,doc.uri,name,doc) } else toast("Selection changed") }
            })
            if (doc.directory) options += Action(Icon.Add,"Open in new pane",guarded { checkedRead(verify) { addPane(Pane(home,device=device.enter(doc))) } })
            else options += Action(Icon.Share,"Open with",guarded { checkedRead(verify) { openDocument(doc) } })
            return
        }
        val e = row.entry ?: return
        val archive = p.archive
        if (archive != null) {
            val verify = { archive.source.tree(archiveCache).verifyDisplayedMember(archive.folder,e) }
            if (e.directory || Archives.supports(e.file)) options += Action(Icon.Add,"Open in new pane",guarded { checkedRead(verify) { openMember(e,separate=true) } })
            if (!e.directory) options += Action(Icon.Share,"Open with",guarded { checkedRead(verify) { openMember(e,external=true) } })
            return
        }
        if (p.mode != Mode.Local || e.reader != Mode.Local || e.document != null || e.localReceipt == null) return
        val f = e.file
        val verify = { validateLocal(listOf(e)) }
        options += Action(Icon.Edit,"Rename",guarded {
            ask("Rename",f.name) { name -> if (stillCurrent()) write { verify(); FileOps.rename(f,name) } else toast("Selection changed") }
        })
        if (!e.directory && f.extension.lowercase() in setOf("apk","apks","apkm","xapk"))
            options += Action(Icon.Add,"Install",guarded { write { verify(); Archives.install(this,f) } })
        if (!e.directory && Archives.supports(f)) {
            options += Action(Icon.Add,"Open in new pane",guarded { checkedRead(verify) { addPane(Pane(p.dir,archive=ArchiveLocation(ArchiveSource(f.path)))) } })
            options += Action(Icon.Folder,"Extract",guarded { write { Archives.extract(f,null,e.localReceipt) } })
            options += Action(Icon.GppMaybe,"Extract with password",guarded { password(f,stillCurrent,e.localReceipt) })
        }
        if (e.directory) options += Action(Icon.Add,"Open in new pane",guarded { checkedRead(verify) { addPane(Pane(f,p.mode)) } })
        else options += Action(Icon.Share,"Open with",guarded { checkedRead(verify) { open(f,true,e.reader) } })
    }

    private fun validateLocal(items: List<Entry>) {
        for (item in items) {
            val expected = checkNotNull(item.localReceipt) { "Source unavailable: ${item.file.path}" }
            check(LocalFileReceipt.read(item.file) == expected) { "Source changed: ${item.file.path}" }
        }
    }
    private fun <T> groupWork(items: List<T>, action: (T)->Unit) {
        var completed = 0
        try { for (item in items) { action(item); completed++ } }
        catch (e: Exception) {
            if (e.isOperationCancellation()) throw e
            throw IllegalStateException("Completed $completed of ${items.size}: ${e.message ?: "Operation failed"}",e)
        }
    }

    private inner class RowTouchLayout : LinearLayout(this@MainActivity) {
        var pressOrigin: NativeMenuOrigin? = null
            private set
        init { gravity = Gravity.CENTER_VERTICAL }
        override fun dispatchTouchEvent(event: MotionEvent): Boolean {
            if (event.actionMasked == MotionEvent.ACTION_DOWN) pressOrigin = NativeMenuOrigin(event.x,event.y)
            if (event.actionMasked == MotionEvent.ACTION_POINTER_DOWN || event.actionMasked == MotionEvent.ACTION_CANCEL)
                pressOrigin = null
            return super.dispatchTouchEvent(event).also {
                if (event.actionMasked == MotionEvent.ACTION_UP) pressOrigin = null
            }
        }
    }

    private inner class Cell(val group: RowTouchLayout) : RecyclerView.ViewHolder(group) {
        val image = ImageView(this@MainActivity)
        val iconTarget = FrameLayout(this@MainActivity).apply {
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        val check = ImageView(this@MainActivity).apply {
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            setImageDrawable(glyph(Icon.CheckCircle,colors.primary))
            isVisible = false
        }
        var remoteRow:Row?=null
        var thumbBound=false
        var localThumbBound=false
        var metadataRow: Row? = null
        var countJob: Job? = null
        var countRequest: Any? = null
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
            image.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            iconTarget.addView(image,FrameLayout.LayoutParams(-1,-1))
            iconTarget.addView(check,FrameLayout.LayoutParams(dp(20),dp(20),Gravity.BOTTOM or Gravity.END).apply {
                marginEnd = dp(6); bottomMargin = dp(2)
            })
            group.addView(iconTarget,dp(58),dp(48))
            group.addView(line(true).apply {
                addView(name)
                addView(info)
                addView(bar,LinearLayout.LayoutParams(-1,dp(3)).apply { topMargin = dp(5) })
            },LinearLayout.LayoutParams(0,-2,1f))
            bytes.setPadding(dp(8),0,dp(14),0)
            group.addView(bytes)
        }
    }
    /** Coalesce actual listing/layout/pane events into one next-frame admission, never poll. */
    private fun Browser.scheduleFolderCounts() {
        if(countAdmission!=null || !localCountRoute || !selectionReady || stopped || browsers.getOrNull(index)!==this || deck.expanded) return
        val generation=cancel
        lateinit var admission: Runnable
        admission=Runnable {
            if(countAdmission!==admission)return@Runnable
            countAdmission=null
            if(cancel===generation && !generation.get() && browsers.getOrNull(index)===this && !deck.expanded && !stopped)
                adapter.visibleFolderCounts(list)
        }
        countAdmission=admission
        list.postOnAnimation(admission)
    }

    private data class FolderCountKey(val file: File,val receipt: LocalFileReceipt)
    private data class FolderCountObservation(val count: DirectFolderCount?)

    private inner class Rows(private val owner: Browser) : RecyclerView.Adapter<Cell>() {
        private val folderCounts=android.util.LruCache<FolderCountKey,FolderCountObservation>(128)
        private val dates=ListingDates()
        private fun clearCount(holder: Cell) {
            holder.countRequest=null
            holder.countJob?.cancel();holder.countJob=null
        }
        fun clearFolderCounts() {
            stopCounts(owner.list);folderCounts.evictAll()
        }
        private fun stopCounts(list: RecyclerView) {
            owner.countAdmission?.let(list::removeCallbacks);owner.countAdmission=null
            for(i in 0 until list.childCount)(list.getChildViewHolder(list.getChildAt(i)) as? Cell)?.let(::clearCount)
        }
        private fun knownSize(row: Row): String = if(row.bytes<0) "" else (if(row.approximate) "≈ " else if(row.partial) "≥ " else "")+size(row.bytes)
        private fun secondary(row: Row): String {
            if(row.partial && row.bytes>=0) return knownSize(row)
            if(row.info.isNotEmpty()) return row.info
            if(row.bytes>=0) return knownSize(row)
            row.entry?.directItems?.let { return DirectFolderCount(it,true).label() }
            val entry=row.entry
            val receipt=entry?.localReceipt
            if(owner.localCountRoute && entry?.directory==true && receipt!=null)
                folderCounts.get(FolderCountKey(entry.file,receipt))?.let { return it.count?.label().orEmpty() }
            val doc=row.remote
            if(doc?.directory==true && doc.partition==null && !doc.bin && !doc.trashed) {
                // Reuse only an already observed complete all-items direct listing, never issue a per-row request.
                val page=recent.peek(doc.uri)
                if(page!=null)return DirectFolderCount(page.size,true).label()
            }
            return ""
        }
        private fun trailing(holder: Cell,row: Row,width: Int) {
            val actual=if(width>0)width else dp(resources.configuration.screenWidthDp)
            holder.bytes.text=if(row.app!=null || row.remote?.partition!=null) knownSize(row)
                else dates.trailing(actual,dp(350)) {
                    row.discarded?.takeIf { it.receipt != null }?.trashedAt ?: row.entry?.modified?.takeIf { it > 0 }
                }
            holder.bytes.isVisible=holder.bytes.text.isNotEmpty()
        }
        private fun showSecondary(holder: Cell,value: String) {
            if(holder.info.text.toString()!=value) holder.info.text=value
            holder.info.isVisible=value.isNotEmpty()
        }
        private fun updateCount(holder: Cell) {
            val row=holder.metadataRow ?: return
            val e=row.entry
            val receipt=e?.localReceipt
            // File/known-size/virtual rows never incur visibility or filesystem count work.
            if(!owner.localCountRoute || row.bytes>=0 || e==null || !e.directory || receipt==null || e.reader!=Mode.Local || e.document!=null)return
            val visible=owner.selectionReady && presentationVisible(holder,row)
            if(!visible) { clearCount(holder);return }
            val key=FolderCountKey(e.file,receipt)
            val known=folderCounts.get(key)
            if(known!=null) { showSecondary(holder,known.count?.label().orEmpty());return }
            if(holder.countRequest!=null)return
            val generation=owner.cancel
            val request=Any()
            holder.countRequest=request
            holder.countJob=lifecycleScope.launch {
                try {
                    val result=withContext(folderCountReads) {
                        val context=currentCoroutineContext()
                        DirectFolderCounts.count(e.file,receipt,{!context.isActive || generation.get()})
                    }
                    if(holder.countRequest===request && owner.cancel===generation && !generation.get() &&
                        holder.metadataRow===row && activeRow(holder,row)) {
                        folderCounts.put(key,FolderCountObservation(result))
                        showSecondary(holder,result?.label().orEmpty())
                    }
                } finally { if(holder.countRequest===request) {holder.countRequest=null;holder.countJob=null} }
            }
        }
        private fun activeRow(holder: Cell, row: Row): Boolean {
            val position = holder.bindingAdapterPosition
            return browsers.getOrNull(index) === owner && owner.boundPane != null &&
                owner.boundPane === panes.getOrNull(index) && owner.list.isEnabled && !deck.expanded &&
                position != RecyclerView.NO_POSITION && data.getOrNull(position) === row
        }

        private fun contextAction(holder: Cell, row: Row): Boolean {
            if (activeRow(holder,row)) {
                val anchor = holder.group
                val pane = owner.boundPane ?: return true
                if (owner.selection.size > 0) {
                    // One selected item can start a range; a multi-selection is already a group.
                    if (owner.selection.size > 1) {
                        owner.groupActions(anchor,anchor.pressOrigin)
                        return true
                    }
                    val key = row.selectionKey() ?: return true
                    if (owner.selection.contains(pane,key)) owner.groupActions(anchor,anchor.pressOrigin)
                    else if (owner.selection.extend(pane,holder.bindingAdapterPosition,data) { it.selectionKey() }) {
                        selectionChanged()
                        owner.updateSelection()
                    }
                    return true
                }
                row.discarded?.let { trashActions(it,anchor) }
                row.entry?.let { if (current.archive != null) memberActions(it,anchor) else actions(it,anchor,row.info.takeIf { _ -> row.partial && row.info.isNotBlank() }) }
                row.remote?.let { documentActions(it,anchor) }
            }
            return true
        }

        private fun bindSelected(holder: Cell, row: Row) {
            val pane = owner.boundPane
            val key = row.selectionKey()
            val checked = pane != null && key != null && owner.selection.contains(pane,key)
            bindSelectionIcon(holder.iconTarget,holder.check,holder.group,
                if (key != null) row.name else null,checked,
                appearance.groupSurfaces.recordingRow.target(colors,true).background,
                longPress={ contextAction(holder,row) }) {
                if (!activeRow(holder,row) || pane == null || key == null) return@bindSelectionIcon
                if (owner.selection.toggle(pane,key,row) != null) {
                    bindSelected(holder,row)
                    owner.updateSelection()
                }
            }
        }
        private var data = listOf<Row>()
        private var maximum = 0L
        var direct = false
        fun selectionChanged() {
            // Selection changes never change listing data, content receipts,
            // thumbnail versions or folder-count ownership.
            if(data.isNotEmpty())notifyItemRangeChanged(0,data.size,selectionPayload)
        }
        fun submit(items: List<Row>, chart: Boolean = false) {
            // Retire visible thumbnail and count owners before changing the adapter snapshot,
            // not later when RecyclerView eventually rebinds its old holders.
            stopPresentation(owner.list)
            maximum = if (chart) (items.maxOfOrNull { it.bytes } ?: 0L).coerceAtLeast(1) else 0L
            data = items
            dates.reset()
            notifyDataSetChanged()
            owner.scheduleFolderCounts()
        }
        private fun unbindRemote(holder:Cell) {
            if(holder.thumbBound) {
                thumbnails.clear(holder.image)
                holder.remoteRow?.let { holder.image.setImageDrawable(it.drawable()) }
            }
            holder.thumbBound=false
        }
        // Visibility checks run synchronously on the main thread during scrolling.
        private val visibleBounds = android.graphics.Rect()
        private fun presentationVisible(holder: Cell, row: Row) =
            !stopped && preferences==null && help==null && activeRow(holder,row) &&
                holder.group.parent===owner.list && holder.group.isAttachedToWindow && holder.group.isShown &&
                holder.group.getGlobalVisibleRect(visibleBounds) && !visibleBounds.isEmpty

        private fun unbindLocal(holder:Cell) {
            if(holder.localThumbBound) thumbnails.clear(holder.image)
            // Keep an already rendered raster for the pane's static preview.
            holder.localThumbBound=false
        }
        private fun updateLocal(holder:Cell) {
            val row=holder.metadataRow ?: return
            if(row.remote!=null)return
            val entry=row.entry?.takeIf { direct && it.reader==Mode.Local && it.document==null && !it.directory }
            if(entry==null && row.app==null)return
            // App identity is not a media preview. Keep the same visible-row ownership,
            // but never hide installed application icons with the file thumbnail setting.
            val visible=(row.app!=null || showThumbnails) && presentationVisible(holder,row)
            if(!visible) { unbindLocal(holder);return }
            if(!holder.localThumbBound) {
                holder.localThumbBound=true
                thumbnails.bind(holder.image,entry,row.app)
            }
        }
        private fun updateRemote(holder:Cell) {
            val row=holder.remoteRow ?: return
            val visible=showThumbnails && showRemoteThumbnails && presentationVisible(holder,row)
            if(!visible) { unbindRemote(holder);return }
            if(!holder.thumbBound) { holder.thumbBound=true;thumbnails.bind(holder.image,remote=row.remote) }
        }
        fun visibleFolderCounts(list: RecyclerView) {
            for(i in 0 until list.childCount)(list.getChildViewHolder(list.getChildAt(i)) as? Cell)?.let(::updateCount)
        }
        fun remoteVisible(list:RecyclerView) {
            for(i in 0 until list.childCount)(list.getChildViewHolder(list.getChildAt(i)) as? Cell)?.let { updateRemote(it); updateLocal(it); updateCount(it) }
        }
        fun stopRemote(list:RecyclerView) {
            for(i in 0 until list.childCount)(list.getChildViewHolder(list.getChildAt(i)) as? Cell)?.let(::unbindRemote)
            stopCounts(list)
        }
        fun stopPresentation(list:RecyclerView) {
            for(i in 0 until list.childCount)(list.getChildViewHolder(list.getChildAt(i)) as? Cell)?.let {
                unbindRemote(it);unbindLocal(it)
            }
            stopCounts(list)
        }
        override fun onViewAttachedToWindow(holder:Cell) { owner.scheduleFolderCounts(); holder.group.post { updateRemote(holder); updateLocal(holder); updateCount(holder) } }
        override fun onViewDetachedFromWindow(holder:Cell) { unbindRemote(holder);unbindLocal(holder);clearCount(holder) }
        override fun onViewRecycled(holder: Cell) { thumbnails.clear(holder.image);holder.thumbBound=false;holder.localThumbBound=false;holder.remoteRow=null;clearCount(holder);holder.metadataRow=null }
        override fun getItemCount() = data.size
        override fun onCreateViewHolder(parent: ViewGroup, type: Int) = Cell(RowTouchLayout()).also { holder ->
            holder.group.addOnLayoutChangeListener { _,left,_,right,_,oldLeft,_,oldRight,_ ->
                if(right-left!=oldRight-oldLeft)holder.metadataRow?.let { trailing(holder,it,right-left) }
            }
        }
        override fun onBindViewHolder(holder: Cell, i: Int, payloads: MutableList<Any>) {
            val row=data.getOrNull(i)
            // RecyclerView may drop payloads for detached holders, merge
            // them with a real update or recycle a previous row. Keep only
            // the exact already bound immutable row and actual position.
            // Its remote version and folder receipt are part of that row.
            if(payloads.isNotEmpty() && payloads.all { it===selectionPayload } &&
                row!=null && holder.bindingAdapterPosition==i && holder.metadataRow===row &&
                holder.remoteRow===(if(row.remote!=null)row else null)) {
                bindSelected(holder,row)
            } else onBindViewHolder(holder,i)
        }
        override fun onBindViewHolder(holder: Cell, i: Int) = with(holder) {
            val r = data[i]
            name.text = r.name
            bar.isVisible = maximum > 0
            if (maximum > 0) bar.share = r.bytes.coerceAtLeast(0).toFloat()/maximum
            clearCount(holder);metadataRow=r
            showSecondary(holder,secondary(r))
            info.contentDescription=if(r.partial&&r.info.isNotBlank()) "${knownSize(r)}, ${r.info}" else null
            trailing(holder,r,owner.screen.width)
            if(owner.localCountRoute && r.entry?.directory==true && r.bytes<0 && r.entry.localReceipt!=null)
                owner.scheduleFolderCounts()
            thumbnails.clear(image);thumbBound=false;localThumbBound=false;remoteRow=r.takeIf { it.remote!=null }
            image.setImageDrawable(r.drawable())
            if(r.remote!=null) holder.group.post { updateRemote(holder) }
            else if (r.app!=null || (showThumbnails && r.entry?.let { direct && it.reader==Mode.Local && it.document==null && !it.directory }==true))
                holder.group.post { updateLocal(holder) }
            bindSelected(holder,r)
            group.tap {
                if (!activeRow(holder,r)) return@tap
                if (owner.selection.size > 0) {
                    val pane = owner.boundPane ?: return@tap
                    val key = r.selectionKey() ?: return@tap
                    if (owner.selection.toggle(pane,key,r) != null) {
                        bindSelected(holder,r)
                        owner.updateSelection()
                    }
                    return@tap
                }
                val e = r.entry
                when {
                    r.discarded != null -> if (r.folder) enterTrash(r.discarded) else openTrash(r.discarded)
                    r.remote?.trashed == true -> documentActions(r.remote,group)
                    r.remote?.partition?.mounted == false -> documentActions(r.remote,group)
                    r.remote != null -> if (r.remote.directory) browse(requireNotNull(current.device).enter(r.remote))
                        else if (!Preview.document(this@MainActivity,r.remote.uri,r.remote.name,r.remote.mime)) openDocument(r.remote)
                    r.app != null -> settings(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,r.app.id)
                    e == null -> Unit
                    current.archive != null -> openMember(e)
                    e.directory -> navigate(e.file)
                    e.document != null -> if (!Preview.document(this@MainActivity,e.document,e.file.name,Preview.mime(e.file))) openGranted(e)
                    Archives.supports(e.file) && e.reader == Mode.Local && current.mode == Mode.Local -> enterArchive(ArchiveLocation(ArchiveSource(e.file.path)))
                    else -> open(e.file,mode=e.reader)
                }
            }
            group.setOnLongClickListener { contextAction(holder,r) }
        }
    }

    private fun showSearch(open: Boolean, focus: Boolean = true) {
        browser.searchOpen = open
        browser.renderHeader()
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

    private fun showPreferences() = showPage(false)
    private fun showDevices() = showPage(true)
    private fun showPage(devices: Boolean,forcePeerRefresh:Boolean=false) {
        dismissModal()
        if (preferences != null) return
        remember()
        browser.adapter.stopPresentation(browser.list)
        search.clearFocus()
        WindowInsetsControllerCompat(window,deck).hide(WindowInsetsCompat.Type.ime())
        deck.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO_HIDE_DESCENDANTS
        val page = Preferences(devices)
        preferences = page
        page.refresh(forcePeerRefresh)
        addContentView(page,ViewGroup.LayoutParams(-1,-1))
        page.requestApplyInsets()
        transitions.show(page,deck,Direction.FORWARD)
        syncBack()
    }

    private fun hidePreferences() {
        val page = preferences ?: return
        transitions.show(deck,page,Direction.BACK) { removePage(page) }
    }

    private fun removePage(page: Preferences) {
        preferences = null
        syncBack()
        (page.parent as? ViewGroup)?.removeView(page)
        deck.importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_AUTO
        browser.list.post { browser.adapter.remoteVisible(browser.list) }
        if (deck.expanded) refreshPeers()
    }

    private fun setAccess(mode: Mode, enabled: Boolean) {
        if (connecting != null) return
        fun update(active: Boolean) {
            connecting = null
            if (active) connected.add(mode) else connected.remove(mode)
            if (mode == Mode.Root) localRootEnabled = active
            preferences?.refresh()
            refreshLocations()
            for (i in panes.indices) if (panes[i].mode == mode || panes[i].androidFolder() != null) browsers[i].loadPane(panes[i],false)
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

    private inner class Preferences(val devices: Boolean) : LinearLayout(this@MainActivity) {
        private val body = line(true)
        private val advanced = mutableMapOf<Mode,NativeToggleRow>()
        private val permissions = mutableListOf<() -> Unit>()
        private var deviceAccessAnchor: View? = null
        private var connectionRequest: Any? = null
        fun beginConnectionRequest(): Any = Any().also { connectionRequest = it }
        fun ownsConnectionRequest(request: Any): Boolean = connectionRequest === request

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

        fun showPeers(result: Result<List<DevicePath>>) {
            body.removeAllViews()
            body.addView(peerRows(result) { device ->
                transitions.show(deck,this,Direction.BACK) {
                    removePage(this)
                    browse(device)
                }
            },-1,-2)
        }

        fun refresh(forcePeerRefresh:Boolean=false) {
            if (devices) {
                if (body.childCount == 0) body.addView(ProgressBar(context),-1,dp(40))
                return refreshPeers(forcePeerRefresh)
            }
            permissions.forEach { it() }
            for ((mode,row) in advanced) widgets.bindToggle(row,mode in connected,connecting == null)
        }

        init {
            orientation = VERTICAL
            isClickable = true
            accessibilityPaneTitle = if (devices) "Devices" else "Settings"
            background = ReverbDesign.windowBackdrop(colors)
            ViewCompat.setOnApplyWindowInsetsListener(this) { v,insets ->
                val b = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
                v.setPadding(b.left,b.top,b.right,b.bottom)
                insets
            }
            val bar = line()
            bar.setPaddingRelative(dp(12),0,dp(12),0)
            bar.control(glyph(Icon.ArrowBack,muted),"Back",::hidePreferences)
            bar.fill(widgets.text(accessibilityPaneTitle.toString(),heading=true).apply {
                gravity = Gravity.CENTER
                setPaddingRelative(0,0,dp(48),0)
            })
            addView(bar,-1,ReverbLibraryLayout.headerHeightPx(density))
            body.setPaddingRelative(dp(16),dp(8),dp(16),dp(20))
            val scroll = ScrollView(context).apply { addView(body,-1,-2) }
            fill(FilePullRefresh(context,colors,lifecycleScope,
                { this@Preferences.takeIf { preferences === it && modal == null && help == null } },
                { !scroll.canScrollVertically(-1) },{
                    refresh(forcePeerRefresh=true)
                    if (devices) peerLoad else null
                }).apply { addView(scroll,FrameLayout.LayoutParams(-1,-1)); attachIndicator() })

            if (!devices) buildSettings()
        }

        fun openDeviceAccess() {
            val row = deviceAccessAnchor ?: return
            if (preferences !== this || !row.isAttachedToWindow || !row.isShown) return
            // Returning from the explicit folder picker may restore a different scroll offset.
            // Bring the actual originating settings row into view, never anchor to its header.
            row.requestRectangleOnScreen(android.graphics.Rect(0,0,row.width,row.height),true)
            row.post { if (preferences === this && modal == null) deviceAccess(row,prompt=false) }
        }

        private fun buildSettings() {
            val browsing = section("Browsing")
            lateinit var files: NativeToggleRow
            files = browsing.append(widgets.toggle("Hidden files") { value ->
                hidden = value
                prefs.edit().putBoolean("showHidden",value).apply()
                widgets.bindToggle(files,value)
                reloadAll()
            })
            widgets.bindToggle(files,hidden)
            lateinit var previews: NativeToggleRow
            previews = browsing.append(widgets.toggle("Thumbnails") { value ->
                showThumbnails = value
                widgets.bindToggle(previews,value)
                prefs.edit().putBoolean("thumbnails",value).apply()
                thumbnails.invalidateMedia()
                browsers.forEach { if (it.boundPane?.apps != true) it.adapter.notifyDataSetChanged() }
            })
            widgets.bindToggle(previews,showThumbnails)
            lateinit var remotePreviews:NativeToggleRow
            remotePreviews=browsing.append(widgets.toggle("Remote thumbnails") { value ->
                showRemoteThumbnails=value
                widgets.bindToggle(remotePreviews,value)
                prefs.edit().putBoolean("remoteThumbnails",value).apply()
                browsers.forEach { it.adapter.stopRemote(it.list) }
                thumbnails.invalidateRemote()
            })
            widgets.bindToggle(remotePreviews,showRemoteThumbnails)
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
            lateinit var confirmDisk: NativeToggleRow
            confirmDisk = connections.append(widgets.toggle("Unlock to mount or unmount") { enabled ->
                val secure = getSystemService(android.app.KeyguardManager::class.java).isDeviceSecure
                if (enabled && !secure) toast("Set a screen lock first")
                prefs.edit().putBoolean("unlockDisks",enabled && secure).apply()
                widgets.bindToggle(confirmDisk,enabled && secure)
            })
            widgets.bindToggle(confirmDisk,prefs.getBoolean("unlockDisks",false))
            if (packageManager.resolveContentProvider("com.smallthingz.centeral.ipc",0)?.packageName == "com.smallthingz.centeral") {
                deviceAccessAnchor = connections.row("Device access",icon=glyph(Icon.Devices,muted)) {
                    deviceAccessAnchor?.let { deviceAccess(it) }
                }
            }
            lateinit var connectedApps: smallthingz.ui.components.NativeSettingsRow
            connectedApps = connections.row("Connected apps",icon=glyph(Icon.Devices,muted)) { approvals(connectedApps) }
        }
    }

    private inner class AndroidGrant(val owner:Browser,val pane:Pane,val folder:AndroidFolder) {
        lateinit var request:String
        var retired=false
    }
    private val androidGrantReceipts=NativeOneShotOwner<AndroidGrant>("android-folder")
    private val pendingAndroidGrant get()=androidGrantReceipts.pending?.owner
    private val androidGrantBinding=lazy {
        NativeOwnedActivityResult(activityResultRegistry,androidGrantReceipts,::finishAndroidGrant)
    }

    private fun ownsAndroidGrant(receipt:AndroidGrant):Boolean = !receipt.retired &&
        receipt.pane.folderGrantRoute==receipt.request && browsers.getOrNull(index)===receipt.owner &&
        panes.getOrNull(index)===receipt.pane && receipt.owner.boundPane===receipt.pane &&
        receipt.pane.androidFolder()==receipt.folder && !deck.expanded && preferences==null

    private fun launchAndroidGrant(owner:Browser,pane:Pane,folder:AndroidFolder) {
        if(pendingAndroidGrant!=null || !resumed || isFinishing || owner!==browser || pane!==current ||
            owner.boundPane!==pane || pane.androidFolder()!=folder || deck.expanded || preferences!=null)return
        val target=AndroidGrant(owner,pane,folder)
        val receipt=androidGrantReceipts.begin(target) ?: return
        target.request=receipt.key
        pane.folderGrantRoute=receipt.key
        // Save the exact route nonce in the existing pane checkpoint, before
        // exposing an external picker. A copied/reopened pane has no nonce.
        save()
        try {
            if(!androidGrantBinding.value.bind(receipt,ActivityResultContracts.StartActivityForResult()){folder.picker()}) {
                androidGrantReceipts.take(receipt)
                retireAndroidGrant(target)
                toast("Folder chooser request is already active")
            }
        } catch(e:RuntimeException) {
            androidGrantReceipts.take(receipt)
            retireAndroidGrant(target)
            toast("Cannot open folder chooser: "+scopedFailureDetail(e))
        }
    }

    private fun restoreAndroidGrant(state:Bundle?) {
        val request=state?.getString("request") ?: return
        val folder=current.androidFolder() ?: return
        if(state.getInt("pane",-1)!=index || current.folderGrantRoute!=request ||
            folder.id!=state.getString("folder") || folder.root!=state.getString("root") ||
            deck.expanded || preferences!=null || browser.boundPane!==current)return
        val target=AndroidGrant(browser,current,folder).also { it.request=request }
        val receipt=androidGrantReceipts.restore(request,target) ?: return
        try {
            if(!androidGrantBinding.value.bind(receipt,ActivityResultContracts.StartActivityForResult())) {
                androidGrantReceipts.take(receipt);retireAndroidGrant(target)
            }
        } catch(e:RuntimeException) {
            androidGrantReceipts.take(receipt);retireAndroidGrant(target)
            toast("Cannot restore folder chooser: "+scopedFailureDetail(e))
        }
    }

    private fun retireAndroidGrant(receipt:AndroidGrant) {
        receipt.retired=true
        if(receipt.pane.folderGrantRoute==receipt.request)receipt.pane.folderGrantRoute=null
        save()
    }

    private fun finishAndroidGrant(receipt:AndroidGrant,result:androidx.activity.result.ActivityResult) {
        // The shared registry owner has already consumed this exact receipt,
        // including cancellation and duplicate protection. Admit only our original SAF route.
        val owns=ownsAndroidGrant(receipt)
        retireAndroidGrant(receipt)
        if(result.resultCode!=RESULT_OK || !owns)return
        val data=result.data ?: run { toast("Folder chooser returned no folder");return }
        val tree=data.data ?: run { toast("Folder chooser returned no folder");return }
        if(data.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION==0){toast("Folder chooser returned no read access");return}
        if(!receipt.folder.covers(tree)){toast("Select the requested folder or its Android storage parent");return}
        lifecycleScope.launch {
            try {
                withContext(Dispatchers.IO) { receipt.folder.retain(contentResolver,tree) }
                reloadAll()
            } catch(e:CancellationException) { throw e }
            catch(e:Exception) { toast("Grant folder access: "+scopedFailureDetail(e)) }
        }
    }

    private var viewerOpen=false
    private val viewerResult=registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        viewerOpen=false
        if(result.resultCode==RESULT_OK){ recent.clear();expireSizes();refreshAfterOperation() }
    }
    internal fun showViewer(request:Intent) {
        if(viewerOpen || !resumed || isFinishing)return
        viewerOpen=true
        try { viewerResult.launch(request) }
        catch(e:RuntimeException){viewerOpen=false;toast("Cannot open document")}
    }

    private fun openGranted(entry: Entry) {
        val intent = Intent(Intent.ACTION_VIEW).setDataAndType(entry.document,Preview.mime(entry.file))
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        runCatching { startActivity(intent) }.onFailure { toast("No viewer available") }
    }

    private fun folderOptions(folder: AndroidFolder, anchor: View) {
        val owner=browser;val pane=current
        fun live()=owner===browser && pane===current && owner.boundPane===pane && pane.androidFolder()==folder && !deck.expanded
        if(!live())return
        choose(listOf(
            Action(Icon.Folder,"Open in Files") {
                if(live())
                    runCatching { startActivity(folder.filesIntent()) }.onFailure { toast("Cannot open Files: "+scopedFailureDetail(it)) }
            },
            Action(Icon.GppMaybe,"Grant folder access") {
                launchAndroidGrant(owner,pane,folder)
            },
            Action(Icon.Devices,"Shizuku") { if(live()) { if (Mode.Shizuku in connected) reload() else setAccess(Mode.Shizuku,true) } },
            Action(Icon.GppMaybe,"Root") { if(live()) { if (Mode.Root in connected) reload() else setAccess(Mode.Root,true) } }
        ),anchor)
    }

    private var emptyTrashLoad: Job? = null

    /** All volumes and top-level receipts, even when invoked in a nested Trash folder. */
    private fun requestEmptyTrash() {
        val owner = browser; val pane = current
        if (!pane.trash || !owner.selectionReady || deck.expanded) return
        dismissModal(); emptyTrashLoad?.cancel()
        emptyTrashLoad = lifecycleScope.launch {
            try {
                val snapshot = withContext(Dispatchers.IO) {
                    SharedTrash.displayed(this@MainActivity).filter { it.receipt != null }
                }
                if (browser !== owner || current !== pane || deck.expanded || !resumed || modal != null) return@launch
                if (snapshot.isEmpty()) return@launch toast("No available Trash items")
                val sheet = ReverbConfirmationSheet(deck,environment.theme,"Empty entire Trash?",
                    "${snapshot.size} available items across Trash. Unavailable entries are retained.","Cancel","Empty Trash",true,
                    ::dismissModal,{
                        dismissModal()
                        if (browser === owner && current === pane && !deck.expanded) queueLocal("Empty Trash",{ SharedTrash.emptyChecked(snapshot) }) {
                            val stillOpen = browsers.indexOf(owner)
                            if (stillOpen >= 0 && panes.getOrNull(stillOpen) === pane && pane.trashPath != null)
                                panes[stillOpen] = Pane(home,trash=true)
                        }
                    })
                modal = sheet; sheet.show()
            } catch (e: Exception) { if(e !is CancellationException) toast(e.message ?: "Cannot read Trash") }
        }
    }

    private fun tools() {
        val items = mutableListOf<Action>()
        val folder = current.androidFolder()
        if (folder != null) {
            val owner=browser;val pane=current;val anchor=owner.title
            items += Action(Icon.GppMaybe,"Folder access") {
                if(owner===browser && pane===current && owner.boundPane===pane)folderOptions(folder,anchor)
            }
        }
        if (folder == null && !current.trash && !current.apps && current.mode == Mode.Local && current.archive == null) {
            val device = current.device
            val owner = browser
            clipboard?.let { clips -> owner.pasteTarget(clips)?.let { target ->
                val name = if (clips.size == 1) clips.first().name else "${clips.size} items"
                items += Action(if (policyFor(clips).allMove) Icon.ContentCut else Icon.ContentCopy,"Paste $name") {
                    pasteFrom(owner,clips,target)
                }
            } }
            if (owner.createTarget() != null) items += Action(Icon.Add,"New") { create(owner) }
            if (device == null) items += Action(Icon.GraphicEq,if (current.analysis) "File view" else "Scan sizes") { scan() }
        }
        if (!browser.searchAction.isVisible) items += Action(Icon.FormatListBulleted,"Search") { showSearch(true) }
        if (clipboard != null) items += Action(Icon.Close,"Clear clipboard") { clipboard = null }
        if (current.trash && browser.selectionReady) items += Action(Icon.Delete,"Empty Trash",::requestEmptyTrash)
        if (!current.trash && !current.apps) {
            items += Action(Icon.FormatListBulleted,"Sort") {
                choose(listOf("Name","Size","Modified").take(if (current.device == null) 3 else 2).mapIndexed { n,s ->
                    Action(if (n == current.sort) Icon.Check else Icon.RadioButtonUnchecked,s) {
                        current.analysis = false
                        current.sort = n
                        reload()
                    }
                })
            }
        }
        if (operations.hasRecords && !browser.operationIndicator.isShown)
            items += Action(Icon.Save,"File operations") { showOperations(browser.moreAction) }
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
            Action(Icon.Folder,"Internal storage") { navigate(home,Mode.Local) }
        )
        if (Mode.Root in connected) options += Action(Icon.Folder,"Root") { navigate(File("/"),Mode.Root) }
        options += Action(Icon.Delete,"Trash") { panes[index] = Pane(home,trash=true); reload() }
        options += Action(Icon.Devices,"Devices",::showDevices)
        options += Action(Icon.Edit,"Go to path") {
            ask("Path",current.dir.path) { val file = File(it)
                val mode = when {
                    file.startsWith(home) -> Mode.Local
                    Mode.Root in connected -> Mode.Root
                    Mode.Shizuku in connected -> Mode.Shizuku
                    else -> Mode.Local
                }
                if (file.isAbsolute) navigate(file,mode) else toast("Use an absolute path") }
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
        help?.updatePaneCount(panes.size)
    }

    private val locationsHost by lazy { FrameLayout(this) }
    private var rootListed: Boolean? = null

    private fun refreshLocations() {
        val root = Mode.Root in connected
        if (rootListed == root) return
        rootListed = root
        val locations = SettingsSection(this,colors,appearance.groupSurfaces.settingsGroup)
        fun icon(id: Int) = getDrawable(id)!!.mutate().apply { setTint(colors.primary) }
        fun open(path: File, mode: Mode = Mode.Local) {
            val i = panes.indexOfFirst { it.dir == path && it.mode == mode && !it.apps && !it.trash && !it.analysis && it.device == null && it.archive == null }
            if (i < 0) addPane(Pane(path,mode)) else switch(i)
        }
        locations.row("Internal storage",icon=icon(R.drawable.mdi_cellphone)) { open(home) }
        if (root) locations.row("Root",icon=icon(R.drawable.mdi_harddisk)) { open(File("/"),Mode.Root) }
        locations.row("Trash",icon=glyph(Icon.Delete,colors.primary)) {
            val i = panes.indexOfFirst { it.trash }
            if (i < 0) addPane(Pane(home,trash=true)) else { switch(i); reload() }
        }
        locationsHost.removeAllViews()
        locationsHost.addView(locations.view,-1,-2)
    }

    private val linkedHost by lazy { FrameLayout(this) }
    private val peerRequests by lazy { PeerRosterLoad<List<DevicePath>>(lifecycleScope) }
    private val peerLoad get()=peerRequests.job

    private fun refreshPeers(force:Boolean=false) {
        peerRequests.refresh(force,{ signal -> catalog.all(signal=signal) }) { result ->
            linkedHost.removeAllViews()
            linkedHost.addView(peerRows(result,::browse),-1,-2)
            preferences?.takeIf { it.devices }?.showPeers(result)
        }
    }

    private fun peerRows(result: Result<List<DevicePath>>, open: (DevicePath) -> Unit): View {
        val group = SettingsSection(this,colors,appearance.groupSurfaces.settingsGroup)
        val peers = result.getOrNull()
        when {
            result.exceptionOrNull() is SecurityException ->
                group.row("Connect MySync",icon=glyph(Icon.Devices,colors.primary)) { requestCenteral() }
            peers == null -> group.row(result.exceptionOrNull()?.message ?: "MySync unavailable",icon=glyph(Icon.RestartAlt,muted),onClick={refreshPeers(force=true)})
            peers.isEmpty() -> group.row("No linked devices",icon=glyph(Icon.Devices,muted),onClick={refreshPeers(force=true)})
            else -> for (device in peers) {
                val name = device.current.name
                val icon = getDrawable(peerIcon(name))!!.mutate().apply { setTint(colors.primary) }
                group.row(name,icon=icon) { open(device) }
            }
        }
        return group.view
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
                Action(Icon.Devices,"Devices",::showDevices),
                Action(Icon.Info,"How to use") { guide() },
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
        content.addView(widgets.sectionLabel("Linked devices"))
        content.addView(linkedHost,-1,-2)
        refreshLocations()
        val scroll = object : ScrollView(this) {
            override fun getTopFadingEdgeStrength() = 0f
        }.apply {
            isVerticalFadingEdgeEnabled = true
            setFadingEdgeLength(dp(38))
            isVerticalScrollBarEnabled = false
            setPadding(dp(16),0,dp(16),0)
            addView(content)
        }
        column.fill(FilePullRefresh(this,colors,lifecycleScope,
            { deck.overview.takeIf { deck.expanded && preferences == null && help == null && modal == null } },
            { !scroll.canScrollVertically(-1) },{
                expireSizes()
                thumbnails.invalidate()
                refreshLinkedCache()
                val disk = storage.refresh()
                refreshLocations()
                refreshPeers(force=true)
                val jobs = listOfNotNull(disk,peerLoad).filter { it.isActive }
                if (jobs.isEmpty()) null else lifecycleScope.launch { jobs.joinAll() }
            }).apply { addView(scroll,FrameLayout.LayoutParams(-1,-1)); attachIndicator() })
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

    private fun choose(options: List<Action>, anchor: View = browser.moreAction,
                       origin: NativeMenuOrigin? = null) {
        chooseNative(options.map { (icon,name,action) ->
            val role = if (icon == Icon.Delete) NativeMenuActionRole.DESTRUCTIVE else NativeMenuActionRole.MUTED_ICON
            NativeMenuAction(name,icon,role,onClick=action)
        },MenuIcons,anchor,origin)
    }

    private fun <I> chooseNative(options: List<NativeMenuAction<I>>, icons: smallthingz.ui.components.NativeMenuIcons<I>,
                                 anchor: View, origin: NativeMenuOrigin? = null) {
        if (!anchor.isShown || !anchor.isAttachedToWindow ||
                !anchor.getGlobalVisibleRect(android.graphics.Rect())) return
        dismissModal()
        val theme = environment.theme
        lateinit var menu: NativePopupMenu<I>
        menu = NativePopupMenu(anchor,theme.density,appearance.typography,theme.fontResolver,colors,
            NativeVerticalScrollState(),AndroidUiFrameClock(Choreographer.getInstance()),lifecycleScope,
            icons,appearance.modals.anchoredPanel,{ menu.expanded(false) },{
                if (modal === menu) dismissModal()
            })
        modal = menu
        menu.setOrigin(origin)
        menu.bindActions(options.map { action -> action.copy(onClick={ if (modal===menu && menu.acceptAction()) action.onClick() }) })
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

    private fun password(file: File, admitted: () -> Boolean = { true }, displayed: LocalFileReceipt? = null) {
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
        val owner = browser
        val host = header.parent as FrameLayout
        owner.headerEditor = true
        owner.renderHeader()
        host.addView(editor)
        window.addFlags(WindowManager.LayoutParams.FLAG_SECURE)
        modal = AutoCloseable {
            field.text.clear()
            host.removeView(editor)
            window.clearFlags(WindowManager.LayoutParams.FLAG_SECURE)
            owner.headerEditor = false
            owner.renderHeader()
        }
        fun extract() {
            val key = field.text.toString()
            dismissModal()
            if (admitted()) write { Archives.extract(file,key,displayed) } else toast("Selection changed")
        }
        editor.control(glyph(Icon.Close,muted),"Cancel",::dismissModal)
        editor.fill(field)
        editor.control(glyph(Icon.Check,ink),"Extract",::extract)
        field.setOnEditorActionListener { _,_,_ -> extract(); true }
        field.requestFocus()
        WindowInsetsControllerCompat(window,field).show(WindowInsetsCompat.Type.ime())
    }
    private fun create(owner: Browser = browser) {
        val p = owner.boundPane ?: return
        val target = owner.createTarget() ?: return
        val token = owner.cancel
        val receipt = owner.localCreateReceipt
        fun currentTarget() = owner === browser && p === current && owner.cancel === token &&
            owner.createTarget() == target && !deck.expanded
        fun createObject(name: String,directory: Boolean) {
            if (!currentTarget()) return toast("Destination changed")
            if (lastCreateDirectory != directory) {
                lastCreateDirectory=directory
                if(prefs.getBoolean("createDirectory",true)!=directory)
                    prefs.edit().putBoolean("createDirectory",directory).apply()
            }
                when (target) {
                    is File -> {
                        val exact = requireNotNull(receipt)
                        queueLocal("Create $name") {
                            val observed = LocalFileReceipt.read(target)
                            check(observed?.key == exact.key && observed.directory && target.canonicalFile == target.absoluteFile) { "Destination changed: ${target.path}" }
                            FileOps.create(target,name,directory)
                        }
                    }
                    is Uri -> write {
                        val doc = remote.stat(target)
                        check(doc.directory && doc.flags and Doc.FLAG_DIR_SUPPORTS_CREATE != 0) { "Destination changed" }
                        remote.create(target,name,directory)
                    }
                    else -> error("Destination unavailable")
                }
        }
        if (!currentTarget()) return
        dismissModal()
        val initial=lastCreateDirectory ?: prefs.getBoolean("createDirectory",true)
        lateinit var sheet:CreateObjectSheet
        sheet=CreateObjectSheet(deck,environment,initial,{if(modal===sheet)dismissModal()}) { name,directory ->
            if(modal===sheet) {
                dismissModal()
                createObject(name,directory)
            }
        }
        modal=sheet;sheet.show()
    }
    private fun browse(device: DevicePath) {
        if (deck.expanded) {
            val existing = panes.indexOfFirst { it.device == device }
            if (existing < 0) addPane(Pane(home,device=device)) else switch(existing)
        } else {
            panes[index] = Pane(home,device=device)
            reload()
        }
    }

    private fun pasteOne(clip: Clip, target: Any) {
        clip.receipt?.let { check(clip.source is File && LocalFileReceipt.read(clip.source) == it) { "Copied source changed" } }
        val trash = clip.source as? TrashItem
        if (trash != null && clip.move) {
            require(target is File) { "Choose a local folder for Trash Move" }
            SharedTrash.moveChecked(trash,target)
            return
        }
        val item = clip.source as? ArchiveLocation
        val extracted = item?.source?.tree(archiveCache)?.materialize(item.folder,archiveCache)
        val source = extracted ?: trash?.let(SharedTrash::readable) ?: clip.source
        try {
            if (source is File && target is File) FileOps.paste(source,target,clip.move)
            else remote.paste(source,target,clip.move)
        } finally { extracted?.parentFile?.deleteRecursively() }
    }

    private fun queueExactLocalPaste(clips: List<Clip>, admission: PasteAdmission) {
        val destination = admission.target as File
        val exact = requireNotNull(admission.localReceipt)
        val moving = policyFor(clips).anyMove
        if (moving && !queuedMoveClipboards.add(clips)) return
        val verb = if (policyFor(clips).allMove) "Move" else "Copy"
        val label = "$verb ${if (clips.size == 1) clips.first().name else "${clips.size} items"}"
        val batch = PasteBatch(clips,verb)
        fun release() {
            queuedMoveClipboards.remove(clips)
        }
        val queued = writing
        operations.enqueue(label,{
            batch.run { clip ->
                val observed = LocalFileReceipt.read(destination)
                // A preceding legitimate task can change directory mtime
                // or contents; only the original directory identity matters.
                check(observed?.key == exact.key && observed.directory &&
                    destination.canonicalFile == destination.absoluteFile) { "Destination changed: ${destination.path}" }
                val original = clip.source as File
                check(LocalFileReceipt.read(original) == clip.receipt) { "Copied source changed: ${original.path}" }
                FileOps.paste(original,destination,clip.move)
            }
        },settled={
            release()
            settlePaste(clips,batch,moving)
        },cancelled={ release() })
        if (queued) toast("Queued: $label")
        drainOperations()
    }

    private fun settlePaste(clips: List<Clip>, batch: PasteBatch<Clip>, moving: Boolean) {
        if (clipboard !== clips) return
        val remaining = batch.remaining(moving)
        if (remaining !== clips) clipboard = remaining
    }

    private fun paste(clips: List<Clip>, target: Any) {
        val policy = policyFor(clips)
        val batch = PasteBatch(clips,if (policy.allMove) "Moved" else "Copied")
        write({ batch.run { pasteOne(it,target) } },{},{
            settlePaste(clips,batch,policy.anyMove)
        })
    }

    private val centeralAccess = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        refreshPeers(force=true)
        preferences?.takeUnless { it.devices }?.openDeviceAccess()
    }

    private fun requestCenteral() {
        val target = packageManager.getLaunchIntentForPackage("com.smallthingz.centeral")
        if (target == null) { toast("Install MySync"); return }
        runCatching { centeralAccess.launch(target) }.onFailure { toast("Cannot open MySync") }
    }

    private var pendingShare:SafShareSelection?=null
    private val shareRegistry by lazy { SafShareRegistry(this) }
    private val folderAccess = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val pending=pendingShare.also{pendingShare=null} ?: return@registerForActivityResult
        val selected=result.data ?: return@registerForActivityResult
        val tree=selected.data ?: return@registerForActivityResult
        if(result.resultCode!=RESULT_OK)return@registerForActivityResult
        lifecycleScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    exactLinkedIdentity(pending.owner,inspectLinkedIdentity(this@MainActivity))
                    val root=android.provider.DocumentsContract.buildDocumentUriUsingTree(tree,
                        android.provider.DocumentsContract.getTreeDocumentId(tree))
                    val label=RemoteFiles(contentResolver).stat(root).name
                    shareRegistry.add(pending.owner,tree,label,pending.writable,selected.flags)
                }
                preferences?.openDeviceAccess()
            }catch(e:CancellationException){throw e}
            catch(e:Exception){toast(e.message?:"Cannot share folder")}
        }
    }

    private fun deviceAccess(anchor: View, prompt: Boolean = true) {
        val page = preferences ?: return
        fun rowVisible() = preferences === page && resumed && !transitions.isOutgoing(page) && anchor.isAttachedToWindow &&
            anchor.isShown && anchor.getGlobalVisibleRect(android.graphics.Rect()) && modal == null
        if (!rowVisible()) return
        val request = page.beginConnectionRequest()
        fun visible() = rowVisible() && page.ownsConnectionRequest(request)
        lifecycleScope.launch {
            val loaded=try { withContext(Dispatchers.IO) {
                val owner=inspectLinkedIdentity(this@MainActivity)
                owner to shareRegistry.list(owner)
            }}catch(e:CancellationException){throw e}
            catch(e:Exception){if(visible()){if(prompt)requestCenteral()else toast(e.message?:"MySync unavailable")};return@launch}
            if(!visible())return@launch
            val (owner,shares)=loaded
            fun request(write:Boolean){
                if(pendingShare!=null)return
                pendingShare=SafShareSelection(owner,write)
                val flags=Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION or
                    if(write)Intent.FLAG_GRANT_WRITE_URI_PERMISSION else 0
                runCatching{folderAccess.launch(Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(flags))}
                    .onFailure{pendingShare=null;toast("Cannot open folder chooser")}
            }
            val actions=mutableListOf(
                Action(Icon.Visibility,"Read only"){request(false)},
                Action(Icon.Edit,"Read and write"){request(true)})
            for(item in shares)actions+=Action(Icon.Close,item.label){
                dismissModal()
                val sheet=ReverbConfirmationSheet(deck,environment.theme,"Revoke access?",item.label,"Cancel","Revoke",true,
                    ::dismissModal,{
                        dismissModal()
                        lifecycleScope.launch{
                            try { withContext(Dispatchers.IO){
                                exactLinkedIdentity(owner,inspectLinkedIdentity(this@MainActivity))
                                shareRegistry.remove(owner,item)
                            };if(visible())deviceAccess(anchor,prompt=false)}
                            catch(e:CancellationException){throw e}
                            catch(e:Exception){if(visible())toast(e.message?:"Cannot revoke folder access")}
                        }
                    })
                modal=sheet;sheet.show()
            }
            choose(actions,anchor)
        }
    }

    private fun approvals(anchor: View) {
        val owner = preferences ?: return
        fun rowVisible() = preferences === owner && resumed && !transitions.isOutgoing(owner) &&
            anchor.isAttachedToWindow && anchor.isShown && anchor.getGlobalVisibleRect(android.graphics.Rect()) && modal == null
        if (!rowVisible()) return
        val request = owner.beginConnectionRequest()
        fun visible() = rowVisible() && owner.ownsConnectionRequest(request)
        lifecycleScope.launch {
            val clients = try {
                withContext(Dispatchers.IO) {
                    McpProviderService.approvedClients(this@MainActivity,MyFmProvider::class.java)
                        .map { approvedAppPresentation(this@MainActivity,it) }
                }
            } catch (e: CancellationException) { throw e }
            catch (e: Exception) {
                if (visible()) toast("Cannot read connected apps: ${e.message ?: e.javaClass.simpleName}")
                return@launch
            }
            if (!visible()) return@launch
            if (clients.isEmpty()) return@launch toast("No connected apps")
            chooseNative(clients.map { presentation ->
                val client = presentation.approval
                NativeMenuAction(presentation.label,presentation.icon,ownerKey=client.installationKey) {
                    dismissModal()
                    if (visible()) {
                        val scopes = client.scopeNames.joinToString("\n",transform=::recordedMcpScopeLabel)
                        val sheet = ReverbConfirmationSheet(deck,environment.theme,"Access for ${client.packageName}",
                            "Recorded permissions:\n$scopes","Close","Disconnect",true,::dismissModal,{
                                dismissModal()
                                lifecycleScope.launch {
                                    try {
                                        withContext(Dispatchers.IO) {
                                            McpProviderService.revokeClient(this@MainActivity,MyFmProvider::class.java,client.installationKey)
                                        }
                                        // Reload only the same still-visible settings owner after persistence succeeds.
                                        if (visible()) approvals(anchor)
                                    } catch (e: CancellationException) { throw e }
                                    catch (e: Exception) {
                                        if (visible()) toast("Cannot disconnect ${client.packageName}: ${e.message ?: e.javaClass.simpleName}")
                                    }
                                }
                            })
                        modal = sheet
                        sheet.show()
                    }
                }
            },ApprovedAppMenuIcons,anchor)
        }
    }

    private fun openDocument(doc: RemoteEntry) {
        val intent = Intent(Intent.ACTION_VIEW).setDataAndType(doc.uri,doc.mime)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        runCatching { startActivity(intent) }.onFailure { toast("Cannot open file") }
    }

    // Only Android handles the screen credential. A recreated activity drops the pending action.
    private var pendingDisk: Pair<Pane,RemoteEntry>? = null
    private val unlockDisk = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { result ->
        val (pane,doc) = pendingDisk ?: return@registerForActivityResult
        pendingDisk = null
        if (result.resultCode == RESULT_OK && current === pane && !deck.expanded && !writing)
            applyPartitionChange(doc)
    }

    @Suppress("DEPRECATION")
    private fun changePartition(doc: RemoteEntry) {
        if (!prefs.getBoolean("unlockDisks",false)) return applyPartitionChange(doc)
        if (pendingDisk != null || writing) return
        val action = if (doc.partition?.mounted == true) "Unmount" else "Mount"
        val intent = getSystemService(android.app.KeyguardManager::class.java)
            .createConfirmDeviceCredentialIntent("$action ${doc.name}",current.device?.current?.name)
            ?: return toast("Set a screen lock first")
        pendingDisk = current to doc
        try { unlockDisk.launch(intent) }
        catch (_: android.content.ActivityNotFoundException) { pendingDisk = null; toast("Screen lock unavailable") }
    }

    private fun applyPartitionChange(doc: RemoteEntry) {
        val source = current
        val device = requireNotNull(source.device)
        var mounted: RemoteEntry? = null
        write({
            mounted = remote.changePartition(Centeral(this).bind(doc.uri),device,doc)
        }) {
            val target = mounted
            if (target != null && current === source && !deck.expanded)
                panes[index] = Pane(home,device=device.enter(target))
        }
    }

    private fun permanent(name: String, queue: Boolean = false, remove: () -> Unit) = Action(Icon.Delete,"Delete permanently") {
        dismissModal()
        val sheet = ReverbConfirmationSheet(deck,environment.theme,"Delete permanently?",name,"Cancel","Delete",true,
            ::dismissModal,{ dismissModal(); if (queue) queueLocal("Delete $name",remove) else write(remove) })
        modal = sheet
        sheet.show()
    }

    private fun enterTrash(item: TrashItem, separate: Boolean = false) {
        val next = Pane(item.file,trash=true,trashPath=TrashPath(item.volume,item.id,item.relative,item.rootOriginal.name))
        if (separate) addPane(next) else { remember(); panes[index] = next; reload() }
    }

    private fun permanentGroup(title: String, message: String, caption: String = "Delete", remove: () -> Unit) = Action(Icon.Delete,caption) {
        dismissModal()
        val sheet = ReverbConfirmationSheet(deck,environment.theme,title,message,"Cancel",caption,true,
            ::dismissModal,{ dismissModal(); remove() })
        modal = sheet
        sheet.show()
    }

    private fun openTrash(item: TrashItem, external: Boolean = false, admitted: () -> Boolean = { true }) {
        val pane = current
        lifecycleScope.launch {
            try {
                val file = withContext(Dispatchers.IO) { SharedTrash.readable(item) }
                if (current === pane && !deck.expanded && resumed && admitted()) {
                    if (external) Preview.external(this@MainActivity,file) else Preview.open(this@MainActivity,file)
                }
            } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Trash item changed") }
        }
    }
    private fun trashActions(item: TrashItem, anchor: View) {
        if (item.receipt == null) return toast("Trash item unavailable; refresh")
        val actions = mutableListOf(
            Action(Icon.ContentCopy,"Copy") { clipboard = listOf(Clip(item,item.originalName,false)) },
            Action(Icon.ContentCut,"Move") { clipboard = listOf(Clip(item,item.originalName,true)) },
            Action(Icon.RestartAlt,"Restore") { queueLocal("Restore ${item.originalName}") { SharedTrash.restoreChecked(item) } },
            permanent(item.originalName,queue=true) { SharedTrash.deleteChecked(item) })
        if (item.file.isDirectory) actions += Action(Icon.Add,"Open in new pane") { enterTrash(item,true) }
        else actions += Action(Icon.Share,"Open with") { openTrash(item,true) }
        choose(actions,anchor)
    }

    private fun trashRequest(op: String, doc: RemoteEntry) {
        val id = android.provider.DocumentsContract.getDocumentId(doc.uri)
        check(Centeral(this).bind(doc.uri).change(op,id).optBoolean("ok")) { "Trash unavailable" }
    }

    private fun changeTrash(op: String, doc: RemoteEntry) = write { trashRequest(op,doc) }

    private fun documentActions(doc: RemoteEntry, anchor: View) {
        val device = requireNotNull(current.device)
        if (doc.trashed) {
            choose(listOf(Action(Icon.RestartAlt,"Restore") { changeTrash("restore",doc) },
                permanent(doc.name) { trashRequest("delete",doc) }),anchor)
            return
        }
        if (doc.bin) {
            choose(listOf(Action(Icon.Add,"Open in new pane") { addPane(Pane(home,device=device.enter(doc))) }),anchor)
            return
        }
        val disk = doc.partition
        if (disk != null && !disk.mounted) {
            choose(listOf(Action(Icon.Add,"Mount") { changePartition(doc) }),anchor)
            return
        }
        val actions = mutableListOf(Action(Icon.ContentCopy,"Copy") { clipboard = listOf(Clip(doc.uri,doc.name,false)) })
        if (disk?.canUnmount == true) actions += Action(Icon.Close,"Unmount") { changePartition(doc) }
        if (doc.flags and Doc.FLAG_SUPPORTS_DELETE != 0) {
            actions += Action(Icon.ContentCut,"Move") { clipboard = listOf(Clip(doc.uri,doc.name,true)) }
            if (doc.trashable) actions += Action(Icon.Delete,"Move to Trash") { changeTrash("trash",doc) }
            actions += permanent(doc.name) { remote.delete(doc.uri) }
        }
        if (doc.flags and Doc.FLAG_SUPPORTS_RENAME != 0)
            actions += Action(Icon.Edit,"Rename") {
                ask("Rename",doc.name) { write { remote.rename(device.current.uri,doc.uri,it) } }
            }
        if (doc.directory) actions += Action(Icon.Add,"Open in new pane") { addPane(Pane(home,device=device.enter(doc))) }
        else actions += Action(Icon.Share,"Open with") { openDocument(doc) }
        choose(actions,anchor)
    }

    private val archiveCache by lazy { File(cacheDir,"archives") }

    private fun enterArchive(location: ArchiveLocation, separate: Boolean = false) {
        remember()
        val next = Pane(current.dir,sort=current.sort,archive=location,previous=current.copy())
        if (separate) addPane(next) else {
            panes[index] = next
            reload()
        }
    }

    private fun openMember(entry: Entry, external: Boolean = false, separate: Boolean = false) {
        val pane = current
        val source = requireNotNull(pane.archive).source
        val path = entry.file.path
        if (entry.directory) return enterArchive(ArchiveLocation(source,path),separate)
        if (!external && Archives.supports(entry.file)) {
            if (source.depth >= 8) return toast("Too many nested archives")
            return enterArchive(ArchiveLocation(ArchiveSource(path,source)),separate)
        }
        val owner = browser
        lifecycleScope.launch {
            owner.beginTask()
            try {
                val file = withContext(Dispatchers.IO) { source.tree(archiveCache).materialize(path,archiveCache) }
                if (current === pane && resumed && !deck.expanded) {
                    if (external) Preview.external(this@MainActivity,file) else Preview.open(this@MainActivity,file)
                }
            } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Cannot open") }
            finally { owner.endTask() }
        }
    }

    private fun memberActions(entry: Entry, anchor: View) {
        val item = ArchiveLocation(requireNotNull(current.archive).source,entry.file.path)
        val options = mutableListOf(Action(Icon.ContentCopy,"Copy") { clipboard = listOf(Clip(item,entry.file.name,false)) })
        if (entry.directory || Archives.supports(entry.file))
            options += Action(Icon.Add,"Open in new pane") { openMember(entry,separate=true) }
        if (!entry.directory) options += Action(Icon.Share,"Open with") { openMember(entry,external=true) }
        choose(options,anchor)
    }

    private fun open(file: File, external: Boolean = false, mode: Mode = current.mode) {
        val pane=current
        lifecycleScope.launch {
            try {
                val source = withContext(Dispatchers.IO) { access.readable(file,mode) }
                if(current !== pane || !resumed || deck.expanded)return@launch
                if (external) Preview.external(this@MainActivity,source) else Preview.open(this@MainActivity,source,mode==Mode.Local && pane.mode==Mode.Local)
            } catch (e: Exception) { if (e !is CancellationException) toast(e.message ?: "Cannot open") }
        }
    }
    private fun write(work: () -> Unit) = write(work,{})
    private fun write(work: () -> Unit, done: () -> Unit) = write(work,done,{})
    private fun write(work: () -> Unit, done: () -> Unit, settled: () -> Unit) {
        // Legacy remote or foreground-owned operations retain their existing immediate admission.
        if (writing) return toast("Operation in progress")
        operations.enqueue("File operation",work,done,settled)
        drainOperations()
    }

    private fun queueLocal(label: String, work: () -> Unit, done: () -> Unit) {
        val queued = writing
        operations.enqueue(label,work,done)
        if (queued) toast("Queued: $label")
        drainOperations()
    }
    private fun queueLocal(label: String, work: () -> Unit) = queueLocal(label,work,{})

    // Invalidation is still global for every settled mutation (including
    // partial/unknown, aliases and remote paths). Defer only rebuilding a
    // genuinely hidden pane; the original read immediately loses admission.
    private fun refreshOperationPane(i:Int) {
        val owner=browsers.getOrNull(i) ?: return
        val pane=panes.getOrNull(i) ?: return
        if(owner.operationReloadPending)owner.loadPane(pane,false)
    }

    private fun refreshVisiblePane(i:Int,resumeAdmission:Boolean=false) {
        val owner=browsers.getOrNull(i) ?: return
        val pane=panes.getOrNull(i) ?: return
        // A layout callback between stop and the next resume must not admit
        // a hidden read from an older scanner generation. The explicit
        // onResume pass already invalidated the shared scanner.
        val visibleReload = owner.resumeReloadPending || owner.linkedReloadPending
        if (owner.operationReloadPending || visibleReload && (!stopped || resumeAdmission))
            owner.loadPane(pane,false)
    }

    private fun Browser.retirePendingListing() {
        cancel.set(true)
        load?.cancel()
        adapter.stopPresentation(list)
        adapter.clearFolderCounts()
        selectionReady=false
        list.isEnabled=false
        canCreate=false
        localCreateReceipt=null
    }

    private fun refreshAfterOperation() {
        remember()
        save()
        for(i in panes.indices) {
            val owner=browsers[i]
            if(!owner.operationReloadPending) {
                owner.operationReloadPending=true
                owner.retirePendingListing()
            }
        }
        // Mark/retire every original before any new bind, so a synchronous
        // preview callback cannot make this settlement reload a pane twice.
        for(i in panes.indices)if(i==index || deck.paneVisible(i))refreshOperationPane(i)
    }

    private fun refreshOperationsPresentation() {
        val snapshot=operations.records()
        val active=snapshot.count{it.state==FileOperationQueue.State.RUNNING ||
            it.state==FileOperationQueue.State.QUEUED || it.state==FileOperationQueue.State.PAUSED}
        for(owner in browsers){
            (owner.operationIndicator as NativeToolbarContentAction).setDescription(
                if(active==0)"File operations" else "File operations, $active active")
            owner.updatePaste()
        }
        (modal as? OperationPanel)?.bind(snapshot)
    }

    private fun drainOperations() {
        refreshOperationsPresentation()
        if (operationDrain?.isActive == true) return
        operationDrain = lifecycleScope.launch {
            while (isActive && !isDestroyed) {
                val task = operations.startNext() ?: break
                refreshOperationsPresentation()
                val owner = browser
                owner.beginTask()
                var failure: String? = null
                var interrupted = false
                try {
                    withContext(Dispatchers.IO) { task.run() }
                    task.done()
                } catch (e: Exception) {
                    if (e.isOperationCancellation()) {
                        // A provider can cancel independently. Only cancellation
                        // of the owning activity should stop admitted successors.
                        interrupted = true
                        failure = "Interrupted"
                        currentCoroutineContext().ensureActive()
                    } else {
                        failure = e.message ?: e.javaClass.simpleName
                        toast("${task.label}: $failure")
                    }
                } finally {
                    try { task.settled() }
                    catch (e: Exception) { failure = failure ?: (e.message ?: e.javaClass.simpleName) }
                    operations.finish(task,failure,interrupted)
                    refreshOperationsPresentation()
                    owner.endTask()
                    recent.clear(); expireSizes()
                    if (!isDestroyed) refreshAfterOperation()
                }
            }
            // End of the eligible drain (including paused-only work): each
            // still-hidden generation is rebuilt once, not once per task.
            if(!isDestroyed)for(i in panes.indices)refreshOperationPane(i)
            refreshOperationsPresentation()
        }
    }

    private fun showOperations(anchor: View) {
        if (!anchor.isAttachedToWindow || !anchor.isShown || operations.records().isEmpty()) return
        dismissModal()
        lateinit var panel: OperationPanel
        panel=OperationPanel(anchor,environment,{ modal===panel && anchor.isShown && anchor.isAttachedToWindow },{ id,command ->
            if(modal===panel){
                val current=operations.record(id)
                when(command){
                    OperationPanel.Command.PAUSE -> if(current?.state==FileOperationQueue.State.QUEUED)operations.pause(id)
                    OperationPanel.Command.RESUME -> if(current?.state==FileOperationQueue.State.PAUSED){operations.resume(id);drainOperations()}
                    OperationPanel.Command.CANCEL -> if(current?.state in setOf(FileOperationQueue.State.QUEUED,FileOperationQueue.State.PAUSED)){
                        operations.cancel(id);drainOperations()
                    }
                }
                refreshOperationsPresentation()
            }
        },{
            if(modal===panel){modal=null;refreshOperationsPresentation()}
        })
        modal=panel
        panel.bind(operations.records())
        panel.show()
    }
    private fun scanDetails(message: String) {
        if(message.isBlank())return
        dismissModal()
        val sheet=ReverbInformationDetailsSheet(deck,environment.theme,"Scan details",message,"Close",::dismissModal)
        modal=sheet;sheet.show()
    }

    private fun actions(entry: Entry, anchor: View, diagnostic: String? = null) {
        val f = entry.file
        val options = mutableListOf<Action>()
        if(!diagnostic.isNullOrBlank())options+=Action(Icon.Info,"Scan details") { scanDetails(diagnostic) }
        if (current.mode == Mode.Local && entry.reader == Mode.Local && entry.document == null) {
            if (!entry.directory && f.extension.lowercase() in setOf("apk","apks","apkm","xapk"))
                options += Action(Icon.Add,"Install") { write { Archives.install(this,f) } }
            if (!entry.directory && Archives.supports(f)) {
                options += Action(Icon.Add,"Open in new pane") {
                    addPane(Pane(current.dir,archive=ArchiveLocation(ArchiveSource(f.path))))
                }
                options += Action(Icon.Folder,"Extract") { write { Archives.extract(f,null) } }
                options += Action(Icon.GppMaybe,"Extract with password") {
                    password(f)
                }
            }
            if (!entry.directory && Preview.mime(f)=="application/octet-stream")
                options += Action(Icon.Edit,"Edit as text") { Preview.document(this,android.net.Uri.fromFile(f),f.name,"text/plain",true) }
            options += Action(Icon.ContentCopy,"Copy") { clipboard = listOf(Clip(f,f.name,false,entry.localReceipt)) }
            options += Action(Icon.ContentCut,"Move") { clipboard = listOf(Clip(f,f.name,true,entry.localReceipt)) }
            options += Action(Icon.Edit,"Rename") { ask("Rename",f.name) { write { FileOps.rename(f,it) } } }
            options += Action(Icon.Save,"Compress") {
                choose(Archives.writers.map { format ->
                    Action(Icon.Save,format) { write { Archives.compress(f,format) } }
                },anchor)
            }
            if (entry.localReceipt != null) {
                options += Action(Icon.Delete,"Move to Trash") { queueLocal("Trash ${f.name}") { validateLocal(listOf(entry)); SharedTrash.trash(this,f) } }
                options += permanent(f.name,queue=true) { validateLocal(listOf(entry)); FileOps.delete(f) }
            }
        }
        if (entry.directory) options += Action(Icon.Add,"Open in new pane") { addPane(Pane(f,current.mode)) }
        else options += Action(Icon.Share,"Open with") { if (entry.document != null) openGranted(entry) else open(f,true,entry.reader) }
        choose(options,anchor)
    }
}
