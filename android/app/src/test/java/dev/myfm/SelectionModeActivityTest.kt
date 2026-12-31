package dev.myfm

import android.os.Environment
import android.os.Looper
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.view.ViewGroup
import android.widget.TextView
import android.widget.ImageView
import android.os.CancellationSignal
import kotlinx.coroutines.*
import dev.myfm.centeral.Folders
import org.json.JSONArray
import org.json.JSONObject
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import androidx.core.view.descendants
import androidx.recyclerview.widget.RecyclerView
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowEnvironment
import java.io.File
import java.time.Duration
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

@Implements(Environment::class)
class OwnedSelectionEnvironment : ShadowEnvironment() {
    companion object {
        var owned: File? = null
        @JvmStatic @Implementation(minSdk=30)
        fun isExternalStorageManager(path: File): Boolean = path.canonicalFile == owned?.canonicalFile
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi",shadows=[OwnedSelectionEnvironment::class])
class SelectionModeActivityTest {
    private val main get() = shadowOf(Looper.getMainLooper())
    private fun <T:Any> await(label:String,read:()->T?):T {
        val until=System.nanoTime()+5_000_000_000L
        while(System.nanoTime()<until){read()?.let{return it};repeat(8){main.runOneTask()};Thread.sleep(10)}
        error("Timed out: $label")
    }
    private fun scenario(setup:(File)->Unit = {},run:(MainActivity,Panes,File)->Unit){
        val app=RuntimeEnvironment.getApplication()
        val root=File(app.cacheDir,"owned-selection-${System.nanoTime()}").apply{check(mkdir())}.canonicalFile
        File(root,"Download").mkdir();File(root,"Folder").mkdir();File(root,"Folder/inside-owned.txt").writeText("nested");File(root,"alpha.txt").writeText("alpha");File(root,"zeta.txt").writeText("zeta")
        ZipOutputStream(File(root,"bundle.zip").outputStream()).use{z->z.putNextEntry(ZipEntry("inside.txt"));z.write("archive".toByteArray());z.closeEntry()}
        setup(root)
        OwnedSelectionEnvironment.owned=root;ShadowEnvironment.setExternalStorageDirectory(root.toPath());ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED)
        app.getSharedPreferences("browser",0).edit().clear().putInt("intro",3).putBoolean("showThumbnails",false).commit()
        val c=Robolectric.buildActivity(MainActivity::class.java).setup()
        try{
            val activity=c.get();val deck=activity.findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
            val decor=activity.window.decorView;val dm=activity.resources.displayMetrics;val w=dm.widthPixels;val h=dm.heightPixels;decor.measure(View.MeasureSpec.makeMeasureSpec(w,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(h,View.MeasureSpec.EXACTLY));decor.layout(0,0,w,h)
            deck.show(false);main.idleFor(Duration.ofMillis(650));run(activity,deck,root)
        }finally{c.pause().stop().destroy();OwnedSelectionEnvironment.owned=null;root.deleteRecursively()}
    }
    private fun row(deck:Panes,name:String):ViewGroup=await("mounted row $name"){
        val list=deck.page.descendants.filterIsInstance<RecyclerView>().firstOrNull{it.isEnabled}
        list?.let{l->(0 until l.childCount).asSequence().map{l.getChildAt(it)}.filterIsInstance<ViewGroup>().firstOrNull{r->r.descendants.filterIsInstance<TextView>().any{it.text.toString()==name}}}
    }
    private fun tap(row:View,x:Float,hold:Long=30){
        assertTrue("actual mounted row width",row.width>x&&row.height>0)
        val now=SystemClock.uptimeMillis();val y=row.height/2f
        val down=MotionEvent.obtain(now,now,MotionEvent.ACTION_DOWN,x,y,0);down.source=InputDevice.SOURCE_TOUCHSCREEN
        try{assertTrue(row.dispatchTouchEvent(down))}finally{down.recycle()};main.idleFor(Duration.ofMillis(hold))
        val up=MotionEvent.obtain(now,SystemClock.uptimeMillis(),MotionEvent.ACTION_UP,x,y,0);up.source=InputDevice.SOURCE_TOUCHSCREEN
        try{assertTrue(row.dispatchTouchEvent(up))}finally{up.recycle()};main.idleFor(Duration.ofMillis(100))
    }
    @Test fun retiredRemoteHolderCannotReadmitAfterListingReplacement() { scenario { activity,deck,_ ->
        row(deck,"alpha.txt")
        val browser=MainActivity::class.java.getDeclaredMethod("getBrowser").apply { isAccessible=true }.invoke(activity)
        val adapter=browser.javaClass.getDeclaredField("adapter").apply { isAccessible=true }.get(browser)
        val list=browser.javaClass.getDeclaredField("list").apply { isAccessible=true }.get(browser) as RecyclerView
        val entry=RemoteEntry(android.provider.DocumentsContract.buildDocumentUri(activity.packageName+".centeral",
            "a".repeat(64)+"_"+"b".repeat(64)+".owned"),"owned-remote.png",false,10,"image/png",0)
        // No thumbnail capability: exercise actual row admission without contacting a peer.
        val ctor=Class.forName("dev.myfm.Row").declaredConstructors.single { it.parameterCount==11 }.apply { isAccessible=true }
        val remote=ctor.newInstance(entry.name,"",entry.size,smallthingz.ui.icons.MaterialRoundedIcon.FormatListBulleted,
            null,null,entry,null,false,false,false)
        val submit=adapter.javaClass.getDeclaredMethod("submit",List::class.java,Boolean::class.javaPrimitiveType).apply { isAccessible=true }
        submit.invoke(adapter,listOf(remote),false)
        val visible=row(deck,entry.name)
        val holder=list.getChildViewHolder(visible)
        val bound=holder.javaClass.getDeclaredField("thumbBound").apply { isAccessible=true }
        val update=adapter.javaClass.getDeclaredMethod("updateRemote",holder.javaClass).apply { isAccessible=true }
        await("visible remote row admitted"){Unit.takeIf { bound.getBoolean(holder) }}
        submit.invoke(adapter,emptyList<Any>(),false)
        assertFalse("Replacing data retires owner before RecyclerView rebind",bound.getBoolean(holder))
        update.invoke(adapter,holder)
        assertFalse("Late pre-rebind callback cannot re-admit stale row",bound.getBoolean(holder))
    }}

    @Test fun selectionPayloadPreservesExactPendingThumbnailAndFolderCountOwners() { scenario { activity,deck,_ ->
        // Establish the same ordinary local-count oracle as the existing
        // narrow/wide metadata tests before introducing a synthetic mixed page.
        val initialFolder=row(deck,"Folder")
        await("initial real direct folder count"){
            initialFolder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}
        }
        val browser=MainActivity::class.java.getDeclaredMethod("getBrowser").apply{isAccessible=true}.invoke(activity)
        val adapter=browser.javaClass.getDeclaredField("adapter").apply{isAccessible=true}.get(browser)
        val list=browser.javaClass.getDeclaredField("list").apply{isAccessible=true}.get(browser) as RecyclerView
        val data=adapter.javaClass.getDeclaredField("data").apply{isAccessible=true}
        val rowClass=Class.forName("dev.myfm.Row")
        val nameField=rowClass.getDeclaredField("name").apply{isAccessible=true}
        val folderRow=(data.get(adapter) as List<*>).filterNotNull().single{nameField.get(it)=="Folder"}
        fun field(owner:Any,name:String):Any?=owner.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(owner)
        val folderEntry=field(folderRow,"entry") as Entry
        assertTrue(folderEntry.directory);assertEquals(Mode.Local,folderEntry.reader)
        assertNull(folderEntry.document);assertNotNull(folderEntry.localReceipt)
        assertEquals(-1L,field(folderRow,"bytes") as Long)
        val remoteId="a".repeat(64)+"_"+"b".repeat(64)+".owned"
        val uri=android.provider.DocumentsContract.buildDocumentUri(activity.packageName+".centeral",remoteId)
        val firstVersion="a".repeat(64);val secondVersion="b".repeat(64)
        val entry=RemoteEntry(uri,"owned-remote.png",false,10,"image/png",0,thumbnailVersion=firstVersion)
        val ctor=rowClass.declaredConstructors.single{it.parameterCount==11}.apply{isAccessible=true}
        fun remoteRow(doc:RemoteEntry)=ctor.newInstance(doc.name,"",doc.size,smallthingz.ui.icons.MaterialRoundedIcon.FormatListBulleted,
            null,null,doc,null,false,false,false)
        val remote=remoteRow(entry)
        val submit=adapter.javaClass.getDeclaredMethod("submit",List::class.java,Boolean::class.javaPrimitiveType).apply{isAccessible=true}

        // Retain the actual loader and its visible row ownership, only replace
        // the remote port in this owned fixture. No real device or source read.
        val started=CountDownLatch(1);val release=CountDownLatch(1);val cancelled=AtomicInteger()
        val cancelDelivered=CountDownLatch(1)
        val requests=AtomicInteger();val nextStarted=CountDownLatch(1)
        val linked=object:Folders {
            override fun account(signal:CancellationSignal?)=error("Unexpected account")
            override fun bind(uri:android.net.Uri):Folders=this
            override fun write(id:String,offset:Long,bytes:ByteArray):Int=error("Unexpected write")
            override fun list(id:String?,signal:CancellationSignal?):JSONArray=error("Unexpected list")
            override fun stat(id:String,signal:CancellationSignal?):JSONObject=error("Unexpected stat")
            override fun read(id:String,offset:Long,length:Int,signal:CancellationSignal?):ByteArray=error("Unexpected original read")
            override fun change(op:String,id:String,fields:JSONObject.()->Unit):JSONObject=error("Unexpected change")
            override fun thumbnail(id:String,version:String,signal:CancellationSignal?):ByteArray {
                assertEquals(remoteId,id);requests.incrementAndGet()
                if(version==firstVersion) {
                    requireNotNull(signal).setOnCancelListener{cancelled.incrementAndGet();cancelDelivered.countDown()}
                    started.countDown();check(release.await(15,TimeUnit.SECONDS))
                    signal.throwIfCanceled()
                }else{
                    assertEquals(secondVersion,version);nextStarted.countDown()
                }
                error("Owned synthetic host response, no implicit retry")
            }
        }
        val scope=CoroutineScope(SupervisorJob()+Dispatchers.Main)
        val loader=Thumbnails(activity,scope,linked)
        val oldLoader=MainActivity::class.java.getDeclaredMethod("getThumbnails").apply{isAccessible=true}.invoke(activity) as Thumbnails
        val delegate=MainActivity::class.java.getDeclaredField("thumbnails\$delegate").apply{isAccessible=true}
        oldLoader.invalidate()
        delegate.set(activity,lazyOf(loader))
        // Occupy the exact two local folder-count dispatcher lanes only in this
        // controlled fixture; the real folder count job will be queued.
        val countDispatcher=MainActivity::class.java.getDeclaredField("folderCountReads").apply{isAccessible=true}.get(activity) as CoroutineDispatcher
        val countEntered=CountDownLatch(2);val countRelease=CountDownLatch(1)
        repeat(2){scope.launch(countDispatcher){countEntered.countDown();check(countRelease.await(15,TimeUnit.SECONDS))}}
        try {
            assertTrue(countEntered.await(5,TimeUnit.SECONDS))
            // The initial real listing may already have completed its count.
            // Evict through the actual invalidation path before the new owner.
            adapter.javaClass.getDeclaredMethod("clearFolderCounts").apply{isAccessible=true}.invoke(adapter)
            submit.invoke(adapter,listOf(folderRow,remote),false)
            // submit() is an artificial mixed snapshot in this fixture; drive
            // the actual RecyclerView layout/frame rather than reading an old
            // Folder holder while RecyclerView still owns pre-layout positions.
            val decor=activity.window.decorView;val width=decor.width;val height=decor.height
            assertTrue(width>0&&height>0)
            decor.measure(View.MeasureSpec.makeMeasureSpec(width,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(height,View.MeasureSpec.EXACTLY))
            decor.layout(0,0,width,height)
            main.idleFor(Duration.ofMillis(32))
            fun state(position:Int,expected:Any):String {
                val h=list.findViewHolderForAdapterPosition(position)
                val v=h?.itemView;val rect=android.graphics.Rect()
                val visible=v?.getGlobalVisibleRect(rect)==true&&!rect.isEmpty
                return "pos=$position bound="+h?.bindingAdapterPosition+
                    " identity="+(h!=null&&field(h,"metadataRow")===expected)+
                    " parent="+(v?.parent===list)+" attached="+(v?.isAttachedToWindow==true)+
                    " shown="+(v?.isShown==true)+" visible="+visible
            }
            fun currentHolder(position:Int,expected:Any):RecyclerView.ViewHolder? {
                val h=list.findViewHolderForAdapterPosition(position)?:return null
                val rect=android.graphics.Rect();val v=h.itemView
                return h.takeIf { h.bindingAdapterPosition==position&&field(h,"metadataRow")===expected&&
                    v.parent===list&&v.isAttachedToWindow&&v.isShown&&v.getGlobalVisibleRect(rect)&&!rect.isEmpty }
            }
            val (folderHolder,remoteHolder)=try {
                await("both actual current mixed-page holders"){
                    val a=currentHolder(0,folderRow);val b=currentHolder(1,remote)
                    if(a!=null&&b!=null)a to b else null
                }
            }catch(e:IllegalStateException){error("Mixed-page holder precondition: "+state(0,folderRow)+"; "+state(1,remote))}
            assertSame(folderHolder,list.getChildViewHolder(row(deck,"Folder")))
            assertSame(remoteHolder,list.getChildViewHolder(row(deck,entry.name)))
            assertEquals(true,field(browser,"localCountRoute"))
            assertEquals(true,field(browser,"selectionReady"))
            assertFalse(deck.expanded);assertTrue(list.isEnabled)
            assertEquals(false,field(activity,"stopped"))
            assertNull(field(activity,"preferences"));assertNull(field(activity,"help"))
            val currentIndex=field(activity,"index") as Int
            assertSame(browser,(field(activity,"browsers") as List<*>)[currentIndex])
            assertSame(field(browser,"boundPane"),(field(activity,"panes") as List<*>)[currentIndex])
            val countRequestField=folderHolder.javaClass.getDeclaredField("countRequest").apply{isAccessible=true}
            val countJobField=folderHolder.javaClass.getDeclaredField("countJob").apply{isAccessible=true}
            val originalCount=try {
                await("queued actual folder count"){countRequestField.get(folderHolder)}
            }catch(e:IllegalStateException){
                error("Folder count admission missing after actual layout: "+state(0,folderRow)+
                    " route="+field(browser,"localCountRoute")+" ready="+field(browser,"selectionReady")+
                    " pendingFrame="+(field(browser,"countAdmission")!=null)+
                    " job="+(countJobField.get(folderHolder)!=null))
            }
            val originalJob=countJobField.get(folderHolder) as Job
            val bound=remoteHolder.javaClass.getDeclaredField("thumbBound").apply{isAccessible=true}
            main.idle();assertTrue(started.await(5,TimeUnit.SECONDS))
            assertTrue(bound.getBoolean(remoteHolder));assertEquals(1,requests.get())
            fun preserved(){
                assertSame(folderHolder,list.getChildViewHolder(row(deck,"Folder")))
                assertSame(remoteHolder,list.getChildViewHolder(row(deck,entry.name)))
                assertSame(originalCount,countRequestField.get(folderHolder))
                assertSame(originalJob,countJobField.get(folderHolder));assertFalse(originalJob.isCancelled)
                assertTrue(bound.getBoolean(remoteHolder));assertEquals(1,requests.get());assertEquals(0,cancelled.get())
            }
            fun selectRange(){
                tap(row(deck,"Folder"),25f)
                tap(row(deck,entry.name),140f,ViewConfiguration.getLongPressTimeout().toLong()+150)
                assertTrue(row(deck,"Folder").isSelected);assertTrue(row(deck,entry.name).isSelected)
                preserved()
            }
            fun action(label:String):View?=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
            selectRange()
            val clear=requireNotNull(action("Clear selection"));tap(clear,clear.width/2f)
            assertFalse(row(deck,"Folder").isSelected);assertFalse(row(deck,entry.name).isSelected)
            preserved()
            selectRange()
            val copy=requireNotNull(action("Copy selected"));tap(copy,copy.width/2f)
            assertFalse(row(deck,"Folder").isSelected);assertFalse(row(deck,entry.name).isSelected)
            preserved()
            // An actual new adapter snapshot/version must still retire both
            // old owners immediately, before RecyclerView rebinds.
            submit.invoke(adapter,listOf(folderRow,remoteRow(entry.copy(thumbnailVersion=secondVersion))),false)
            assertTrue(originalJob.isCancelled);assertNull(countRequestField.get(folderHolder))
            assertFalse(bound.getBoolean(remoteHolder))
            // Ownership ends synchronously. Provider cancellation runs on IO.
            assertTrue(cancelDelivered.await(5,TimeUnit.SECONDS))
            assertEquals(1,cancelled.get())
            release.countDown();countRelease.countDown()
            row(deck,entry.name);main.idle();assertTrue(nextStarted.await(5,TimeUnit.SECONDS))
            assertEquals(2,requests.get())
            println("ACTUAL_SELECTION_PAYLOAD_OWNERS_PRESERVED_RANGE_CLEAR_COPY_AND_TRUE_VERSION_RETIRED")
        }finally{
            release.countDown();countRelease.countDown()
            loader.invalidate();scope.cancel()
            delegate.set(activity,lazyOf(oldLoader))
        }
    }}

    private fun observedModal(activity:MainActivity)=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}.get(activity)
    private fun queueMenuClick(menu:ViewGroup,label:String) {
        val button=await("actual menu $label"){
            menu.descendants.firstOrNull {
                val node=it.createAccessibilityNodeInfo()
                node?.text?.toString()==label || node?.contentDescription?.toString()==label
            }?.let { target->generateSequence(target){it.parent as? View}.firstOrNull{it.isClickable&&it.isEnabled} }
        }
        assertTrue(button.performClick())
    }
    private fun confirmLocalDelete(activity:MainActivity,deck:Panes,name:String) {
        fun action(label:String)=deck.page.descendants.firstOrNull { it.isShown&&it.contentDescription==label }
        tap(row(deck,name),25f)
        val more=requireNotNull(action("Selected actions"));assertTrue(more.performClick())
        val menu=await("actual local actions"){observedModal(activity) as? ViewGroup};queueMenuClick(menu,"Delete")
        val sheet=await("actual delete confirmation"){observedModal(activity) as? smallthingz.ui.reverb.ReverbConfirmationSheet}
        val decor=requireNotNull(sheet.window).decorView
        val info=await("attached confirmation"){org.robolectric.util.ReflectionHelpers.getField<Any?>(decor,"mAttachInfo")}
        org.robolectric.util.ReflectionHelpers.setField(info,"mHasWindowFocus",true)
        sheet.window?.callback?.onWindowFocusChanged(true)
        await("shared confirmation admitted"){Unit.takeIf{sheet.canRespond}}
        assertTrue(sheet.respond(true))
        main.idleFor(Duration.ofMillis(100))
        action("Clear selection")?.let{tap(it,it.width/2f)}
    }

    @Test fun selectedCompressionQueuesBehindRunningTaskAndReportsExactReplacedSource() = scenario { activity,deck,root ->
        row(deck,"alpha.txt");row(deck,"zeta.txt")
        val entered=CountDownLatch(1);val release=CountDownLatch(1)
        val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
        val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
        fun menu()=await("actual group menu"){observedModal(activity) as? ViewGroup}
        try {
            val blocker:()->Unit={entered.countDown();check(release.await(20,TimeUnit.SECONDS))}
            queueMethod.invoke(activity,"Owned blocker",blocker)
            assertTrue(entered.await(5,TimeUnit.SECONDS))
            tap(row(deck,"alpha.txt"),25f);tap(row(deck,"zeta.txt"),140f)
            val more=deck.page.descendants.first{it.isShown&&it.contentDescription=="Selected actions"}
            assertTrue(more.performClick())
            queueMenuClick(menu(),"Compress")
            queueMenuClick(menu(),"zip")
            assertEquals("Selected compression must queue exactly one owned task",1,queue.records().count{it.label=="Compress 2 items"})
            val task=queue.records().single{it.label=="Compress 2 items"}
            assertEquals(FileOperationQueue.State.QUEUED,task.state)
            assertFalse(root.resolve("Archive.zip").exists())
            // The prior task can legitimately change these paths before the
            // queued archive starts. Its original selection must not be replaced.
            val original=root.resolve("zeta.txt")
            val retained=root.resolve("original-zeta.txt")
            assertTrue(original.renameTo(retained));original.writeText("replacement")
            release.countDown()
            await("queued compression settles"){Unit.takeIf{!queue.busy}}
            val failed=queue.records().single{it.id==task.id}
            assertEquals(FileOperationQueue.State.FAILED,failed.state)
            assertTrue(failed.error.orEmpty(),failed.error.orEmpty().contains(original.path))
            assertFalse(root.resolve("Archive.zip").exists())
            assertEquals("alpha",root.resolve("alpha.txt").readText())
            assertEquals("zeta",retained.readText());assertEquals("replacement",original.readText())
        } finally {release.countDown()}
    }

    @Test fun confirmedLocalDeleteIsNotDroppedWhileAnotherWriteRuns() = scenario { activity,deck,root ->
        row(deck,"alpha.txt")
        val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
        val write=MainActivity::class.java.getDeclaredMethod("write",kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
        try {
            val first:()->Unit={entered.countDown();check(release.await(15,java.util.concurrent.TimeUnit.SECONDS))}
            write.invoke(activity,first)
            assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
            confirmLocalDelete(activity,deck,"alpha.txt")
            assertTrue(root.resolve("alpha.txt").exists())
            release.countDown()
            await("confirmed second deletion runs after first finishes"){Unit.takeIf{!root.resolve("alpha.txt").exists()}}
        }finally{release.countDown()}
    }

    @Test fun localQueueKeepsConfirmedOperationsAcrossPanesAndRejectsReplacedSource() =
        scenario(setup={ it.resolve("Download/marker.txt").writeText("marker") }) { activity,deck,root ->
            val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
            val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
            val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
            fun menu()=await("actual task menu"){observedModal(activity) as? ViewGroup}
            try {
                val first:()->Unit={entered.countDown();check(release.await(15,java.util.concurrent.TimeUnit.SECONDS))}
                queueMethod.invoke(activity,"Owned blocker",first)
                assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
                confirmLocalDelete(activity,deck,"alpha.txt")
                deck.onSwitch(1);main.idleFor(Duration.ofMillis(650))
                confirmLocalDelete(activity,deck,"marker.txt")
                val before=queue.records()
                assertEquals(listOf("Owned blocker","Delete alpha.txt","Delete marker.txt"),before.map{it.label})
                assertEquals(listOf(FileOperationQueue.State.RUNNING,FileOperationQueue.State.QUEUED,FileOperationQueue.State.QUEUED),before.map{it.state})
                var cancelledRan=false
                val pending:()->Unit={cancelledRan=true}
                queueMethod.invoke(activity,"Owned cancel",pending)
                val more=deck.page.descendants.first{it.isShown&&it.contentDescription=="More options"}
                assertTrue(more.performClick());queueMenuClick(menu(),"File operations")
                queueMenuClick(menu(),"Owned blocker · Running")
                await("active operation shows information, not pause/cancel controls"){
                    observedModal(activity) as? smallthingz.ui.reverb.ReverbInformationDetailsSheet
                }
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(100))
                assertTrue(more.performClick());queueMenuClick(menu(),"File operations")
                queueMenuClick(menu(),"Delete alpha.txt · Queued");queueMenuClick(menu(),"Pause")
                assertEquals(FileOperationQueue.State.PAUSED,queue.records().single{it.label=="Delete alpha.txt"}.state)
                queueMenuClick(menu(),"Delete alpha.txt · Paused");queueMenuClick(menu(),"Resume")
                assertEquals(FileOperationQueue.State.QUEUED,queue.records().single{it.label=="Delete alpha.txt"}.state)
                queueMenuClick(menu(),"Owned cancel · Queued");queueMenuClick(menu(),"Cancel queued operation")
                assertEquals(FileOperationQueue.State.CANCELLED,queue.records().single{it.label=="Owned cancel"}.state)
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(200))
                // Close the first pane; its admitted immutable operation belongs to the task queue.
                MainActivity::class.java.getDeclaredMethod("closePane",Int::class.javaPrimitiveType).apply{isAccessible=true}.invoke(activity,0)
                assertEquals(FileOperationQueue.State.QUEUED,queue.records().single{it.label=="Delete alpha.txt"}.state)
                assertTrue(root.resolve("alpha.txt").renameTo(root.resolve("original-alpha.txt")))
                root.resolve("alpha.txt").writeText("replacement")
                release.countDown()
                await("all admitted operations settle"){Unit.takeIf{!queue.busy}}
                assertEquals("replacement",root.resolve("alpha.txt").readText())
                assertEquals("alpha",root.resolve("original-alpha.txt").readText())
                assertFalse(root.resolve("Download/marker.txt").exists())
                assertFalse(cancelledRan)
                val records=queue.records().associateBy{it.label}
                assertEquals(FileOperationQueue.State.COMPLETED,records.getValue("Owned blocker").state)
                assertEquals(FileOperationQueue.State.FAILED,records.getValue("Delete alpha.txt").state)
                assertTrue(records.getValue("Delete alpha.txt").error.orEmpty().contains(root.resolve("alpha.txt").path))
                assertEquals(FileOperationQueue.State.COMPLETED,records.getValue("Delete marker.txt").state)
            } finally {release.countDown()}
        }

