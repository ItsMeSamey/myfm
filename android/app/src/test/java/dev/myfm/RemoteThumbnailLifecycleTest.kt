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
        val finished = CountDownLatch(1)
        val linked = object: Folders {
            override fun account() = error("No account request")
            override fun list(id: String?): JSONArray = error("No list request")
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
                    owner.setOnCancelListener { cancelled.countDown() }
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
            loader.invalidateRemote()
            assertTrue(cancelled.await(5,TimeUnit.SECONDS))
            assertTrue(finished.await(5,TimeUnit.SECONDS))
            shadowOf(Looper.getMainLooper()).idle()
            assertSame(fallback,row.drawable)
            assertEquals(1,requested.get())
            assertEquals(0,originalReads.get())
        } finally {
            loader.invalidate()
            scope.cancel()
        }
    }
}
