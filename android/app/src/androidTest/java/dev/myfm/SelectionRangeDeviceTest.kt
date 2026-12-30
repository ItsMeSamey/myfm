package dev.myfm

import android.app.Activity
import android.content.Intent
import android.graphics.Rect
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import androidx.core.view.descendants
import androidx.recyclerview.widget.RecyclerView
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import app.smallthingz.trash.SharedTrash
import app.smallthingz.trash.TrashPath
import app.smallthingz.trash.TrashNative
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import java.util.zip.ZipFile

/** Only run against distinct explicitly isolated test application. */
@RunWith(AndroidJUnit4::class)
class SelectionRangeDeviceTest {
    private val runner=InstrumentationRegistry.getInstrumentation()
    private val app=runner.targetContext
    private lateinit var activeActivity: Activity
    private fun onlyFixture(){org.junit.Assume.assumeTrue("Owned fixture only",app.packageName=="dev.myfm.ownedselection")}
    private fun settle(){runner.waitForIdleSync();SystemClock.sleep(180)}
    private fun <T:Any> await(label:String,block:()->T?):T {
        val end=SystemClock.elapsedRealtime()+8000
        while(SystemClock.elapsedRealtime()<end){var found:T?=null;runner.runOnMainSync{found=block()};if(found!=null)return found!!;settle()}
        error("Owned fixture could not find $label")
    }
    private fun pane(file:File,trash:Boolean=false)=JSONObject().put("dir",file.path).put("mode","Local").put("apps",false).put("q","").put("scroll",0).put("sort",0).put("trash",trash)
    private fun launch(first:File,second:File,trash:Boolean=false):Activity = launchPanes(listOf(pane(first,trash),pane(second)))
    private fun launchPanes(panes:List<JSONObject>,nativeOpen:Boolean=false):Activity {
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).putBoolean("thumbnails",false)
            .putBoolean("remoteThumbnails",false).putString("panes",JSONArray(panes).toString()).putInt("index",0).commit()
        val activity=runner.startActivitySync(Intent().setClassName(app.packageName,"dev.myfm.MainActivity").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK))
        activeActivity=activity;settle();runner.runOnMainSync{activity.window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)}
        if(nativeOpen){
            // Cold-start onboarding/overview must be genuinely attached and focused before any
            // user gesture. Do not bypass card selection with deck.show(false).
            val preview=awaitVisibleStage(activity,"focused initial overview card"){
                if(!activity.hasWindowFocus()||!deck(activity).expanded) null else
                    deck(activity).overview.descendants.firstOrNull{it.contentDescription=="Preview 1"&&visible(it)}
            }
            val location=IntArray(2);val local=Rect()
            runner.runOnMainSync{check(preview.getLocalVisibleRect(local));preview.getLocationOnScreen(location)}
            touch(location[0]+local.exactCenterX(),location[1]+local.exactCenterY())
            awaitVisibleStage(activity,"settled visible first listing"){
                if(deck(activity).expanded||!activity.hasWindowFocus()) null else
                    deck(activity).page.descendants.filterIsInstance<FilePullRefresh>().firstOrNull{visible(it)}
            }
            SystemClock.sleep(350);settle()
        }else{runner.runOnMainSync{deck(activity).show(false)};settle()}
        return activity
    }
    private fun deck(activity:Activity)=activity.findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
    private fun visible(view:View):Boolean {
        val rect=Rect()
        return view.isAttachedToWindow&&view.isShown&&view.width>0&&view.height>0&&view.getGlobalVisibleRect(rect)&&rect.width()>0&&rect.height()>0
    }
    private fun <T:Any> awaitVisibleStage(activity:Activity,label:String,block:()->T?):T {
        try{return await(label,block)}catch(failure:IllegalStateException){
            var state=""
            runner.runOnMainSync{
                fun viewState(v:View):String= "${v.javaClass.simpleName}:${v.visibility}:${v.width}x${v.height}:attached=${v.isAttachedToWindow}:shown=${v.isShown}:global=${visible(v)}"
                val pane=deck(activity)
                val listing=pane.page.descendants.filterIsInstance<FilePullRefresh>().firstOrNull()
                val chain=generateSequence(listing as View?){it.parent as? View}.joinToString(" -> ",transform=::viewState)
                state="focus=${activity.hasWindowFocus()}, windowVisibility=${activity.window.decorView.windowVisibility}, expanded=${pane.expanded}, page=${viewState(pane.page)}, overview=${viewState(pane.overview)}, listing=$chain"
            }
            error("$label visibility/state failure: $state; ${failure.message}")
        }
    }
    private fun visibleRow(activity:Activity,name:String):ViewGroup=awaitVisibleStage(activity,"visible row $name"){
        val list=deck(activity).page.descendants.filterIsInstance<RecyclerView>().firstOrNull{it.isEnabled&&visible(it)}
        list?.let{l->(0 until l.childCount).asSequence().map{l.getChildAt(it)}.filterIsInstance<ViewGroup>().firstOrNull{r->visible(r)&&r.descendants.filterIsInstance<TextView>().any{it.text.toString()==name}}}
    }
    private fun visibleRefresh(activity:Activity,label:String):FilePullRefresh=awaitVisibleStage(activity,label){
        if(!activity.hasWindowFocus()||deck(activity).expanded)null else deck(activity).page.descendants.filterIsInstance<FilePullRefresh>().firstOrNull{visible(it)}
    }
    private fun row(activity:Activity,name:String):ViewGroup=await(name){
        val list=deck(activity).page.descendants.filterIsInstance<RecyclerView>().firstOrNull{it.isEnabled}
        list?.let{l->(0 until l.childCount).asSequence().map{l.getChildAt(it)}.filterIsInstance<ViewGroup>().firstOrNull{r->r.descendants.filterIsInstance<TextView>().any{it.text.toString()==name}}}
    }
    private fun selected(activity:Activity,name:String):Boolean {val r=row(activity,name);var result=false;runner.runOnMainSync{result=r.isSelected};return result}
    private fun touch(x:Float,y:Float,hold:Long=45){val down=SystemClock.uptimeMillis();for(action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)){
        val e=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0);e.source=InputDevice.SOURCE_TOUCHSCREEN
        try{runner.sendPointerSync(e)}finally{e.recycle()};if(action==MotionEvent.ACTION_DOWN)SystemClock.sleep(hold)
    };settle()}
    private fun hit(view:View,icon:Boolean=false,hold:Long=45){val location=IntArray(2);var x=0f;var y=0f;runner.runOnMainSync{view.getLocationOnScreen(location);x=location[0]+if(icon)25*app.resources.displayMetrics.density else view.width*.55f;y=location[1]+view.height*.5f};touch(x,y,hold)}
    private fun toolbar(activity:Activity,label:String):View=await(label){deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}}
    private fun modal(activity:Activity):Any?=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activity)
    private fun guide(activity:Activity):Guide?=MainActivity::class.java.getDeclaredField("help").apply{isAccessible=true}.get(activity) as? Guide
    private fun closeMenu(){runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle()}
    private fun bounds(view:View):Rect {
        val result=Rect();runner.runOnMainSync{val p=IntArray(2);view.getLocationOnScreen(p);result.set(p[0],p[1],p[0]+view.width,p[1]+view.height)};return result
    }
    private fun pull(view:View, distanceDp:Float=145f){
        val rect=bounds(view);val d=app.resources.displayMetrics.density;val x=rect.exactCenterX();val y=rect.top+24*d
        val dy=minOf(distanceDp*d,rect.height()-55*d);check(dy>0)
        val down=SystemClock.uptimeMillis()
        fun send(action:Int,t:Float){val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y+dy*t,0);event.source=InputDevice.SOURCE_TOUCHSCREEN;try{runner.sendPointerSync(event)}finally{event.recycle()}}
        send(MotionEvent.ACTION_DOWN,0f)
        for(i in 1..16){SystemClock.sleep(18);send(MotionEvent.ACTION_MOVE,i/16f)}
        send(MotionEvent.ACTION_UP,1f);settle()
    }
    private fun activeRefresh(activity:Activity):FilePullRefresh=await("active listing refresh") {
        deck(activity).page.descendants.filterIsInstance<FilePullRefresh>().firstOrNull{it.isShown&&it.width>0}
    }
    private fun pinch(activity:Activity){
        val root=bounds(activity.window.decorView);val down=SystemClock.uptimeMillis()
        val props=Array(2){i->MotionEvent.PointerProperties().apply{id=i;toolType=MotionEvent.TOOL_TYPE_FINGER}}
        fun send(action:Int,count:Int,t:Float){
            val coords=Array(2){i->MotionEvent.PointerCoords().apply{pressure=1f;size=.1f;x=root.exactCenterX()+(2*i-1)*root.width()*(.31f-.22f*t);y=root.top+root.height()*.43f}}
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,count,props,coords,0,0,1f,1f,0,0,InputDevice.SOURCE_TOUCHSCREEN,0)
            try{runner.sendPointerSync(event)}finally{event.recycle()}
        }
        send(MotionEvent.ACTION_DOWN,1,0f);send(MotionEvent.ACTION_POINTER_DOWN or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,0f)
        for(i in 1..18){SystemClock.sleep(16);send(MotionEvent.ACTION_MOVE,2,i/18f)}
        send(MotionEvent.ACTION_POINTER_UP or (1 shl MotionEvent.ACTION_POINTER_INDEX_SHIFT),2,1f);send(MotionEvent.ACTION_UP,1,1f);SystemClock.sleep(400);settle()
    }
    private fun menu(label:String){
        val end=SystemClock.elapsedRealtime()+5000;var diagnostic="none"
        while(SystemClock.elapsedRealtime()<end){
            var hit:Pair<Float,Float>?=null
            runner.runOnMainSync {
                val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
                val view=when(modal){is ViewGroup->modal;is smallthingz.ui.reverb.ReverbConfirmationSheet->modal.window?.decorView as? ViewGroup;else->null}
                val base=activeActivity.window.decorView as ViewGroup
                val views=if(view!=null) sequenceOf(view)+view.descendants else sequenceOf(base)+base.descendants
                val labels=ArrayList<String>()
                for(v in views){
                    if(!v.isShown||v.width<=0||v.height<=0)continue
                    val info=v.createAccessibilityNodeInfo();val names=listOfNotNull(v.contentDescription?.toString(),info?.text?.toString(),info?.contentDescription?.toString()).distinct()
                    if(names.isNotEmpty())labels.addAll(names)
                    if(label in names && hit==null){val bounds=IntArray(2);v.getLocationOnScreen(bounds);hit=(bounds[0]+v.width/2f) to (bounds[1]+v.height/2f)}
                }
                diagnostic="modal=${modal?.javaClass?.simpleName} labels=${labels.distinct()}"
            }
            if(hit!=null){val p=hit!!;android.util.Log.i("MyFMOwnedSelection","Real modal action $label $diagnostic");touch(p.first,p.second);return}
            val root=runner.uiAutomation.rootInActiveWindow
            if(root!=null){val nodes=root.findAccessibilityNodeInfosByText(label);val matching=nodes.filter{it.isVisibleToUser&&(it.text?.toString()==label||it.contentDescription?.toString()==label)};val n=matching.firstOrNull{it.isClickable}?:matching.lastOrNull()
                if(n!=null){val r=Rect();n.getBoundsInScreen(r);if(!r.isEmpty){touch(r.exactCenterX(),r.exactCenterY());return}}}
            settle()
        };error("Missing actual popup action: $label; $diagnostic")
    }
    private fun files(root:File){root.resolve("Folder").mkdir();root.resolve("Folder/inside.txt").writeText("nested");root.resolve("alpha.txt").writeText("alpha");root.resolve("zeta.txt").writeText("zeta");ZipOutputStream(root.resolve("bundle.zip").outputStream()).use{z->z.putNextEntry(ZipEntry("inside.txt"));z.write("archive".toByteArray());z.closeEntry()}}
    private fun ownedRoot():File {onlyFixture();return app.getExternalFilesDir(null)!!.resolve("Selection-${UUID.randomUUID()}").canonicalFile.apply{check(mkdir())}}
    private fun ownedUiRoot():File {onlyFixture();return app.cacheDir.resolve("Selection-${UUID.randomUUID()}").canonicalFile.apply{check(mkdir())}}
    private fun swipe(activity:Activity,direction:Int){
        val root=activity.window.decorView;val down=SystemClock.uptimeMillis()
        fun send(action:Int,t:Float){val x=root.width*(.5f+direction*(.31f-.62f*t));val y=root.height*.61f
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0);event.source=InputDevice.SOURCE_TOUCHSCREEN;try{runner.sendPointerSync(event)}finally{event.recycle()}}
        send(MotionEvent.ACTION_DOWN,0f)
        for(i in 1..24){SystemClock.sleep(10);send(MotionEvent.ACTION_MOVE,i/24f)}
        send(MotionEvent.ACTION_UP,1f);SystemClock.sleep(350);settle()
    }
    @Test fun physicalRefreshLocalSearchArchiveAndTrash(){
        val root=ownedUiRoot();files(root);val empty=root.resolve("Empty").apply{mkdir()};val activity=launchPanes(listOf(pane(root),pane(empty)),nativeOpen=true)
        val prefs=app.getSharedPreferences("owned-fixture",0)
        try {
            visibleRow(activity,"alpha.txt")
            root.resolve("new-local.txt").writeText("local")
            pull(visibleRefresh(activity,"ordinary local refresh"));visibleRow(activity,"new-local.txt")
            // Refresh a genuinely empty second pane, not just a RecyclerView row.
            swipe(activity,1);await("empty mounted list"){deck(activity).page.descendants.filterIsInstance<RecyclerView>().firstOrNull{it.isEnabled&&visible(it)&&it.adapter?.itemCount==0}}
            empty.resolve("first.txt").writeText("empty refreshed")
            pull(visibleRefresh(activity,"empty pane refresh"));visibleRow(activity,"first.txt")
            swipe(activity,-1);hit(toolbar(activity,"Search"))
            val field=await("search field"){deck(activity).page.descendants.filterIsInstance<android.widget.EditText>().firstOrNull{it.isShown}}
            runner.runOnMainSync{field.setText("new-");field.clearFocus();activity.window.decorView.windowInsetsController?.hide(android.view.WindowInsets.Type.ime())};settle()
            visibleRow(activity,"new-local.txt");root.resolve("new-filtered.txt").writeText("search refreshed")
            pull(visibleRefresh(activity,"search refresh"));visibleRow(activity,"new-filtered.txt");assertEquals("new-",field.text.toString())
            hit(toolbar(activity,"Close search"));hit(visibleRow(activity,"bundle.zip"));visibleRow(activity,"inside.txt")
            ZipOutputStream(root.resolve("bundle.zip").outputStream()).use{z->z.putNextEntry(ZipEntry("changed.txt"));z.write("archive refreshed".toByteArray());z.closeEntry()}
            pull(visibleRefresh(activity,"archive refresh"));visibleRow(activity,"changed.txt")
            runner.runOnMainSync{activity.finish()};settle()
            // A separate owned Trash route exercises true trash metadata reloading.
            prefs.edit().putString("root",root.path).commit();SharedTrash.put(root,root.resolve("alpha.txt"))
            val trash=launchPanes(listOf(pane(root,true),pane(empty)),nativeOpen=true)
            try{visibleRow(trash,"alpha.txt");SharedTrash.put(root,root.resolve("zeta.txt"));pull(visibleRefresh(trash,"trash refresh"));visibleRow(trash,"zeta.txt")}
            finally{runner.runOnMainSync{trash.finish()};settle()}
        }finally{runner.runOnMainSync{activity.finish()};settle();prefs.edit().clear().commit();root.deleteRecursively()}
    }

    @Test fun physicalSizeViewRefreshInvalidatesTheNativeScan(){
        val root=ownedUiRoot();files(root);val activity=launch(root,root.resolve("Other").apply{mkdir()})
        fun field(o:Any,name:String)=o.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(o)
        fun measuredFolder():Long?{
            val owner=(field(activity,"browsers") as List<*>).first() ?: return null
            if(field(owner,"selectionReady")!=true || field(owner,"scanStatus")!="complete") return null
            val row=(field(owner,"rows") as List<*>).filterNotNull().firstOrNull{field(it,"name")=="Folder"}?:return null
            return (field(row,"bytes") as Long).takeIf{it>=0}
        }
        try{
            row(activity,"Folder");hit(toolbar(activity,"More options"));menu("Scan sizes")
            val first=await("initial real native folder scan"){measuredFolder()}
            val file=root.resolve("Folder/inside.txt");val old=file.length();val replacement=65536
            file.writeBytes(ByteArray(replacement){(it%251).toByte()})
            val start=SystemClock.elapsedRealtime()
            pull(activeRefresh(activity))
            val next=await("refreshed real native folder scan"){measuredFolder()?.takeIf{it!=first}}
            assertEquals("Apparent-size delta from actual native scanner",replacement-old,next-first)
            android.util.Log.i("MyFMOwnedSelection","Native usage pull-to-complete including gesture ${SystemClock.elapsedRealtime()-start}ms, exact delta ${next-first}")
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    @Test fun physicalSelectionOverflowAndLongPressShareMenuAndAnchor(){
        val root=ownedUiRoot();files(root);val activity=launch(root,root.resolve("Other").apply{mkdir()})
        fun popup():View=await("actual popup"){(modal(activity) as? View)?.takeIf{it.isAttachedToWindow&&it.width>0&&it.height>0}}
        fun anchor(view:View):View=view.javaClass.getDeclaredField("anchor").apply{isAccessible=true}.get(view) as View
        fun labels(view:View):Set<String>{var result=emptySet<String>();runner.runOnMainSync{result=(sequenceOf(view)+(view as ViewGroup).descendants).filter{it.isShown}.flatMap{v->val node=v.createAccessibilityNodeInfo();sequenceOf(v.contentDescription?.toString(),node?.text?.toString(),node?.contentDescription?.toString()).filterNotNull()}.toSet()};return result}
        try {
            row(activity,"alpha.txt")
            val count=bounds(toolbar(activity,"Pane 1 of 2"));val search=bounds(toolbar(activity,"Search"));val more=bounds(toolbar(activity,"More options"))
            assertEquals("Equal icon center distance",search.centerX()-count.centerX(),more.centerX()-search.centerX())
            hit(toolbar(activity,"More options"));val normal=labels(popup());assertFalse("No obsolete Refresh or Locations action",normal.any{it=="Refresh"||it=="Locations"});closeMenu()
            hit(row(activity,"alpha.txt"),icon=true);hit(row(activity,"zeta.txt"));assertTrue(selected(activity,"alpha.txt"));assertTrue(selected(activity,"zeta.txt"));assertFalse(selected(activity,"Folder"))
            val selectedButton=toolbar(activity,"Selected actions");hit(selectedButton);val toolbarMenu=popup()
            assertSame("Popup anchored to actual overflow button",selectedButton,anchor(toolbarMenu))
            val menuRect=bounds(toolbarMenu);val buttonRect=bounds(selectedButton);val tolerance=(5*app.resources.displayMetrics.density).toInt()
            assertTrue("Actual right aligned popup $menuRect vs $buttonRect",kotlin.math.abs(menuRect.right-buttonRect.right)<=tolerance)
            val expected=labels(toolbarMenu);assertTrue(expected.containsAll(listOf("Copy","Move","Compress")));closeMenu()
            // Holding an unselected row when multiple items are selected must keep the selected set.
            val folder=row(activity,"Folder");val rowRect=bounds(folder);val x=rowRect.left+rowRect.width()*.55f;val y=rowRect.exactCenterY();touch(x,y,650)
            val held=popup();assertSame(folder,anchor(held));assertEquals(expected,labels(held));assertTrue(selected(activity,"alpha.txt"));assertTrue(selected(activity,"zeta.txt"));assertFalse(selected(activity,"Folder"))
            val origin=held.javaClass.getDeclaredField("origin").apply{isAccessible=true}.get(held) as smallthingz.ui.components.NativeMenuOrigin
            assertEquals(x-rowRect.left,origin.x,tolerance.toFloat());assertEquals(y-rowRect.top,origin.y,tolerance.toFloat())
            val heldRect=bounds(held);assertTrue("Actual row menu position differs from header",heldRect!=menuRect)
            closeMenu()
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    @Test fun physicalOverviewAndDevicesAlsoRefresh(){
        val root=ownedUiRoot();files(root);val activity=launch(root,root.resolve("Other").apply{mkdir()})
        fun field(o:Any,name:String)=o.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(o)
        fun getter(o:Any,name:String)=o.javaClass.getDeclaredMethod(name).apply{isAccessible=true}.invoke(o)
        // The current request is deliberately retired on completion; it is
        // neither a backing field nor a retained completed Job. Observe the
        // quiescent request owner plus a new actual published result view.
        fun peerIdle()=getter(activity,"getPeerLoad")==null
        fun rosterHost()=getter(activity,"getLinkedHost") as ViewGroup
        fun publication(parent:ViewGroup,shown:Boolean):ViewGroup? {
            val group=parent.getChildAt(0) as? ViewGroup ?: return null
            if(!peerIdle() || !group.isAttachedToWindow || shown && !group.isShown) return null
            val populated=group.descendants.any { row ->
                if(shown && !row.isShown) false else row.createAccessibilityNodeInfo()?.let { node ->
                    !node.text.isNullOrBlank() || !node.contentDescription.isNullOrBlank()
                }==true
            }
            return group.takeIf { populated }
        }
        fun dashboardJob()=field(requireNotNull(field(activity,"dashboard")),"work") as? kotlinx.coroutines.Job
        try{
            row(activity,"alpha.txt");hit(toolbar(activity,"Pane 1 of 2"));SystemClock.sleep(350);settle()
            val surface=await("overview refresh surface"){deck(activity).overview.descendants.filterIsInstance<FilePullRefresh>().firstOrNull{it.isShown&&it.height>0}}
            val oldDisk=await("overview storage query"){dashboardJob()}
            val oldPeer=await("settled overview roster publication"){publication(rosterHost(),shown=true)}
            pull(surface)
            await("new storage query"){dashboardJob()?.takeIf{it!==oldDisk}}
            val newPeer=await("fresh overview roster publication"){publication(rosterHost(),shown=true)?.takeIf{it!==oldPeer}}
            runner.runOnMainSync{assertNull("Old roster view retired",oldPeer.parent);assertSame(rosterHost(),newPeer.parent)}
            val overviewMore=await("overview more action"){deck(activity).overview.descendants.firstOrNull{it.isShown&&it.contentDescription=="More options"}}
            hit(overviewMore);menu("Devices");SystemClock.sleep(350);settle()
            val devicePage=await("devices page"){activity.findViewById<ViewGroup>(android.R.id.content).descendants.filterIsInstance<ViewGroup>().firstOrNull{it.isShown&&it.accessibilityPaneTitle=="Devices"}}
            val deviceSurface=await("devices refresh surface"){devicePage.descendants.filterIsInstance<FilePullRefresh>().firstOrNull{it.isShown&&it.height>0}}
            val body=await("actual devices result body"){field(devicePage,"body") as? ViewGroup}
            val before=await("settled device roster publication"){
                val visible=publication(body,shown=true)
                val overview=publication(rosterHost(),shown=false)
                if(visible!=null&&overview!=null) visible to overview else null
            }
            pull(deviceSurface)
            val after=await("fresh device and shared overview roster publication"){
                val visible=publication(body,shown=true)
                val overview=publication(rosterHost(),shown=false)
                if(visible!=null&&overview!=null&&visible!==before.first&&overview!==before.second) visible to overview else null
            }
            runner.runOnMainSync{
                assertNull("Old devices result retired",before.first.parent)
                assertNull("Old shared roster retired",before.second.parent)
                assertSame(body,after.first.parent)
                assertSame(rosterHost(),after.second.parent)
            }
            runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle()
            hit(overviewMore);menu("Settings");SystemClock.sleep(350);settle()
            val settingSurface=await("settings refresh surface"){
                activity.findViewById<ViewGroup>(android.R.id.content).descendants.filterIsInstance<ViewGroup>().firstOrNull{it.isShown&&it.accessibilityPaneTitle=="Settings"}?.descendants?.filterIsInstance<FilePullRefresh>()?.firstOrNull{it.isShown&&it.height>0}
            }
            pull(settingSurface);assertTrue(settingSurface.isShown)
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    @Test fun physicalGuideCompletesWithOneAndTwoPanes(){
        val root=ownedUiRoot();files(root);val other=root.resolve("Other").apply{mkdir()}
        try{for(n in 1..2){
            val activity=launchPanes(listOf(pane(root),pane(other)).take(n))
            try{
                row(activity,"alpha.txt");hit(toolbar(activity,"More options"));menu("How to use")
                SystemClock.sleep(350);settle()
                await("preview lesson"){guide(activity)?.takeIf{it.page==0&&deck(activity).expanded}}
                assertEquals(n,deck(activity).count)
                val preview=await("actual selected preview"){deck(activity).overview.descendants.firstOrNull{it.isShown&&it.contentDescription=="Preview 1"&&it.width>0}}
                hit(preview);SystemClock.sleep(350);settle();await("pinch lesson"){guide(activity)?.takeIf{it.page==1&&!deck(activity).expanded}}
                pinch(activity)
                if(n==2){SystemClock.sleep(350);settle();await("swipe lesson"){guide(activity)?.takeIf{it.page==2&&!deck(activity).expanded}};swipe(activity,1)}
                await("guide completed"){Unit.takeIf{guide(activity)==null}}
                assertEquals("No fabricated panes",n,deck(activity).count)
                android.util.Log.i("MyFMOwnedSelection","Guide completed with $n panes")
            }finally{runner.runOnMainSync{activity.finish()};settle()}
        }}finally{root.deleteRecursively()}
    }
    @Test fun physicalSelectionRangeSingleHeaderGroupCompressAndPane(){val root=ownedUiRoot();files(root);val second=root.resolve("Other").apply{mkdir()};val activity=launch(root,second)
        try {
            hit(row(activity,"alpha.txt"),true);assertTrue(selected(activity,"alpha.txt"));hit(row(activity,"Folder"));assertTrue(selected(activity,"Folder"));hit(row(activity,"bundle.zip"));assertTrue(selected(activity,"bundle.zip"));hit(row(activity,"zeta.txt"));assertTrue(selected(activity,"zeta.txt"))
            assertTrue(toolbar(activity,"Clear selection").isShown);runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Up"})}
            hit(row(activity,"Folder"),hold=650);runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle();for(name in listOf("Folder","alpha.txt","bundle.zip","zeta.txt"))assertTrue(selected(activity,name));hit(row(activity,"Folder"),hold=650);menu("Compress");menu("zip")
            val end=SystemClock.elapsedRealtime()+8000;while(!root.resolve("Archive.zip").exists()&&SystemClock.elapsedRealtime()<end)settle()
            val output=root.resolve("Archive.zip");val finished=SystemClock.elapsedRealtime()+8000;while(SystemClock.elapsedRealtime()<finished&&!runCatching{ZipFile(output).use{it.size()==5}}.getOrDefault(false))settle()
            ZipFile(output).use{z->assertEquals(setOf("alpha.txt","Folder/","Folder/inside.txt","bundle.zip","zeta.txt"),z.entries().asSequence().map{it.name}.toSet());assertEquals("nested",z.getInputStream(z.getEntry("Folder/inside.txt")).reader().readText())}
            hit(toolbar(activity,"Clear selection"));hit(row(activity,"Folder"),true);hit(row(activity,"zeta.txt"),hold=650)
            for(name in listOf("Folder","Other","alpha.txt","Archive.zip","bundle.zip","zeta.txt"))assertTrue("range $name",selected(activity,name))
            swipe(activity,1);runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Clear selection"})};swipe(activity,-1);assertTrue(selected(activity,"Folder"));hit(toolbar(activity,"Clear selection"))
            hit(toolbar(activity,"Search"));val search=await("search field"){deck(activity).page.descendants.filterIsInstance<android.widget.EditText>().firstOrNull{it.isShown}};runner.runOnMainSync{search.setText("alpha")};settle();hit(row(activity,"alpha.txt"),true);assertFalse(search.isShown);hit(toolbar(activity,"Clear selection"));assertTrue(search.isShown);assertEquals("alpha",search.text.toString());hit(toolbar(activity,"Close search"));hit(row(activity,"Folder"));row(activity,"inside.txt")
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }
    @Test fun physicalSixGroupArchiveFormatsAndOwnedTrashSnapshot(){val root=ownedRoot();try{
        files(root);val selected=listOf(root.resolve("Folder"),root.resolve("alpha.txt"),root.resolve("bundle.zip"));val receipt=selected.map{requireNotNull(LocalFileReceipt.read(it))}
        for(format in Archives.writers){val out=Archives.compressGroup(selected,format,receipt);val tree=ArchiveTree(out);assertEquals(setOf("Folder","alpha.txt","bundle.zip"),tree.list("").map{it.file.path}.toSet());val copy=tree.materialize("Folder",root);assertEquals("nested",copy.resolve("inside.txt").readText());copy.parentFile!!.deleteRecursively();if(format=="tar.zst")assertTrue("Unpadded tiny zstd stream",out.length()<10240);android.util.Log.i("MyFMOwnedSelection","GROUP_FORMAT $format bytes=${out.length()} exact roundtrip") }
        val first=root.resolve("Folder");val firstId=SharedTrash.put(root,first);val other=root.resolve("alpha.txt");SharedTrash.put(root,other)
        val top=SharedTrash.displayed(root);assertEquals(2,top.size);assertTrue(top.all{it.receipt!=null});val dir=top.single{it.id==firstId}
        val child=SharedTrash.children(root,TrashPath(root,dir.id,"",dir.originalName)).single();assertEquals("inside.txt",child.originalName);SharedTrash.restoreChecked(child);assertEquals("nested",first.resolve("inside.txt").readText());assertTrue(dir.file.isDirectory)
        val snapshot=SharedTrash.displayed(root);val late=root.resolve("zeta.txt");val lateId=SharedTrash.put(root,late);val unknown=root.resolve(".MyFM-Trash/unknown-owned-marker").apply{writeText("preserve")}
        SharedTrash.emptyChecked(snapshot);assertEquals(listOf(lateId),SharedTrash.displayed(root).map{it.id});assertEquals("preserve",unknown.readText());assertEquals("nested",first.resolve("inside.txt").readText())
        SharedTrash.deleteChecked(SharedTrash.displayed(root).single());assertTrue(unknown.delete())
    }finally{root.deleteRecursively()}}
    @Test fun physicalNestedTrashRangeRestoreAndEmptyCancelConfirm(){
        val root=ownedUiRoot();val folder=root.resolve("Folder").apply{mkdir()};folder.resolve("alpha.txt").writeText("alpha");folder.resolve("beta.txt").writeText("beta");folder.resolve("Deep/Sub").mkdirs();folder.resolve("Deep/Sub/leaf.txt").writeText("deep");root.resolve("old.txt").writeText("old")
        SharedTrash.put(root,folder);SharedTrash.put(root,root.resolve("old.txt"));val unknown=root.resolve(".MyFM-Trash/owned-unknown-marker").apply{writeText("retain")}
        app.getSharedPreferences("owned-fixture",0).edit().putString("root",root.path).commit()
        val other=root.resolve("Other").apply{mkdir()};val destination=other.resolve("Moved").apply{mkdir()};val activity=launch(root,other,true)
        try {
            hit(row(activity,"Folder"));hit(row(activity,"Deep"));hit(row(activity,"Sub"));row(activity,"leaf.txt")
            val originalRecord=SharedTrash.displayed(root).single{it.originalName=="Folder"};val originalReceipt=originalRecord.receipt!!;val metadata=originalReceipt.infoText
            val sibling=SharedTrash.children(root,TrashPath(root,originalRecord.id,"","Folder")).single{it.originalName=="alpha.txt"}
            val leaf=SharedTrash.children(root,TrashPath(root,originalRecord.id,"Deep/Sub","Folder")).single()
            hit(row(activity,"leaf.txt"),true);hit(toolbar(activity,"Copy selected"));swipe(activity,1);row(activity,"Moved");hit(toolbar(activity,"More options"));menu("Paste leaf.txt")
            val copied=other.resolve("leaf.txt");val copyEnd=SystemClock.elapsedRealtime()+8000;while(!runCatching{copied.readText()=="deep"}.getOrDefault(false)&&SystemClock.elapsedRealtime()<copyEnd)settle()
            assertEquals("deep",copied.readText());assertTrue(leaf.file.exists());assertEquals(leaf.receipt,SharedTrash.children(root,TrashPath(root,originalRecord.id,"Deep/Sub","Folder")).single().receipt);val afterCopy=SharedTrash.displayed(root).single{it.id==originalRecord.id}.receipt!!;assertEquals(metadata,afterCopy.infoText);assertEquals(originalReceipt.info,afterCopy.info);assertEquals(originalReceipt.root,afterCopy.root)
            swipe(activity,-1);assertFalse(selected(activity,"leaf.txt"));hit(row(activity,"leaf.txt"),true);hit(row(activity,"leaf.txt"),hold=650);menu("Move");swipe(activity,1);hit(row(activity,"Moved"));hit(toolbar(activity,"More options"));menu("Paste leaf.txt")
            val moved=destination.resolve("leaf.txt");val moveEnd=SystemClock.elapsedRealtime()+8000;while(!moved.exists()&&SystemClock.elapsedRealtime()<moveEnd)settle()
            assertEquals("deep",moved.readText());assertFalse(leaf.file.exists());assertTrue(originalRecord.file.resolve("alpha.txt").exists());assertEquals(sibling.receipt,SharedTrash.children(root,TrashPath(root,originalRecord.id,"","Folder")).single{it.originalName=="alpha.txt"}.receipt);val afterMove=SharedTrash.displayed(root).single{it.id==originalRecord.id}.receipt!!;assertEquals(metadata,afterMove.infoText);assertEquals(originalReceipt.info,afterMove.info);assertEquals(originalReceipt.root,afterMove.root)
            swipe(activity,-1);runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(row(activity,"alpha.txt"),true);hit(row(activity,"beta.txt"),hold=650);assertTrue(selected(activity,"alpha.txt"));assertTrue(selected(activity,"beta.txt"));hit(row(activity,"alpha.txt"),hold=650);menu("Restore")
            val end=SystemClock.elapsedRealtime()+8000;while((!folder.resolve("alpha.txt").exists()||!folder.resolve("beta.txt").exists())&&SystemClock.elapsedRealtime()<end)settle()
            assertEquals("alpha",folder.resolve("alpha.txt").readText());assertEquals("beta",folder.resolve("beta.txt").readText());assertEquals(2,SharedTrash.displayed(root).size)
            // Still inside Folder: whole-Trash Empty must be explicit and affect other records too.
            row(activity,"Deep");val beforeCancel=SharedTrash.displayed(root).associate{it.id to it.receipt};hit(toolbar(activity,"Empty Trash"));menu("Cancel");assertEquals(beforeCancel,SharedTrash.displayed(root).associate{it.id to it.receipt});assertEquals(2,SharedTrash.displayed(root).size)
            hit(toolbar(activity,"Empty Trash"));menu("Empty Trash")
            val done=SystemClock.elapsedRealtime()+8000;while(SharedTrash.displayed(root).isNotEmpty()&&SystemClock.elapsedRealtime()<done)settle()
            assertTrue(SharedTrash.displayed(root).isEmpty());assertEquals("retain",unknown.readText());assertEquals("alpha",folder.resolve("alpha.txt").readText())
        }finally{runner.runOnMainSync{activity.finish()};settle();app.getSharedPreferences("owned-fixture",0).edit().clear().commit();root.deleteRecursively()}
    }
    @Test fun actualOwnedGenericSharedTrashDescriptorCapabilities(){
        onlyFixture();check(android.os.Environment.isExternalStorageManager())
        val download=android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS).canonicalFile
        val root=download.resolve("MyFMSelectionFixture-${UUID.randomUUID()}");check(root.mkdir());val rootId=TrashNative.stamp(root.path).substringBefore('|')
        android.util.Log.i("MyFMOwnedSelection","Owned generic root ${root.name} identity $rootId")
        // On any uncertainty leave the exact synthetic nonce root for inspection; never path-only cleanup.
        val folder=root.resolve("Folder").apply{check(mkdir())};val a=folder.resolve("alpha.txt").apply{writeText("alpha")};val aid=TrashNative.stamp(a.path).substringBefore('|');folder.resolve("beta.txt").writeText("beta");folder.resolve("Deep/Sub").mkdirs();folder.resolve("Deep/Sub/leaf.txt").writeText("deep")
        val archive=Archives.compressGroup(listOf(a,folder.resolve("beta.txt")),"zip");ZipFile(archive).use{assertEquals(setOf("alpha.txt","beta.txt"),it.entries().asSequence().map{e->e.name}.toSet())};val id=SharedTrash.put(root,folder);val bin=root.resolve(".MyFM-Trash");val binId=TrashNative.stamp(bin.path).substringBefore('|')
        val item=SharedTrash.displayed(root).single();assertEquals(id,item.id);assertNotNull(item.receipt)
        val deep=SharedTrash.children(root,TrashPath(root,id,"Deep/Sub","Folder")).single();assertEquals("deep",SharedTrash.readable(deep).readText());val children=SharedTrash.children(root,TrashPath(root,id,"","Folder"));SharedTrash.restoreChecked(children.single{it.originalName=="alpha.txt"});SharedTrash.deleteChecked(children.single{it.originalName=="beta.txt"})
        assertEquals("alpha",a.readText());assertEquals(aid,TrashNative.stamp(a.path).substringBefore('|'));val folderId=TrashNative.stamp(folder.path).substringBefore('|');SharedTrash.deleteChecked(SharedTrash.displayed(root).single())
        assertEquals(aid,TrashNative.stamp(a.path).substringBefore('|'));assertTrue(a.delete());assertEquals(folderId,TrashNative.stamp(folder.path).substringBefore('|'));assertEquals(emptyList<File>(),folder.listFiles()!!.toList());assertTrue(folder.delete())
        assertEquals(binId,TrashNative.stamp(bin.path).substringBefore('|'));assertEquals(emptyList<File>(),bin.listFiles()!!.toList());assertTrue(bin.delete())
        assertEquals(rootId,TrashNative.stamp(root.path).substringBefore('|'));assertEquals(emptyList<File>(),root.listFiles()!!.toList());assertTrue(root.delete());assertFalse(root.exists())
    }
    @Test fun physicalLocalMultipleMoveOneClipboardGroup(){
        val root=ownedUiRoot();root.resolve("one.txt").writeText("one");root.resolve("two.txt").writeText("two");val destination=root.resolve("Destination").apply{mkdir()};val activity=launch(root,destination)
        try {
            hit(row(activity,"one.txt"),true);hit(row(activity,"two.txt"));assertTrue(selected(activity,"one.txt"));assertTrue(selected(activity,"two.txt"))
            hit(toolbar(activity,"Selected actions"));menu("Move");assertFalse(selected(activity,"one.txt"));assertFalse(selected(activity,"two.txt"));assertTrue(toolbar(activity,"Paste").isShown);swipe(activity,1);hit(toolbar(activity,"Paste"))
            val deadline=SystemClock.elapsedRealtime()+8000;while((!destination.resolve("one.txt").exists()||!destination.resolve("two.txt").exists())&&SystemClock.elapsedRealtime()<deadline)settle()
            assertEquals("one",destination.resolve("one.txt").readText());assertEquals("two",destination.resolve("two.txt").readText());assertFalse(root.resolve("one.txt").exists());assertFalse(root.resolve("two.txt").exists())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }
    @Test fun physicalVisiblePasteCopyRepeatCutAndPane() {
        val root = ownedUiRoot(); files(root)
        val dest = root.resolve("Other").apply { check(mkdir()) }
        val nested = dest.resolve("Nested").apply { check(mkdir()) }
        val activity = launch(root,dest)
        fun noPaste() { runner.runOnMainSync { assertFalse(deck(activity).page.descendants.any { it.isShown && it.contentDescription == "Paste" }) } }
        fun fileEquals(file: File, value: String) {
            val deadline=SystemClock.elapsedRealtime()+8000
            while(!file.isFile && SystemClock.elapsedRealtime()<deadline) settle()
            assertEquals(value,file.readText())
        }
        try {
            row(activity,"alpha.txt"); noPaste()
            hit(row(activity,"alpha.txt"),true); hit(toolbar(activity,"Copy selected"))
            assertFalse(selected(activity,"alpha.txt")); assertTrue(toolbar(activity,"Paste").isShown)
            swipe(activity,1); row(activity,"Nested")
            runner.runOnMainSync { assertFalse(deck(activity).page.descendants.any { it.isShown && it.contentDescription == "Clear selection" }) }
            hit(toolbar(activity,"Paste")); fileEquals(dest.resolve("alpha.txt"),"alpha")
            row(activity,"alpha.txt")
            var searchAction:View?=null;runner.runOnMainSync{searchAction=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Search"}}
            if(searchAction!=null) hit(searchAction!!) else {hit(toolbar(activity,"More options"));menu("Search")}
            assertTrue(toolbar(activity,"Paste").isShown);hit(toolbar(activity,"Close search"))
            hit(row(activity,"Nested")); hit(toolbar(activity,"Paste")); fileEquals(nested.resolve("alpha.txt"),"alpha")
            assertTrue(root.resolve("alpha.txt").isFile)
            swipe(activity,-1); assertFalse(selected(activity,"alpha.txt")); assertTrue(toolbar(activity,"Paste").isShown)
            hit(row(activity,"bundle.zip"));row(activity,"inside.txt");noPaste()
            hit(toolbar(activity,"Up"));row(activity,"zeta.txt");assertTrue(toolbar(activity,"Paste").isShown)
            hit(row(activity,"zeta.txt"),true); hit(toolbar(activity,"Selected actions")); menu("Move")
            swipe(activity,1); row(activity,"alpha.txt"); hit(toolbar(activity,"Paste")); fileEquals(nested.resolve("zeta.txt"),"zeta")
            row(activity,"zeta.txt"); assertFalse(root.resolve("zeta.txt").exists()); noPaste()
        } finally { runner.runOnMainSync { activity.finish() }; settle(); root.deleteRecursively() }
    }

    @Test fun physicalPartialPasteRetainsOnlyUnconsumedCopy() {
        val root=ownedUiRoot();files(root);val dest=root.resolve("Other").apply{check(mkdir())};val activity=launch(root,dest)
        try {
            hit(row(activity,"alpha.txt"),true);hit(row(activity,"zeta.txt"));hit(toolbar(activity,"Copy selected"))
            // Deliberate owned source replacement after the exact selection receipt, before Paste.
            root.resolve("zeta.txt").writeText("changed after Copy")
            swipe(activity,1);hit(toolbar(activity,"Paste"));row(activity,"alpha.txt")
            assertEquals("alpha",dest.resolve("alpha.txt").readText());assertFalse(dest.resolve("zeta.txt").exists())
            hit(toolbar(activity,"Paste"));settle();assertEquals(setOf("alpha.txt"),dest.list()!!.toSet())
            assertTrue(toolbar(activity,"Paste").isShown);hit(toolbar(activity,"More options"));menu("Clear clipboard")
            runner.runOnMainSync{assertFalse(deck(activity).page.descendants.any{it.isShown&&it.contentDescription=="Paste"})}
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    private fun editActualSheet(value:String) {
        fun field(node:android.view.accessibility.AccessibilityNodeInfo?):android.view.accessibility.AccessibilityNodeInfo? {
            if(node==null)return null
            if(node.isVisibleToUser && node.isEditable)return node
            for(i in 0 until node.childCount) {val result=field(node.getChild(i));if(result!=null)return result}
            return null
        }
        val end=SystemClock.elapsedRealtime()+5000
        while(SystemClock.elapsedRealtime()<end) {
            val node=field(runner.uiAutomation.rootInActiveWindow)
            if(node!=null) {
                val bounds=Rect();node.getBoundsInScreen(bounds);assertFalse(bounds.isEmpty)
                touch(bounds.exactCenterX(),bounds.exactCenterY())
                // The actual merged editable sheet owns standard platform accessibility input.
                val active=field(runner.uiAutomation.rootInActiveWindow) ?: node
                assertTrue(active.performAction(android.view.accessibility.AccessibilityNodeInfo.ACTION_SET_TEXT,android.os.Bundle().apply {
                    putCharSequence(android.view.accessibility.AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE,value)
                }));settle();return
            }
            settle()
        }
        error("Missing actual owned rename/create editable sheet")
    }

    /** Locate the real separately owned rename Dialog button; never call its action or callback. */
    private fun sheetButton(label:String) {
        fun modal():Any?=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
        val button=await("actual sheet $label button") {
            val sheet=modal() as? smallthingz.ui.reverb.ReverbRecordingRenameSheet ?: return@await null
            fun get(name:String)=sheet.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(sheet)
            val title=get("title") as String;val cancel=get("cancelLabel") as String
            assertTrue("Actual sheet label $title / $cancel",label==title||label==cancel)
            val dialog=get("dialog") as android.app.Dialog
            val view=get(if(label==cancel)"cancel" else "confirm") as View
            val bounds=Rect()
            if(!dialog.isShowing || view.rootView!==dialog.window?.decorView?.rootView || !view.isShown || !view.getGlobalVisibleRect(bounds) || bounds.isEmpty)null
            else view
        }
        android.util.Log.i("MyFMOwnedSelection","Physical rename/create sheet button $label ${button.width}x${button.height}")
        hit(button)
        await("actual sheet dismissed") { if(modal() !is smallthingz.ui.reverb.ReverbRecordingRenameSheet) true else null }
    }

    private fun assertPopupActions(present:Set<String>,absent:Set<String>) {
        val end=SystemClock.elapsedRealtime()+5000
        while(SystemClock.elapsedRealtime()<end) {
            val labels=linkedSetOf<String>()
            runner.runOnMainSync {
                val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activeActivity)
                if(modal is ViewGroup) for(v in sequenceOf(modal)+modal.descendants) {
                    val info=v.createAccessibilityNodeInfo();labels.addAll(listOfNotNull(v.contentDescription?.toString(),info?.text?.toString(),info?.contentDescription?.toString()))
                }
            }
            if(labels.containsAll(present)) {assertTrue("Unexpected singleton menu $labels",labels.intersect(absent).isEmpty());return}
            settle()
        }
        error("Expected actual menu labels $present")
    }

    @Test fun physicalSingleSelectedRenameExtractAndDirectNew() {
        val root=ownedUiRoot();files(root);val dest=root.resolve("Other").apply{check(mkdir())};root.resolve("owned-test.apk").writeText("not an installable package")
        val activity=launch(root,dest)
        fun settledWrite() {await("owned worker settled") {val writing=MainActivity::class.java.getDeclaredMethod("getWriting").apply{isAccessible=true}.invoke(activity) as Boolean;if(!writing && deck(activity).page.descendants.filterIsInstance<RecyclerView>().any{it.isEnabled}) true else null}}
        try {
            val alpha=row(activity,"alpha.txt");val amount=android.text.format.Formatter.formatShortFileSize(activity,5L)
            await("file size below name"){alpha.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()==amount}}
            val folder=row(activity,"Folder");await("direct count"){folder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            hit(alpha,true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Rename","Open with","Copy","Compress"),setOf("Install","Extract"))
            menu("Rename");editActualSheet("renamed.txt");sheetButton("Rename");row(activity,"renamed.txt");assertEquals("alpha",root.resolve("renamed.txt").readText());assertFalse(root.resolve("alpha.txt").exists())
            hit(row(activity,"renamed.txt"),true);hit(toolbar(activity,"Selected actions"));menu("Rename");editActualSheet("wrong.txt")
            root.resolve("renamed.txt").writeText("changed after prompt")
            sheetButton("Rename");settledWrite();row(activity,"renamed.txt");assertFalse(root.resolve("wrong.txt").exists());assertEquals("changed after prompt",root.resolve("renamed.txt").readText())
            // Return to a clean selection without forcing a popup action on additional rows.
            var clear:View?=null;runner.runOnMainSync{clear=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Clear selection"}};clear?.let{hit(it)}
            hit(row(activity,"bundle.zip"),true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Rename","Extract","Extract with password","Open in new pane","Open with"),setOf("Install"));menu("Extract")
            val limit=SystemClock.elapsedRealtime()+8000;while(!root.resolve("bundle/inside.txt").exists()&&SystemClock.elapsedRealtime()<limit)settle()
            assertEquals("archive",root.resolve("bundle/inside.txt").readText())
            row(activity,"bundle"); var selectedClear:View?=null;runner.runOnMainSync{selectedClear=deck(activity).page.descendants.firstOrNull{it.isShown&&it.contentDescription=="Clear selection"}};selectedClear?.let{hit(it)}
            hit(row(activity,"owned-test.apk"),true);hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Install","Rename","Open with"),emptySet());runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(toolbar(activity,"Clear selection"))
            hit(row(activity,"Folder"),true);hit(row(activity,"bundle.zip"));hit(toolbar(activity,"Selected actions"));assertPopupActions(setOf("Copy","Compress"),setOf("Rename","Open with","Extract","Open in new pane"));runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);settle();hit(toolbar(activity,"Clear selection"))
            swipe(activity,1);hit(toolbar(activity,"New"));menu("Folder");editActualSheet("cancelled");sheetButton("Cancel");assertFalse(dest.resolve("cancelled").exists())
            hit(toolbar(activity,"New"));menu("Folder");editActualSheet("created");sheetButton("Folder");row(activity,"created");assertTrue(dest.resolve("created").isDirectory)
            hit(row(activity,"created"));hit(toolbar(activity,"New"));menu("File");editActualSheet("new.txt");sheetButton("File");row(activity,"new.txt");assertTrue(dest.resolve("created/new.txt").isFile)
            dest.resolve("created/new.txt").writeText("keep existing")
            hit(toolbar(activity,"More options"));menu("New");menu("File");editActualSheet("new.txt");sheetButton("File");settledWrite();assertEquals("keep existing",dest.resolve("created/new.txt").readText())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

    @Test fun physicalOrdinaryRowsNeverRestartExplicitRecursiveScan() {
        val root=ownedUiRoot();files(root);val other=root.resolve("Other").apply{check(mkdir())}
        val wide=root.resolve("Wide").apply{check(mkdir())};repeat(128){check(wide.resolve("owned-$it").createNewFile())}
        val launched=SystemClock.elapsedRealtime();val activity=launch(root,other)
        // Observe the actual existing scanner-entry flag in the isolated app, not a fake implementation.
        val observed=Class.forName("dev.myfm.MainActivityKt").getDeclaredField("scannerUsed").apply{isAccessible=true}.get(null) as java.util.concurrent.atomic.AtomicBoolean
        try {
            observed.set(false)
            val folder=row(activity,"Folder");await("initial direct metadata"){folder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse(observed.get())
            val wideRow=row(activity,"Wide");await("wide direct count"){wideRow.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="128 items"}}
            android.util.Log.i("MyFMOwnedSelection","Direct counts available on first mounted page at ${SystemClock.elapsedRealtime()-launched}ms (128 children, no recursion)")
            val analysisStart=SystemClock.elapsedRealtime();hit(toolbar(activity,"More options"));menu("Scan sizes")
            val amount=android.text.format.Formatter.formatShortFileSize(activity,6L+root.resolve("Folder").length())
            await("explicit analysis entered"){if(observed.get()) true else null}
            val scanned=row(activity,"Folder");await("explicit scanned folder size"){scanned.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()==amount}}
            android.util.Log.i("MyFMOwnedSelection","Explicit analysis folder size available at ${SystemClock.elapsedRealtime()-analysisStart}ms")
            observed.set(false)
            val normalStart=SystemClock.elapsedRealtime();hit(toolbar(activity,"More options"));menu("File view")
            val normal=row(activity,"Folder");await("normal count after prior analysis"){normal.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse("Ordinary view must not restart Scanner with history",observed.get())
            android.util.Log.i("MyFMOwnedSelection","Normal direct count after analysis history at ${SystemClock.elapsedRealtime()-normalStart}ms")
            val switchStart=SystemClock.elapsedRealtime();swipe(activity,1);swipe(activity,-1);row(activity,"Folder");assertFalse(observed.get())
            android.util.Log.i("MyFMOwnedSelection","Two physical pane switches and current folder at ${SystemClock.elapsedRealtime()-switchStart}ms")
            hit(toolbar(activity,"Pane 1 of 2"));SystemClock.sleep(350);settle();runner.sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK);SystemClock.sleep(350);settle()
            val returned=row(activity,"Folder");await("count after overview return"){returned.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
            assertFalse(observed.get())
        }finally{runner.runOnMainSync{activity.finish()};settle();root.deleteRecursively()}
    }

}