    @Test fun queuedLocalCreateRechecksDisplayedDestinationIdentity() = scenario { activity,deck,root ->
        row(deck,"alpha.txt")
        val started=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
        val write=MainActivity::class.java.getDeclaredMethod("write",kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
        val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
        fun action(label:String)=deck.page.descendants.firstOrNull { it.isShown&&it.contentDescription==label }
        fun create(name:String) {
            val direct=action("New")
            if(direct!=null) assertTrue(direct.performClick()) else {
                assertTrue(requireNotNull(action("More options")).performClick())
                queueMenuClick(await("normal overflow"){observedModal(activity) as? ViewGroup},"New")
            }
            queueMenuClick(await("new menu"){observedModal(activity) as? ViewGroup},"File")
            val sheet=await("actual file name sheet"){observedModal(activity) as? smallthingz.ui.reverb.ReverbRecordingRenameSheet}
            fun field(name:String)=sheet.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(sheet)
            val dialog=field("dialog") as android.app.Dialog
            val decor=requireNotNull(dialog.window).decorView
            val attach=await("attached name sheet"){org.robolectric.util.ReflectionHelpers.getField<Any?>(decor,"mAttachInfo")}
            org.robolectric.util.ReflectionHelpers.setField(attach,"mHasWindowFocus",true)
            dialog.onWindowFocusChanged(true)
            val fieldView=field("field")
            val editor=fieldView.javaClass.getDeclaredField("editor").apply{isAccessible=true}.get(fieldView)
                as smallthingz.ui.reverb.ReverbSingleLineInputView
            assertTrue(editor.setTextFromSemantics(name))
            val confirm=(field("confirm") as smallthingz.ui.reverb.ReverbSheetButton).accessibilitySemanticView
            assertTrue(confirm.performClick())
            await("new operation admitted"){Unit.takeIf{queue.records().any{it.label=="Create $name"} }}
        }
        try {
            val blocker:()->Unit={started.countDown();check(release.await(15,java.util.concurrent.TimeUnit.SECONDS))}
            write.invoke(activity,blocker);assertTrue(started.await(5,java.util.concurrent.TimeUnit.SECONDS))
            create("queued-root.txt")
            deck.onSwitch(1);main.idleFor(Duration.ofMillis(650))
            create("queued-download.txt")
            val download=root.resolve("Download");val original=root.resolve("old-download")
            assertTrue(download.renameTo(original));assertTrue(download.mkdir())
            release.countDown()
            await("queued creates settle"){Unit.takeIf{!queue.busy}}
            assertTrue(root.resolve("queued-root.txt").isFile)
            assertFalse(download.resolve("queued-download.txt").exists());assertFalse(original.resolve("queued-download.txt").exists())
            val records=queue.records().associateBy{it.label}
            assertEquals(FileOperationQueue.State.COMPLETED,records.getValue("Create queued-root.txt").state)
            assertEquals(FileOperationQueue.State.FAILED,records.getValue("Create queued-download.txt").state)
            assertTrue(records.getValue("Create queued-download.txt").error.orEmpty().contains(download.path))
        } finally {release.countDown()}
    }

    @Test fun readableEmptyScopedFolderCanPullToRefreshWithoutPermissionPrompt() = scenario(
        setup={ root -> check(File(root,"Android/data/owned").mkdirs()) }
    ) { _,deck,root ->
        tap(row(deck,"Android"),140f)
        tap(row(deck,"data"),140f)
        tap(row(deck,"owned"),140f)
        val empty=await("successful empty protected folder") {
            deck.page.descendants.firstOrNull { it.isShown && it.contentDescription=="Empty" }
        }
        assertFalse("Readable empty folder is not a permission action",empty.isClickable)
        assertFalse(deck.page.descendants.any { it.isShown && it.contentDescription?.toString()?.startsWith("Allow folder access")==true })
        File(root,"Android/data/owned/first.txt").writeText("owned refresh")
        val surface=await("mounted protected folder pull surface") {
            deck.page.descendants.filterIsInstance<FilePullRefresh>().firstOrNull { it.isShown && it.width>0 && it.height>225 }
        }
        val down=SystemClock.uptimeMillis()
        for((action,y) in listOf(MotionEvent.ACTION_DOWN to 80f,MotionEvent.ACTION_MOVE to 150f,
            MotionEvent.ACTION_MOVE to 225f,MotionEvent.ACTION_UP to 225f)) {
            val event=MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,surface.width/2f,y,0)
            event.source=InputDevice.SOURCE_TOUCHSCREEN
            try { surface.dispatchTouchEvent(event) } finally {event.recycle()}
        }
        row(deck,"first.txt")
        assertFalse("Fresh actual listing retired the empty indicator",empty.isShown)
        assertFalse(deck.page.descendants.any { it.isShown && it.contentDescription?.toString()?.startsWith("Allow folder access")==true })
    }
    @Test fun selectedBodyDoesNotNavigateOrOpen(){scenario{activity,deck,root->
        val alpha=row(deck,"alpha.txt");tap(alpha,25f);assertTrue(alpha.isSelected)
        val folder=row(deck,"Folder");tap(folder,140f)
        assertTrue("selected mode row body must toggle Folder, not navigate",folder.isSelected)
        val archive=row(deck,"bundle.zip");tap(archive,140f);assertTrue("archive body must toggle, not open",archive.isSelected)
        assertTrue(row(deck,"alpha.txt").isSelected)
    }}
    @Test fun selectionReplacesNormalToolbar(){scenario{_,deck,_->
        val alpha=row(deck,"alpha.txt");tap(alpha,25f);assertTrue(alpha.isSelected)
        assertTrue(deck.page.descendants.any{it.contentDescription=="Clear selection"&&it.isShown})
        assertFalse("normal Up must not remain visible during selection",deck.page.descendants.any{it.contentDescription=="Up"&&it.isShown})
    }}
    @Test fun actualRangeAcrossFolderArchiveAndFilesAndClear(){scenario{activity,deck,_->
        val folder=row(deck,"Folder");tap(folder,25f);assertTrue(folder.isSelected)
        val last=row(deck,"zeta.txt");tap(last,140f,ViewConfiguration.getLongPressTimeout().toLong()+150)
        for(name in listOf("Folder","alpha.txt","bundle.zip","zeta.txt")) assertTrue("range $name",row(deck,name).isSelected)
        assertFalse("Outside range",row(deck,"Download").isSelected)
        tap(row(deck,"bundle.zip"),140f);assertFalse(row(deck,"bundle.zip").isSelected)
        tap(row(deck,"bundle.zip"),140f);assertTrue(row(deck,"bundle.zip").isSelected)
        val modal=MainActivity::class.java.getDeclaredField("modal").apply { isAccessible=true }
        val group=row(deck,"Folder");val now=SystemClock.uptimeMillis();val y=group.height/2f
        val down=MotionEvent.obtain(now,now,MotionEvent.ACTION_DOWN,140f,y,0);down.source=InputDevice.SOURCE_TOUCHSCREEN
        try{assertTrue(group.dispatchTouchEvent(down))}finally{down.recycle()}
        // Real popup has a continuous frame owner. Do not idle an entire virtual-time interval while open.
        repeat(2500) { if(modal.get(activity)==null) main.runOneTask() }
        assertNotNull("long press selected opens actual group menu",modal.get(activity))
        val up=MotionEvent.obtain(now,SystemClock.uptimeMillis(),MotionEvent.ACTION_UP,140f,y,0);up.source=InputDevice.SOURCE_TOUCHSCREEN
        try{group.dispatchTouchEvent(up)}finally{up.recycle()}
        for(name in listOf("Folder","alpha.txt","bundle.zip","zeta.txt")) assertTrue(row(deck,name).isSelected)
        // Hosted WindowManager does not route the popup's own predictive Back. Actual handset
        // fixture exercises it; retire the actual owned modal here without virtual frame looping.
        MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
        assertNull("Popup cleanup",modal.get(activity));main.idleFor(Duration.ofMillis(200))
        val clear=deck.page.descendants.first{it.contentDescription=="Clear selection"&&it.isShown}
        tap(clear,clear.width/2f)
        assertFalse("Actual clear action",row(deck,"Folder").isSelected);assertTrue(deck.page.descendants.any{it.contentDescription=="Up"&&it.isShown})
        tap(row(deck,"Folder"),140f)
        row(deck,"inside-owned.txt")
        assertFalse(deck.page.descendants.any { it.contentDescription=="Clear selection" && it.isShown })
    }}
    @Test fun selectionModePersistsAcrossPaneSwitchAndSearchRestored(){scenario{activity,deck,_->
        val alpha=row(deck,"alpha.txt");tap(alpha,25f)
        deck.onSwitch(1);main.idleFor(Duration.ofMillis(650))
        assertFalse(deck.page.descendants.any { it.contentDescription=="Clear selection" && it.isShown })
        deck.onSwitch(-1);main.idleFor(Duration.ofMillis(650));assertTrue(row(deck,"alpha.txt").isSelected)
        activity.onBackPressedDispatcher.onBackPressed();main.idleFor(Duration.ofMillis(200))
        deck.page.descendants.first{it.contentDescription=="Search"&&it.isShown}.performClick()
        val search=deck.page.descendants.filterIsInstance<android.widget.EditText>().first();assertTrue(search.isShown);search.setText("alpha")
        // Focused native field owns an unbounded frame callback in this host. Advance single tasks only.
        repeat(20) { main.runOneTask() };search.clearFocus()
        val alphaRow=row(deck,"alpha.txt");val now=SystemClock.uptimeMillis()
        for(action in listOf(MotionEvent.ACTION_DOWN,MotionEvent.ACTION_UP)) {
            val event=MotionEvent.obtain(now,now,action,25f,alphaRow.height/2f,0);event.source=InputDevice.SOURCE_TOUCHSCREEN
            try{assertTrue(alphaRow.dispatchTouchEvent(event))}finally{event.recycle()}
        }
        repeat(120) { if(!alphaRow.isSelected) main.runOneTask() }
        assertTrue("Actual icon click delivered",alphaRow.isSelected)
        assertFalse(search.isShown)
        activity.onBackPressedDispatcher.onBackPressed();assertTrue(search.isShown);assertEquals("alpha",search.text.toString());search.clearFocus()
    }}
    @Test @Config(qualifiers="w240dp-h800dp-mdpi") fun compactToolbarNarrow()=compactToolbarWidth(240)
    @Test @Config(qualifiers="w620dp-h800dp-mdpi") fun compactToolbarWide()=compactToolbarWidth(620)
    private fun compactToolbarWidth(w:Int){scenario{activity,deck,_->
        tap(row(deck,"alpha.txt"),25f)
        val decor=activity.window.decorView
        assertEquals("Actual configured viewport",w,decor.width)
        val clear=deck.page.descendants.first{it.contentDescription=="Clear selection"&&it.isShown}
        val copy=deck.page.descendants.first{it.contentDescription=="Copy selected"&&it.isShown}
        val more=deck.page.descendants.first{it.contentDescription=="Selected actions"&&it.isShown}
        val a=android.graphics.Rect();val b=android.graphics.Rect();val c=android.graphics.Rect()
        val shown=listOf(clear.getGlobalVisibleRect(a),copy.getGlobalVisibleRect(b),more.getGlobalVisibleRect(c))
        val detail="width=$w decor=${decor.width} pane=${deck.page.width} clear=$a copy=$b more=$c shown=$shown measured=${clear.width}/${copy.width}/${more.width}"
        println(detail)
        assertTrue(detail,shown.all{it});assertFalse(detail,android.graphics.Rect.intersects(a,b));assertFalse(detail,android.graphics.Rect.intersects(b,c));assertFalse(detail,android.graphics.Rect.intersects(a,c));assertTrue(detail,listOf(a,b,c).all{it.left>=0&&it.right<=w});assertFalse(detail,deck.page.descendants.any{it.contentDescription=="Up"&&it.isShown})
    }}
    @Test fun copyThenGroupMovePasteActualFilesAndPreserveOtherPaneSelection() =
        scenario(setup={ it.resolve("Download/marker.txt").writeText("marker") }) { activity,deck,root ->
            fun action(label:String)=deck.page.descendants.firstOrNull { it.isShown && it.contentDescription==label }
            fun toolbar(label:String)=await("toolbar $label"){action(label)}
            fun press(label:String) { val v=toolbar(label);tap(v,v.width/2f) }
            fun switch(offset:Int) { deck.onSwitch(offset);main.idleFor(Duration.ofMillis(650)) }
            switch(1);tap(row(deck,"marker.txt"),25f)
            assertTrue(row(deck,"marker.txt").isSelected)
            switch(-1);tap(row(deck,"alpha.txt"),25f);press("Copy selected")
            assertNull(action("Clear selection"));assertFalse(row(deck,"alpha.txt").isSelected)
            assertNotNull(toolbar("Paste"))
            switch(1);assertTrue("Other pane's selection survives staging",row(deck,"marker.txt").isSelected)
            press("Clear selection");press("Paste")
            // Creation precedes the first write. Wait for the actual payload.
            await("actual copied bytes"){root.resolve("Download/alpha.txt").takeIf { it.isFile && it.length()==5L }}
            assertEquals("alpha",root.resolve("Download/alpha.txt").readText());assertTrue(root.resolve("alpha.txt").isFile)
            row(deck,"alpha.txt")
            switch(-1);tap(row(deck,"Folder"),25f);tap(row(deck,"zeta.txt"),140f)
            assertTrue(row(deck,"Folder").isSelected);assertTrue(row(deck,"zeta.txt").isSelected)
            val more=toolbar("Selected actions")
            assertTrue(more.performClick())
            val modal=MainActivity::class.java.getDeclaredField("modal").apply{isAccessible=true}
            val menu=await("actual group menu"){modal.get(activity) as? ViewGroup}
            val move=await("actual Move action") {
                menu.descendants.firstOrNull {
                    val node=it.createAccessibilityNodeInfo()
                    node?.text?.toString()=="Move" || node?.contentDescription?.toString()=="Move"
                }?.let { label -> generateSequence(label) { it.parent as? View }
                    .firstOrNull { it.isClickable && it.isEnabled } }
            }
            assertTrue("Actual enabled Move menu row",move.performClick())
            assertNull(action("Clear selection"))
            MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
            main.idleFor(Duration.ofMillis(200))
            assertFalse(row(deck,"Folder").isSelected);assertFalse(row(deck,"zeta.txt").isSelected)
            switch(1);press("Paste")
            await("actual moved group"){root.resolve("Download/Folder/inside-owned.txt").takeIf{it.isFile && root.resolve("Download/zeta.txt").isFile && !root.resolve("Folder").exists() && !root.resolve("zeta.txt").exists()}}
            assertEquals("nested",root.resolve("Download/Folder/inside-owned.txt").readText())
            assertEquals("zeta",root.resolve("Download/zeta.txt").readText())
            assertFalse(root.resolve("Folder").exists());assertFalse(root.resolve("zeta.txt").exists())
            assertEquals("marker",root.resolve("Download/marker.txt").readText())
            row(deck,"zeta.txt");assertNull(action("Paste"))
        }

