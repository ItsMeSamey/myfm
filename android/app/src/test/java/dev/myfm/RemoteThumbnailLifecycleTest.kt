package dev.myfm

import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.CancellationSignal
import android.os.Looper
import android.provider.DocumentsContract as Docs
import android.provider.DocumentsContract.Document as Doc
import android.widget.ImageView
import dev.myfm.centeral.Folders
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.job
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RemoteThumbnailLifecycleTest {
    @Test fun linkedDemandDoesNotCompeteWithTheHostOrLocalPreviewAndQueuedRetirement() {
        val app = RuntimeEnvironment.getApplication()
        val main = shadowOf(Looper.getMainLooper())
        val version = "a".repeat(64)
        fun entry(name:String):RemoteEntry {
            val id = "b".repeat(64)+"_"+"c".repeat(64)+"."+name
            return RemoteEntry(Docs.buildDocumentUri(app.packageName+".centeral",id),
                "$name.png",false,1024,"image/png",0,thumbnailVersion=version)
        }
        val first=entry("first");val removed=entry("removed");val last=entry("last")
        val firstStarted=CountDownLatch(1);val releaseFirst=CountDownLatch(1);val lastStarted=CountDownLatch(1)
        val calls=java.util.concurrent.CopyOnWriteArrayList<String>()
        val active=AtomicInteger();val maximum=AtomicInteger()
        val linked=object:Folders {
            override fun account(signal: CancellationSignal?)=error("Unexpected account")
            override fun bind(uri:android.net.Uri):Folders=this
            override fun write(id:String,offset:Long,bytes:ByteArray):Int=error("Unexpected write")
            override fun list(id:String?,signal:CancellationSignal?):JSONArray=error("Unexpected list")
            override fun stat(id:String,signal:CancellationSignal?):JSONObject=error("Unexpected stat")
            override fun read(id:String,offset:Long,length:Int,signal:CancellationSignal?):ByteArray=error("Unexpected original read")
            override fun change(op:String,id:String,fields:JSONObject.()->Unit):JSONObject=error("Unexpected change")
            override fun thumbnail(id:String,version:String,signal:CancellationSignal?):ByteArray {
                val name=id.substringAfterLast('.')
                calls.add(name);maximum.accumulateAndGet(active.incrementAndGet(),::maxOf)
                try {
                    if(name=="first") { firstStarted.countDown();check(releaseFirst.await(5,TimeUnit.SECONDS)) }
                    if(name=="last") lastStarted.countDown()
                    if(name=="platform") throw android.os.OperationCanceledException()
                    if(name=="cancelled") throw kotlinx.coroutines.CancellationException("Host retired request")
                    error("Opaque host response error; no implicit retry")
                } finally { active.decrementAndGet() }
            }
        }
        val scope=CoroutineScope(SupervisorJob()+Dispatchers.Main)
        val loader=Thumbnails(app,scope,linked)
        val view=ImageView(app);val retired=ImageView(app);val other=ImageView(app);val local=ImageView(app)
        val file=java.io.File.createTempFile("owned-thumb-",".txt",app.cacheDir).apply { writeText("local preview") }
        try {
            loader.bind(view,remote=first);main.idle();assertTrue(firstStarted.await(5,TimeUnit.SECONDS))
            loader.bind(retired,remote=removed);loader.bind(other,remote=last);main.idle()
            // Both are visible demands, but the host has one decoder. Neither may enter until first retires.
            assertFalse(lastStarted.await(200,TimeUnit.MILLISECONDS));assertEquals(listOf("first"),calls)
            // Recycled row loses its capability: ordinary rebind must cancel the queued work.
            loader.bind(retired,remote=removed.copy(thumbnailVersion=null))
            loader.bind(local,Entry(file,false,file.length(),file.lastModified()));main.idle()
            val until=System.nanoTime()+2_000_000_000L
            while(local.drawable !is android.graphics.drawable.BitmapDrawable && System.nanoTime()<until) {
                main.idle();Thread.sleep(10)
            }
            assertTrue("Local preview must finish while linked decoder is busy",local.drawable is android.graphics.drawable.BitmapDrawable)
            releaseFirst.countDown();assertTrue(lastStarted.await(5,TimeUnit.SECONDS))
            assertEquals(listOf("first","last"),calls);assertEquals(1,maximum.get())
            val drained=System.nanoTime()+2_000_000_000L
            while(scope.coroutineContext.job.children.any() && System.nanoTime()<drained) {
                main.idle();Thread.sleep(10)
            }
            assertTrue("No idle request jobs remain",scope.coroutineContext.job.children.none())
            loader.bind(view,remote=first)
            loader.bind(other,remote=last)
            main.idle()
            assertEquals("Opaque failures are not retried implicitly",listOf("first","last"),calls)
            assertTrue(scope.coroutineContext.job.children.none())
            // A cancelled producer must not strand a coalesced subscriber or
            // become a cached failure. Only new explicit demand retries it.
            val interrupted=entry("cancelled")
            loader.bind(view,remote=interrupted)
            loader.bind(other,remote=interrupted)
            fun awaitIdle() {
                val end=System.nanoTime()+3_000_000_000L
                while(scope.coroutineContext.job.children.any() && System.nanoTime()<end) {
                    main.idle();Thread.sleep(5)
                }
                assertTrue(scope.coroutineContext.job.children.none())
            }
            awaitIdle()
            assertEquals(1,calls.count { it=="cancelled" })
            loader.bind(view,remote=interrupted)
            awaitIdle()
            assertEquals(2,calls.count { it=="cancelled" })
            val platform=entry("platform")
            repeat(2) {
                loader.bind(view,remote=platform)
                loader.bind(other,remote=platform)
                awaitIdle()
            }
            assertEquals("Explicit demand after Android cancellation",2,calls.count { it=="platform" })
        }finally{releaseFirst.countDown();loader.invalidate();scope.cancel();file.delete()}
    }

    @Test fun linkedCapabilityAndOwnerCancellationNeverReadOriginal() {
        val app = RuntimeEnvironment.getApplication()
        val version = "a".repeat(64)
        val id = "b".repeat(64)+"_"+"c".repeat(64)+".owned"
        val uri = Docs.buildDocumentUri(app.packageName+".centeral",id)
        val entry = RemoteEntry(uri,"owned.png",false,1024,"image/png",Doc.FLAG_SUPPORTS_THUMBNAIL)
        val requested = AtomicInteger()
        val originalReads = AtomicInteger()
        val started = CountDownLatch(1)
        val cancelled = CountDownLatch(1)
        val releaseCancel = CountDownLatch(1)
        val cancelThread = java.util.concurrent.atomic.AtomicReference<Thread>()
        val finished = CountDownLatch(1)
        val linked = object: Folders {
            override fun account(signal: CancellationSignal?) = error("No account request")
            override fun bind(uri:android.net.Uri):Folders=this
            override fun write(id:String,offset:Long,bytes:ByteArray):Int=error("Unexpected write")
            override fun list(id: String?,signal: CancellationSignal?): JSONArray = error("No list request")
            override fun stat(id: String, signal: CancellationSignal?): JSONObject = error("No stat request")
            override fun read(id: String, offset: Long, length: Int, signal: CancellationSignal?): ByteArray {
                originalReads.incrementAndGet()
                error("No original read")
            }
            override fun change(op: String, id: String, fields: JSONObject.() -> Unit): JSONObject = error("No change request")
            override fun thumbnail(id: String, version: String, signal: CancellationSignal?): ByteArray {
                requested.incrementAndGet()
                try {
                    assertEquals(entry.uri,Docs.buildDocumentUri(app.packageName+".centeral",id))
                    assertEquals("a".repeat(64),version)
                    val owner = requireNotNull(signal)
                    owner.setOnCancelListener {
                        cancelThread.set(Thread.currentThread())
                        cancelled.countDown()
                        releaseCancel.await(400,TimeUnit.MILLISECONDS)
                    }
                    started.countDown()
                    assertTrue(cancelled.await(5,TimeUnit.SECONDS))
                    owner.throwIfCanceled()
                    error("Expected cancellation")
                } finally { finished.countDown() }
            }
        }
        val scope = CoroutineScope(SupervisorJob()+Dispatchers.Main)
        val loader = Thumbnails(app,scope,linked)
        val row = ImageView(app)
        val fallback = ColorDrawable(Color.GRAY)
        try {
            row.setImageDrawable(fallback)
            // Even a generic document-thumbnail flag cannot fall through for
            // a linked item without the host's explicit version capability.
            loader.bind(row,remote=entry)
            assertTrue(scope.coroutineContext.job.children.none())
            assertEquals(0,requested.get())
            loader.bind(row,remote=entry.copy(thumbnailVersion=version))
            shadowOf(Looper.getMainLooper()).idle()
            assertTrue(started.await(5,TimeUnit.SECONDS))
            // This is the actual settings disable/owner retirement path.
            val begin = System.nanoTime()
            loader.invalidateRemote()
            val elapsed = (System.nanoTime()-begin)/1000
            println("Thumbnail cancellation caller ${elapsed}us")
            assertTrue(cancelled.await(5,TimeUnit.SECONDS))
            assertNotSame("invalidateRemote took ${elapsed}us on caller",Thread.currentThread(),cancelThread.get())
            releaseCancel.countDown()
            assertTrue(finished.await(5,TimeUnit.SECONDS))
            shadowOf(Looper.getMainLooper()).idle()
            assertSame(fallback,row.drawable)
            assertEquals(1,requested.get())
            assertEquals(0,originalReads.get())
        } finally {
            releaseCancel.countDown()
            loader.invalidate()
            scope.cancel()
        }
    }
}
