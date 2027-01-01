package dev.myfm

import android.os.Environment
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import androidx.recyclerview.widget.RecyclerView
import kotlinx.coroutines.Job
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.android.controller.ActivityController
import org.robolectric.shadows.ShadowEnvironment
import java.io.File
import java.nio.file.Files
import java.time.Duration
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/** Exact production queue and pane visibility baseline; no product instrumentation.
 * The remote/PFD and native-size measurements belong to separate fixtures. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk=[35],qualifiers="w360dp-h800dp-mdpi",shadows=[OwnedSelectionEnvironment::class])
class OperationRefreshCoalescingTest {
    private val main get()=shadowOf(Looper.getMainLooper())
    private fun await(label:String,ready:()->Boolean) {
        val end=System.nanoTime()+10_000_000_000L
        while(System.nanoTime()<end) {
            if(ready())return
            repeat(8){main.runOneTask()}
            Thread.sleep(5)
        }
        error("Timed out: $label")
    }
    private inline fun <reified T> field(owner:Any,name:String):T =
        owner.javaClass.getDeclaredField(name).apply{isAccessible=true}.get(owner) as T

    private fun scenario(run:(MainActivity,Panes,File,List<File>)->Unit) =
        lifecycleScenario { a,deck,root,paths,_ -> run(a,deck,root,paths) }

    private fun lifecycleScenario(run:(MainActivity,Panes,File,List<File>,ActivityController<MainActivity>)->Unit) {
        val app=RuntimeEnvironment.getApplication()
        val root=Files.createTempDirectory(app.cacheDir.toPath(),"owned-refresh-").toFile().canonicalFile
        val dirs=List(10){i->root.resolve("dir-$i").apply{check(mkdir());resolve("marker-$i").writeText("owned $i")}}
        // Two identical paths plus ten distinct child folders exercise real
        // Pane/Browser ownership, not an artificial numerical model.
        val paths=listOf(root,root)+dirs
        OwnedSelectionEnvironment.owned=root
        ShadowEnvironment.setExternalStorageDirectory(root.toPath())
        ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED)
        val saved=JSONArray()
        paths.forEach{saved.put(JSONObject().put("dir",it.absolutePath).put("mode","Local")
            .put("apps",false).put("q","").put("scroll",0).put("sort",0).put("offset",0))}
        val prefs=app.getSharedPreferences("browser",0)
        prefs.edit().clear().putInt("intro",3).putBoolean("showThumbnails",false)
            .putBoolean("remoteThumbnails",false).putString("panes",saved.toString()).putInt("index",0).commit()
        val c=Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val a=c.get()
            val deck=a.findViewById<ViewGroup>(android.R.id.content).getChildAt(0) as Panes
            val decor=a.window.decorView
            val dm=a.resources.displayMetrics;val w=dm.widthPixels;val h=dm.heightPixels
            decor.measure(View.MeasureSpec.makeMeasureSpec(w,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(h,View.MeasureSpec.EXACTLY))
            decor.layout(0,0,w,h)
            deck.show(false);main.idleFor(Duration.ofMillis(650))
            assertEquals(12,deck.count)
            run(a,deck,root,paths,c)
        } finally {
            c.pause().stop().destroy()
            prefs.edit().clear().commit()
            OwnedSelectionEnvironment.owned=null
            root.deleteRecursively()
        }
    }
    private fun browsers(a:MainActivity)=field<List<Any>>(a,"browsers")
    private fun tokens(a:MainActivity)=browsers(a).map{field<AtomicBoolean>(it,"cancel")}
    private fun dirty(a:MainActivity)=browsers(a).map{field<Boolean>(it,"operationReloadPending")}
    private fun jobs(a:MainActivity)=browsers(a).map{field<Job?>(it,"load")}
    private fun loaded(a:MainActivity)=browsers(a).all{field<RecyclerView>(it,"list").isEnabled && field<Job?>(it,"load")?.isActive!=true}

    private fun clipFor(file:File,receipt:LocalFileReceipt?):Any =
        Class.forName("dev.myfm.MainActivity\$Clip").getDeclaredConstructor(
            Any::class.java,String::class.java,Boolean::class.javaPrimitiveType,LocalFileReceipt::class.java)
            .apply { isAccessible=true }.newInstance(file,file.name,false,receipt)

    private fun publishClipboard(a:MainActivity,clips:List<Any>) {
        a.javaClass.getDeclaredMethod("setClipboard",List::class.java)
            .apply { isAccessible=true }.invoke(a,clips)
    }

    @Test fun pausedOnlyQueueDoesNotHideForegroundPaste()=scenario { a,deck,root,paths ->
        await("initial listings"){loaded(a)}
        deck.onSwitch(2);main.idleFor(Duration.ofMillis(650))
        val queue=field<FileOperationQueue>(a,"operations")
        val paused=queue.enqueue("paused",{error("must remain paused")})
        assertTrue(queue.pause(paused.id))
        val source=root.resolve("foreground.txt").apply { writeText("owned") }
        // Without an exact receipt this paste cannot queue behind a writer.
        publishClipboard(a,listOf(clipFor(source,null)))
        val paste=field<View>(browsers(a)[2],"pasteHeader")
        assertTrue("Only a paused task exists, unrelated Paste should be available",paste.isShown)
        assertTrue(paste.performClick())
        await("foreground paste settled"){queue.records().any{it.state==FileOperationQueue.State.COMPLETED}}
        assertEquals("owned",paths[2].resolve(source.name).readText())
        assertEquals(FileOperationQueue.State.PAUSED,queue.record(paused.id)?.state)
        assertTrue(queue.cancel(paused.id))
        assertFalse(queue.busy)
    }

    @Test fun clipboardEligibilityIsBoundedAcrossPaneUpdatesAndRetiresOnReplacement()=scenario { a,_,root,_ ->
        await("initial listings"){loaded(a)}
        val queue=field<FileOperationQueue>(a,"operations")
        val work=queue.enqueue("held",{})
        assertSame(work,queue.startNext())
        val file=root.resolve("source").apply { writeText("owned") }
        val exact=clipFor(file,requireNotNull(LocalFileReceipt.read(file)))
        val owners=browsers(a)
        val update=a.javaClass.getDeclaredMethod("updatePaste",owners.first().javaClass).apply{isAccessible=true}
        val clips=object:AbstractList<Any>(){
            override val size=16_384
            var reads=0
            override fun get(index:Int):Any {reads++;return exact}
        }
        try {
            val begin=System.nanoTime()
            publishClipboard(a,clips)
            val initial=clips.reads
            repeat(20){for(owner in owners)update.invoke(a,owner)}
            println("PASTE_ADMISSION panes=${owners.size} initial=$initial total=${clips.reads} us=${(System.nanoTime()-begin)/1000}")
            assertTrue(field<View>(owners[0],"pasteHeader").isShown)
            assertEquals(clips.size,clips.reads)
            publishClipboard(a,listOf(clipFor(file,null)))
            assertFalse("Replacement must not inherit queue admission",field<View>(owners[0],"pasteHeader").isShown)
        } finally {queue.finish(work)}
    }

    @Test fun listingCompletionKeepsActiveTransferFeedbackAndNavigation()=scenario { a,deck,_,_ ->
        await("initial listings"){loaded(a)}
        val owner=browsers(a)[0]
        val marker=field<View>(owner,"progress")
        val queue=field<FileOperationQueue>(a,"operations")
        val started=CountDownLatch(1)
        val finish=CountDownLatch(1)
        queue.enqueue("held transfer",{
            started.countDown()
            check(finish.await(20,TimeUnit.SECONDS))
        })
        try {
            a.javaClass.getDeclaredMethod("drainOperations").apply{isAccessible=true}.invoke(a)
            await("transfer admitted"){started.count==0L && marker.isShown}
            val old=jobs(a)[0]
            a.javaClass.getDeclaredMethod("refreshListing",owner.javaClass).apply{isAccessible=true}.invoke(a,owner)
            await("folder read completed"){jobs(a)[0]!==old && loaded(a)}
            assertTrue(queue.busy)
            assertTrue("Refresh hid the still-running transfer",marker.isShown)
            deck.onSwitch(2);main.idleFor(Duration.ofMillis(650))
            assertTrue(field<RecyclerView>(browsers(a)[2],"list").isShown)
            assertFalse(field<View>(browsers(a)[2],"progress").isShown)
            deck.onSwitch(-2);main.idleFor(Duration.ofMillis(650))
            assertTrue(marker.isShown)
            finish.countDown()
            await("settled and refreshed"){!queue.busy && loaded(a)}
            assertFalse(marker.isShown)
        } finally {finish.countDown()}
    }

    @Test fun linkedRowClickImmediatelyShowsShellAndAllowsSwitchBeforeReply()=linkedRowClick(false)
    @Test fun leaveLinkedFolderDuringLoadCancelsLastWaiterAndRejectsLateRows()=linkedRowClick(true)

    private fun linkedRowClick(leaveFolder:Boolean)=scenario { a,deck,_,_ ->
        await("initial listings"){loaded(a)}
        val owner=browsers(a)[0]
        val list=field<RecyclerView>(owner,"list")
        val parent=android.net.Uri.parse("content://app.itsmesamey.myfm.centeral/tree/test/document/root")
        val child=parent.buildUpon().appendPath("child").build()
        val cache=field<Lazy<ListingCache<android.net.Uri,RemoteEntry>>>(a,"recent\$delegate").value
        kotlinx.coroutines.runBlocking {
            cache.get(parent){listOf(RemoteEntry(child,"Child",true,-1,android.provider.DocumentsContract.Document.MIME_TYPE_DIR,0))}
        }
        val started=CountDownLatch(1)
        val release=CountDownLatch(1)
        val scope=kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.Dispatchers.IO)
        val cancelled=CountDownLatch(1)
        val returned=CountDownLatch(1)
        val seed=scope.launch {
            cache.get(child) { signal ->
                signal.setOnCancelListener { cancelled.countDown() }
                started.countDown()
                check(release.await(10,TimeUnit.SECONDS))
                returned.countDown()
                listOf(RemoteEntry(child.buildUpon().appendPath("file").build(),"ready.txt",false,1,"text/plain",0))
            }
        }
        try {
            assertTrue(started.await(5,TimeUnit.SECONDS))
            a.javaClass.getDeclaredMethod("browse",DevicePath::class.java).apply{isAccessible=true}
                .invoke(a,DevicePath(parent,listOf(Location(parent,"Root",0))))
            main.idleFor(Duration.ofMillis(650))
            await("linked parent visible"){list.isShown && list.childCount==1 && "Child" in rowNames(a,0)}
            val row=list.getChildAt(0)
            val startedAt=System.nanoTime()
            assertTrue(row.performClick())
            val shellUs=(System.nanoTime()-startedAt)/1000
            assertEquals("Child",field<android.widget.TextView>(owner,"title").text.toString())
            assertTrue(field<View>(owner,"progress").isShown)
            assertFalse(list.isEnabled)
            assertEquals(0,list.adapter!!.itemCount)
            assertTrue(jobs(a)[0]?.isActive==true)
            println("Linked click to loading shell ${shellUs}us")
            // The browser is now the sole waiter on the exact transport.
            seed.cancel()
            await("synthetic seed detached"){seed.isCompleted}
            assertEquals(1L,cancelled.count)
            if (leaveFolder) {
                val old=requireNotNull(jobs(a)[0])
                a.javaClass.getDeclaredMethod("browse",DevicePath::class.java).apply{isAccessible=true}
                    .invoke(a,DevicePath(parent,listOf(Location(parent,"Root",0))))
                await("parent restored while child read held"){old.isCancelled && list.isEnabled && "Child" in rowNames(a,0)}
                assertTrue(cancelled.await(5,TimeUnit.SECONDS))
                release.countDown()
                assertTrue(returned.await(5,TimeUnit.SECONDS))
                main.idleFor(Duration.ofMillis(300))
                assertNull(cache.peek(child))
                assertEquals(setOf("Child"),rowNames(a,0))
                assertFalse(field<View>(owner,"progress").isShown)
                return@scenario
            }
            deck.onSwitch(2)
            main.idleFor(Duration.ofMillis(650))
            val sibling=field<RecyclerView>(browsers(a)[2],"list")
            assertTrue(sibling.isShown && sibling.isEnabled)
            assertTrue("marker-0" in rowNames(a,2))
            release.countDown()
            await("hidden linked result") {list.isEnabled && "ready.txt" in rowNames(a,0)}
            assertTrue(sibling.isShown && "marker-0" in rowNames(a,2))
        } finally { release.countDown();scope.cancel() }
    }

    @Test fun linkedProducerCancellationLeavesAnActionableRetryOnTheCurrentPane()=scenario { a,_,_,_ ->
        await("initial listings"){loaded(a)}
        val owner=browsers(a)[0]
        val list=field<RecyclerView>(owner,"list")
        val uri=android.net.Uri.parse("content://app.itsmesamey.myfm.centeral/tree/test/document/interrupted")
        val cache=field<Lazy<ListingCache<android.net.Uri,RemoteEntry>>>(a,"recent\$delegate").value
        val started=CountDownLatch(1)
        val release=CountDownLatch(1)
        val scope=kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.Dispatchers.IO)
        scope.launch {
            cache.get(uri){
                started.countDown()
                check(release.await(10,TimeUnit.SECONDS))
                throw kotlinx.coroutines.CancellationException("owned producer ended")
            }
        }
        try {
            assertTrue(started.await(5,TimeUnit.SECONDS))
            a.javaClass.getDeclaredMethod("browse",DevicePath::class.java).apply{isAccessible=true}
                .invoke(a,DevicePath(uri,listOf(Location(uri,"Interrupted",0))))
            val job=requireNotNull(jobs(a)[0])
            assertTrue(job.isActive)
            release.countDown()
            await("interrupted provider settled"){job.isCompleted}
            main.idleFor(Duration.ofMillis(300))
            assertFalse(field<View>(owner,"progress").isShown)
            assertFalse(list.isEnabled)
            val retry=field<View>(owner,"empty")
            assertTrue("An active pane cannot remain blank after provider cancellation",retry.isShown && retry.isClickable)
            assertEquals("Retry",retry.contentDescription)
            val search=field<android.widget.EditText>(owner,"search")
            search.setText("old")
            search.text.clear()
            assertTrue("Closing search must preserve retry",retry.isShown && retry.isClickable)
            val fresh=RemoteEntry(uri,"retried.txt",false,42,"text/plain",0)
            kotlinx.coroutines.runBlocking { cache.get(uri){listOf(fresh)} }
            assertTrue(retry.performClick())
            await("one explicit retry restores usable folder"){list.isEnabled && rowNames(a,0)==setOf("retried.txt")}
            assertFalse(retry.isShown)
        } finally {release.countDown();scope.cancel()}
    }

    @Test fun pullRefreshReadmitsRetiredLinkedPaneOnlyWhenVisible()=scenario { a,deck,_,_ ->
        await("initial listings"){loaded(a)}
        val owner=browsers(a)[8]
        val pane=field<Any>(owner,"boundPane")
        val uri=android.net.Uri.parse("content://app.itsmesamey.myfm.centeral/tree/test/document/owned")
        val device=DevicePath(uri,listOf(Location(uri,"Owned",0)))
        pane.javaClass.getDeclaredField("device").apply{isAccessible=true}.set(pane,device)
        val cache=field<Lazy<ListingCache<android.net.Uri,RemoteEntry>>>(a,"recent\$delegate").value
        val started=CountDownLatch(1)
        val cancelled=CountDownLatch(1)
        val release=CountDownLatch(1)
        val scope=kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.Dispatchers.IO)
        scope.launch {
            cache.get(uri){signal->
                signal.setOnCancelListener { cancelled.countDown() }
                started.countDown()
                check(release.await(5,TimeUnit.SECONDS))
                emptyList()
            }
        }
        try {
            assertTrue(started.await(5,TimeUnit.SECONDS))
            // Let the actual hidden browser join the in-flight transport.
            a.javaClass.getDeclaredMethod("loadPane",owner.javaClass,pane.javaClass,
                Boolean::class.javaPrimitiveType,Boolean::class.javaPrimitiveType)
                .apply{isAccessible=true}.invoke(a,owner,pane,false,false)
            val pending=requireNotNull(jobs(a)[8])
            assertTrue(pending.isActive)
            assertFalse(field<RecyclerView>(owner,"list").isEnabled)
            a.javaClass.getDeclaredMethod("refreshListing",owner.javaClass).apply{isAccessible=true}.invoke(a,browsers(a)[0])
            assertTrue(cancelled.await(5,TimeUnit.SECONDS))
            release.countDown()
            assertTrue("Retired linked read has no path back to a fresh listing",field(owner,"linkedReloadPending"))
            assertSame(pending,jobs(a)[8])
            // Seed a complete fresh observation, without contacting a device.
            val entry=RemoteEntry(uri,"fresh.txt",false,12,"text/plain",0)
            kotlinx.coroutines.runBlocking { cache.get(uri){listOf(entry)} }
            deck.onPaneWillShow(8)
            await("linked preview readmitted"){field<RecyclerView>(owner,"list").isEnabled && "fresh.txt" in rowNames(a,8)}
            assertFalse(field(owner,"linkedReloadPending"))
            val fresh=jobs(a)[8]
            deck.onPaneWillShow(8)
            assertSame(fresh,jobs(a)[8])
        } finally {release.countDown();scope.cancel()}
    }

    @Test fun cancelledTransferSettlesPartialBatchAndDrainsAdmittedSuccessor() =
        interruptedBatch(kotlinx.coroutines.CancellationException("transfer cancelled"))

    @Test fun platformCancellationPreservesPartialClipboardAndDrainsSuccessor() =
        interruptedBatch(android.os.OperationCanceledException("provider cancelled"))

    @Test fun groupPreservesDirectCancellationButReportsIncompleteCleanup()=scenario { a,_,_,_ ->
        val group=a.javaClass.getDeclaredMethod("groupWork",List::class.java,Function1::class.java)
            .apply { isAccessible=true }
        fun failure(error:Exception):Throwable? {
            val seen=mutableListOf<Int>()
            val action:(Int)->Unit={ seen.add(it); if(it==2) throw error }
            val result=assertThrows(java.lang.reflect.InvocationTargetException::class.java) {
                group.invoke(a,listOf(1,2,3),action)
            }
            assertEquals(listOf(1,2),seen)
            return result.cause
        }
        val cancel=android.os.OperationCanceledException()
        assertSame(cancel,failure(cancel))
        val cleanup=java.io.IOException("Check partial files",cancel)
        val reported=requireNotNull(failure(cleanup))
        assertSame(cleanup,reported.cause)
        assertEquals("Completed 1 of 3: Check partial files",reported.message)
    }

    private fun interruptedBatch(interruption:RuntimeException)=scenario { a,_,root,_ ->
        await("initial listings"){loaded(a)}
        val queue=field<FileOperationQueue>(a,"operations")
        val batch=PasteBatch(listOf("copied","interrupted","later"),"Copy")
        var pending:List<String>?=null
        val first=queue.enqueue("first",{
            batch.run { name ->
                if(name=="interrupted")throw interruption
                root.resolve(name).writeText(name)
            }
        },settled={pending=batch.remaining(false)})
        val second=queue.enqueue("second",{root.resolve("successor").writeText("done")})
        a.javaClass.getDeclaredMethod("drainOperations").apply{isAccessible=true}.invoke(a)
        await("drain returned"){field<Job?>(a,"operationDrain")?.isCompleted==true}
        assertEquals(listOf("interrupted","later"),pending)
        assertEquals("copied",root.resolve("copied").readText())
        assertFalse(root.resolve("later").exists())
        assertFalse("A worker cancellation stranded the remaining queue",queue.busy)
        assertEquals("done",root.resolve("successor").readText())
        val records=queue.records().associateBy { it.id }
        assertEquals(FileOperationQueue.State.CANCELLED,records.getValue(first.id).state)
        assertEquals(FileOperationQueue.State.COMPLETED,records.getValue(second.id).state)
    }

    @Test fun legacyMixedBatchPartialPasteReportsFailedAndRetainsOnlyUncommittedSuffix()=scenario { a,deck,root,paths ->
        await("initial real listings"){loaded(a)}
        val archive=root.resolve("owned-paste.zip")
        java.util.zip.ZipOutputStream(archive.outputStream()).use { out ->
            for(name in listOf("first.txt","conflict.txt","later.txt")) {
                out.putNextEntry(java.util.zip.ZipEntry(name))
                out.write("archive:$name".toByteArray())
                out.closeEntry()
            }
        }
        val destination=paths[2]
        val existing=destination.resolve("conflict.txt").apply { writeText("keep original") }
        val source=ArchiveSource(archive.path)
        val first=root.resolve("first.txt").apply { writeText("local first") }
        val conflict=root.resolve("conflict.txt").apply { writeText("local conflict") }
        val ctor=Class.forName("dev.myfm.MainActivity\$Clip").getDeclaredConstructor(
            Any::class.java,String::class.java,Boolean::class.javaPrimitiveType,LocalFileReceipt::class.java)
            .apply { isAccessible=true }
        // A real mixed clipboard takes the legacy path even when the local
        // prefix has exact receipts. The third archive item must not run;
        // host Robolectric cannot load Android libarchive.
        val clips=listOf(first,conflict).map { file ->
            ctor.newInstance(file,file.name,false,requireNotNull(LocalFileReceipt.read(file)))
        } + ctor.newInstance(ArchiveLocation(source,"later.txt"),"later.txt",false,null)
        val clipField=a.javaClass.getDeclaredField("clipboard").apply { isAccessible=true }
        // Android's one-pane selection cannot build this synthetic mixed
        // clipboard via the UI, but its real Paste admission is exercised.
        // The third archive member must not run (host has no libarchive JNI).
        deck.onSwitch(2);main.idleFor(Duration.ofMillis(650))
        val owner=browsers(a)[2]
        await("destination listing ready"){field<Boolean>(owner,"selectionReady")&&
            field<RecyclerView>(owner,"list").isEnabled&&"marker-0" in rowNames(a,2)}
        a.javaClass.getDeclaredMethod("setClipboard",List::class.java)
            .apply { isAccessible=true }.invoke(a,clips)
        val paste=field<View>(owner,"pasteHeader")
        await("actual visible Paste"){paste.isShown&&paste.isEnabled}
        assertTrue(paste.performClick())
        val queue=field<FileOperationQueue>(a,"operations")
        await("actual mixed paste settled"){!queue.busy&&queue.records().isNotEmpty()}
        val result=queue.records().single()
        assertEquals(FileOperationQueue.State.FAILED,result.state)
        assertTrue(result.error.orEmpty(),result.error.orEmpty().contains("Copied 1 of 3"))
        assertTrue(result.error.orEmpty(),result.error.orEmpty().contains("conflict.txt"))
        assertEquals("local first",destination.resolve("first.txt").readText())
        assertEquals("keep original",existing.readText())
        assertFalse(destination.resolve("later.txt").exists())
        val remainder=clipField.get(a) as List<*>
        assertEquals(2,remainder.size)
        assertSame(clips[1],remainder[0]);assertSame(clips[2],remainder[1])
    }

    @Test fun localThumbnailDemandRetiresOnStopAndReadmitsOnlyVisiblePane()=lifecycleScenario { a,deck,_,_,c ->
        await("initial listings"){loaded(a)}
        // Existing loader's actual admission and cancellation, only suspend its
        // owned coroutine dispatcher so no decode completes before lifecycle stop.
        val queued=ArrayDeque<Runnable>()
        val dispatcher=object:kotlinx.coroutines.CoroutineDispatcher() {
            override fun dispatch(context:kotlin.coroutines.CoroutineContext,block:Runnable) { queued.addLast(block) }
        }
        val scope=kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.SupervisorJob()+dispatcher)
        val loader=Thumbnails(a,scope)
        val delegate=a.javaClass.getDeclaredField("thumbnails\$delegate").apply{isAccessible=true}
        val old=a.javaClass.getDeclaredMethod("getThumbnails").apply{isAccessible=true}.invoke(a) as Thumbnails
        old.invalidate();delegate.set(a,lazyOf(loader))
        val show=a.javaClass.getDeclaredField("showThumbnails").apply{isAccessible=true}
        val prior=show.getBoolean(a);show.setBoolean(a,true)
        try {
            deck.onSwitch(2);main.idleFor(Duration.ofMillis(650))
            val owner=browsers(a)[2];val list=field<RecyclerView>(owner,"list")
            val adapter=field<RecyclerView.Adapter<*>>(owner,"adapter")
            adapter.notifyDataSetChanged()
            fun pending()=field<Map<*,*>>(loader,"pending")
            fun bindings()=field<Map<*,*>>(loader,"bindings")
            fun visibleImage():android.widget.ImageView? {
                if(list.childCount!=1 || !list.isShown)return null
                return field(list.getChildViewHolder(list.getChildAt(0)),"image")
            }
            await("real visible local thumbnail admitted"){visibleImage()?.let{bindings().containsKey(it)}==true}
            val request=requireNotNull(bindings()[requireNotNull(visibleImage())])
            val signal=field<android.os.CancellationSignal>(request,"signal")
            assertFalse(signal.isCanceled)
            c.pause().stop()
            assertTrue("Stopped activity must cancel original decoder",signal.isCanceled)
            assertTrue(pending().isEmpty());assertTrue(bindings().isEmpty())
            // Retired work cannot mutate raster or launch decode while stopped.
            while(queued.isNotEmpty())queued.removeFirst().run()
            assertTrue(pending().isEmpty())
            c.restart().resume()
            await("visible original row readmitted"){pending().isNotEmpty()&&list.isEnabled}
            assertEquals(1,pending().size);assertEquals(1,bindings().size)
            assertNotSame(request,pending().values.single())
        } finally {
            loader.invalidate();scope.coroutineContext[kotlinx.coroutines.Job]?.cancel()
            while(queued.isNotEmpty())queued.removeFirst().run()
            delegate.set(a,lazyOf(old));show.setBoolean(a,prior)
        }
    }

    @Test fun twentySettlementsCoalesceHiddenPaneGenerations()=scenario { a,deck,root,paths ->
        await("twelve initial real listings"){loaded(a)}
        val queue=field<FileOperationQueue>(a,"operations")
        val enqueue=a.javaClass.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
        val entered=List(20){CountDownLatch(1)}
        val release=List(20){CountDownLatch(1)}
        val initialTokens=tokens(a);val initialJobs=jobs(a)
        var before=initialTokens;var previousJobs=initialJobs
        var loads=0;var jobsReplaced=0;var previouslyActiveCancelled=0
        val partial=7
        try {
            repeat(20){i->
                val work:()->Unit={
                    entered[i].countDown()
                    check(release[i].await(30,TimeUnit.SECONDS)){"Owned fixture gate expired"}
                    // Actual create + write; partial failure has a real completed
                    // mutation before reporting failure, and must still refresh.
                    FileOps.create(root,"queued-$i",false).writeText("owned mutation $i")
                    if(i==partial) error("Owned partial mutation")
                }
                enqueue.invoke(a,"Owned-$i",work)
            }
            await("first real queued worker"){entered[0].count==0L}
            repeat(20){i->
                assertEquals(FileOperationQueue.State.RUNNING,queue.records().single{it.label=="Owned-$i"}.state)
                val activeBefore=previousJobs.map{it?.isActive==true}
                release[i].countDown()
                await("settlement $i before next original worker") {
                    val row=queue.records().single{it.label=="Owned-$i"}
                    row.state==if(i==partial) FileOperationQueue.State.FAILED else FileOperationQueue.State.COMPLETED
                }
                if(i<19)await("next original worker ${i+1}"){entered[i+1].count==0L}
                val now=tokens(a);val nextJobs=jobs(a)
                assertEquals(12,now.size)
                assertEquals(setOf(0),visible(deck))
                for(p in now.indices) {
                    if(i==19 || p==0){
                        assertNotSame("visible or final settlement $i pane $p",before[p],now[p])
                        loads++
                    }else{
                        assertSame("hidden pane must not be rebound each operation",before[p],now[p])
                        assertTrue(dirty(a)[p])
                        assertFalse(field<RecyclerView>(browsers(a)[p],"list").isEnabled)
                    }
                    assertTrue("original pane token retired",before[p].get())
                    if(previousJobs[p]!==nextJobs[p])jobsReplaced++
                    if(activeBefore[p] && previousJobs[p]!!.isCancelled)previouslyActiveCancelled++
                }
                before=now;previousJobs=nextJobs
            }
            await("all final pane listings actually enabled"){loaded(a)}
            assertEquals(31,loads)
            assertEquals(31,jobsReplaced)
            assertFalse(dirty(a).any{it})
            for(p in 0..1)assertTrue(rowNames(a,p).containsAll((0 until 20).map{"queued-$it"}))
            assertEquals((0 until 20).toSet(),root.listFiles()!!.filter{it.name.startsWith("queued-")}.map{it.name.removePrefix("queued-").toInt()}.toSet())
            repeat(20){assertEquals("owned mutation $it",root.resolve("queued-$it").readText())}
            assertEquals("Owned partial mutation",queue.records().single{it.label=="Owned-$partial"}.error)
            assertFalse(queue.busy)
            assertEquals(12,paths.size)
            println("ACTUAL_COALESCED_PANE_ADMISSIONS=$loads JOBS_REPLACED=$jobsReplaced ACTIVE_CANCELLED=$previouslyActiveCancelled")
        } finally {
            release.forEach{it.countDown()}
        }
    }

    private fun visible(deck:Panes):Set<Int>{
        // Actual rendered surfaces, not index/expanded or fixture-predicted
        // visibility. Panes sets these in render() and independently drag().
        val pages=field<ViewGroup>(deck,"pages")
        return (0 until pages.childCount).filter{pages.getChildAt(it).visibility==View.VISIBLE}.toSet()
    }
    private fun motion(deck:Panes,action:Int,x:Float,y:Float,down:Long):MotionEvent =
        MotionEvent.obtain(down,SystemClock.uptimeMillis(),action,x,y,0)

    private fun rowNames(a:MainActivity,i:Int):Set<String> =
        field<List<Any>>(browsers(a)[i],"rows").map{field<String>(it,"name")}.toSet()
    private fun freshVisible(a:MainActivity,deck:Panes,marker:String){
        val shown=visible(deck)
        assertTrue(shown.all{!dirty(a)[it]})
        await("all currently visible original panes contain $marker"){
            shown.all{field<RecyclerView>(browsers(a)[it],"list").isEnabled && marker in rowNames(a,it)}
        }
    }

    @Test fun stoppedResumeAdmitsOnlyVisibleSizeListingsAndThenActualPreviews()=lifecycleScenario { a,deck,_,paths,c ->
        await("initial real pane listings"){loaded(a)}
        assertEquals(setOf(0),visible(deck))
        val initial=tokens(a)
        val initialJobs=jobs(a)
        // Controlled model state of a previously size-bearing listing.
        // The actual local listing/visibility lifecycle is exercised here;
        // native recursive Session reuse has its own native test.
        for(i in 0..10) {
            val owner=browsers(a)[i]
            owner.javaClass.getDeclaredField("hasSizes").apply{isAccessible=true}.setBoolean(owner,true)
        }
        fun pending(i:Int)=field<Boolean>(browsers(a)[i],"resumeReloadPending")
        c.pause().stop()
        paths.distinct().forEach { FileOps.create(it,"resume-marker",false) }
        // Robolectric 4.15.1 SDK35 restart() invokes Android
        // performRestart(true), which already performs onStart.
        c.restart().resume()
        await("visible current refresh") {
            !pending(0) && field<RecyclerView>(browsers(a)[0],"list").isEnabled && "resume-marker" in rowNames(a,0)
        }
        assertNotSame(initial[0],tokens(a)[0])
        assertTrue(initial[0].get())
        for(i in 1..10){
            assertTrue(pending(i));assertSame(initial[i],tokens(a)[i]);assertTrue(initial[i].get())
            assertSame(initialJobs[i],jobs(a)[i])
            assertFalse(field<RecyclerView>(browsers(a)[i],"list").isEnabled)
        }
        // Ordinary non-size listing is not newly invalidated on resume.
        assertFalse(pending(11));assertSame(initial[11],tokens(a)[11]);assertFalse(initial[11].get())
        fun shownFresh(){
            val shown=visible(deck).filter{it<=10}
            assertTrue(shown.none(::pending))
            await("visible size-bearing panes refresh"){
                shown.all{field<RecyclerView>(browsers(a)[it],"list").isEnabled && "resume-marker" in rowNames(a,it)}
            }
        }
        assertTrue(deck.beginBack())
        deck.seekBack(.65f)
        val predicted=visible(deck)
        assertTrue(predicted.contains(0)&&predicted.size>1&&predicted.size<12)
        shownFresh()
        deck.endBack(false);main.idleFor(Duration.ofMillis(650))
        deck.show(true);main.idleFor(Duration.ofMillis(650));shownFresh()
        deck.recents.center(6);main.idleFor(Duration.ofMillis(100));shownFresh()
        deck.show(false);main.idleFor(Duration.ofMillis(650))
        // Select an original still hidden size-bearing pane; actual focus
        // must retire the old owner before input even without preview.
        val hidden=(1..10).firstOrNull(::pending) ?: error("fixture exposed every size pane")
        deck.onSwitch(hidden);main.idleFor(Duration.ofMillis(650))
        assertEquals(setOf(hidden),visible(deck));shownFresh()
        assertFalse(pending(hidden));assertNotSame(initial[hidden],tokens(a)[hidden])
        assertSame(initial[11],tokens(a)[11])
        println("ACTUAL_RESUME_SIZE_DEMAND initial=1 predicted=$predicted")
    }

    @Test fun livePreviewsAdmitDirtyGenerationsBeforeVisibility()=scenario { a,deck,_,paths ->
        await("real initial pane listings"){loaded(a)}
        val queue=field<FileOperationQueue>(a,"operations")
        val enqueue=a.javaClass.getDeclaredMethod("queueLocal",String::class.java,kotlin.jvm.functions.Function0::class.java).apply{isAccessible=true}
        val entered=List(3){CountDownLatch(1)};val release=List(3){CountDownLatch(1)}
        val origins=tokens(a)
        try {
            repeat(3){i->
                val work:()->Unit={
                    entered[i].countDown();check(release[i].await(30,TimeUnit.SECONDS))
                    for(path in paths.distinct())FileOps.create(path,"phase-$i",false)
                }
                enqueue.invoke(a,"Visibility-$i",work)
            }
            await("first gated operation entered"){entered[0].count==0L}
            release[0].countDown()
            await("second worker held after first settlement"){entered[1].count==0L}
            freshVisible(a,deck,"phase-0")
            assertEquals(setOf(0),visible(deck))
            assertTrue((1..11).all{dirty(a)[it]&&tokens(a)[it]===origins[it]&&origins[it].get()})
            // Predictive preview occurs before expanded=true. Every newly
            // visible original surface must be fresh or normal loading,
            // never still pending its hidden dirty generation.
            assertTrue(deck.beginBack())
            deck.seekBack(.65f)
            val predictive=visible(deck)
            assertTrue(predictive.contains(0)&&predictive.size>1&&predictive.size<12)
            assertFalse(deck.expanded)
            freshVisible(a,deck,"phase-0")
            assertTrue((predictive-setOf(0)).all{tokens(a)[it]!==origins[it]})
            deck.endBack(false);main.idleFor(Duration.ofMillis(650))
            assertEquals(setOf(0),visible(deck))
            deck.show(true);main.idleFor(Duration.ofMillis(650))
            val overview=visible(deck)
            assertTrue(overview.contains(0)&&overview.size>1&&overview.size<12)
            freshVisible(a,deck,"phase-0")
            deck.recents.center(6);main.idleFor(Duration.ofMillis(100))
            val scrolled=visible(deck)
            assertTrue(scrolled.contains(6));assertNotEquals(overview,scrolled)
            freshVisible(a,deck,"phase-0")
            deck.show(false);main.idleFor(Duration.ofMillis(650))
            assertEquals(setOf(0),visible(deck))
            release[1].countDown()
            await("third worker held after second settlement"){entered[2].count==0L}
            freshVisible(a,deck,"phase-1")
            assertTrue(dirty(a)[1])
            val down=SystemClock.uptimeMillis()
            val y=deck.height*.5f;val startX=deck.width*.8f;val endX=deck.width*.25f
            motion(deck,MotionEvent.ACTION_DOWN,startX,y,down).also{try{deck.onInterceptTouchEvent(it)}finally{it.recycle()}}
            motion(deck,MotionEvent.ACTION_MOVE,endX,y,down).also{try{assertTrue(deck.onInterceptTouchEvent(it))}finally{it.recycle()}}
            val swipe=visible(deck);assertTrue(swipe.containsAll(setOf(0,1)));assertFalse(deck.expanded)
            freshVisible(a,deck,"phase-1")
            motion(deck,MotionEvent.ACTION_CANCEL,endX,y,down).also{try{assertTrue(deck.onTouchEvent(it))}finally{it.recycle()}}
            main.idleFor(Duration.ofMillis(650));assertEquals(setOf(0),visible(deck))
            // Ordinary selection also admits a hidden pane before input.
            assertTrue(dirty(a)[10])
            deck.onSwitch(10);main.idleFor(Duration.ofMillis(650))
            assertEquals(setOf(10),visible(deck));freshVisible(a,deck,"phase-1")
            release[2].countDown()
            await("final drain all original panes refreshed"){!queue.busy&&loaded(a)&&!dirty(a).any{it}}
            assertTrue(paths.indices.all{rowNames(a,it).containsAll(listOf("phase-0","phase-1","phase-2"))})
            println("ACTUAL_DIRTY_PREVIEW_ADMISSION predictive=$predictive overview=$overview scrolled=$scrolled swipe=$swipe")
        }finally{release.forEach{it.countDown()}}
    }
}