    @Test fun exactLocalCopyCanQueueWhileBusyAndKeepOriginalPasteDestinations() =
        scenario(setup={it.resolve("Download/marker.txt").writeText("marker")}) { activity,deck,root ->
            val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
            val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
            val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
            fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
            fun press(label:String){val v=await("actual $label"){action(label)};tap(v,v.width/2f)}
            fun switch(offset:Int){deck.onSwitch(offset);main.idleFor(Duration.ofMillis(650))}
            val source=root.resolve("alpha.txt")
            val timestamp=source.lastModified()
            try{
                tap(row(deck,"alpha.txt"),25f);press("Copy selected")
                val first:()->Unit={entered.countDown();check(release.await(30,java.util.concurrent.TimeUnit.SECONDS));root.resolve("prior-created.txt").writeText("earlier operation")}
                queueMethod.invoke(activity,"Owned blocker",first);assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
                switch(1);row(deck,"marker.txt");press("Paste")
                assertEquals(FileOperationQueue.State.QUEUED,queue.records().single{it.label=="Copy alpha.txt"}.state)
                assertFalse(root.resolve("Download/alpha.txt").exists())
                switch(-1);row(deck,"alpha.txt");press("Paste")
                assertEquals(2,queue.records().count{it.label=="Copy alpha.txt"&&it.state==FileOperationQueue.State.QUEUED})
                assertFalse(root.resolve("alpha (copy).txt").exists())
                release.countDown()
                await("both queued copy operations settle"){Unit.takeIf{!queue.busy}}
                assertEquals("alpha",source.readText())
                assertEquals(timestamp,source.lastModified())
                assertEquals("alpha",root.resolve("Download/alpha.txt").readText())
                val duplicate=root.resolve("alpha (copy).txt")
                assertEquals("alpha",duplicate.readText());assertEquals(timestamp,duplicate.lastModified())
                assertEquals("marker",root.resolve("Download/marker.txt").readText())
                assertEquals("earlier operation",root.resolve("prior-created.txt").readText())
                assertEquals(2,queue.records().count{it.label=="Copy alpha.txt"&&it.state==FileOperationQueue.State.COMPLETED})
            } finally {release.countDown()}
        }

    @Test fun queuedMovePartialFailureDoesNotClearReplacementClipboard() =
        scenario(setup={it.resolve("Download/marker.txt").writeText("marker")}) { activity,deck,root ->
            val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
            val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
            val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
            fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
            fun press(label:String){val v=await("actual $label"){action(label)};tap(v,v.width/2f)}
            fun switch(offset:Int){deck.onSwitch(offset);main.idleFor(Duration.ofMillis(650))}
            try {
                tap(row(deck,"alpha.txt"),25f);tap(row(deck,"zeta.txt"),140f)
                assertTrue(requireNotNull(action("Selected actions")).performClick())
                queueMenuClick(await("actual group menu"){observedModal(activity) as? ViewGroup},"Move")
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(200))
                val blocker:()->Unit={entered.countDown();check(release.await(30,java.util.concurrent.TimeUnit.SECONDS))}
                queueMethod.invoke(activity,"Owned blocker",blocker);assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
                switch(1);row(deck,"marker.txt");press("Paste")
                assertEquals(FileOperationQueue.State.QUEUED,queue.records().single{it.label=="Move 2 items"}.state)
                assertNull("Original queued Move is reserved once",action("Paste"))
                switch(-1);tap(row(deck,"Folder"),25f);press("Copy selected")
                assertNotNull("Replacement clipboard independent of original queued Move",action("Paste"))
                assertTrue(root.resolve("zeta.txt").renameTo(root.resolve("original-zeta.txt")))
                root.resolve("zeta.txt").writeText("replacement")
                release.countDown()
                await("queued partial move settles"){Unit.takeIf{!queue.busy}}
                assertEquals("alpha",root.resolve("Download/alpha.txt").readText())
                assertFalse(root.resolve("alpha.txt").exists())
                assertEquals("replacement",root.resolve("zeta.txt").readText())
                assertEquals("zeta",root.resolve("original-zeta.txt").readText())
                assertFalse(root.resolve("Download/zeta.txt").exists())
                val failed=queue.records().single{it.label=="Move 2 items"}
                assertEquals(FileOperationQueue.State.FAILED,failed.state)
                assertTrue(failed.error.orEmpty().contains("Move 1 of 2"))
                assertTrue(failed.error.orEmpty().contains(root.resolve("zeta.txt").path))
                row(deck,"Folder");press("Paste")
                await("replacement clipboard still pastes actual directory"){
                    root.resolve("Folder (copy)/inside-owned.txt").takeIf{it.isFile&&!queue.busy}
                }
                assertEquals("nested",root.resolve("Folder (copy)/inside-owned.txt").readText())
            }finally{release.countDown()}
        }

    @Test fun queuedPartialMoveWithUnchangedClipboardRetainsOnlyUnfinishedSuffix() =
        scenario(setup={it.resolve("Download/marker.txt").writeText("marker")}) { activity,deck,root ->
            val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
            val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
            val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
            fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
            fun press(label:String){val v=await("actual $label"){action(label)};tap(v,v.width/2f)}
            val second=root.resolve("zeta.txt");val originalReceipt=requireNotNull(LocalFileReceipt.read(second))
            try {
                tap(row(deck,"alpha.txt"),25f);tap(row(deck,"zeta.txt"),140f)
                assertTrue(requireNotNull(action("Selected actions")).performClick())
                queueMenuClick(await("actual group menu"){observedModal(activity) as? ViewGroup},"Move")
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(200))
                val blocker:()->Unit={entered.countDown();check(release.await(30,java.util.concurrent.TimeUnit.SECONDS))}
                queueMethod.invoke(activity,"Owned blocker",blocker);assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
                deck.onSwitch(1);main.idleFor(Duration.ofMillis(650));row(deck,"marker.txt");press("Paste")
                assertEquals(FileOperationQueue.State.QUEUED,queue.records().single{it.label=="Move 2 items"}.state)
                assertNull("Original queued Move cannot be admitted twice",action("Paste"))
                val parked=root.resolve("parked-zeta.txt")
                assertTrue(second.renameTo(parked));second.writeText("replacement")
                release.countDown()
                await("partial move settles"){Unit.takeIf{!queue.busy}}
                assertEquals("alpha",root.resolve("Download/alpha.txt").readText())
                assertFalse(root.resolve("alpha.txt").exists())
                assertFalse(root.resolve("Download/zeta.txt").exists())
                assertEquals("replacement",second.readText())
                val failed=queue.records().single{it.label=="Move 2 items"}
                assertEquals(FileOperationQueue.State.FAILED,failed.state)
                assertTrue(failed.error.orEmpty().contains("Move 1 of 2"))
                // A separate external edit puts the original exact unfinished
                // inode back. User clicks the real Paste again; no automatic retry.
                assertTrue(second.renameTo(root.resolve("replacement-zeta.txt")))
                assertTrue(parked.renameTo(second));assertEquals(originalReceipt,LocalFileReceipt.read(second))
                row(deck,"marker.txt");press("Paste")
                await("unfinished suffix only receives explicit second paste"){Unit.takeIf{!queue.busy}}
                assertEquals("zeta",root.resolve("Download/zeta.txt").readText())
                assertFalse(second.exists())
                assertEquals("alpha",root.resolve("Download/alpha.txt").readText())
                assertEquals("replacement",root.resolve("replacement-zeta.txt").readText())
                assertEquals(FileOperationQueue.State.COMPLETED,queue.records().single{it.label=="Move zeta.txt"}.state)
                assertEquals(1,queue.records().count{it.label=="Move 2 items"})
                row(deck,"marker.txt");assertNull("Successful suffix move clears original clipboard",action("Paste"))
            }finally{release.countDown()}
        }

    @Test fun cancelledQueuedMoveCanBeReadmittedButReplacedDestinationCannotReceiveIt() =
        scenario(setup={it.resolve("Download/marker.txt").writeText("marker")}) { activity,deck,root ->
            val entered=java.util.concurrent.CountDownLatch(1);val release=java.util.concurrent.CountDownLatch(1)
            val queueMethod=MainActivity::class.java.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
            val queue=MainActivity::class.java.getDeclaredField("operations").apply{isAccessible=true}.get(activity) as FileOperationQueue
            fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
            fun press(label:String){val v=await("actual $label"){action(label)};tap(v,v.width/2f)}
            try{
                tap(row(deck,"alpha.txt"),25f)
                assertTrue(requireNotNull(action("Selected actions")).performClick())
                queueMenuClick(await("actual single selection menu"){observedModal(activity) as? ViewGroup},"Move")
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(200))
                val blocker:()->Unit={entered.countDown();check(release.await(30,java.util.concurrent.TimeUnit.SECONDS))}
                queueMethod.invoke(activity,"Owned blocker",blocker);assertTrue(entered.await(5,java.util.concurrent.TimeUnit.SECONDS))
                deck.onSwitch(1);main.idleFor(Duration.ofMillis(650));row(deck,"marker.txt");press("Paste")
                val first=queue.records().single{it.label=="Move alpha.txt"}
                assertEquals(FileOperationQueue.State.QUEUED,first.state)
                assertNull(action("Paste"))
                assertTrue(requireNotNull(action("More options")).performClick())
                queueMenuClick(await("operations menu"){observedModal(activity) as? ViewGroup},"File operations")
                queueMenuClick(await("queued move menu"){observedModal(activity) as? ViewGroup},"Move alpha.txt · Queued")
                queueMenuClick(await("operation actions"){observedModal(activity) as? ViewGroup},"Cancel queued operation")
                assertEquals(FileOperationQueue.State.CANCELLED,queue.records().single{it.id==first.id}.state)
                MainActivity::class.java.getDeclaredMethod("dismissModal").apply{isAccessible=true}.invoke(activity)
                main.idleFor(Duration.ofMillis(200))
                press("Paste")
                val second=queue.records().single{it.label=="Move alpha.txt"&&it.state==FileOperationQueue.State.QUEUED}
                assertNotEquals(first.id,second.id)
                val destination=root.resolve("Download");val previous=root.resolve("old-download")
                assertTrue(destination.renameTo(previous));assertTrue(destination.mkdir())
                release.countDown()
                await("queued replacement destination settles"){Unit.takeIf{!queue.busy}}
                assertEquals("alpha",root.resolve("alpha.txt").readText())
                assertFalse(destination.resolve("alpha.txt").exists());assertFalse(previous.resolve("alpha.txt").exists())
                assertEquals("marker",previous.resolve("marker.txt").readText())
                val failed=queue.records().single{it.id==second.id}
                assertEquals(FileOperationQueue.State.FAILED,failed.state)
                assertTrue(failed.error.orEmpty().contains(destination.path))
            }finally{release.countDown()}
        }

    @Test @Config(qualifiers="w240dp-h800dp-mdpi") fun visiblePasteNarrow()=visiblePasteWidth(240)
    @Test @Config(qualifiers="w620dp-h800dp-mdpi") fun visiblePasteWide()=visiblePasteWidth(620)
    private fun visiblePasteWidth(w:Int) {scenario{activity,deck,_->
        fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
        row(deck,"alpha.txt");assertNull(action("Paste"));assertNotNull(action("Search"))
        tap(row(deck,"alpha.txt"),25f); val copy=requireNotNull(action("Copy selected"));tap(copy,copy.width/2f)
        assertNull("Successful Copy retires the current selection",action("Clear selection"))
        val paste=await("visible Paste without manual clear"){action("Paste")}
        val decor=activity.window.decorView;decor.measure(View.MeasureSpec.makeMeasureSpec(w,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(decor.height,View.MeasureSpec.EXACTLY));decor.layout(0,0,w,decor.height)
        val controls=listOfNotNull(action("Up"),action("Paste"),action("Search"),action("More options"),deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription?.startsWith("Pane ")==true})
        val rects=controls.map{android.graphics.Rect().also{r->assertTrue(it.getGlobalVisibleRect(r))}}
        assertEquals(w,decor.width);assertTrue(paste.width>=48);assertEquals(w>=350,action("Search")!=null)
        assertTrue(rects.all{it.left>=0&&it.right<=w&&it.width()>=48});for(i in rects.indices)for(j in 0 until i)assertFalse(android.graphics.Rect.intersects(rects[i],rects[j]))
        println("Paste viewport=$w visible controls=$rects")
        // The real archive browser route must retire Paste before the native listing completes.
        // Actual libarchive contents and return to the local Paste route are checked on handset.
        tap(row(deck,"bundle.zip"),140f)
        await("archive route header"){deck.page.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="bundle.zip"&&it.parent !is RecyclerView}}
        assertNull(action("Paste"))
    }}

    @Test @Config(qualifiers="w240dp-h800dp-mdpi") fun emptyNewAndRowMetadataNarrow()=emptyNewAndMetadata(240)
    @Test @Config(qualifiers="w620dp-h800dp-mdpi") fun emptyNewAndRowMetadataWide()=emptyNewAndMetadata(620)
    private fun emptyNewAndMetadata(w:Int){scenario{activity,deck,root->
        fun action(label:String)=deck.page.descendants.firstOrNull{it.isShown&&it.contentDescription==label}
        val file=row(deck,"alpha.txt")
        val filename=file.descendants.filterIsInstance<TextView>().single{it.text.toString()=="alpha.txt"}
        val expected=android.text.format.Formatter.formatShortFileSize(activity,5L)
        val amount=file.descendants.filterIsInstance<TextView>().single{it.text.toString()==expected&&it.isShown}
        val nameRect=android.graphics.Rect();val sizeRect=android.graphics.Rect();assertTrue(filename.getGlobalVisibleRect(nameRect));assertTrue(amount.getGlobalVisibleRect(sizeRect));assertTrue(sizeRect.top>=nameRect.bottom)
        val date=java.text.DateFormat.getDateInstance(java.text.DateFormat.SHORT).format(java.util.Date(root.resolve("alpha.txt").lastModified()))
        val dateView=file.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()==date}
        if(w>=350) {val rect=android.graphics.Rect();assertNotNull(dateView);assertTrue(dateView!!.getGlobalVisibleRect(rect));assertTrue(rect.left>=nameRect.right)} else assertNull(dateView)
        val folder=row(deck,"Folder")
        await("direct item count below folder"){folder.descendants.filterIsInstance<TextView>().firstOrNull{it.isShown&&it.text.toString()=="1 item"}}
        assertNull(action("New"));tap(file,25f);val copy=requireNotNull(action("Copy selected"));tap(copy,copy.width/2f)
        assertNull("Successful Copy retires the current selection",action("Clear selection"))
        tap(row(deck,"Download"),140f)
        val paste=await("empty destination Paste"){action("Paste")};val create=await("visible New in empty destination"){action("New")}
        val decor=activity.window.decorView;decor.measure(View.MeasureSpec.makeMeasureSpec(w,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(decor.height,View.MeasureSpec.EXACTLY));decor.layout(0,0,w,decor.height)
        val a=android.graphics.Rect();val b=android.graphics.Rect();assertTrue(paste.getGlobalVisibleRect(a));assertTrue(create.getGlobalVisibleRect(b));assertFalse(android.graphics.Rect.intersects(a,b));assertTrue(a.width()>=48&&b.width()>=48)
        if(w>=410) assertEquals(a.top,b.top) else assertTrue(b.top>a.bottom)
        println("metadata and empty primary width=$w name=$nameRect size=$sizeRect paste=$a new=$b")
    }}

}
